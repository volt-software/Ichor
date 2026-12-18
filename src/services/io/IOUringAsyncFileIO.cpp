#include <ichor/Assert.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include <ichor/services/io/IOUringAsyncFileIO.h>
#include <ichor/ichor_liburing.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ichor/ScopedServiceProxy.h>
#include <unistd.h>
#include <algorithm>
#include <memory>

namespace {
    /// Closes the file however the coroutine using it ends
    struct OpenFile final {
        explicit OpenFile(int _fd) noexcept : fd(_fd) {}
        OpenFile(OpenFile const &) = delete;
        OpenFile(OpenFile &&) = delete;
        OpenFile &operator=(OpenFile const &) = delete;
        OpenFile &operator=(OpenFile &&) = delete;
        ~OpenFile() {
            if(fd >= 0) {
                ::close(fd);
            }
        }

        int const fd;
    };
}

/// Reading or copying one file, in the frame of the coroutine that does it. Requests complete in any order, so each part of the file has its
/// own offset, and the coroutine only continues (and frees this) once the last of them has completed.
struct Ichor::v1::IOUringAsyncFileIO::Transfer final {
    AsyncManualResetEvent evt{};
    int from{-1};
    int to{-1};
    uint64_t next{}; // offset of the first part no request was made for yet
    uint64_t end{}; // the size of the file, less if it turns out to be shorter
    uint32_t active{}; // parts being transferred
    int error{}; // the first one, as a negative errno
};

Ichor::v1::IOUringAsyncFileIO::IOUringAsyncFileIO(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    reg.registerDependency<IIOUringQueue>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
}


Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::IOUringAsyncFileIO::start() {
    if(_q->getKernelVersion() < Version{.major=5, .minor=5, .patch=0}) {
        fmt::println("Kernel version too old to use IOUringAsyncFileIO. Requires >= 5.5.0");
        co_return tl::unexpected(StartError::FAILED);
    }
    co_return {};
}

Ichor::Task<void> Ichor::v1::IOUringAsyncFileIO::stop() {
    _shouldStop = true; // TODO stop() currently doesn't get called if there are any open coroutines. Perhaps change the Ichor architecture for that? Hmm.
    co_return;
}

void Ichor::v1::IOUringAsyncFileIO::addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*> q, IService&) noexcept {
    _q = std::move(q);
}

void Ichor::v1::IOUringAsyncFileIO::removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept {
    _q = nullptr;
}

void Ichor::v1::IOUringAsyncFileIO::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService&) noexcept {
    _logger = std::move(logger);
}

void Ichor::v1::IOUringAsyncFileIO::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) noexcept {
    _logger = nullptr;
}

