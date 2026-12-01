// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hyperapple {

inline constexpr float kDefaultClarityValue = 50.0f;
inline constexpr char kClarityConfigFile[] = "clarity.conf";
inline constexpr char kClarityShmFile[] = "clarity.shm";
inline constexpr std::uint32_t kClarityShmMagic = 0x48414743u; // "HAGC"
inline constexpr std::uint32_t kClarityShmVersion = 1u;
inline constexpr std::size_t kClarityShmSize = 4096;

struct SharedClarityPage {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t clarityBits;
};

static_assert(sizeof(SharedClarityPage) <= kClarityShmSize);
static_assert(offsetof(SharedClarityPage, clarityBits) == 8);

inline bool isValidClarity(float clarity) {
    return std::isfinite(clarity) && clarity >= 0.0f && clarity <= 100.0f;
}

inline std::optional<float> parseClarityText(std::string_view config) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto start = config.find_first_not_of(whitespace);
    if (start == std::string_view::npos) {
        return std::nullopt;
    }
    const auto end = config.find_last_not_of(whitespace) + 1;
    const auto text = config.substr(start, end - start);

    bool seenDot = false;
    bool hasDigitsBeforeDot = false;
    bool hasDigitsAfterDot = false;
    double value = 0.0;
    double fractionScale = 0.1;
    for (const char ch : text) {
        if (ch == '.') {
            if (seenDot || !hasDigitsBeforeDot) {
                return std::nullopt;
            }
            seenDot = true;
            continue;
        }
        if (ch < '0' || ch > '9') {
            return std::nullopt;
        }
        const int digit = ch - '0';
        if (!seenDot) {
            hasDigitsBeforeDot = true;
            value = value * 10.0 + digit;
            if (value > 100.0) {
                return std::nullopt;
            }
        } else {
            hasDigitsAfterDot = true;
            value += digit * fractionScale;
            fractionScale *= 0.1;
            if (value > 100.0) {
                return std::nullopt;
            }
        }
    }
    if (!hasDigitsBeforeDot || (seenDot && !hasDigitsAfterDot)) {
        return std::nullopt;
    }
    const float result = static_cast<float>(value);
    return isValidClarity(result) ? std::optional<float>(result) : std::nullopt;
}

inline float readClarityConfig(int directory) {
    const int fd = openat(directory, kClarityConfigFile, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return kDefaultClarityValue;
    }
    std::string config;
    struct stat info{};
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 && info.st_size <= 16) {
        config.resize(static_cast<size_t>(info.st_size));
        std::size_t offset = 0;
        while (offset < config.size()) {
            const auto count = read(fd, config.data() + offset, config.size() - offset);
            if (count > 0) {
                offset += static_cast<std::size_t>(count);
            } else if (count == 0 || errno != EINTR) {
                config.clear();
                break;
            }
        }
    }
    close(fd);
    return parseClarityText(config).value_or(kDefaultClarityValue);
}

inline std::uint32_t encodeClarityFloatBits(float clarity) {
    const float clamped = isValidClarity(clarity) ? clarity : kDefaultClarityValue;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &clamped, sizeof(bits));
    return bits;
}

inline std::optional<float> readSharedClarity(const SharedClarityPage* page) {
    if (!page) {
        return std::nullopt;
    }
    if (__atomic_load_n(&page->magic, __ATOMIC_ACQUIRE) != kClarityShmMagic ||
        __atomic_load_n(&page->version, __ATOMIC_ACQUIRE) != kClarityShmVersion) {
        return std::nullopt;
    }
    const std::uint32_t bits = __atomic_load_n(&page->clarityBits, __ATOMIC_RELAXED);
    float clarity = 0.0f;
    std::memcpy(&clarity, &bits, sizeof(clarity));
    return isValidClarity(clarity) ? std::optional<float>(clarity) : std::nullopt;
}

