#include "Storage.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Format.h"

namespace motion::detail {

    namespace {

        void setError(std::string *errorOut, const std::string &message) {
            if(errorOut) {
                *errorOut = message;
            }
        }

        void setErrnoError(std::string *errorOut, const char *op, int err) {
            if(errorOut) {
                *errorOut = std::string(op) + ": " + std::strerror(err);
            }
        }

    } // namespace

    ImageStorage::ImageStorage(const std::uint8_t *data, std::size_t size,
                               std::vector<std::uint8_t> owned,
                               bool mapped) noexcept :
        _data(data), _size(size), _owned(std::move(owned)), _mapped(mapped) {}

    ImageStorage::~ImageStorage() {
        if(_mapped && _data && _size > 0) {
            ::munmap(const_cast<std::uint8_t *>(_data), _size);
        }
    }

    std::shared_ptr<const ImageStorage>
    ImageStorage::fromMemory(std::vector<std::uint8_t> bytes) {
        const std::uint8_t *data = bytes.data();
        const std::size_t size = bytes.size();
        return std::shared_ptr<ImageStorage>(
            new ImageStorage(data, size, std::move(bytes), false));
    }

    std::shared_ptr<const ImageStorage>
    ImageStorage::fromReadOnlyFile(const std::filesystem::path &path,
                                   std::string *errorOut,
                                   bool *notFoundOut) {
        if(notFoundOut) {
            *notFoundOut = false;
        }
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if(fd < 0) {
            const int err = errno;
            if(notFoundOut && err == ENOENT) {
                *notFoundOut = true;
            }
            setErrnoError(errorOut, "open", err);
            return nullptr;
        }

        struct stat st{};
        if(::fstat(fd, &st) != 0) {
            const int err = errno;
            ::close(fd);
            setErrnoError(errorOut, "fstat", err);
            return nullptr;
        }
        if(!S_ISREG(st.st_mode)) {
            ::close(fd);
            setError(errorOut, "cache file is not a regular file");
            return nullptr;
        }
        if(st.st_size < static_cast<off_t>(sizeof(ImageHeader)) ||
           static_cast<std::uint64_t>(st.st_size) > kMaxImageBytes) {
            ::close(fd);
            setError(errorOut, "cache file size out of range");
            return nullptr;
        }

        const auto fileSize = static_cast<std::size_t>(st.st_size);
        void *mapping =
            ::mmap(nullptr, fileSize, PROT_READ, MAP_PRIVATE, fd, 0);
        const int mmapErr = errno;
        // POSIX keeps the mapping alive after closing the descriptor.
        ::close(fd);

        if(mapping == MAP_FAILED) {
            setErrnoError(errorOut, "mmap", mmapErr);
            return nullptr;
        }

        return std::shared_ptr<ImageStorage>(new ImageStorage(
            static_cast<const std::uint8_t *>(mapping), fileSize, {}, true));
    }

} // namespace motion::detail
