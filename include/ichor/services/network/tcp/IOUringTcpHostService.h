#pragma once

#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/dependency_management/AdvancedService.h>

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <ichor/services/network/IHostService.h>
#include <ichor/services/logging/Logger.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include <ichor/ScopedServiceProxy.h>

namespace Ichor::v1 {
    /**
     * Service for creating a TCP host
     *
     * Properties:
     * - "Address" std::string - What address to bind to (default INADDR_ANY)
     * - "Port" uint16_t - What port to bind to (required)
     * - "Deadline" RelativeDeadline - How soon new connections and what they receive should be handled (default DEFAULT_DEADLINE)
     * - "ListenBacklogSize" uint16_t - Maximum length of the queue of pending connections (default 100)
     * - "TimeoutSendUs" int64_t - Timeout in microseconds for send calls (default 250'000)
     * - "TimeoutRecvUs" int64_t - Timeout in microseconds for recv calls (default 250'000)
     * - "BufferEntries" uint32_t - BufferEntries config to pass on to newly created connections (default: none)
     * - "BufferEntrySize" uint32_t - BufferEntrySize config to pass on to newly created connections (default: none)
     */
    class IOUringTcpHostService final : public IHostService, public AdvancedService<IOUringTcpHostService> {
    public:
        IOUringTcpHostService(DependencyRegister &reg, Properties props);
        ~IOUringTcpHostService() final = default;

        void setDeadline(RelativeDeadline deadline) final;
        RelativeDeadline getDeadline() final;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final;
        Task<void> stop() final;

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &isvc) noexcept;

        void addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;
        void removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept;

        void armAccept();
        UringCallback createAcceptHandler() noexcept;

        friend DependencyRegister;
        friend DependencyManager;

        int _socket{-1};
        int _bindFd{};
        RelativeDeadline _deadline{DEFAULT_DEADLINE};
        uint64_t _acceptRequest{}; // user_data of the accept that is in flight, 0 if there is none
        uint16_t _listenBacklogSize{100};
        int64_t _sendTimeout{250'000};
        int64_t _recvTimeout{250'000};
		tl::optional<uint32_t> _bufferEntries{};
		tl::optional<uint32_t> _bufferEntrySize{};
        bool _quit{};
        Ichor::ScopedServiceProxy<IIOUringQueue*> _q {};
        Ichor::ScopedServiceProxy<ILogger*> _logger {};
        std::vector<ServiceIdType> _connections;
        AsyncManualResetEvent _quitEvt;
    };
}