Ichor::Task<tl::expected<std::string, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::readWholeFile(std::filesystem::path const &file_path) {
    INTERNAL_IO_DEBUG("readWholeFile({})", file_path);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    AsyncManualResetEvent evt;

    int res{};
    auto *sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("openat res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        res = cqe->res;
        evt.set();
    });
    if(file_path.is_absolute()) {
        io_uring_prep_openat(sqe, 0, file_path.c_str(), O_RDONLY | O_CLOEXEC, 0);
    } else {
        io_uring_prep_openat(sqe, AT_FDCWD, file_path.c_str(), O_RDONLY | O_CLOEXEC, 0);
    }
    co_await evt;
    INTERNAL_IO_DEBUG("readWholeFile({}) 1", file_path);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(res < 0) {
        co_return tl::unexpected(mapErrnoToError(-res));
    }

    OpenFile const file{res};
    struct statx x{};
    res = 0;
    evt.reset();
    sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("statx res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        res = cqe->res;
        evt.set();
    });
    io_uring_prep_statx(sqe, file.fd, "", AT_EMPTY_PATH, STATX_SIZE, &x);
    co_await evt;
    INTERNAL_IO_DEBUG("readWholeFile({}) statx res: {} {}", file_path, res, x.stx_size);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(res < 0) {
        co_return tl::unexpected(mapErrnoToError(-res));
    }

    std::string contents;

    if(x.stx_size == 0) {
        INTERNAL_IO_DEBUG("readWholeFile({}) 3", file_path);
        co_return contents;
    }

    if(x.stx_size > contents.max_size()) {
        ICHOR_LOG_ERROR(_logger, "Attempt to read file with size {} that is larger than string max size {}", x.stx_size, contents.max_size());
        co_return tl::unexpected(IOError::FILE_SIZE_TOO_BIG);
    }

    contents.resize(static_cast<size_t>(x.stx_size));

    Transfer transfer{};
    transfer.from = file.fd;
    transfer.end = x.stx_size;
    uint32_t const parallel = partsInParallel(x.stx_size);
    transfer.active = parallel;
    for(uint32_t i = 0; i < parallel; i++) {
        readNextPart(transfer, contents.data());
    }
    co_await transfer.evt;
    INTERNAL_IO_DEBUG("readWholeFile({}) 4", file_path);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(transfer.error < 0) {
        co_return tl::unexpected(mapErrnoToError(-transfer.error));
    }

    contents.resize(static_cast<size_t>(transfer.end));
    co_return contents;
}

Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::copyFile(const std::filesystem::path &from, const std::filesystem::path &to) {
    INTERNAL_IO_DEBUG("copyFile({}, {})", from, to);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(_q->sqeSpaceLeft() < 2) {
        _q->forceSubmit();
    }

    AsyncManualResetEvent evt;

    int fromFd{-1};
    int toFd{-1};
    auto *sqe = _q->getSqeWithData(this, [&fromFd](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("openat res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        fromFd = cqe->res;
    });
    if(from.is_absolute()) {
        io_uring_prep_openat(sqe, 0, from.c_str(), O_RDONLY | O_CLOEXEC, 0);
    } else {
        io_uring_prep_openat(sqe, AT_FDCWD, from.c_str(), O_RDONLY | O_CLOEXEC, 0);
    }
    // Without a file to copy, the next one is cancelled: it would truncate the destination. After preparing, which clears the
    // flags in some versions of liburing.
    sqe->flags |= IOSQE_IO_LINK;
    sqe = _q->getSqeWithData(this, [&evt, &toFd](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("openat res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        toFd = cqe->res;
        evt.set();
    });
    if(to.is_absolute()) {
        io_uring_prep_openat(sqe, 0, to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH);
    } else {
        io_uring_prep_openat(sqe, AT_FDCWD, to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH);
    }
    co_await evt;
    OpenFile const fromFile{fromFd};
    OpenFile const toFile{toFd};
    INTERNAL_IO_DEBUG("copyFile({}, {}) 1", from, to);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(fromFd < 0) {
        co_return tl::unexpected(mapErrnoToError(-fromFd));
    }

    if(toFd < 0) {
        co_return tl::unexpected(mapErrnoToError(-toFd));
    }

    struct statx x{};
    int res = 0;
    evt.reset();
    sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("statx res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        res = cqe->res;
        evt.set();
    });
    io_uring_prep_statx(sqe, fromFd, "", AT_EMPTY_PATH, STATX_SIZE, &x);
    co_await evt;
    INTERNAL_IO_DEBUG("copyFile({}, {}) statx res: {} {}", from, to, res, x.stx_size);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(res < 0) {
        co_return tl::unexpected(mapErrnoToError(-res));
    }

    if(x.stx_size == 0) {
        INTERNAL_IO_DEBUG("copyFile({}, {}) 3", from, to);
        co_return {};
    }

    Transfer transfer{};
    transfer.from = fromFile.fd;
    transfer.to = toFile.fd;
    transfer.end = x.stx_size;
    uint32_t const parallel = partsInParallel(x.stx_size);
    transfer.active = parallel;
    // NOLINTNEXTLINE(modernize-avoid-c-arrays): one buffer for each part being copied
    auto const buffers = std::make_unique_for_overwrite<char[]>(static_cast<size_t>(parallel) * _bufferSize);
    for(uint32_t i = 0; i < parallel; i++) {
        copyNextPart(transfer, buffers.get() + static_cast<size_t>(i) * _bufferSize);
    }
    co_await transfer.evt;
    INTERNAL_IO_DEBUG("copyFile({}, {}) 4", from, to);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(transfer.error < 0) {
        co_return tl::unexpected(mapErrnoToError(-transfer.error));
    }

    co_return {};
}

Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::removeFile(const std::filesystem::path &file) {
    INTERNAL_IO_DEBUG("removeFile({})", file);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    AsyncManualResetEvent evt;

    int res{};
    auto *sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("unlinkat res: {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        res = cqe->res;
        evt.set();
    });
    if(file.is_absolute()) {
        io_uring_prep_unlinkat(sqe, 0, file.c_str(), 0);
    } else {
        io_uring_prep_unlinkat(sqe, AT_FDCWD, file.c_str(), 0);
    }
    co_await evt;
    INTERNAL_IO_DEBUG("removeFile({}) 1", file);

    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    if(res < 0) {
        co_return tl::unexpected(mapErrnoToError(-res));
    }

    co_return {};
}

Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::writeFile(const std::filesystem::path &file_path, std::string_view contents) {
    INTERNAL_IO_DEBUG("writeFile({})", file_path);

    return writeContents(file_path, contents, O_TRUNC);
}

Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::appendFile(const std::filesystem::path &file_path, std::string_view contents) {
    INTERNAL_IO_DEBUG("appendFile({})", file_path);

    return writeContents(file_path, contents, O_APPEND);
}

Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringAsyncFileIO::writeContents(const std::filesystem::path &file_path, std::string_view contents, int openFlag) {
    if(_shouldStop) {
        co_return tl::unexpected(IOError::SERVICE_STOPPED);
    }

    AsyncManualResetEvent evt;

    int res{};
    auto *sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("openat res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
        res = cqe->res;
        evt.set();
    });
    io_uring_prep_openat(sqe, file_path.is_absolute() ? 0 : AT_FDCWD, file_path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | openFlag, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH);
    co_await evt;
    OpenFile const file{res};

    // A write can be shorter than asked for, and is limited to 2 GiB
    do {
        if(_shouldStop) {
            co_return tl::unexpected(IOError::SERVICE_STOPPED);
        }

        if(res < 0) {
            co_return tl::unexpected(mapErrnoToError(-res));
        }

        if(contents.empty()) {
            break;
        }

        evt.reset();
        sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
            INTERNAL_IO_DEBUG("write res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
            // Nothing written without an error: trying again could go on forever
            res = cqe->res == 0 ? -EIO : cqe->res;
            evt.set();
        });
        io_uring_prep_write(sqe, file.fd, contents.data(), static_cast<unsigned>(std::min<size_t>(contents.size(), 1U << 30U)), std::numeric_limits<__u64>::max());
        co_await evt;

        if(res > 0) {
            contents.remove_prefix(static_cast<size_t>(res));
        }
    } while(true);

    co_return {};
}

