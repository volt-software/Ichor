#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32) && !defined(__APPLE__)) || defined(__CYGWIN__)

#include <ichor/Assert.h>
#include <ichor/DependencyManager.h>
#include "SilentPeer.h"
#include <ichor/PropertyAccess.h>
#include <ichor/services/network/tcp/TcpConnectionService.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/ScopeGuard.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <algorithm>
#include <chrono>
#include <ichor/ScopedServiceProxy.h>

namespace {
    constexpr std::chrono::seconds CONNECT_TIMEOUT{5};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::v1::TcpConnectionService<InterfaceT>::TcpConnectionService(DependencyRegister &reg, Properties props) : AdvancedService<TcpConnectionService<InterfaceT>>(std::move(props)) {
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<ITimerFactory>(this, DependencyFlags::REQUIRED);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::TcpConnectionService<InterfaceT>::start() {
    if(auto propIt = AdvancedService<TcpConnectionService>::getProperties().find("Priority"); propIt != AdvancedService<TcpConnectionService>::getProperties().end()) {
        _priority = Ichor::v1::any_cast<uint64_t>(propIt->second);
    }
    if(auto propIt = AdvancedService<TcpConnectionService>::getProperties().find("TimeoutSendUs"); propIt != AdvancedService<TcpConnectionService>::getProperties().end()) {
        _sendTimeout = Ichor::v1::any_cast<int64_t>(propIt->second);
    }

    if(AdvancedService<TcpConnectionService>::getProperties().contains("Socket")) {
        if(auto propIt = AdvancedService<TcpConnectionService>::getProperties().find("Socket"); propIt != AdvancedService<TcpConnectionService>::getProperties().end()) {
            _socket = Ichor::v1::any_cast<int>(propIt->second);
        }

        int setting = 1;
        ::setsockopt(_socket, IPPROTO_TCP, TCP_NODELAY, &setting, sizeof(setting));

        timeval timeout{};
        timeout.tv_usec = _sendTimeout;
        setsockopt(_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        ICHOR_LOG_DEBUG(_logger, "[{}] Starting TCP connection for existing socket", AdvancedService<TcpConnectionService>::getServiceId());
    } else {
        auto addrIt = AdvancedService<TcpConnectionService>::getProperties().find("Address");
        auto portIt = AdvancedService<TcpConnectionService>::getProperties().find("Port");

        if(addrIt == AdvancedService<TcpConnectionService>::getProperties().end()) {
            ICHOR_LOG_ERROR(_logger, "[{}] Missing address", AdvancedService<TcpConnectionService>::getServiceId());
            co_return tl::unexpected(StartError::FAILED);
        }
        if(portIt == AdvancedService<TcpConnectionService>::getProperties().end()) {
            ICHOR_LOG_ERROR(_logger, "[{}] Missing port", AdvancedService<TcpConnectionService>::getServiceId());
            co_return tl::unexpected(StartError::FAILED);
        }
        ICHOR_LOG_TRACE(_logger, "[{}] connecting to {}:{}", AdvancedService<TcpConnectionService>::getServiceId(), Ichor::v1::any_cast<std::string const&>(addrIt->second), Ichor::v1::any_cast<uint16_t>(portIt->second));

        // Non-blocking until connected, an unreachable host would otherwise block everything else on this queue
        if(_socket == -1) {
            _socket = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (_socket == -1) {
                fmt::println("Couldn't create socket: errno = {}", std::to_string(errno));
                GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<TcpConnectionService>::getServiceId(), AdvancedService<TcpConnectionService>::getServiceId(), true);
                co_return tl::unexpected(Ichor::StartError::FAILED);
            }
        }

        int setting = 1;
        ::setsockopt(_socket, IPPROTO_TCP, TCP_NODELAY, &setting, sizeof(setting));

        timeval timeout{};
        timeout.tv_usec = _sendTimeout;
        setsockopt(_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(Ichor::v1::any_cast<uint16_t>(portIt->second));

        int ret = inet_pton(AF_INET, Ichor::v1::any_cast<std::string const&>(addrIt->second).c_str(), &address.sin_addr);
        if(ret == 0) {
            fmt::println("inet_pton invalid address for given address family (has to be ipv4-valid address)");
            ::close(_socket);
            _socket = -1;
            co_return tl::unexpected(Ichor::StartError::FAILED);
        }

        auto const giveUpAt = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
        int error{};
        // The host may not be listening yet, retry a couple of times
        for(uint32_t attempt = 0; attempt < 50; attempt++) {
            if(attempt > 0) {
                ICHOR_LOG_TRACE(_logger, "[{}] connect error {}, retrying", AdvancedService<TcpConnectionService>::getServiceId(), error);
                co_await sleepFor(10ms);
            }

            error = connect(_socket, reinterpret_cast<struct sockaddr *>(&address), sizeof(address)) == 0 ? 0 : errno;

            for(auto interval = 1ms; error == EINPROGRESS || error == EALREADY; interval = std::min(2 * interval, 50ms)) {
                if(AdvancedService<TcpConnectionService>::isStopRequested() || std::chrono::steady_clock::now() >= giveUpAt) {
                    error = ETIMEDOUT;
                    break;
                }
                co_await sleepFor(interval);

                pollfd pfd{.fd = _socket, .events = POLLOUT, .revents = 0};
                if(poll(&pfd, 1, 0) > 0) {
                    socklen_t len = sizeof(error);
                    if(getsockopt(_socket, SOL_SOCKET, SO_ERROR, &error, &len) != 0) {
                        error = errno;
                    }
                }
            }

            if(error == 0 || error == EISCONN || error == ETIMEDOUT || AdvancedService<TcpConnectionService>::isStopRequested() || std::chrono::steady_clock::now() >= giveUpAt) {
                break;
            }
        }
        bool const connected = error == 0 || error == EISCONN;

        auto *ip = ::inet_ntoa(address.sin_addr);

        if(!connected) {
            ICHOR_LOG_ERROR(_logger, "[{}] Couldn't start TCP connection for {}:{}, error {}", AdvancedService<TcpConnectionService>::getServiceId(), ip, ::ntohs(address.sin_port), error);
            ::close(_socket);
            _socket = -1;
            GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<TcpConnectionService>::getServiceId(), AdvancedService<TcpConnectionService>::getServiceId(), true);
            co_return tl::unexpected(StartError::FAILED);
        }
        // sendAsync() blocks for at most TimeoutSendUs
        int const flags = ::fcntl(_socket, F_GETFL);
        // NOLINTNEXTLINE(hicpp-signed-bitwise,bugprone-signed-bitwise): fcntl defines its flags as int
        ::fcntl(_socket, F_SETFL, flags & ~O_NONBLOCK);
        ICHOR_LOG_DEBUG(_logger, "[{}] Starting TCP connection for {}:{}", AdvancedService<TcpConnectionService>::getServiceId(), ip, ::ntohs(address.sin_port));
    }

    auto const *idleTimeout = findProperty<uint64_t>(AdvancedService<TcpConnectionService>::getProperties(), "IdleTimeoutMs");
    if(!Detail::detectSilentPeer(_socket, idleTimeout != nullptr ? *idleTimeout : 300'000)) {
        ICHOR_LOG_WARN(_logger, "[{}] Couldn't make the socket detect a silent peer: errno = {}", AdvancedService<TcpConnectionService>::getServiceId(), errno);
    }

    _timer = _timerFactory->createTimer();
    _timer->setFireOnce(true);
    _timer->setChronoInterval(20ms);
    _timer->setCallback([this]() {
        recvHandler();
    });
    _timer->startTimer(true);

    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<void> Ichor::v1::TcpConnectionService<InterfaceT>::sleepFor(std::chrono::milliseconds duration) {
    AsyncManualResetEvent evt{};
    auto timer = _timerFactory->createTimer();
    timer.setFireOnce(true);
    timer.setChronoInterval(duration);
    timer.setCallback([&evt]() {
        evt.set();
    });
    timer.startTimer();
    co_await evt;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<void> Ichor::v1::TcpConnectionService<InterfaceT>::stop() {
    _quit = true;
    ICHOR_LOG_INFO(_logger, "[{}] stopping service", AdvancedService<TcpConnectionService>::getServiceId());

    if(_socket >= 0) {
        ::shutdown(_socket, SHUT_RDWR);
        ::close(_socket);
    }

    _timer.reset();

    co_return;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
    _logger = std::move(logger);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
    _logger = nullptr;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> timerFactory, IService &) {
    _timerFactory = std::move(timerFactory);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*>, IService&) {
    _timerFactory = nullptr;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::TcpConnectionService<InterfaceT>::sendAsync(std::vector<uint8_t> &&msg) {
    size_t sent_bytes = 0;

    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<TcpConnectionService>::getServiceId());
        co_return tl::unexpected(IOError::SERVICE_QUITTING);
    }

    while(sent_bytes < msg.size()) {
        auto ret = ::send(_socket, msg.data() + sent_bytes, msg.size() - sent_bytes, MSG_NOSIGNAL);
        ICHOR_LOG_TRACE(_logger, "[{}] queued sending {} bytes, errno = {}", AdvancedService<TcpConnectionService>::getServiceId(), ret, errno);

        if(ret < 0) {
            co_return tl::unexpected(IOError::FAILED);
        }

        sent_bytes += static_cast<size_t>(ret);
    }

    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::TcpConnectionService<InterfaceT>::sendAsync(std::vector<std::vector<uint8_t>> &&msgs) {
    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<TcpConnectionService>::getServiceId());
        co_return tl::unexpected(IOError::SERVICE_QUITTING);
    }

    for(auto &msg : msgs) {
        size_t sent_bytes = 0;

        while(sent_bytes < msg.size()) {
            auto ret = ::send(_socket, msg.data() + sent_bytes, msg.size() - sent_bytes, 0);
            ICHOR_LOG_TRACE(_logger, "[{}] queued sending {} bytes", AdvancedService<TcpConnectionService>::getServiceId(), ret);

            if(ret < 0) {
                co_return tl::unexpected(IOError::FAILED);
            }

            sent_bytes += static_cast<size_t>(ret);
        }
    }

    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::setPriority(uint64_t priority) {
    _priority = priority;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
uint64_t Ichor::v1::TcpConnectionService<InterfaceT>::getPriority() {
    return _priority;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
bool Ichor::v1::TcpConnectionService<InterfaceT>::isClient() const noexcept {
    return AdvancedService<TcpConnectionService>::getProperties().find("Socket") == AdvancedService<TcpConnectionService>::getProperties().end();
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::shutdownSend() {
    if(_socket >= 0 && ::shutdown(_socket, SHUT_WR) != 0) {
        ICHOR_LOG_TRACE(_logger, "[{}] shutdown SHUT_WR failed: {}", AdvancedService<TcpConnectionService>::getServiceId(), errno);
    }
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::setReceiveHandler(std::function<void(std::span<uint8_t const>)> recvHandler) {
    _recvHandler = recvHandler;

    for(auto &msg : _queuedMessages) {
        _recvHandler(msg);
    }
    _queuedMessages.clear();
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::recvHandler() {
    ScopeGuard sg{[this]() {
        if(!_quit) {
            if(!_timer->startTimer()) {
                GetThreadLocalEventQueue().pushEvent<RunFunctionEvent>(AdvancedService<TcpConnectionService>::getServiceId(), [this]() {
                    bool const started = _timer->startTimer();
                    ICHOR_ASSERT_ALWAYS(started, "TcpConnectionService {} couldn't restart its receive timer, which is {}", AdvancedService<TcpConnectionService>::getServiceId(), _timer->getState());
                });
            }
        } else {
            ICHOR_LOG_TRACE(_logger, "[{}] quitting, no push", AdvancedService<TcpConnectionService>::getServiceId());
        }
    }};
	std::vector<uint8_t> msg{};
	ssize_t ret{};
	{
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): recv fills it, zeroing 4 KiB for every receive would be wasted
        std::array<uint8_t, 4096> buf;
		do {
			ret = recv(_socket, buf.data(), buf.size(), MSG_DONTWAIT);
			if (ret > 0) {
				auto data = std::span<uint8_t const>{reinterpret_cast<uint8_t const*>(buf.data()), static_cast<decltype(buf.size())>(ret)};
				msg.insert(msg.end(), data.begin(), data.end());
			}
		} while (ret > 0 && !_quit);
	}
    ICHOR_LOG_TRACE(_logger, "[{}] last received {} bytes, msg size = {}, errno = {}", AdvancedService<TcpConnectionService>::getServiceId(), ret, msg.size(), errno);

    if (_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting", AdvancedService<TcpConnectionService>::getServiceId());
        return;
    }

	if(!msg.empty()) {
		if(_recvHandler) {
			_recvHandler(msg);
		} else {
			_queuedMessages.emplace_back(msg);
		}
	}

    if(ret == 0) {
        // closed connection
        ICHOR_LOG_INFO(_logger, "[{}] peer closed connection", AdvancedService<TcpConnectionService>::getServiceId());
        GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<TcpConnectionService>::getServiceId(), AdvancedService<TcpConnectionService>::getServiceId(), true);
        connectionLost();
        return;
    }

    if(ret < 0) {
		if(errno == EAGAIN) {
			return;
		}
        ICHOR_LOG_ERROR(_logger, "[{}] Error receiving from socket: {}", AdvancedService<TcpConnectionService>::getServiceId(), errno);
        GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<TcpConnectionService>::getServiceId(), AdvancedService<TcpConnectionService>::getServiceId(), true);
        connectionLost();
        return;
    }
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::setCloseHandler(std::function<void()> closeHandler) {
    _closeHandler = std::move(closeHandler);

    if(_lost && _closeHandler) {
        _closeHandler();
    }
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::TcpConnectionService<InterfaceT>::connectionLost() {
    if(std::exchange(_lost, true)) {
        return;
    }
    if(_closeHandler) {
        _closeHandler();
    }
}

template class Ichor::v1::TcpConnectionService<Ichor::v1::IConnectionService>;
template class Ichor::v1::TcpConnectionService<Ichor::v1::IHostConnectionService>;
template class Ichor::v1::TcpConnectionService<Ichor::v1::IClientConnectionService>;

#endif
