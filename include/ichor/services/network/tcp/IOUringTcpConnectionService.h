#pragma once

#include <ichor/dependency_management/AdvancedService.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include <vector>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {

    /**
     * Service for managing a TCP connection
     *
     * Properties:
     * - "Address" std::string - What address to connect to (required if Socket is not present)
     * - "Port" uint16_t - What port to connect to (required if Socket is not present)
     * - "Socket" int - An existing socket to manage (required if Address/Port are not present)
     * - "RecvFunction" std::function<void(std::span<uint8_t const>)> - Function to call when socket receives data (required)
     * - "RecvBufferSize" size_t - Size of receive buffer (default 2048, only if kernel version is < 6.0.0)
     * - "TimeoutSendUs" int64_t - Timeout in microseconds for send calls (default 250'000)
     * - "TimeoutRecvUs" int64_t - Timeout in microseconds for recv calls (default 250'000)
     * - "IdleTimeoutMs" uint64_t - The connection is lost if nothing arrives from the peer for this long, not even its operating system answering
     *   that it is still there. Also if it doesn't accept data for this long. 0 to never notice that (default 300'000, at least about 2'000)
     * - "BufferEntries" uint32_t - If kernel supports multishot, how many buffers to create for recv (default 8)
     * - "BufferEntrySize" uint32_t - If kernel supports multishot, how big one entry is for the allocated buffers (default 16'384)
     */
    template <typename InterfaceT> requires DerivedAny<InterfaceT, IConnectionService, IHostConnectionService, IClientConnectionService>
    class IOUringTcpConnectionService final : public InterfaceT, public AdvancedService<IOUringTcpConnectionService<InterfaceT>> {
    public:
        IOUringTcpConnectionService(DependencyRegister &reg, Properties props);
        ~IOUringTcpConnectionService() final = default;

        Task<tl::expected<void, IOError>> sendAsync(std::vector<uint8_t>&& msg) final;
        Task<tl::expected<void, IOError>> sendAsync(std::vector<std::vector<uint8_t>>&& msgs) final;
        void setPriority(uint64_t priority) final;
        uint64_t getPriority() final;

        [[nodiscard]] bool isClient() const noexcept final;
        void shutdownSend() final;

        void setReceiveHandler(std::function<void(std::span<uint8_t const>)>) final;
        void setCloseHandler(std::function<void()>) final;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc) noexcept;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;

        UringCallback createRecvHandler() noexcept;

        /// Nothing will be received anymore, calls the close handler the first time
        void connectionLost();

        friend DependencyRegister;

        int _socket{-1};
        int64_t _sendTimeout{250'000};
        int64_t _recvTimeout{250'000};
        uint32_t _bufferEntries{16};
        uint32_t _bufferEntrySize{8192};
        tl::optional<IOUringBuf> _buffer{};
        bool _quit{};
        Ichor::ScopedServiceProxy<IIOUringQueue*> _q {};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        std::vector<uint8_t> _recvBuf{};
        std::vector<decltype(_recvBuf)> _queuedMessages{};
        std::function<void(std::span<uint8_t const>)> _recvHandler;
        std::function<void()> _closeHandler;
        bool _lost{};
        AsyncManualResetEvent _quitEvt;
    };
}