inline bool writeAllAt(int fd, const void* data, std::size_t length, off_t offset) {
    const auto* bytes = static_cast<const char*>(data);
    while (length > 0) {
        const auto count = pwrite(fd, bytes, length, offset);
        if (count > 0) {
            bytes += count;
            length -= static_cast<std::size_t>(count);
            offset += count;
        } else if (count == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

inline bool readAllAt(int fd, void* data, std::size_t length, off_t offset) {
    auto* bytes = static_cast<char*>(data);
    while (length > 0) {
        const auto count = pread(fd, bytes, length, offset);
        if (count > 0) {
            bytes += count;
            length -= static_cast<std::size_t>(count);
            offset += count;
        } else if (count == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

// Keep the backing file's inode intact so existing PROT_READ MAP_SHARED mappings see updates.
inline bool writeClarityShm(int directory, float clarity, bool onlyIfMissingOrInvalid = false) {
    if (directory < 0 || !isValidClarity(clarity)) {
        return false;
    }
    while (flock(directory, LOCK_EX) != 0) {
        if (errno != EINTR) {
            return false;
        }
    }

    bool ok = false;
    const int fd = openat(directory, kClarityShmFile,
                          O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        struct stat info{};
        if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
            const std::uint32_t bits = encodeClarityFloatBits(clarity);
            SharedClarityPage existing{};
            const bool sized = info.st_size >= static_cast<off_t>(kClarityShmSize);
            const bool initialized = sized &&
                readAllAt(fd, &existing, sizeof(existing), 0) &&
                existing.magic == kClarityShmMagic &&
                existing.version == kClarityShmVersion;
            if (!initialized) {
                const SharedClarityPage initial{kClarityShmMagic, kClarityShmVersion, bits};
                ok = (sized || ftruncate(fd, static_cast<off_t>(kClarityShmSize)) == 0) &&
                    writeAllAt(fd, &initial, sizeof(initial), 0);
            } else if (onlyIfMissingOrInvalid) {
                ok = true;
            } else {
                ok = writeAllAt(fd, &bits, sizeof(bits),
                                static_cast<off_t>(offsetof(SharedClarityPage, clarityBits)));
            }
        }
        close(fd);
    }

    while (flock(directory, LOCK_UN) != 0 && errno == EINTR) {
    }
    return ok;
}

inline int openClarityShmReadOnly(int directory, bool createIfMissing) {
    if (directory < 0) {
        return -1;
    }
    auto tryOpen = [&]() -> int {
        const int fd = openat(directory, kClarityShmFile, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            return -1;
        }
        struct stat info{};
        SharedClarityPage header{};
        const bool valid = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
            info.st_size >= static_cast<off_t>(kClarityShmSize) &&
            readAllAt(fd, &header, sizeof(header), 0) &&
            header.magic == kClarityShmMagic &&
            header.version == kClarityShmVersion;
        if (valid) {
            return fd;
        }
        close(fd);
        return -1;
    };

    if (const int fd = tryOpen(); fd >= 0) {
        return fd;
    }
    if (!createIfMissing || !writeClarityShm(directory, readClarityConfig(directory), true)) {
        return -1;
    }
    return tryOpen();
}

inline const SharedClarityPage* mapClarityShmReadOnly(int fd) {
    if (fd < 0) {
        return nullptr;
    }
    struct stat info{};
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_size < static_cast<off_t>(kClarityShmSize)) {
        return nullptr;
    }
    void* mapped = mmap(nullptr, kClarityShmSize, PROT_READ, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        return nullptr;
    }
    const auto* page = static_cast<const SharedClarityPage*>(mapped);
    if (!readSharedClarity(page)) {
        munmap(mapped, kClarityShmSize);
        return nullptr;
    }
    return page;
}

inline bool sendClarityResponseWithFd(int socketFd, const void* payload, std::size_t length, int shmFd) {
    iovec iov{const_cast<void*>(payload), length};
    msghdr message{};
    message.msg_iov = &iov;
    message.msg_iovlen = 1;

    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    if (shmFd >= 0) {
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        cmsghdr* cmsg = CMSG_FIRSTHDR(&message);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &shmFd, sizeof(shmFd));
    }

    const auto* bytes = static_cast<const char*>(payload);
    std::size_t remaining = length;
    while (remaining > 0) {
        const ssize_t sent = sendmsg(socketFd, &message, MSG_NOSIGNAL);
        if (sent > 0) {
            const auto count = static_cast<std::size_t>(sent);
            bytes += count;
            remaining -= count;
            iov.iov_base = const_cast<char*>(bytes);
            iov.iov_len = remaining;
            // Ancillary data must only be sent once with the first non-empty write.
            message.msg_control = nullptr;
            message.msg_controllen = 0;
        } else if (sent == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

inline bool receiveClarityResponseWithFd(int socketFd, void* payload, std::size_t length, int& shmFdOut) {
    shmFdOut = -1;
    auto* bytes = static_cast<char*>(payload);
    std::size_t remaining = length;
    bool firstRead = true;
    while (remaining > 0) {
        iovec iov{bytes, remaining};
        msghdr message{};
        message.msg_iov = &iov;
        message.msg_iovlen = 1;
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        if (firstRead) {
            message.msg_control = control;
            message.msg_controllen = sizeof(control);
        }
        const ssize_t received = recvmsg(socketFd, &message, MSG_CMSG_CLOEXEC);
        if (received > 0) {
            if (firstRead) {
                firstRead = false;
                for (cmsghdr* cmsg = CMSG_FIRSTHDR(&message); cmsg; cmsg = CMSG_NXTHDR(&message, cmsg)) {
                    if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
                        cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
                        if (shmFdOut < 0) {
                            std::memcpy(&shmFdOut, CMSG_DATA(cmsg), sizeof(shmFdOut));
                        } else {
                            int extraFd = -1;
                            std::memcpy(&extraFd, CMSG_DATA(cmsg), sizeof(extraFd));
                            if (extraFd >= 0) {
                                close(extraFd);
                            }
                        }
                    }
                }
            }
            const auto count = static_cast<std::size_t>(received);
            bytes += count;
            remaining -= count;
        } else if (received == 0 || errno != EINTR) {
            if (shmFdOut >= 0) {
                close(shmFdOut);
                shmFdOut = -1;
            }
            return false;
        }
    }
    return true;
}

} // namespace hyperapple
