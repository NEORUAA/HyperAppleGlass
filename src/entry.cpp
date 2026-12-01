#include "glass_hooks.h"
#include "hyos_glass_material.h"
#include "window_backdrop.h"

#include <sys/types.h>

#include "zygisk.hpp"
#include "zygisk_next_api.h"

#include <android/log.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace {

constexpr char kLogTag[] = "HyperAppleGlass";
constexpr char kScopeFile[] = "scope.conf";
constexpr char kSystemPackagesFile[] = "system-packages.list";
constexpr char kClarityFile[] = "clarity.conf";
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

float readClarity(int directory) {
    const auto config = readConfig(directory, kClarityFile, 16);
    constexpr std::string_view whitespace = " \t\r\n";
    const auto start = config.find_first_not_of(whitespace);
    if (start == std::string::npos) {
        return hyperapple::kDefaultGlassClarity;
    }
    const auto end = config.find_last_not_of(whitespace) + 1;
    const auto text = std::string_view(config).substr(start, end - start);

    bool seenDot = false;
    bool hasDigitsBeforeDot = false;
    bool hasDigitsAfterDot = false;
    double value = 0.0;
    double fractionScale = 0.1;
    for (const char ch : text) {
        if (ch == '.') {
            if (seenDot || !hasDigitsBeforeDot) {
                return hyperapple::kDefaultGlassClarity;
            }
            seenDot = true;
            continue;
        }
        if (ch < '0' || ch > '9') {
            return hyperapple::kDefaultGlassClarity;
        }
        const int digit = ch - '0';
        if (!seenDot) {
            hasDigitsBeforeDot = true;
            value = value * 10.0 + digit;
            if (value > 100.0) {
                return hyperapple::kDefaultGlassClarity;
            }
        } else {
            hasDigitsAfterDot = true;
            value += digit * fractionScale;
            fractionScale *= 0.1;
            if (value > 100.0) {
                return hyperapple::kDefaultGlassClarity;
            }
        }
    }
    if (!hasDigitsBeforeDot || (seenDot && !hasDigitsAfterDot)) {
        return hyperapple::kDefaultGlassClarity;
    }
    const float result = static_cast<float>(value);
    return std::isfinite(result) && result >= 0.0f && result <= 100.0f
        ? result : hyperapple::kDefaultGlassClarity;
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

struct AppSettings {
    bool permits;
    float clarity = hyperapple::kDefaultGlassClarity;
};

AppSettings zygiskAppSettings(zygisk::Api* api, JNIEnv* env, const zygisk::AppSpecializeArgs& args,
                              std::string_view package) {
    const int directory = api->getModuleDir();
    if (directory < 0) {
        const auto match = matchScope({}, package);
        if (match == ScopeMatch::SystemPackage) {
            return {hasSystemPartition(readJavaString(env, args.se_info))};
        }
        return {permitsScope(match, package, {})};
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
    const auto clarity = permits ? readClarity(directory) : hyperapple::kDefaultGlassClarity;
    close(directory);
    return {permits, clarity};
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
        const auto settings = zygiskAppSettings(api_, env_, *args, package);
        if (!settings.permits) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        const auto result = hyperapple::installGlassMaterial(
            settings.clarity, {}, vm_, package == "com.android.systemui", true);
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
                __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "Installed Zygisk MiGlass material in %s clarity=%.2f",
                                    name.c_str(), static_cast<double>(settings.clarity));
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
float hyosClarity = hyperapple::kDefaultGlassClarity;
hyperapple::GlassHookBackend hyosBackend;
hyperapple::HyosPltHook hyosPltHook;
const ZygiskNextAPI* hyosApi;
void* hyosModuleHandle;

struct ScopeLengths {
    uint32_t scope;
    uint32_t systemPackages;
};

enum class CompanionRequest : std::uint8_t {
    Scope = 1,
    Clarity = 2,
};

constexpr std::uint32_t kClarityReplyTag = UINT32_MAX;
constexpr int kLegacyRequestWaitMs = 50;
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

bool validClarity(float clarity) {
    return std::isfinite(clarity) && clarity >= 0.0f && clarity <= 100.0f;
}

std::uint32_t encodeWireClarity(float clarity) {
    if (!validClarity(clarity) || clarity == 0.0f) {
        return 0;
    }
    // Keep non-zero float payloads clear of legacy uint32 (0..100) clarity packets.
    const float normalized = std::max(clarity, 1e-4f);
    std::uint32_t bits = 0;
    std::memcpy(&bits, &normalized, sizeof(bits));
    return bits;
}

std::optional<float> decodeWireClarity(std::uint32_t wire) {
    if (wire <= 100) {
        return static_cast<float>(wire);
    }
    float clarity = 0.0f;
    std::memcpy(&clarity, &wire, sizeof(clarity));
    if (validClarity(clarity)) {
        return clarity;
    }
    return std::nullopt;
}

void sendHyosScope(int fd, int directory) {
    bool scopeValid = false;
    const auto scope = readConfig(directory, kScopeFile, kMaxScopeBytes, &scopeValid);
    if (!scopeValid) {
        return;
    }
    const auto systemPackages = readConfig(directory, kSystemPackagesFile, kMaxSystemPackageBytes);
    const std::uint32_t clarityWire = encodeWireClarity(readClarity(directory));
    const ScopeLengths lengths{
        static_cast<uint32_t>(scope.size()),
        static_cast<uint32_t>(systemPackages.size()),
    };
    if (sendAll(fd, &lengths, sizeof(lengths)) &&
        sendAll(fd, scope.data(), scope.size()) &&
        sendAll(fd, systemPackages.data(), systemPackages.size())) {
        sendAll(fd, &clarityWire, sizeof(clarityWire));
    }
}

void onZnSettingsConnected(int fd) {
    // Legacy clients wait for the scope without sending a request.
    CompanionRequest request = CompanionRequest::Scope;
    pollfd pending{fd, POLLIN, 0};
    if (poll(&pending, 1, kLegacyRequestWaitMs) > 0) {
        recv(fd, &request, sizeof(request), MSG_DONTWAIT);
    }
    const int directory = open(kDefaultModuleDir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory >= 0) {
        if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &kScopeSocketTimeout,
                       sizeof(kScopeSocketTimeout)) == 0) {
            if (request == CompanionRequest::Clarity) {
                const std::uint32_t reply[]{kClarityReplyTag, encodeWireClarity(readClarity(directory))};
                sendAll(fd, reply, sizeof(reply));
            } else {
                sendHyosScope(fd, directory);
            }
        }
        close(directory);
    }
    close(fd);
}

