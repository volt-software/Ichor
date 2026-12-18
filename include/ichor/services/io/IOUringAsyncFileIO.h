#pragma once

#include <ichor/event_queues/IIOUringQueue.h>

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <ichor/services/io/IAsyncFileIO.h>
#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/ScopedServiceProxy.h>

struct io_uring;

namespace Ichor::v1 {
    class IOUringAsyncFileIO final : public IAsyncFileIO, public AdvancedService<IOUringAsyncFileIO> {
    public:
        IOUringAsyncFileIO(DependencyRegister &reg, Properties props);

        Task<tl::expected<std::string, IOError>> readWholeFile(std::filesystem::path const &file) final;
        Task<tl::expected<void, IOError>> copyFile(std::filesystem::path const &from, std::filesystem::path const &to) final;
        Task<tl::expected<void, IOError>> removeFile(std::filesystem::path const &file) final;
        Task<tl::expected<void, IOError>> writeFile(std::filesystem::path const &file, std::string_view contents) final;
        Task<tl::expected<void, IOError>> appendFile(std::filesystem::path const &file, std::string_view contents) final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;
        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) noexcept;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        /// Ends what is in progress with SERVICE_STOPPED
        void onStopRequested() final;

        struct Transfer;
        /// openFlag: O_TRUNC or O_APPEND
        Task<tl::expected<void, IOError>> writeContents(std::filesystem::path const &file, std::string_view contents, int openFlag);
        [[nodiscard]] uint32_t partsInParallel(uint64_t fileSize) const noexcept;
        /// Requests the next part of the file, or finishes one of the transfer's active parts if there is nothing left to do. Don't use transfer
        /// after calling these: the last part to finish continues the coroutine it belongs to.
        void readNextPart(Transfer &transfer, char *contents);
        void copyNextPart(Transfer &transfer, char *buffer);
        void finishPart(Transfer &transfer) noexcept;
        void readPart(Transfer &transfer, char *contents, uint64_t offset, uint32_t size);
        /// Reads size bytes at offset into buffer and then writes them, with more requests if a read or write is shorter
        void copyPart(Transfer &transfer, char *buffer, uint64_t offset, uint32_t size);
        /// Writes buffer[written, size) to offset + written, after which the unread bytes of the part that follow still have to be copied
        void writePart(Transfer &transfer, char *buffer, uint64_t offset, uint32_t written, uint32_t size, uint32_t unread);
        void failTransfer(Transfer &transfer, int error, std::string_view what);

        Ichor::ScopedServiceProxy<IIOUringQueue*> _q {};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        uint32_t _bufferSize{64*1024};
        uint32_t _bufferBatchSize{64};
        bool _shouldStop{true}; // until started
    };
}
