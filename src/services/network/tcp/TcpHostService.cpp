#if (!defined(WIN32) && !defined(_WIN32) && !defined(__WIN32) && !defined(__APPLE__)) || defined(__CYGWIN__)

#include <fmt/chrono.h>
#include <ichor/DependencyManager.h>
#include <ichor/services/network/IConnectionService.h>
#include <ichor/services/network/tcp/TcpHostService.h>
#include <ichor/services/network/tcp/TcpConnectionService.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/ScopeGuard.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <netdb.h>
#include <fcntl.h>
#include <ichor/ScopedServiceProxy.h>

Ichor::v1::TcpHostService::TcpHostService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<ITimerFactory>(this, DependencyFlags::REQUIRED);
}

Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::TcpHostService::start() {
    if(auto propIt = getProperties().find("Deadline"); propIt != getProperties().end()) {
        _deadline = Ichor::v1::any_cast<RelativeDeadline>(propIt->second);
    }

    _newSocketEventHandlerRegistration = GetThreadLocalManager().registerEventHandler<NewSocketEvent>(this, this);

    _socket = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if(_socket == -1) {
        fmt::println("Couldn't create socket: errno = ", std::to_string(errno));
        co_return tl::unexpected(StartError::FAILED);
    }

    int setting = 1;
    ::setsockopt(_socket, SOL_SOCKET, SO_REUSEADDR, &setting, sizeof(setting));
    ::setsockopt(_socket, IPPROTO_TCP, TCP_NODELAY, &setting, sizeof(setting));
    auto flags = ::fcntl(_socket, F_GETFL, 0);
    // NOLINTNEXTLINE(bugprone-signed-bitwise): fcntl takes and returns its flags as int
    ::fcntl(_socket, F_SETFL, flags | O_NONBLOCK);

    sockaddr_in address{};
    address.sin_family = AF_INET;

    auto const addressProp = getProperties().find("Address");

    if(addressProp != cend(getProperties())) {
        auto hostname = Ichor::v1::any_cast<std::string>(addressProp->second);
        if(::inet_aton(hostname.c_str(), &address.sin_addr) != 0) {
            auto *hp = ::gethostbyname(hostname.c_str());
            if (hp == nullptr) {
                close(_socket);
                _socket = -1;
                fmt::println("gethostbyname: errno = ", std::to_string(errno));
                co_return tl::unexpected(StartError::FAILED);
            }

            memcpy(&address.sin_addr, hp->h_addr, sizeof(address.sin_addr));
        }
    } else {
        address.sin_addr.s_addr = INADDR_ANY;
    }
    address.sin_port = ::htons(Ichor::v1::getProperty<uint16_t>(getProperties(), "Port"));

    _bindFd = ::bind(_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address));

    if(_bindFd == -1) {
        close(_socket);
        _socket = -1;
        fmt::println("Couldn't bind socket: errno = {}", std::to_string(errno));
        co_return tl::unexpected(StartError::FAILED);
    }

    if(::listen(_socket, 10) != 0) {
        close(_socket);
        _socket = -1;
        fmt::println("Couldn't listen on socket: errno = {}", std::to_string(errno));
        co_return tl::unexpected(StartError::FAILED);
    }

    _timer = _timerFactory->createTimer();
    _timer->setFireOnce(true);
    _timer->setChronoInterval(20ms);
    _timer->setCallback([this]() {
        acceptHandler();
    });
    _timer->startTimer(true);

    co_return {};
}

Ichor::Task<void> Ichor::v1::TcpHostService::stop() {
    _quit = true;

    if(_socket >= 0) {
        ::shutdown(_socket, SHUT_RDWR);
        ::close(_socket);
    }

    _newSocketEventHandlerRegistration.reset();
    _timer.reset();

    co_return;
}

void Ichor::v1::TcpHostService::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
    _logger = std::move(logger);
}

void Ichor::v1::TcpHostService::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
    _logger = nullptr;
}

void Ichor::v1::TcpHostService::addDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*> timerFactory, IService &) {
    _timerFactory = std::move(timerFactory);
}

void Ichor::v1::TcpHostService::removeDependencyInstance(Ichor::ScopedServiceProxy<ITimerFactory*>, IService&) {
    _timerFactory = nullptr;
}

void Ichor::v1::TcpHostService::setDeadline(RelativeDeadline deadline) {
    _deadline = deadline;
}

Ichor::RelativeDeadline Ichor::v1::TcpHostService::getDeadline() {
    return _deadline;
}

Ichor::AsyncGenerator<Ichor::IchorBehaviour> Ichor::v1::TcpHostService::handleEvent(NewSocketEvent const &evt) {
    Properties props{};
    props.reserve(4);
    props.emplace("Deadline", Ichor::v1::make_any<RelativeDeadline>(_deadline));
    props.emplace("Socket", Ichor::v1::make_any<int>(evt.socket));
    props.emplace("TimeoutSendUs", Ichor::v1::make_any<int64_t>(_sendTimeout));
    props.emplace("TcpHostService", Ichor::v1::make_any<ServiceIdType>(getServiceId()));
    _connections.emplace_back(GetThreadLocalManager().template createServiceManager<TcpConnectionService<IHostConnectionService>, IConnectionService, IHostConnectionService>(std::move(props))->getServiceId());

    co_return {};
}

void Ichor::v1::TcpHostService::acceptHandler() {
    sockaddr_in client_addr{};
    socklen_t client_addr_size = sizeof(client_addr);
    ScopeGuard sg{[this]() {
        if(!_quit) {
            _timer->startTimer();
        } else {
            ICHOR_LOG_TRACE(_logger, "quitting, no push");
        }
    }};
    int newConnection = ::accept(_socket, reinterpret_cast<sockaddr *>(&client_addr), &client_addr_size);

    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "quitting");
        return;
    }

    if (newConnection == -1) {
		if(errno == EAGAIN) {
			return;
		}
        ICHOR_LOG_ERROR(_logger, "New connection but accept() returned {} errno {}", newConnection, errno);
        GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(getServiceId(), getServiceId(), true);
        return;
    }

    auto *ip = ::inet_ntoa(client_addr.sin_addr);
    ICHOR_LOG_TRACE(_logger, "new connection from {}:{}", ip, ::ntohs(client_addr.sin_port));

    GetThreadLocalEventQueue().pushEventWithDeadline<NewSocketEvent>(getServiceId(), _deadline, newConnection);
}

#endif
