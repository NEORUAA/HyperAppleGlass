#pragma once

#include <cstddef>

// Native ABI used by the HyOS adapter, based on the public v1.5.3 API.
// https://github.com/Dr-TSNG/ZygiskNext/tree/cddf38d5b1501d0cbf08393767afed09ac478b14

inline constexpr int ZYGISK_NEXT_API_VERSION = 4;
inline constexpr int ZYGISK_NEXT_HYOS_API_VERSION = 1;
inline constexpr int ZN_SUCCESS = 0;

struct ZygiskNextRuntime;

struct ZygiskNextAPI {
    using ReservedFunction = void (*)();

    int (*pltHook)(void* base, const char* symbol, void* replacement, void** original);
    int (*inlineHook)(void* target, void* replacement, void** original);
    int (*inlineUnhook)(void* target);
    ReservedFunction reservedResolver[5];
    int (*connectCompanion)(void* handle);
    const ZygiskNextRuntime* (*getRuntime)();
};

static_assert(offsetof(ZygiskNextAPI, connectCompanion) == 8 * sizeof(void*));
static_assert(offsetof(ZygiskNextAPI, getRuntime) == 9 * sizeof(void*));

struct ZygiskNextModule {
    int target_api_version;
    void (*onModuleLoaded)(void* handle, const ZygiskNextAPI* api);
};

enum ZygiskNextRuntimeType : int {
    ZN_RUNTIME_HYOS = 1,
};

struct ZygiskNextRuntime {
    ZygiskNextRuntimeType type;
    int api_version;
    int (*registerModule)(const void* module);
};

struct ZnHyosAppSpecializeArgs {
    const char* process_name;
    const char* package_name;
    const char* se_info;
};

struct ZygiskNextHyosModule {
    int target_api_version;
    void (*onAppSpecialized)(const ZnHyosAppSpecializeArgs* args);
};

struct ZygiskNextCompanionModule {
    int target_api_version;
    void (*onCompanionLoaded)();
    void (*onModuleConnected)(int fd);
};

extern "C" [[gnu::visibility("default")]] ZygiskNextModule zn_module;
extern "C" [[gnu::visibility("default")]] ZygiskNextCompanionModule zn_companion_module;
