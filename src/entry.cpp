#include "glass_hooks.h"
#include "hyos_glass_material.h"
#include "window_backdrop.h"

#include <sys/types.h>

#include "zygisk.hpp"
#include "zygisk_next_api.h"

#include <android/log.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

constexpr char kLogTag[] = "HyperAppleGlass";
constexpr char kScopeFile[] = "scope.conf";
constexpr char kSystemPackagesFile[] = "system-packages.list";
constexpr char kDefaultModuleDir[] = "/data/adb/modules/hyperappleglass";
constexpr size_t kMaxScopeBytes = 16 * 1024;
constexpr size_t kMaxSystemPackageBytes = 128 * 1024;

std::string readConfig(int directory, const char* name, size_t limit, bool* valid = nullptr) {
    const int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (valid) {
            *valid = errno == ENOENT;
        }
        return {};
    }

    std::string config;
    struct stat info{};
    bool fullyRead = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
                     info.st_size >= 0 && info.st_size <= static_cast<off_t>(limit);
    if (fullyRead) {
        config.resize(static_cast<size_t>(info.st_size));
        size_t offset = 0;
        while (offset < config.size()) {
            const auto count = read(fd, config.data() + offset, config.size() - offset);
            if (count > 0) {
                offset += static_cast<size_t>(count);
            } else if (count == 0 || errno != EINTR) {
                fullyRead = false;
                config.clear();
                break;
            }
        }
    }
    close(fd);
    if (valid) {
        *valid = fullyRead;
    }
    return config;
}

std::string_view nextField(std::string_view& text, char separator) {
    const auto end = text.find(separator);
    const auto field = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    return field;
}

bool containsField(std::string_view text, char separator, std::string_view field) {
    while (!text.empty()) {
        if (nextField(text, separator) == field) {
            return true;
        }
    }
    return false;
}

bool isScopePackage(std::string_view name) {
    if (name == "android") {
        return true;
    }
    if (name.find('.') == std::string_view::npos) {
        return false;
    }
    const auto isLetter = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
    };
    bool segmentStart = true;
    for (const char ch : name) {
        if (segmentStart ? !isLetter(ch) :
                !(isLetter(ch) || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.')) {
            return false;
        }
        segmentStart = ch == '.';
    }
    return !segmentStart;
}

bool areScopeRulesValid(std::string_view rules) {
    if (rules.ends_with(',')) {
        return false;
    }
    while (!rules.empty()) {
        const auto rule = nextField(rules, ',');
        if (rule != "system" && rule != "xiaomi" && rule != "miui") {
            return false;
        }
    }
    return true;
}

enum class ScopeMatch {
    Excluded,
    Included,
    SystemPackage,
};

ScopeMatch matchScope(std::string_view config, std::string_view package) {
    if (config.starts_with("\xef\xbb\xbf")) {
        config.remove_prefix(3);
    }
    bool whitelist = true;
    bool excluded = false;
    bool included = false;
    std::string_view rules = "system,xiaomi,miui";
    while (!config.empty()) {
        auto line = nextField(config, '\n');
        constexpr std::string_view whitespace = " \t\r";
        const auto start = line.find_first_not_of(whitespace);
        if (start == std::string_view::npos) {
            continue;
        }
        line = line.substr(start, line.find_last_not_of(whitespace) - start + 1);
        if (line.starts_with('#')) {
            continue;
        }
        if (line.find('=') == std::string_view::npos) {
            return ScopeMatch::Excluded;
        }
        const auto key = nextField(line, '=');
        if (key == "mode") {
            if (line != "include" && line != "exclude") {
                return ScopeMatch::Excluded;
            }
            whitelist = line != "exclude";
        } else if (key == "rules") {
            if (!areScopeRulesValid(line)) {
                return ScopeMatch::Excluded;
            }
            rules = line;
        } else if ((key == "exclude" || key == "include") && isScopePackage(line)) {
            if (key == "exclude") {
                excluded |= line == package;
            } else {
                included |= line == package;
            }
        } else {
            return ScopeMatch::Excluded;
        }
    }

    if (!whitelist) {
        return excluded ? ScopeMatch::Excluded : ScopeMatch::Included;
    }
    if (package.empty()) {
        return ScopeMatch::Excluded;
    }
    if (included ||
        (package.starts_with("com.xiaomi.") && containsField(rules, ',', "xiaomi")) ||
        (package.starts_with("com.miui.") && containsField(rules, ',', "miui"))) {
        return ScopeMatch::Included;
    }
    return containsField(rules, ',', "system") ? ScopeMatch::SystemPackage : ScopeMatch::Excluded;
}

