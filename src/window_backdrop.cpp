// SPDX-License-Identifier: Apache-2.0
#include "window_backdrop.h"

#include "glass_hooks.h"

#include <android/log.h>
#include <sys/types.h>

#include "zygisk.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <vector>

namespace hyperapple {
namespace {

constexpr char kHardwareRenderer[] = "android/graphics/HardwareRenderer";
constexpr char kLogTag[] = "HyperAppleGlass";
constexpr jint kBaseApplication = 1;
constexpr jint kMatchParent = -1;
constexpr jint kTransparent = -2;
constexpr jint kTranslucent = -3;

using RendererSetName = void (*)(JNIEnv*, jclass, jlong, jstring);
RendererSetName originalRendererSetName;

struct WindowApi {
    bool load(JNIEnv* env) {
        const auto manager = env->FindClass("android/view/WindowManagerGlobal");
        if (!manager) {
            return false;
        }
        getInstance = env->GetStaticMethodID(manager, "getInstance", "()Landroid/view/WindowManagerGlobal;");
        getViewRootNames = method(env, manager, "getViewRootNames", "()[Ljava/lang/String;");
        getRootView = method(env, manager, "getRootView", "(Ljava/lang/String;)Landroid/view/View;");
        if (!getRootView) {
            return false;
        }
        const auto view = env->FindClass("android/view/View");
        if (!view) {
            return false;
        }
        getLayoutParams = method(env, view, "getLayoutParams", "()Landroid/view/ViewGroup$LayoutParams;");
        isAttachedToWindow = method(env, view, "isAttachedToWindow", "()Z");
        getRenderNode = method(env, view, "getRenderNode", "()Landroid/graphics/RenderNode;");
        getRadius = method(env, view, "getMiBackgroundBlurRadius", "()I");
        setRadius = method(env, view, "setMiBackgroundBlurRadius", "(I)V");
        if (!setRadius) {
            return false;
        }
        const auto node = env->FindClass("android/graphics/RenderNode");
        if (!node) {
            return false;
        }
        getUniqueId = method(env, node, "getUniqueId", "()J");
        if (!getUniqueId) {
            return false;
        }
        const auto params = env->FindClass("android/view/WindowManager$LayoutParams");
        if (!params) {
            return false;
        }
        type = field(env, params, "type");
        width = field(env, params, "width");
        height = field(env, params, "height");
        format = field(env, params, "format");
        return format != nullptr;
    }

    jmethodID getInstance;
    jmethodID getViewRootNames;
    jmethodID getRootView;
    jmethodID getLayoutParams;
    jmethodID isAttachedToWindow;
    jmethodID getRenderNode;
    jmethodID getRadius;
    jmethodID setRadius;
    jmethodID getUniqueId;
    jfieldID type;
    jfieldID width;
    jfieldID height;
    jfieldID format;

private:
    static jmethodID method(JNIEnv* env, jclass type, const char* name, const char* signature) {
        return env->ExceptionCheck() ? nullptr : env->GetMethodID(type, name, signature);
    }