int connectHyosSettings(void* handle, const ZygiskNextAPI* api, CompanionRequest request) {
    const int fd = api->connectCompanion ? api->connectCompanion(handle) : -1;
    if (fd >= 0) {
        // An older companion can send its response and close before reading a request.
        sendAll(fd, &request, sizeof(request));
    }
    return fd;
}

bool receiveCompanionHeader(int fd, void* header, size_t length) {
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &kScopeSocketTimeout, sizeof(kScopeSocketTimeout)) == 0 &&
        receiveAll(fd, header, length);
}

bool validScopeLengths(ScopeLengths lengths) {
    return lengths.scope <= kMaxScopeBytes && lengths.systemPackages <= kMaxSystemPackageBytes;
}

std::optional<float> receiveClarity(int fd) {
    // A companion already running during an upgrade may only send the scope.
    std::uint32_t clarityWire = 0;
    if (receiveAll(fd, &clarityWire, sizeof(clarityWire))) {
        return decodeWireClarity(clarityWire);
    }
    return std::nullopt;
}

bool receiveHyosScope(int fd) {
    ScopeLengths lengths{};
    if (!receiveCompanionHeader(fd, &lengths, sizeof(lengths)) || !validScopeLengths(lengths)) {
        return false;
    }
    hyosScope.resize(lengths.scope);
    hyosSystemPackages.resize(lengths.systemPackages);
    if (!receiveAll(fd, hyosScope.data(), hyosScope.size()) ||
        !receiveAll(fd, hyosSystemPackages.data(), hyosSystemPackages.size())) {
        return false;
    }
    hyosClarity = receiveClarity(fd).value_or(hyperapple::kDefaultGlassClarity);
    return true;
}

struct HyosAppClarity {
    float value = hyosClarity;
    const char* source = "inherited";
};

HyosAppClarity receiveHyosAppClarity(int fd) {
    std::uint32_t reply[2]{};
    if (!receiveCompanionHeader(fd, reply, sizeof(reply))) {
        return {};
    }
    if (reply[0] == kClarityReplyTag) {
        if (const auto clarity = decodeWireClarity(reply[1])) {
            return {*clarity, "compact"};
        }
        return {};
    }

    // An older companion sends the full scope response regardless of the request.
    const ScopeLengths lengths{reply[0], reply[1]};
    if (!validScopeLengths(lengths)) {
        return {};
    }
    std::array<char, 4096> buffer;
    std::size_t remaining = static_cast<std::size_t>(lengths.scope) + lengths.systemPackages;
    while (remaining != 0) {
        const auto chunk = std::min(remaining, buffer.size());
        if (!receiveAll(fd, buffer.data(), chunk)) {
            return {};
        }
        remaining -= chunk;
    }
    if (const auto clarity = receiveClarity(fd)) {
        return {*clarity, "legacy"};
    }
    return {};
}

HyosAppClarity readHyosAppClarity() {
    const int fd = connectHyosSettings(hyosModuleHandle, hyosApi, CompanionRequest::Clarity);
    if (fd < 0) {
        return {};
    }
    const auto clarity = receiveHyosAppClarity(fd);
    close(fd);
    return clarity;
}

bool loadHyosScope(void* handle, const ZygiskNextAPI* api) {
    const int fd = connectHyosSettings(handle, api, CompanionRequest::Scope);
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
    const auto clarity = readHyosAppClarity();
    if (diagnostics) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                            "HyOS material setting process=%s clarity=%.2f source=%s",
                            process, static_cast<double>(clarity.value), clarity.source);
    }
    const auto result = hyperapple::installGlassMaterial(clarity.value, hyosBackend);
    if (result == hyperapple::InstallResult::Installed && diagnostics) {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                            "Installed HyOS HWUI MiGlass material in %s", process);
    }
    hyperapple::installHyosGlassMaterial(clarity.value, hyosBackend, hyosPltHook);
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
    // Apply the inherited scope before any companion connection in the child.
    if (!loadHyosScope(handle, api)) {
        __android_log_write(ANDROID_LOG_WARN, kLogTag, "Could not read HyOS scope from the ZN companion");
        return;
    }
    hyosApi = api;
    hyosModuleHandle = handle;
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
    ZYGISK_NEXT_API_VERSION, onZnCompanionLoaded, onZnSettingsConnected,
};
}
