#include <ichor/DependencyManager.h>
#include <ichor/event_queues/IIOUringQueue.h>
#include "SilentPeer.h"
#include <ichor/PropertyAccess.h>
#include <ichor/services/network/tcp/IOUringTcpConnectionService.h>
#include <ichor/events/RunFunctionEvent.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <thread>
#include <array>
#include <utility>
#include <ichor/ichor_liburing.h>
#include <ichor/ScopedServiceProxy.h>

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::v1::IOUringTcpConnectionService<InterfaceT>::IOUringTcpConnectionService(DependencyRegister &reg, Properties props) : AdvancedService<IOUringTcpConnectionService>(std::move(props)) {
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<IIOUringQueue>(this, DependencyFlags::REQUIRED);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::IOUringTcpConnectionService<InterfaceT>::start() {
    if(_q->getKernelVersion() < Version{.major=5, .minor=5, .patch=0}) {
        fmt::println("Kernel version too old to use IOUringTcpConnectionService. Requires >= 5.5.0");
        co_return tl::unexpected(StartError::FAILED);
    }
    // fmt::println("{}::start() {}", typeName<IOUringTcpConnectionService>(), AdvancedService<IOUringTcpConnectionService>::getServiceId());
    auto const &props = AdvancedService<IOUringTcpConnectionService>::getProperties();

    if(auto propIt = props.find("TimeoutSendUs"); propIt != props.end()) {
        _sendTimeout = Ichor::v1::any_cast<int64_t>(propIt->second);
    }
    if(auto propIt = props.find("TimeoutRecvUs"); propIt != props.end()) {
        _recvTimeout = Ichor::v1::any_cast<int64_t>(propIt->second);
    }
    if(auto propIt = props.find("BufferEntries"); propIt != props.end()) {
        _bufferEntries = Ichor::v1::any_cast<uint32_t>(propIt->second);
    }
    if(auto propIt = props.find("BufferEntrySize"); propIt != props.end()) {
        _bufferEntrySize = Ichor::v1::any_cast<uint32_t>(propIt->second);
    }
    auto socketPropIt = props.find("Socket");
    auto addrIt = props.find("Address");
    auto portIt = props.find("Port");

    if(socketPropIt != props.end()) {
        _socket = Ichor::v1::any_cast<int>(socketPropIt->second);

        ICHOR_LOG_TRACE(_logger, "[{}] Starting TCP connection for existing socket", AdvancedService<IOUringTcpConnectionService>::getServiceId());
    } else {

        if(addrIt == props.end()) {
            ICHOR_LOG_ERROR(_logger, "[{}] Missing address", AdvancedService<IOUringTcpConnectionService>::getServiceId());
            co_return tl::unexpected(StartError::FAILED);
        }
        if(portIt == props.end()) {
            ICHOR_LOG_ERROR(_logger, "[{}] Missing port", AdvancedService<IOUringTcpConnectionService>::getServiceId());
            co_return tl::unexpected(StartError::FAILED);
        }


        if(_q->getKernelVersion() >= Version{.major=5, .minor=19, .patch=0}) {
            AsyncManualResetEvent evt;

            int res{};
            auto *sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
                INTERNAL_IO_DEBUG("socket res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
                res = cqe->res;
                evt.set();
            });
            io_uring_prep_socket(sqe, AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0, 0);
            co_await evt;

            if (res < 0) {
                ICHOR_LOG_ERROR(_logger, "Couldn't open a socket to {}:{}: {}", Ichor::v1::any_cast<std::string const &>(addrIt->second),
                                Ichor::v1::any_cast<uint16_t>(portIt->second), mapErrnoToError(-res));
                GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<IOUringTcpConnectionService>::getServiceId(), AdvancedService<IOUringTcpConnectionService>::getServiceId(), true);
                co_return tl::unexpected(StartError::FAILED);
            }

            _socket = res;
        } else {
            _socket = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        }
    }

    if(_q->getKernelVersion() >= Version{.major=6, .minor=7, .patch=0}) {
        int setting = 1;
        int resNodelay{-1};
        int resRcvtimeo{-1};
        int resSndtimeo{-1};
        timeval timeout{};
        AsyncManualResetEvent evtSockopt;
        if(_q->sqeSpaceLeft() < 3) {
            _q->forceSubmit();
        }
        auto *sqe = _q->getSqeWithData(this, [&resNodelay](io_uring_cqe *cqe) {
            INTERNAL_IO_DEBUG("setsockopt TCP_NODELAY res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
            resNodelay = cqe->res;
        });
        sqe->flags |= IOSQE_IO_HARDLINK;
        io_uring_prep_cmd_sock(sqe, SOCKET_URING_OP_SETSOCKOPT, _socket, IPPROTO_TCP, TCP_NODELAY, &setting, sizeof(setting));

        timeout.tv_usec = _recvTimeout;
        sqe = _q->getSqeWithData(this, [&resRcvtimeo](io_uring_cqe *cqe) {
            INTERNAL_IO_DEBUG("setsockopt SO_RCVTIMEO res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
            resRcvtimeo = cqe->res;
        });
        sqe->flags |= IOSQE_IO_HARDLINK;
        io_uring_prep_cmd_sock(sqe, SOCKET_URING_OP_SETSOCKOPT, _socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        timeout.tv_usec = _sendTimeout;
        sqe = _q->getSqeWithData(this, [&evtSockopt, &resSndtimeo](io_uring_cqe *cqe) {
            INTERNAL_IO_DEBUG("setsockopt SO_SNDTIMEO res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
            resSndtimeo = cqe->res;
            evtSockopt.set();
        });
        io_uring_prep_cmd_sock(sqe, SOCKET_URING_OP_SETSOCKOPT, _socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        co_await evtSockopt;

        if(resNodelay < 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set TCP_NODELAY");
        }
        if(resRcvtimeo < 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set SO_RCVTIMEO");
        }
        if(resSndtimeo < 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set SO_SNDTIMEO");
        }
    } else {
        int setting = 1;
        if(::setsockopt(_socket, IPPROTO_TCP, TCP_NODELAY, &setting, sizeof(setting)) != 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set TCP_NODELAY");
        }
        timeval timeout{};
        timeout.tv_usec = _recvTimeout;
        if(::setsockopt(_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set SO_RCVTIMEO");
        }
        timeout.tv_usec = _sendTimeout;
        if(::setsockopt(_socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
            ICHOR_LOG_ERROR(_logger, "failed to set SO_SNDTIMEO");
        }
    }

    if(socketPropIt == props.end()) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(Ichor::v1::any_cast<uint16_t>(portIt->second));

        int ret = inet_pton(AF_INET, Ichor::v1::any_cast<std::string const &>(addrIt->second).c_str(), &address.sin_addr);
        if(ret == 0)
        {
            fmt::println("inet_pton invalid address for given address family (has to be ipv4-valid address)");
            co_return tl::unexpected(Ichor::StartError::FAILED);
        }

        int res = 0;
        // the host may not be listening yet (e.g. when started in the same application), retry a couple of times
        for(uint32_t attempt = 0; attempt < 50; ++attempt) {
            if(attempt > 0) {
                ICHOR_LOG_TRACE(_logger, "[{}] connect error {}, retrying", AdvancedService<IOUringTcpConnectionService>::getServiceId(), mapErrnoToError(-res));
                AsyncManualResetEvent timeoutEvt;
                __kernel_timespec ts{.tv_sec = 0, .tv_nsec = 10'000'000};
                auto *sqe = _q->getSqeWithData(this, [&timeoutEvt](io_uring_cqe *) {
                    timeoutEvt.set();
                });
                io_uring_prep_timeout(sqe, &ts, 0, 0);
                co_await timeoutEvt;
            }

            AsyncManualResetEvent evt;
            __kernel_timespec connectTimeout{.tv_sec = 5, .tv_nsec = 0};
            if(_q->sqeSpaceLeft() < 2) {
                _q->forceSubmit();
            }
            auto *sqe = _q->getSqeWithData(this, [&evt, &res](io_uring_cqe *cqe) {
                INTERNAL_IO_DEBUG("connect res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
                res = cqe->res;
                evt.set();
            });
            io_uring_prep_connect(sqe, _socket, reinterpret_cast<struct sockaddr *>(&address), sizeof(address));
            // Quitting waits for this as well
            sqe->flags |= IOSQE_IO_LINK;
            sqe = _q->getSqeWithData(this, [](io_uring_cqe *) {});
            io_uring_prep_link_timeout(sqe, &connectTimeout, 0);
            co_await evt;

            if(res != -ECONNREFUSED || AdvancedService<IOUringTcpConnectionService>::isStopRequested()) {
                break;
            }
        }

        if(res < 0) {
            ICHOR_LOG_ERROR(_logger, "[{}] Couldn't connect to {}:{}: {}", AdvancedService<IOUringTcpConnectionService>::getServiceId(), Ichor::v1::any_cast<std::string const &>(addrIt->second), Ichor::v1::any_cast<uint16_t>(portIt->second), mapErrnoToError(-res));
            close(_socket);
            _socket = -1;
            GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<IOUringTcpConnectionService>::getServiceId(), AdvancedService<IOUringTcpConnectionService>::getServiceId(), true);
            co_return tl::unexpected(StartError::FAILED);
        }

        ICHOR_LOG_TRACE(_logger, "[{}] Starting TCP connection for {}:{}", AdvancedService<IOUringTcpConnectionService>::getServiceId(), Ichor::v1::any_cast<std::string const &>(addrIt->second), Ichor::v1::any_cast<uint16_t>(portIt->second));
    }

    auto const *idleTimeout = findProperty<uint64_t>(AdvancedService<IOUringTcpConnectionService>::getProperties(), "IdleTimeoutMs");
    if(!Detail::detectSilentPeer(_socket, idleTimeout != nullptr ? *idleTimeout : 300'000)) {
        ICHOR_LOG_WARN(_logger, "[{}] Couldn't make the socket detect a silent peer: errno = {}", AdvancedService<IOUringTcpConnectionService>::getServiceId(), errno);
    }

    bool armedMultishot{};
    if(_q->getKernelVersion() >= Version{.major=6, .minor=0, .patch=0}) {
        auto buffer = _q->createProvidedBuffer(static_cast<unsigned short>(_bufferEntries), _bufferEntrySize);
        if(buffer) {
            _buffer = std::move(*buffer);
            auto *sqe = _q->getSqeWithData(this, createRecvHandler());
            io_uring_prep_recv_multishot(sqe, _socket, nullptr, 0, 0);
            sqe->buf_group = static_cast<__u16>(_buffer->getBufferGroupId());
            sqe->flags |= IOSQE_BUFFER_SELECT;
            armedMultishot = true;
        } else {
            ICHOR_LOG_WARN(_logger, "Couldn't create provided buffers: {}", buffer.error());
        }
    }
    if(!armedMultishot) {
        if(auto propIt = props.find("RecvBufferSize"); propIt != props.end()) {
            _recvBuf.reserve(Ichor::v1::any_cast<size_t>(propIt->second));
            ICHOR_LOG_WARN(_logger, "_recvBuf size {}", _recvBuf.size());
        } else {
            _recvBuf.resize(2048);
            ICHOR_LOG_WARN(_logger, "_recvBuf size2 {}", _recvBuf.size());
        }

        auto *sqe = _q->getSqeWithData(this, createRecvHandler());
        io_uring_prep_recv(sqe, _socket, _recvBuf.data(), _recvBuf.size(), 0);
    }

    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<void> Ichor::v1::IOUringTcpConnectionService<InterfaceT>::stop() {
    _quit = true;
    INTERNAL_IO_DEBUG("quit");

    if(_socket >= 0) {
        if(_q->getKernelVersion() >= Version{.major=5, .minor=19, .patch=0}) {
            int shutdownRes{};
            int closeRes{};
            AsyncManualResetEvent evt;
            if(_q->sqeSpaceLeft() < 2) {
                _q->forceSubmit();
            }
            auto *sqe = _q->getSqeWithData(this, [&shutdownRes](io_uring_cqe *cqe) {
                INTERNAL_IO_DEBUG("shutdown res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
                shutdownRes = cqe->res;
            });
            sqe->flags |= IOSQE_IO_HARDLINK;
            io_uring_prep_shutdown(sqe, _socket, SHUT_RDWR);

            sqe = _q->getSqeWithData(this, [&evt, &closeRes](io_uring_cqe *cqe) {
                INTERNAL_IO_DEBUG("close res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");
                closeRes = cqe->res;
                evt.set();
            });
            io_uring_prep_close(sqe, _socket);

            co_await evt;

            if(shutdownRes < 0 && shutdownRes != -ENOTCONN) {
                ICHOR_LOG_ERROR(_logger, "Couldn't shutdown socket: {}", mapErrnoToError(-shutdownRes));
            }
            if(closeRes < 0) {
                ICHOR_LOG_ERROR(_logger, "Couldn't close socket: {}", mapErrnoToError(-closeRes));
            }

            co_await _quitEvt;
        } else {
            int res = shutdown(_socket, SHUT_RDWR);

            if(res < 0) {
                ICHOR_LOG_ERROR(_logger, "Couldn't shutdown socket: {}", mapErrnoToError(errno));
            }

            res = close(_socket);

            if(res < 0) {
                ICHOR_LOG_ERROR(_logger, "Couldn't close socket: {}", mapErrnoToError(errno));
            }

            co_await _quitEvt;
        }

        _socket = 0;
    }

    co_return;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) noexcept {
    _logger = std::move(logger);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) noexcept {
    _logger = nullptr;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*> q, IService&) noexcept {
    _q = std::move(q);
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::removeDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>, IService&) noexcept {
    _q = nullptr;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::UringCallback Ichor::v1::IOUringTcpConnectionService<InterfaceT>::createRecvHandler() noexcept {
    return [this](io_uring_cqe *cqe) {
        INTERNAL_IO_DEBUG("recv res: {} {}", cqe->res, cqe->res < 0 ? strerror(-cqe->res) : "");

        if(_quit) {
            INTERNAL_IO_DEBUG("quit");
            _quitEvt.set();
            return;
        }

        // TODO: check for -ENOBUFS and if so, create more provided buffers, swap and re-arm
        if(cqe->res <= 0) {
            if(cqe->res < 0 && cqe->res != -ECONNRESET) {
                ICHOR_LOG_ERROR(_logger, "recv returned an error {}:{}", cqe->res, strerror(-cqe->res));
            } else {
                ICHOR_LOG_TRACE(_logger, "recv returned an error {}:{}", cqe->res, strerror(-cqe->res));
            }
            GetThreadLocalEventQueue().pushEvent<StopServiceEvent>(AdvancedService<IOUringTcpConnectionService>::getServiceId(), AdvancedService<IOUringTcpConnectionService>::getServiceId(), true);
            _quitEvt.set();
            connectionLost();
            return;
        }

        if(_buffer) {
            if((cqe->flags & IORING_CQE_F_BUFFER) != IORING_CQE_F_BUFFER) {
                ICHOR_LOG_ERROR(_logger, "no buffer to cqe, connection probably closed? {}", cqe->res);
                return;
            }

            auto entry = cqe->flags >> IORING_CQE_BUFFER_SHIFT;
            auto entryData = _buffer->readMemory(entry);
            auto data = std::span<uint8_t const>{reinterpret_cast<uint8_t const*>(entryData.data()), std::min(entryData.size(), static_cast<decltype(entryData.size())>(cqe->res))};
//            fmt::println("received {} len, entry {}, {} {}", cqe->res, entry, _bufferEntries, _bufferEntrySize);
            if(_recvHandler) {
                _recvHandler(data);
            } else {
                auto &copy = _queuedMessages.emplace_back();
                copy.assign(data.begin(), data.end());
            }
            _buffer->markEntryAvailableAgain(static_cast<unsigned short>(entry));
        } else {
            if(_recvHandler) {
                _recvHandler(std::span<uint8_t const>{_recvBuf.begin(), _recvBuf.begin() + cqe->res});
            } else {
                _queuedMessages.emplace_back(std::move(_recvBuf));
            }

            auto *sqe = _q->getSqeWithData(this, createRecvHandler());
            io_uring_prep_recv(sqe, _socket, _recvBuf.data(), _recvBuf.size(), 0);
        }
    };
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringTcpConnectionService<InterfaceT>::sendAsync(std::vector<uint8_t> &&msg) {
    size_t sent_bytes = 0;

    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<IOUringTcpConnectionService>::getServiceId());
        co_return tl::unexpected(IOError::SERVICE_QUITTING);
    }

    while(sent_bytes < msg.size()) {
        if(_quit) {
            ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<IOUringTcpConnectionService>::getServiceId());
            co_return tl::unexpected(IOError::SERVICE_QUITTING);
        }

        AsyncManualResetEvent evt{};
        int32_t res{};
        auto *sqe = _q->getSqeWithData(this, [&res, &evt](io_uring_cqe *cqe) {
            res = cqe->res;
            evt.set();
        });
        io_uring_prep_send(sqe, _socket, msg.data() + sent_bytes, msg.size() - sent_bytes, MSG_NOSIGNAL);
        co_await evt;
        if(res < 0) {
            auto ret = mapErrnoToError(res);
            ICHOR_LOG_ERROR(_logger, "Couldn't send message: {}", ret);
            co_return tl::unexpected(ret);
        }
//        fmt::println("sent {} bytes", res);

        sent_bytes += static_cast<size_t>(res);
    }

    INTERNAL_IO_DEBUG("sending done");
    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
Ichor::Task<tl::expected<void, Ichor::v1::IOError>> Ichor::v1::IOUringTcpConnectionService<InterfaceT>::sendAsync(std::vector<std::vector<uint8_t>> &&msgs) {
    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<IOUringTcpConnectionService>::getServiceId());
        co_return tl::unexpected(IOError::SERVICE_QUITTING);
    }

    if(_quit) {
        ICHOR_LOG_TRACE(_logger, "[{}] quitting, no send", AdvancedService<IOUringTcpConnectionService>::getServiceId());
        co_return tl::unexpected(IOError::SERVICE_QUITTING);
    }

    AsyncManualResetEvent evt{};
    int32_t res{};
    uint64_t totalBytes{};
    msghdr hdr{};
    if(msgs.size() < 64) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): filled up to msgs.size() below, which is all sendmsg reads
        std::array<iovec, 64> vecs;
        hdr.msg_iov = vecs.data();
        hdr.msg_iovlen = msgs.size();
        for(std::size_t i = 0; i < msgs.size(); i++) {
            vecs[i].iov_base = msgs[i].data();
            vecs[i].iov_len = msgs[i].size();
            totalBytes += msgs[i].size();
        }
        auto *sqe = _q->getSqeWithData(this, [&res, &evt](io_uring_cqe *cqe) {
            res = cqe->res;
            evt.set();
        });
        io_uring_prep_sendmsg(sqe, _socket, &hdr, 0);
        co_await evt;
    } else {
        std::vector<iovec> vecs;
        vecs.resize(msgs.size());
        hdr.msg_iov = vecs.data();
        hdr.msg_iovlen = msgs.size();
        for(std::size_t i = 0; i < msgs.size(); i++) {
            vecs[i].iov_base = msgs[i].data();
            vecs[i].iov_len = msgs[i].size();
            totalBytes += msgs[i].size();
        }
        auto *sqe = _q->getSqeWithData(this, [&res, &evt](io_uring_cqe *cqe) {
            res = cqe->res;
            evt.set();
        });
        io_uring_prep_sendmsg(sqe, _socket, &hdr, 0);
        co_await evt;
    }
    if(res < 0) {
        auto ret = mapErrnoToError(res);
        ICHOR_LOG_ERROR(_logger, "Couldn't send message: {} {} {} {}", ret, res, msgs.size(), totalBytes);
        co_return tl::unexpected(ret);
    }
//    fmt::println("sent {} bytes, expected to send {} bytes", res, totalBytes);
    if(std::cmp_not_equal(res, totalBytes)) {
        std::terminate();
    }

    INTERNAL_IO_DEBUG("sending done");
    co_return {};
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::setPriority(uint64_t priority) {

}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
uint64_t Ichor::v1::IOUringTcpConnectionService<InterfaceT>::getPriority() {
    return 0;
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
bool Ichor::v1::IOUringTcpConnectionService<InterfaceT>::isClient() const noexcept {
    return AdvancedService<IOUringTcpConnectionService>::getProperties().find("Socket") == AdvancedService<IOUringTcpConnectionService>::getProperties().end();
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::shutdownSend() {
    // Not through io_uring: it doesn't block, and the recv that is in flight has to keep going
    if(_socket >= 0 && ::shutdown(_socket, SHUT_WR) != 0) {
        ICHOR_LOG_TRACE(_logger, "[{}] shutdown SHUT_WR failed: {}", AdvancedService<IOUringTcpConnectionService>::getServiceId(), mapErrnoToError(errno));
    }
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::setReceiveHandler(std::function<void(std::span<uint8_t const>)> recvHandler) {
    _recvHandler = recvHandler;

    for(auto &msg : _queuedMessages) {
        _recvHandler(msg);
    }
    _queuedMessages.clear();
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::setCloseHandler(std::function<void()> closeHandler) {
    _closeHandler = std::move(closeHandler);

    if(_lost && _closeHandler) {
        _closeHandler();
    }
}

template <typename InterfaceT> requires Ichor::DerivedAny<InterfaceT, Ichor::v1::IConnectionService, Ichor::v1::IHostConnectionService, Ichor::v1::IClientConnectionService>
void Ichor::v1::IOUringTcpConnectionService<InterfaceT>::connectionLost() {
    if(std::exchange(_lost, true)) {
        return;
    }
    if(_closeHandler) {
        _closeHandler();
    }
}

template class Ichor::v1::IOUringTcpConnectionService<Ichor::v1::IConnectionService>;
template class Ichor::v1::IOUringTcpConnectionService<Ichor::v1::IHostConnectionService>;
template class Ichor::v1::IOUringTcpConnectionService<Ichor::v1::IClientConnectionService>;
