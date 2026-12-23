#pragma once

#include <ichor/coroutines/Task.h>
#include <ichor/dependency_management/AdvancedService.h>

#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32) && !defined(__APPLE__)) || defined(__CYGWIN__)

#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/Concepts.h>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {

    /**
     * Service for managing a TCP connection
     *
     * Properties:
     * - "Address" std::string - What address to connect to (required if Socket is not present)
     * - "Port" uint16_t - What port to connect to (required if Socket is not present)
     * - "Socket" int - An existing socket to manage (required if Address/Port are not present)
     * - "Priority" uint64_t - Which priority to use for inserted events (default INTERNAL_EVENT_PRIORITY)
     * - "TimeoutSendUs" int64_t - Timeout in microseconds for send calls (default 250'000)
     * - "IdleTimeoutMs" uint64_t - The connection is lost if nothing arrives from the peer for this long, not even its operating system answering
     *   that it is still there. Also if it doesn't accept data for this long. 0 to never notice that (default 300'000, at least about 2'000)
     */
    template <typename InterfaceT> requires DerivedAny<InterfaceT, IConnectionService, IHostConnectionService, IClientConnectionService>
    class TcpConnectionService final : public InterfaceT, public AdvancedService<TcpConnectionService<InterfaceT>> {
    public:
        TcpConnectionService(DependencyRegister &reg, Properties props);
        ~TcpConnectionService() final = default;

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

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc);

        void addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> logger, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> logger, IService &isvc);

        void recvHandler();
        /// Without blocking the event loop
        Task<void> sleepFor(std::chrono::milliseconds duration);

        /// Nothing will be received anymore, calls the close handler the first time
        void connectionLost();

        friend DependencyRegister;

        int _socket{-1};
        uint64_t _priority{INTERNAL_EVENT_PRIORITY};
        int64_t _sendTimeout{250'000};
        bool _quit{};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        Ichor::ScopedServiceProxy<ITimerFactory*> _timerFactory {};
        tl::optional<TimerRef> _timer{};
        std::vector<std::vector<uint8_t>> _queuedMessages{};
        std::function<void(std::span<uint8_t const>)> _recvHandler;
        std::function<void()> _closeHandler;
        bool _lost{};
    };
}

#endif