    static jfieldID field(JNIEnv* env, jclass type, const char* name) {
        return env->ExceptionCheck() ? nullptr : env->GetFieldID(type, name, "I");
    }
};

WindowApi windowApi;

struct WindowRoot {
    std::uint64_t id;
    jweak root;
};

std::mutex rootsMutex;
std::vector<WindowRoot> registeredRoots;

bool matchesRootKey(std::string_view key, std::string_view title) {
    if (!key.starts_with(title)) {
        return false;
    }
    key.remove_prefix(title.size());
    if (!key.starts_with('/')) {
        return false;
    }
    key.remove_prefix(1);
    // WindowManagerGlobal appends the actual Java class and the root's int hash.
    const auto classEnd = key.find('@');
    if (classEnd == 0 || classEnd == std::string_view::npos ||
        key.substr(0, classEnd).find_first_of("/ \t\r\n") != std::string_view::npos) {
        return false;
    }
    const auto hash = key.substr(classEnd + 1);
    return !hash.empty() && hash.size() <= 2 * sizeof(jint) && std::ranges::all_of(hash, [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}

bool isRootKey(JNIEnv* env, jstring key, std::string_view title) {
    const auto* chars = env->GetStringUTFChars(key, nullptr);
    if (!chars) {
        return false;
    }
    const bool matches = matchesRootKey(chars, title);
    env->ReleaseStringUTFChars(key, chars);
    return matches;
}

jobject findNamedRoot(JNIEnv* env, jobject manager, jobjectArray keys, jstring name) {
    const auto* title = env->GetStringUTFChars(name, nullptr);
    if (!title) {
        return nullptr;
    }
    const auto count = env->GetArrayLength(keys);
    jobject matching = nullptr;
    jobject unattached = nullptr;
    int matches = 0;
    int unattachedMatches = 0;
    for (jsize i = 0; i < count && !env->ExceptionCheck(); ++i) {
        const auto key = static_cast<jstring>(env->GetObjectArrayElement(keys, i));
        if (!key || !isRootKey(env, key, title)) {
            env->DeleteLocalRef(key);
            continue;
        }
        const auto root = env->CallObjectMethod(manager, windowApi.getRootView, key);
        env->DeleteLocalRef(key);
        if (!root || env->ExceptionCheck()) {
            continue;
        }
        const bool attached = env->CallBooleanMethod(root, windowApi.isAttachedToWindow);
        ++matches;
        if (!attached) {
            ++unattachedMatches;
            if (!unattached) {
                unattached = root;
                continue;
            }
        }
        if (matches == 1) {
            matching = root;
        } else {
            env->DeleteLocalRef(root);
        }
    }
    env->ReleaseStringUTFChars(name, title);
    // Initial naming happens during addView, before the new root attaches. An
    // attached window can have the same title when an activity has two instances.
    if (unattachedMatches == 1) {
        return unattached;
    }
    return matches == 1 ? matching : nullptr;
}

bool updateRegistration(JNIEnv* env, jobject root, std::uint64_t id, bool eligible) {
    const std::lock_guard lock(rootsMutex);
    std::erase_if(registeredRoots, [env, id, eligible](const WindowRoot& entry) {
        if ((entry.id != id || eligible) && !env->IsSameObject(entry.root, nullptr)) {
            return false;
        }
        unregisterWindowBackdrop(entry.id);
        env->DeleteWeakGlobalRef(entry.root);
        return true;
    });
    if (!eligible || std::ranges::any_of(registeredRoots, [id](const WindowRoot& entry) {
            return entry.id == id;
        })) {
        return false;
    }
    const auto ref = env->NewWeakGlobalRef(root);
    if (!ref) {
        return false;
    }
    registeredRoots.push_back({id, ref});
    registerWindowBackdrop(id);
    return true;
}

void discoverBackdrop(JNIEnv* env, jstring name) {
    const auto managerClass = env->FindClass("android/view/WindowManagerGlobal");
    if (!managerClass) {
        return;
    }
    const auto manager = env->CallStaticObjectMethod(managerClass, windowApi.getInstance);
    if (!manager || env->ExceptionCheck()) {
        return;
    }
    const auto names = static_cast<jobjectArray>(env->CallObjectMethod(manager, windowApi.getViewRootNames));
    if (!names || env->ExceptionCheck()) {
        return;
    }
    const auto root = findNamedRoot(env, manager, names, name);
    if (!root || env->ExceptionCheck()) {
        return;
    }
    const auto params = env->CallObjectMethod(root, windowApi.getLayoutParams);
    if (!params || env->ExceptionCheck()) {
        return;
    }
    const auto paramsClass = env->FindClass("android/view/WindowManager$LayoutParams");
    if (!paramsClass || !env->IsInstanceOf(params, paramsClass)) {
        return;
    }
    const auto format = env->GetIntField(params, windowApi.format);
    const bool eligible = (format == kTransparent || format == kTranslucent) &&
        env->GetIntField(params, windowApi.type) == kBaseApplication &&
        env->GetIntField(params, windowApi.width) == kMatchParent &&
        env->GetIntField(params, windowApi.height) == kMatchParent;
    const auto node = env->CallObjectMethod(root, windowApi.getRenderNode);
    if (!node || env->ExceptionCheck()) {
        return;
    }
    const auto id = static_cast<std::uint64_t>(env->CallLongMethod(node, windowApi.getUniqueId));
    if (!id || env->ExceptionCheck() || !updateRegistration(env, root, id, eligible)) {
        return;
    }
    // An activity can set its blur before its renderer exists. Replay only the
    // authored value so the native setter applies the policy once.
    const auto radius = env->CallIntMethod(root, windowApi.getRadius);
    if (radius > 0 && !env->ExceptionCheck()) {
        env->CallVoidMethod(root, windowApi.setRadius, radius);
    }
}

void onRendererSetName(JNIEnv* env, jclass renderer, jlong proxy, jstring name) {
    originalRendererSetName(env, renderer, proxy, name);
    if (!name || env->ExceptionCheck()) {
        return;
    }
    if (env->PushLocalFrame(12) == JNI_OK) {
        discoverBackdrop(env, name);
        env->PopLocalFrame(nullptr);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
}

} // namespace

void installWindowBackdropDiscovery(zygisk::Api* api, JNIEnv* env) {
    if (!api || !env || env->ExceptionCheck() || originalRendererSetName) {
        return;
    }
    if (env->PushLocalFrame(8) == JNI_OK) {
        if (windowApi.load(env)) {
            const auto replacement = reinterpret_cast<void*>(onRendererSetName);
            JNINativeMethod hook{"nSetName", "(JLjava/lang/String;)V", replacement};
            api->hookJniNativeMethods(env, kHardwareRenderer, &hook, 1);
            if (hook.fnPtr != replacement) {
                originalRendererSetName = reinterpret_cast<RendererSetName>(hook.fnPtr);
            }
        }
        env->PopLocalFrame(nullptr);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    if (glassDiagnosticsEnabled()) {
        __android_log_write(ANDROID_LOG_DEBUG, kLogTag, originalRendererSetName
            ? "Window backdrop discovery installed" : "Window backdrop discovery unavailable");
    }
}

} // namespace hyperapple