bool permitsScope(ScopeMatch scope, std::string_view package, std::string_view systemPackages) {
    return scope == ScopeMatch::Included ||
           (scope == ScopeMatch::SystemPackage && containsField(systemPackages, '\n', package));
}

bool hasSystemPartition(std::string_view seInfo) {
    // PackageManager adds the system partition to the trusted specialization label.
    nextField(seInfo, ':'); // Skip the base SELinux label.
    while (!seInfo.empty()) {
        const auto field = nextField(seInfo, ':');
        if (field == "complete") {
            break;
        }
        if (field == "partition=system" || field == "partition=system_ext" ||
            field == "partition=product" || field == "partition=vendor" ||
            field == "partition=odm" || field == "partition=oem") {
            return true;
        }
    }
    return false;
}

std::string readJavaString(JNIEnv* env, jstring value) {
    if (!value) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        return {};
    }
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}

std::string appPackage(JNIEnv* env, const zygisk::AppSpecializeArgs& args) {
    // The app data directory identifies packages with custom process names.
    auto package = readJavaString(env, args.app_data_dir);
    const auto separator = package.rfind('/');
    if (separator != std::string::npos && separator + 1 < package.size()) {
        package.erase(0, separator + 1);
        return package;
    }
    package = readJavaString(env, args.nice_name);
    if (const auto colon = package.find(':'); colon != std::string::npos) {
        package.resize(colon);
    }
    return package;
}

bool permitsZygiskScope(zygisk::Api* api, JNIEnv* env, const zygisk::AppSpecializeArgs& args,
                        std::string_view package) {
    const int directory = api->getModuleDir();
    if (directory < 0) {
        const auto match = matchScope({}, package);
        if (match == ScopeMatch::SystemPackage) {
            return hasSystemPartition(readJavaString(env, args.se_info));
        }
        return permitsScope(match, package, {});
    }
    bool scopeValid = false;
    const auto config = readConfig(directory, kScopeFile, kMaxScopeBytes, &scopeValid);
    const auto match = scopeValid ? matchScope(config, package) : ScopeMatch::Excluded;
    bool permits = match == ScopeMatch::Included;
    if (match == ScopeMatch::SystemPackage) {
        // A trusted partition label also covers additions since the snapshot was made.
        permits = hasSystemPartition(readJavaString(env, args.se_info)) ||
            containsField(readConfig(directory, kSystemPackagesFile, kMaxSystemPackageBytes), '\n', package);
    }
    close(directory);
    return permits;
}

class AppleGlassModule final : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api* api, JNIEnv* env) override {
        api_ = api;
        env_ = env;
        env->GetJavaVM(&vm_);
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs* args) override {
        if (args->is_child_zygote && *args->is_child_zygote) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        const auto package = appPackage(env_, *args);
        if (!permitsZygiskScope(api_, env_, *args, package)) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        const auto result = hyperapple::installGlassMaterial({}, vm_, package == "com.android.systemui", true);
        if (result == hyperapple::InstallResult::Skipped) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        if (hyperapple::windowBackdropDiscoverySupported()) {
            hyperapple::installWindowBackdropDiscovery(api_, env_);
        }
        if (result == hyperapple::InstallResult::Installed &&
            hyperapple::glassDiagnosticsEnabled() && args->nice_name) {
            const auto name = readJavaString(env_, args->nice_name);
            if (!name.empty()) {
                __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "Installed Zygisk MiGlass material in %s",
                                    name.c_str());
            }
        }
    }

    void preServerSpecialize(zygisk::ServerSpecializeArgs*) override {
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

private:
    zygisk::Api* api_ = nullptr;
    JNIEnv* env_ = nullptr;
    JavaVM* vm_ = nullptr;
};

std::string hyosScope;
std::string hyosSystemPackages;
hyperapple::GlassHookBackend hyosBackend;
hyperapple::HyosPltHook hyosPltHook;

struct ScopeLengths {
    uint32_t scope;
    uint32_t systemPackages;
};

constexpr timeval kScopeSocketTimeout{1, 0};

