#include "DiskStore.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace motion::detail {

    namespace {

        constexpr const char *kCacheDirEnv = "YOGHOURT_MOTION_IMAGE_CACHE_DIR";
        constexpr std::size_t kExpectedHexKeyLength = 64u;
        constexpr int kMaxTempCreateAttempts = 16;

        std::atomic<std::uint64_t> &tempSequence() noexcept {
            static std::atomic<std::uint64_t> seq{ 0 };
            return seq;
        }

        bool isDisabledValue(std::string_view value) noexcept {
            if(value.empty() || value == "0") {
                return true;
            }
            if(value.size() == 3u) {
                return (value[0] == 'o' || value[0] == 'O') &&
                    (value[1] == 'f' || value[1] == 'F') &&
                    (value[2] == 'f' || value[2] == 'F');
            }
            if(value.size() == 8u) {
                static constexpr std::string_view kDisabled = "disabled";
                for(std::size_t i = 0; i < kDisabled.size(); ++i) {
                    const auto ch = static_cast<unsigned char>(value[i]);
                    if(std::tolower(ch) !=
                       static_cast<unsigned char>(kDisabled[i])) {
                        return false;
                    }
                }
                return true;
            }
            return false;
        }

        bool isLowerHexKey(std::string_view hexKey) noexcept {
            if(hexKey.size() != kExpectedHexKeyLength) {
                return false;
            }
            for(const char ch : hexKey) {
                const bool digit = ch >= '0' && ch <= '9';
                const bool lowerHex = ch >= 'a' && ch <= 'f';
                if(!digit && !lowerHex) {
                    return false;
                }
            }
            return true;
        }

        std::string formatErrno(int err) {
            return std::strerror(err);
        }

        std::filesystem::path
        makeTempPath(const std::filesystem::path &parentDir,
                     std::string_view hexKey, std::uint64_t seq) {
            const auto pid = static_cast<std::uint64_t>(::getpid());
            const auto tid = static_cast<std::uint64_t>(
                std::hash<std::thread::id>{}(std::this_thread::get_id()));
            std::string name;
            name.reserve(hexKey.size() + 64u);
            name.push_back('.');
            name.append(hexKey);
            name.push_back('.');
            name.append(std::to_string(pid));
            name.push_back('.');
            name.append(std::to_string(tid));
            name.push_back('.');
            name.append(std::to_string(seq));
            name.append(".tmp");
            return parentDir / name;
        }

        int createUniqueTempFile(const std::filesystem::path &parentDir,
                                 std::string_view hexKey,
                                 std::filesystem::path &outTempPath,
                                 int &outErrno) {
            for(int attempt = 0; attempt < kMaxTempCreateAttempts; ++attempt) {
                const auto seq =
                    tempSequence().fetch_add(1u, std::memory_order_relaxed);
                auto candidate = makeTempPath(parentDir, hexKey, seq);
                const int fd =
                    ::open(candidate.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
                if(fd >= 0) {
                    outTempPath = std::move(candidate);
                    return fd;
                }
                const int err = errno;
                if(err != EEXIST) {
                    outErrno = err;
                    return -1;
                }
            }
            outErrno = EEXIST;
            return -1;
        }

        bool writeAll(int fd, std::span<const std::uint8_t> bytes,
                      int &outErrno) {
            const std::uint8_t *cursor = bytes.data();
            std::size_t remaining = bytes.size();
            while(remaining > 0) {
                const ssize_t written = ::write(fd, cursor, remaining);
                if(written > 0) {
                    cursor += written;
                    remaining -= static_cast<std::size_t>(written);
                    continue;
                }
                if(written < 0 && errno == EINTR) {
                    continue;
                }
                outErrno = written < 0 ? errno : EIO;
                return false;
            }
            return true;
        }

    } // namespace

    std::optional<std::filesystem::path> resolveMotionImageCacheDir() {
        if(const char *overrideDir = std::getenv(kCacheDirEnv)) {
            const std::string_view value(overrideDir);
            if(isDisabledValue(value)) {
                return std::nullopt;
            }
            return std::filesystem::path(value);
        }

#if defined(__APPLE__)
        const char *home = std::getenv("HOME");
        if(home == nullptr || home[0] == '\0') {
            return std::nullopt;
        }
        return std::filesystem::path(home) / "Library" / "Caches" / "Yoghourt" /
            "motion-image";
#else
        if(const char *xdgCache = std::getenv("XDG_CACHE_HOME");
           xdgCache != nullptr && xdgCache[0] != '\0') {
            return std::filesystem::path(xdgCache) / "yoghourt" /
                "motion-image";
        }
        const char *home = std::getenv("HOME");
        if(home == nullptr || home[0] == '\0') {
            return std::nullopt;
        }
        return std::filesystem::path(home) / ".cache" / "yoghourt" /
            "motion-image";
#endif
    }

    std::optional<std::filesystem::path>
    resolveMotionImageCachePath(std::uint32_t formatVersion,
                                std::string_view hexKey) {
        if(!isLowerHexKey(hexKey)) {
            return std::nullopt;
        }
        auto rootDir = resolveMotionImageCacheDir();
        if(!rootDir) {
            return std::nullopt;
        }
        const std::string versionDir = "v" + std::to_string(formatVersion);
        const std::string shardDir(hexKey.substr(0, 2));
        std::string fileName(hexKey);
        fileName.append(".yoms"); // Yoghourt Metasave
        return *rootDir / versionDir / shardDir / fileName;
    }

    DiskStoreResult storeMotionImageAtomic(std::uint32_t formatVersion,
                                           std::string_view hexKey,
                                           std::span<const std::uint8_t> bytes) {
        if(bytes.empty()) {
            return { false, {}, "motion image buffer is empty" };
        }
        auto targetPath = resolveMotionImageCachePath(formatVersion, hexKey);
        if(!targetPath) {
            return { false, {}, "disk cache disabled or invalid cache key" };
        }

        const auto parentDir = targetPath->parent_path();
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        if(ec) {
            return { false, *targetPath, ec.message() };
        }

        std::filesystem::path tempPath;
        int err = 0;
        const int fd = createUniqueTempFile(parentDir, hexKey, tempPath, err);
        if(fd < 0) {
            return { false, *targetPath, formatErrno(err) };
        }

        const bool wrote = writeAll(fd, bytes, err);
        const int closeResult = ::close(fd);
        const int closeErr = closeResult == 0 ? 0 : errno;
        if(!wrote) {
            ::unlink(tempPath.c_str());
            return { false, *targetPath, formatErrno(err) };
        }
        if(closeErr != 0) {
            ::unlink(tempPath.c_str());
            return { false, *targetPath, formatErrno(closeErr) };
        }

        if(::rename(tempPath.c_str(), targetPath->c_str()) != 0) {
            const int renameErr = errno;
            ::unlink(tempPath.c_str());
            return { false, *targetPath, formatErrno(renameErr) };
        }

        return { true, std::move(*targetPath), {} };
    }

} // namespace motion::detail
