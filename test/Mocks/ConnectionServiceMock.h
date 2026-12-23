#pragma once

#include <ichor/services/network/IConnectionService.h>
#include <string>

template <typename T>
struct ConnectionServiceMock : public T, public AdvancedService<ConnectionServiceMock<T>> {
    ConnectionServiceMock(DependencyRegister &reg, Properties props) : AdvancedService<ConnectionServiceMock<T>>(std::move(props)) {}
    Ichor::Task<tl::expected<void, IOError>> sendAsync(std::vector<uint8_t>&& msg) override {
        sentMessages.emplace_back(std::move(msg));
        co_return {};
    }

    Ichor::Task<tl::expected<void, IOError>> sendAsync(std::vector<std::vector<uint8_t>>&& msgs) override {
        sentMessages.insert(sentMessages.end(), msgs.begin(), msgs.end());
        co_return {};
    }

    void setDeadline(RelativeDeadline deadline) override {

    }

    RelativeDeadline getDeadline() override {
        return DEFAULT_DEADLINE;
    }

    [[nodiscard]] bool isClient() const noexcept override {
        return is_client;
    }

    void shutdownSend() override {
        sendShutdown = true;
    }

    void setReceiveHandler(std::function<void(std::span<uint8_t const>)> _rcvHandler) override {
        rcvHandler = std::move(_rcvHandler);
        // Like a connection that received something before the handler was set
        if(!receivedBeforeHandler.empty()) {
            rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t const*>(receivedBeforeHandler.data()), receivedBeforeHandler.size()});
        }
    }

    std::vector<std::vector<uint8_t>> sentMessages;
    std::function<void(std::span<uint8_t const>)> rcvHandler;
    std::string receivedBeforeHandler;
    bool sendShutdown{};
    bool is_client{};
};
