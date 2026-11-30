// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <jni.h>

namespace zygisk {
struct Api;
}

namespace hyperapple {

void installWindowBackdropDiscovery(zygisk::Api* api, JNIEnv* env);

} // namespace hyperapple
