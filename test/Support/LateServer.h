#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

/// Listens on 127.0.0.1 and answers the requests of one connection at a time, some of them late
class LateServer final {
public:
    struct Reply {
        std::string data;
        std::chrono::milliseconds delay{};
        bool close{}; // the connection afterwards
    };

    explicit LateServer(std::function<Reply(std::string_view)> onRequest, uint16_t port = 0) : _onRequest(std::move(onRequest)), _fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        socklen_t len = sizeof(addr);
        int const reuse = 1;
        ::setsockopt(_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        if(_fd >= 0 && ::bind(_fd, reinterpret_cast<sockaddr *>(&addr), len) == 0 && ::listen(_fd, 16) == 0 && ::getsockname(_fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
            _port = ntohs(addr.sin_port);
        }
        _thread = std::thread([this]() { serve(); });
    }
    ~LateServer() {
        _quit = true;
        _thread.join();
        ::close(_fd);
    }
    LateServer(LateServer const &) = delete;
    LateServer(LateServer &&) = delete;
    LateServer &operator=(LateServer const &) = delete;
    LateServer &operator=(LateServer &&) = delete;

    /// 0 if it couldn't listen
    [[nodiscard]] uint16_t port() const noexcept {
        return _port;
    }
    /// Whether it got a request that it answers late
    [[nodiscard]] bool isLate() const noexcept {
        return _late;
    }

private:
    [[nodiscard]] bool waitFor(int fd) const {
        pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
        while(!_quit) {
            if(::poll(&p, 1, 10) == 1) {
                return true;
            }
        }
        return false;
    }

    void serve() {
        while(waitFor(_fd)) {
            int const client = ::accept(_fd, nullptr, nullptr);
            std::array<char, 4096> request{};
            while(waitFor(client)) {
                auto const received = ::recv(client, request.data(), request.size(), 0);
                if(received <= 0) {
                    break;
                }
                auto const reply = _onRequest(std::string_view{request.data(), static_cast<size_t>(received)});
                if(reply.delay.count() > 0) {
                    _late = true;
                    std::this_thread::sleep_for(reply.delay);
                }
                if(::send(client, reply.data.data(), reply.data.size(), MSG_NOSIGNAL) < 0 || reply.close) {
                    break;
                }
            }
            ::close(client);
        }
    }

    std::function<Reply(std::string_view)> _onRequest;
    int _fd;
    uint16_t _port{};
    std::atomic<bool> _late{};
    std::atomic<bool> _quit{};
    std::thread _thread;
};
