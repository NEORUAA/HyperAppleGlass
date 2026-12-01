// SPDX-License-Identifier: Apache-2.0
#include "clarity_shm.h"

#include <fcntl.h>
#include <string_view>
#include <unistd.h>

int main(int argc, char* argv[]) {
    if (argc != 3) {
        return 1;
    }
    const bool syncFromConfig = std::string_view(argv[1]) == "--sync";
    const char* moduleDir = syncFromConfig ? argv[2] : argv[1];
    const int directory = open(moduleDir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory < 0) {
        return 1;
    }

    bool ok = false;
    if (syncFromConfig) {
        ok = hyperapple::writeClarityShm(directory, hyperapple::readClarityConfig(directory));
    } else if (const auto clarity = hyperapple::parseClarityText(argv[2])) {
        ok = hyperapple::writeClarityShm(directory, *clarity);
    }
    close(directory);
    return ok ? 0 : 1;
}
