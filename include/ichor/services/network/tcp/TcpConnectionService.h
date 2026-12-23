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
     * - "Deadline" RelativeDeadline - How soon inserted events should be handled (default DEFAULT_DEADLINE)
     * - "TimeoutSendUs" int64_t - Timeout in microseconds for send calls (default 250'000)
     */
    template <typename InterfaceT> requires DerivedAny<InterfaceT, IConnectionService, IHostConnectionService, IClientConnectionService>
    class TcpConnectionService final : public InterfaceT, public AdvancedService<TcpConnectionService<InterfaceT>> {
    public:
        TcpConnectionService(DependencyRegister &reg, Properties props);
        ~TcpConnectionService() final = default;

        Task<tl::expected<void, IOError>> sendAsync(std::vector<uint8_t>&& msg) final;
        Task<tl::expected<void, IOError>> sendAsync(std::vector<std::vector<uint8_t>>&& msgs) final;
        void setDeadline(RelativeDeadline deadline) final;
        RelativeDeadline getDeadline() final;

        [[nodiscard]] bool isClient() const noexcept final;
        void shutdownSend() final;

        void setReceiveHandler(std::function<void(std::span<uint8_t const>)>) final;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc);

        void addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> logger, IService &isvc);
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> logger, IService &isvc);

        void recvHandler();

        friend DependencyRegister;

        int _socket{-1};
        uint64_t _attempts{};
        RelativeDeadline _deadline{DEFAULT_DEADLINE};
        int64_t _sendTimeout{250'000};
        bool _quit{};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        Ichor::ScopedServiceProxy<ITimerFactory*> _timerFactory {};
        tl::optional<TimerRef> _timer{};
        std::vector<std::vector<uint8_t>> _queuedMessages{};
        std::function<void(std::span<uint8_t const>)> _recvHandler;
    };
}

#endif
