#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#ifdef __linux__
#include <linux/filter.h>
#endif

/// Listens on 127.0.0.1 and passes on what is sent between one client at a time and a server on another port, until told to break the connection
class TcpRelay final {
public:
    enum class Break : uint_fast16_t {
        NONE,
        END, // what the operating system does with the connections of a process that crashed
        RESET, // or when it still had something to read, or doesn't know the connection (anymore)
        SILENCE, // nothing arrives anymore, without anything telling so, like an unplugged cable. Until the next client connects.
        SILENCE_WITH_ANSWER // like SILENCE, once the server has sent something that still arrives
    };

    explicit TcpRelay(uint16_t serverPort) : _serverPort(serverPort), _fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        sockaddr_in addr = localAddress(0);
        socklen_t len = sizeof(addr);
        if(_fd >= 0 && ::bind(_fd, reinterpret_cast<sockaddr *>(&addr), len) == 0 && ::listen(_fd, 16) == 0 && ::getsockname(_fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
            _port = ntohs(addr.sin_port);
        }
        _thread = std::thread([this]() { run(); });
    }
    ~TcpRelay() {
        _quit = true;
        _thread.join();
        ::close(_fd);
    }
    TcpRelay(TcpRelay const &) = delete;
    TcpRelay(TcpRelay &&) = delete;
    TcpRelay &operator=(TcpRelay const &) = delete;
    TcpRelay &operator=(TcpRelay &&) = delete;

    /// 0 if it couldn't listen
    [[nodiscard]] uint16_t port() const noexcept {
        return _port;
    }
    /// Breaks the current connection, on both sides. The next one works again.
    void breakConnection(Break how) noexcept {
        _break = how;
    }

private:
    [[nodiscard]] static sockaddr_in localAddress(uint16_t port) noexcept {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        return addr;
    }

    /// \return false if from closed or to doesn't take it
    [[nodiscard]] static bool pass(int from, int to) noexcept {
        std::array<char, 4096> data{};
        auto const received = ::recv(from, data.data(), data.size(), 0);
        return received > 0 && ::send(to, data.data(), static_cast<size_t>(received), MSG_NOSIGNAL) == received;
    }

    /// Makes the operating system drop what arrives for fd without acknowledging it. It otherwise does that itself: for TCP only what the
    /// programs send would go silent. Only on Linux.
    static void ignore([[maybe_unused]] int fd) noexcept {
#ifdef __linux__
        sock_filter dropAll = BPF_STMT(BPF_RET | BPF_K, 0);
        sock_fprog const filter{.len = 1, .filter = &dropAll};
        ::setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &filter, sizeof(filter));
#endif
    }

    void run() {
        while(!_quit) {
            pollfd listening{.fd = _fd, .events = POLLIN, .revents = 0};
            if(::poll(&listening, 1, 10) != 1) {
                continue;
            }
            int const client = ::accept(_fd, nullptr, nullptr);
            closeSilent();
            int const server = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_in const addr = localAddress(_serverPort);
            if(::connect(server, reinterpret_cast<sockaddr const *>(&addr), sizeof(addr)) == 0) {
                if(relay(client, server) == Break::SILENCE) {
                    ignore(client);
                    ignore(server);
                    _silent = {client, server};
                    continue;
                }
            }
            ::close(client);
            ::close(server);
        }
        closeSilent();
    }

    void closeSilent() {
        for(int &fd : _silent) {
            if(fd >= 0) {
                ::close(fd);
            }
            fd = -1;
        }
    }

    /// \return how it was told to break the connection, if it was
    Break relay(int client, int server) {
        while(!_quit) {
            if(auto const how = _break.load(); how != Break::NONE && how != Break::SILENCE_WITH_ANSWER) {
                _break = Break::NONE;
                if(how == Break::RESET) {
                    linger const discard{.l_onoff = 1, .l_linger = 0};
                    ::setsockopt(client, SOL_SOCKET, SO_LINGER, &discard, sizeof(discard));
                    ::setsockopt(server, SOL_SOCKET, SO_LINGER, &discard, sizeof(discard));
                }
                return how;
            }
            std::array<pollfd, 2> fds{pollfd{.fd = client, .events = POLLIN, .revents = 0}, pollfd{.fd = server, .events = POLLIN, .revents = 0}};
            if(::poll(fds.data(), fds.size(), 10) < 1) {
                continue;
            }
            if(fds[1].revents != 0 && _break == Break::SILENCE_WITH_ANSWER) {
                _break = Break::NONE;
                // Before the answer arrives, to not receive what the client sends right after it
                ignore(client);
                return pass(server, client) ? Break::SILENCE : Break::NONE;
            }
            if((fds[0].revents != 0 && !pass(client, server)) || (fds[1].revents != 0 && !pass(server, client))) {
                return Break::NONE;
            }
        }
        return Break::NONE;
    }

    uint16_t _serverPort;
    int _fd;
    uint16_t _port{};
    std::array<int, 2> _silent{-1, -1}; // only used by _thread
    std::atomic<Break> _break{Break::NONE};
    std::atomic<bool> _quit{};
    std::thread _thread;
};