uint32_t Ichor::v1::IOUringAsyncFileIO::partsInParallel(uint64_t fileSize) const noexcept {
    uint64_t const parts = (fileSize + _bufferSize - 1) / _bufferSize;
    return static_cast<uint32_t>(std::min<uint64_t>({parts, _bufferBatchSize, _q->getMaxEntriesCount()}));
}

void Ichor::v1::IOUringAsyncFileIO::finishPart(Transfer &transfer) noexcept {
    transfer.active--;
    if(transfer.active == 0) {
        // Resumes the coroutine, after which transfer may not exist anymore
        transfer.evt.set();
    }
}

void Ichor::v1::IOUringAsyncFileIO::readNextPart(Transfer &transfer, char *contents) {
    if(_shouldStop || transfer.error < 0 || transfer.next >= transfer.end) {
        finishPart(transfer);
        return;
    }

    uint64_t const offset = transfer.next;
    auto const size = static_cast<uint32_t>(std::min<uint64_t>(_bufferSize, transfer.end - offset));
    transfer.next += size;
    readPart(transfer, contents, offset, size);
}

void Ichor::v1::IOUringAsyncFileIO::readPart(Transfer &transfer, char *contents, uint64_t offset, uint32_t size) {
    auto *sqe = _q->getSqeWithData(this, [this, &transfer, contents, offset, size](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("read response {} {} {} at {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "", _shouldStop, offset);
        if(cqe->res < 0) {
            failTransfer(transfer, cqe->res, "read");
        } else if(cqe->res == 0) {
            // It became shorter since asking for its size
            transfer.end = std::min(transfer.end, offset);
        } else if(auto const bytes = static_cast<uint32_t>(cqe->res); bytes < size && !_shouldStop && transfer.error == 0) {
            readPart(transfer, contents, offset + bytes, size - bytes);
            return;
        }
        readNextPart(transfer, contents);
    });
    io_uring_prep_read(sqe, transfer.from, contents + offset, size, offset);
}

void Ichor::v1::IOUringAsyncFileIO::copyNextPart(Transfer &transfer, char *buffer) {
    if(_shouldStop || transfer.error < 0 || transfer.next >= transfer.end) {
        finishPart(transfer);
        return;
    }

    uint64_t const offset = transfer.next;
    auto const size = static_cast<uint32_t>(std::min<uint64_t>(_bufferSize, transfer.end - offset));
    transfer.next += size;
    copyPart(transfer, buffer, offset, size);
}

void Ichor::v1::IOUringAsyncFileIO::copyPart(Transfer &transfer, char *buffer, uint64_t offset, uint32_t size) {
    auto *sqe = _q->getSqeWithData(this, [this, &transfer, buffer, offset, size](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("copy read response {} {} {} at {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "", _shouldStop, offset);
        if(cqe->res < 0) {
            failTransfer(transfer, cqe->res, "read");
        } else if(cqe->res == 0) {
            // It became shorter since asking for its size
            transfer.end = std::min(transfer.end, offset);
        } else if(!_shouldStop && transfer.error == 0) {
            auto const bytes = static_cast<uint32_t>(cqe->res);
            writePart(transfer, buffer, offset, 0, bytes, size - bytes);
            return;
        }
        copyNextPart(transfer, buffer);
    });
    io_uring_prep_read(sqe, transfer.from, buffer, size, offset);
}

void Ichor::v1::IOUringAsyncFileIO::writePart(Transfer &transfer, char *buffer, uint64_t offset, uint32_t written, uint32_t size, uint32_t unread) {
    auto *sqe = _q->getSqeWithData(this, [this, &transfer, buffer, offset, written, size, unread](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("copy write response {} {} {} at {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "", _shouldStop, offset + written);
        if(cqe->res <= 0) {
            // Nothing written without an error: trying again could go on forever
            failTransfer(transfer, cqe->res == 0 ? -EIO : cqe->res, "write");
        } else if(!_shouldStop && transfer.error == 0) {
            auto const total = written + static_cast<uint32_t>(cqe->res);
            if(total < size) {
                writePart(transfer, buffer, offset, total, size, unread);
                return;
            }
            if(unread > 0) {
                copyPart(transfer, buffer, offset + size, unread);
                return;
            }
        }
        copyNextPart(transfer, buffer);
    });
    io_uring_prep_write(sqe, transfer.to, buffer + written, size - written, offset + written);
}

void Ichor::v1::IOUringAsyncFileIO::failTransfer(Transfer &transfer, int error, [[maybe_unused]] std::string_view what) {
    if(transfer.error == 0) {
        ICHOR_LOG_ERROR(_logger, "{} failed with result {}", what, error);
        transfer.error = error;
    }
}