bool sendAll(int fd, const void* data, size_t length) {
    const auto* bytes = static_cast<const char*>(data);
    while (length > 0) {
        const auto count = send(fd, bytes, length, MSG_NOSIGNAL);
        if (count > 0) {
            bytes += count;
            length -= static_cast<size_t>(count);
        } else if (count == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

bool receiveAll(int fd, void* data, size_t length) {
    auto* bytes = static_cast<char*>(data);
    while (length > 0) {
        const auto count = recv(fd, bytes, length, 0);
        if (count > 0) {
            bytes += count;
            length -= static_cast<size_t>(count);
        } else if (count == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

void onZnCompanionLoaded() {}

void onZnScopeConnected(int fd) {
    // Send only this module's two fixed files. The client supplies no input.
    const int directory = open(kDefaultModuleDir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory >= 0) {
        bool scopeValid = false;
        const auto scope = readConfig(directory, kScopeFile, kMaxScopeBytes, &scopeValid);
        const auto systemPackages = readConfig(directory, kSystemPackagesFile, kMaxSystemPackageBytes);
        close(directory);
        const ScopeLengths lengths{
            static_cast<uint32_t>(scope.size()),
            static_cast<uint32_t>(systemPackages.size()),
        };
        if (scopeValid &&
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &kScopeSocketTimeout,
                       sizeof(kScopeSocketTimeout)) == 0 &&
            sendAll(fd, &lengths, sizeof(lengths)) &&
            sendAll(fd, scope.data(), scope.size())) {
            sendAll(fd, systemPackages.data(), systemPackages.size());
        }
    }
    close(fd);
}

bool receiveHyosScope(int fd) {
    ScopeLengths lengths{};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &kScopeSocketTimeout,
                   sizeof(kScopeSocketTimeout)) != 0 ||
        !receiveAll(fd, &lengths, sizeof(lengths)) ||
        lengths.scope > kMaxScopeBytes || lengths.systemPackages > kMaxSystemPackageBytes) {
        return false;
    }
    hyosScope.resize(lengths.scope);
    hyosSystemPackages.resize(lengths.systemPackages);
    return receiveAll(fd, hyosScope.data(), hyosScope.size()) &&
           receiveAll(fd, hyosSystemPackages.data(), hyosSystemPackages.size());
}

bool loadHyosScope(void* handle, const ZygiskNextAPI* api) {
    const int fd = api->connectCompanion ? api->connectCompanion(handle) : -1;
    if (fd < 0) {
        return false;
    }
    const bool loaded = receiveHyosScope(fd);
    close(fd);
    return loaded;
}

void onHyosAppSpecialized(const ZnHyosAppSpecializeArgs* args) {
    if (!args) {
        return;
    }
    const std::string_view package = args->package_name ? args->package_name : "";
    const auto match = matchScope(hyosScope, package);
    const bool permits = (match == ScopeMatch::SystemPackage && args->se_info && hasSystemPartition(args->se_info)) ||
        permitsScope(match, package, hyosSystemPackages);
    const bool diagnostics = hyperapple::glassDiagnosticsEnabled();
    const char* process = args->process_name ? args->process_name : "(unknown)";
    if (diagnostics) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "HyOS specialization process=%s inScope=%d",
                            process, permits);
    }
    if (!permits) {
        return;
    }
    const auto result = hyperapple::installGlassMaterial(hyosBackend);
    if (result == hyperapple::InstallResult::Installed && diagnostics) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                            "Installed HyOS HWUI MiGlass material in %s", process);
    }
    hyperapple::installHyosGlassMaterial(hyosBackend, hyosPltHook);
}

void onZnLoaded(void* handle, const ZygiskNextAPI* api) {
    if (!api || !api->getRuntime || !api->inlineHook || !api->inlineUnhook) {
        return;
    }
    const auto* runtime = api->getRuntime();
    if (!runtime || runtime->type != ZN_RUNTIME_HYOS ||
        runtime->api_version < ZYGISK_NEXT_HYOS_API_VERSION || !runtime->registerModule) {
        return;
    }
    // Snapshot the rules before forking so child processes need no socket or file access.
    if (!loadHyosScope(handle, api)) {
        __android_log_write(ANDROID_LOG_WARN, kLogTag, "Could not read HyOS scope from the ZN companion");
        return;
    }
    hyosBackend = {api->inlineHook, api->inlineUnhook};
    hyosPltHook = api->pltHook;
    // Apply the material in each matching child process.
    static constexpr ZygiskNextHyosModule module{ZYGISK_NEXT_HYOS_API_VERSION, onHyosAppSpecialized};
    if (runtime->registerModule(&module) != ZN_SUCCESS) {
        __android_log_write(ANDROID_LOG_WARN, kLogTag, "HyOS child callback registration failed");
    } else if (hyperapple::glassDiagnosticsEnabled()) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "Registered HyOS child callback (API %d)",
                            runtime->api_version);
    }
}

} // namespace

REGISTER_ZYGISK_MODULE(AppleGlassModule)

extern "C" {
ZygiskNextModule zn_module{ZYGISK_NEXT_API_VERSION, onZnLoaded};
ZygiskNextCompanionModule zn_companion_module{
    ZYGISK_NEXT_API_VERSION, onZnCompanionLoaded, onZnScopeConnected,
};
}
