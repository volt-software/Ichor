#include "Common.h"
#include "Support/FreePort.h"
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include "TestServices/TcpService.h"
#include <array>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace Ichor;

std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;
std::atomic<uint64_t> evtGate;

#ifdef TEST_URING
#include <ichor/services/network/tcp/IOUringTcpConnectionService.h>
#include <ichor/services/network/tcp/IOUringTcpHostService.h>
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/stl/LinuxUtils.h>
#include <catch2/generators/catch_generators.hpp>
#include <algorithm>

#define QIMPL IOUringQueue
#define CONNIMPL IOUringTcpConnectionService
#define HOSTIMPL IOUringTcpHostService
#else
#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/network/tcp/TcpConnectionService.h>
#include <ichor/services/network/tcp/TcpHostService.h>
#include <ichor/event_queues/CondVarQueue.h>

#define QIMPL CondVarQueue
#define CONNIMPL TcpConnectionService
#define HOSTIMPL TcpHostService
#endif

using namespace std::string_literals;

#ifdef TEST_URING

tl::optional<v1::Version> emulateKernelVersion;
TEST_CASE("TcpTests_uring") {

    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

#else
TEST_CASE("TcpTests") {
#endif
    SECTION("Send message") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
#if defined(TEST_URING)
        auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
#else
        auto queue = std::make_unique<QIMPL>(500, true);
#endif
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            std::vector<uint8_t> data;
            std::string_view str = "This is a message\n";
            data.assign(str.begin(), str.end());
            auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
            REQUIRE(ret);
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto& msgs = (*svc).first->getMsgs();
            REQUIRE(msgs.size() == 2);
            std::string_view str{reinterpret_cast<char const *>(msgs[0].data()), msgs[0].size()};
            REQUIRE(str == "This is a message\n");

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(queue->is_running()) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        t.join();
    }

    SECTION("Send huge message") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
        auto queue = std::make_unique<QIMPL>(true);
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_DEBUG)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_DEBUG)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}, {"BufferEntries", Ichor::v1::make_any<uint32_t>(static_cast<uint16_t>(16))}, {"BufferEntrySize", Ichor::v1::make_any<uint32_t>(static_cast<uint16_t>(16'384))}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });
        std::vector<uint8_t> data;
        data.reserve(256'001);
        for(uint64_t i = 0; i < 256'000; i++) {
            data.emplace_back('a');
        }
        data.emplace_back('\n');

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
            REQUIRE(ret);
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto& msgs = (*svc).first->getMsgs();
            REQUIRE(msgs.size() == 2);
            REQUIRE(msgs[0] == data);

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        t.join();
    }

    SECTION("Send multiple message") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
        auto queue = std::make_unique<QIMPL>(true);
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            {
                std::vector<uint8_t> data;
                std::string_view str = "This is a message\n";
                data.assign(str.begin(), str.end());
                auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
                REQUIRE(ret);
            }
            {
                std::vector<uint8_t> data;
                std::string_view str = "This is a message\n";
                data.assign(str.begin(), str.end());
                auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
                REQUIRE(ret);
            }
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 2) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto& msgs = (*svc).first->getMsgs();
            REQUIRE(msgs.size() == 3);
            {
                std::string_view str{reinterpret_cast<char const *>(msgs[0].data()), msgs[0].size()};
                REQUIRE(str == "This is a message\n");
            }
            {
                std::string_view str{reinterpret_cast<char const *>(msgs[1].data()), msgs[1].size()};
                REQUIRE(str == "This is a message\n");
            }

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        t.join();
    }

    SECTION("Send multiple message in one go") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
        auto queue = std::make_unique<QIMPL>(true);
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            std::vector<std::vector<uint8_t>> data;
            std::vector<uint8_t> subdata;
            std::string_view str = "This is a message";
            subdata.assign(str.begin(), str.end());
            data.push_back(subdata);
            str = "This is a message\n";
            subdata.assign(str.begin(), str.end());
            data.push_back(subdata);
            auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
            REQUIRE(ret);
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto& msgs = (*svc).first->getMsgs();
            REQUIRE(msgs.size() == 2);
            std::string_view str{reinterpret_cast<char const *>(msgs[0].data()), msgs[0].size()};
            REQUIRE(str == "This is a messageThis is a message\n");

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        t.join();
    }

    SECTION("Send multiple message in one go huge") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
        auto queue = std::make_unique<QIMPL>(true);
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}, {"BufferEntries", Ichor::v1::make_any<uint32_t>(static_cast<uint16_t>(512))}, {"BufferEntrySize", Ichor::v1::make_any<uint32_t>(static_cast<uint16_t>(32))}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);
        static constexpr size_t TEST_SIZE = 128'00;

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            std::vector<std::vector<uint8_t>> data;
            std::vector<uint8_t> subdata;
            std::string_view str = "This is a message";
            subdata.assign(str.begin(), str.end());
            while(data.size() * str.size() < TEST_SIZE) {
                data.push_back(subdata);
            }
            str = "This is a message\n";
            subdata.assign(str.begin(), str.end());
            data.push_back(subdata);
            auto ret = co_await (*svc).first->sendClientAsync(std::move(data));
            REQUIRE(ret);
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            auto& msgs = (*svc).first->getMsgs();
            REQUIRE(msgs.size() == 2);
            REQUIRE(msgs[0].size() > TEST_SIZE);
            REQUIRE(msgs[0].back() == '\n');

            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        t.join();
    }

    SECTION("Closing connection removes services") {
        auto const port = freeTcpPort();
        testEvt = std::make_unique<Ichor::AsyncManualResetEvent>();
        auto queue = std::make_unique<QIMPL>(true);
        ServiceIdType tcpClientId;
        evtGate = 0;
        Ichor::v1::Detail::_local_dm = nullptr;

        std::thread t([&]() {
#ifdef TEST_URING
            REQUIRE(queue->createEventLoop());
#endif
            auto &dm = queue->getManager();
            Ichor::v1::Detail::_local_dm = &dm;
            Ichor::RelativeDeadline deadlineToEnsureHostStartingFirst = std::chrono::milliseconds(1);
            dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}}, deadlineToEnsureHostStartingFirst);
            dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>>, IClientFactory<IConnectionService>>();
#ifndef TEST_URING
            dm.createServiceManager<TimerFactoryFactory>(Properties{}, deadlineToEnsureHostStartingFirst);
#endif
            tcpClientId = dm.createServiceManager<TcpService, ITcpService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}})->getServiceId();

            queue->start(CaptureSigInt);
        });

        auto start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 1) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svc = dm.getService<ITcpService>(tcpClientId);
            REQUIRE(svc);
            queue->pushEvent<StopServiceEvent>(tcpClientId, (*svc).first->getClientId(), true);
            co_return {};
        });

        start = std::chrono::steady_clock::now();
        while(evtGate.load(std::memory_order_acquire) != 2) {
            std::this_thread::sleep_for(500us);
            auto now = std::chrono::steady_clock::now();
            REQUIRE(now - start < 10s);
        }

        evtGate.store(0, std::memory_order_release);

        std::this_thread::sleep_for(50ms);

        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
            auto &dm = GetThreadLocalManager();
            auto svcs = dm.getAllServicesOfType<IConnectionService>();
            REQUIRE(svcs.empty());
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });

        t.join();
    }
}

namespace {
    /// Connects to a host on this machine, -1 if that failed
    int connectTo(uint16_t port) {
        int const client = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if(::connect(client, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
            ::close(client);
            return -1;
        }
        return client;
    }

#ifndef TEST_URING
    /// Keeps the deadlines of the events for new connections
    struct NewSocketInterceptor final : public AdvancedService<NewSocketInterceptor> {
        struct Config final {
            std::vector<RelativeDeadline> *deadlines{};
        };
        NewSocketInterceptor(DependencyRegister &, Properties props, Config config) : AdvancedService(std::move(props)), _config(config) {}
        ~NewSocketInterceptor() final = default;
        Task<tl::expected<void, StartError>> start() final {
            _registration = GetThreadLocalManager().registerEventInterceptor<NewSocketEvent>(this, this);
            co_return {};
        }
        Task<void> stop() final {
            _registration.reset();
            co_return;
        }
        bool preInterceptEvent(NewSocketEvent const &evt) {
            _config.deadlines->push_back(evt.deadline.relative);
            return AllowOthersHandling;
        }
        void postInterceptEvent(NewSocketEvent const &, bool) {}
        Config _config;
        EventInterceptorRegistration _registration{};
    };
#endif
}

#ifdef TEST_URING
TEST_CASE("TcpTests_uring: new connections have the deadline of the host") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }
#else
TEST_CASE("TcpTests: new connections have the deadline of the host") {
#endif
    auto const port = freeTcpPort();
    int client{-1};
    std::vector<RelativeDeadline> accepted{};
#ifdef TEST_URING
    size_t acceptedBefore{};
#else
    std::vector<RelativeDeadline> newSocketDeadlines{};
#endif
    std::thread t([&]() {
#ifdef TEST_URING
        auto queue = std::make_unique<QIMPL>(500, 1'000'000);
        REQUIRE(queue->createEventLoop());
#else
        auto queue = std::make_unique<QIMPL>();
#endif
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}});
#ifndef TEST_URING
        dm.createServiceManager<TimerFactoryFactory>();
        dm.createServiceManager<NewSocketInterceptor>(NewSocketInterceptor::Config{.deadlines = &newSocketDeadlines});
#endif
        dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)},
            {"Deadline", Ichor::v1::make_any<RelativeDeadline>(20s)}});

        auto const start = std::chrono::steady_clock::now();
        std::function<void()> const waitForConnection = [&]() {
            for(auto &conn : dm.getStartedServices<IHostConnectionService>()) {
                accepted.push_back(conn->getDeadline());
            }
            if(accepted.empty() && std::chrono::steady_clock::now() - start < 10s) {
                std::this_thread::sleep_for(1ms);
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1min, [&]() { waitForConnection(); });
                return;
            }
            queue->pushEvent<QuitEvent>(ServiceIdType{0});
        };
        std::function<void()> const waitForHost = [&]() {
            if(dm.getStartedServices<IHostService>().empty()) {
                queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() { waitForHost(); });
                return;
            }
#ifdef TEST_URING
            queue->forceSubmit();
#endif
            client = connectTo(port);
#ifdef TEST_URING
            // Accepted while handling these, which are more urgent
            for(int i = 0; i < 5; i++) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, []() { std::this_thread::sleep_for(5ms); });
            }
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 10s, [&]() { acceptedBefore = dm.getAllServicesOfType<IHostConnectionService>().size(); });
#endif
            waitForConnection();
        };
        // After the host started
        queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, [&]() { waitForHost(); });
        queue->start(CaptureSigInt);
    });
    t.join();
    if(client >= 0) {
        ::close(client);
    }

    REQUIRE(client >= 0);
    REQUIRE(accepted == std::vector<RelativeDeadline>{20s});
#ifdef TEST_URING
    REQUIRE(acceptedBefore == 0);
#else
    REQUIRE(newSocketDeadlines == std::vector<RelativeDeadline>{20s});
#endif
}

#ifdef TEST_URING
TEST_CASE("TcpTests_uring: received data has the deadline of the connection") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }
    // From the property, or changed after it already started receiving
    bool const changed = GENERATE(false, true);
    // An older kernel doesn't receive with provided buffers, and makes a new request after everything it receives
    bool const providedBuffers = GENERATE(false, true);
    if(providedBuffers && version < v1::Version{.major=6, .minor=0, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }
    INFO("changed " << changed << " provided buffers " << providedBuffers);

    std::array<int, 2> sockets{};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    std::string order{};
    std::thread t([&]() {
        auto queue = std::make_unique<QIMPL>(500, 1'000'000, providedBuffers ? tl::optional<v1::Version>{} : v1::Version{.major=5, .minor=18, .patch=0});
        REQUIRE(queue->createEventLoop());
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}});
        auto const connId = dm.createServiceManager<CONNIMPL<IConnectionService>, IConnectionService>(Properties{{"Socket", Ichor::v1::make_any<int>(sockets[0])},
            {"Deadline", Ichor::v1::make_any<RelativeDeadline>(changed ? 1ms : 20s)}})->getServiceId();

        // Handles only these events and what is more urgent than after, lets the kernel do things in between
        auto const afterAWhile = [&queue](RelativeDeadline after, std::function<void()> fn) {
            for(int i = 0; i < 5; i++) {
                queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, after - 500ms, []() { std::this_thread::sleep_for(5ms); });
            }
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, after, std::move(fn));
        };
        auto const send = [&](std::string_view data) {
            REQUIRE(std::cmp_equal(::send(sockets[1], data.data(), data.size(), MSG_NOSIGNAL), data.size()));
        };
        auto const checkOrder = [&]() {
            send("r");
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 40s, [&]() { order += '2'; });
            queue->pushEventWithDeadline<QuitEvent>(ServiceIdType{0}, 1min);
            afterAWhile(10s, [&]() { order += '1'; });
        };
        if(changed) {
            // Received before there is a handler
            send("q");
        }
        afterAWhile(1s, [&]() {
            auto conn = dm.getService<IConnectionService>(connId);
            REQUIRE(conn);
            conn->first->setReceiveHandler([&](std::span<uint8_t const> data) { order.append(data.begin(), data.end()); });
            if(!changed) {
                checkOrder();
                return;
            }
            conn->first->setDeadline(20s);
            // Also for the receive that was already waiting
            checkOrder();
        });
        queue->start(CaptureSigInt);
    });
    t.join();
    ::close(sockets[1]);

    REQUIRE(order == (changed ? "q1r2" : "1r2"));
}

TEST_CASE("TcpTests_uring: stopping doesn't wait for the deadline of a connection or host") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }
    bool const oldKernel = GENERATE(false, true);
    INFO("old kernel " << oldKernel);

    std::array<int, 2> sockets{};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    auto const port = freeTcpPort();
    bool started{};
    bool stopped{};
    std::thread t([&]() {
        auto queue = std::make_unique<QIMPL>(500, 1'000'000, oldKernel ? v1::Version{.major=5, .minor=18, .patch=0} : tl::optional<v1::Version>{});
        REQUIRE(queue->createEventLoop());
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}});
        auto const connId = dm.createServiceManager<CONNIMPL<IConnectionService>, IConnectionService>(Properties{{"Socket", Ichor::v1::make_any<int>(sockets[0])},
            {"Deadline", Ichor::v1::make_any<RelativeDeadline>(1min)}})->getServiceId();
        auto const hostId = dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)},
            {"Deadline", Ichor::v1::make_any<RelativeDeadline>(1min)}})->getServiceId();

        // Always something to do that is more urgent than what they receive
        std::chrono::steady_clock::time_point start{};
        std::function<void()> const busy = [&]() {
            stopped = !dm.getIService(connId) && !dm.getIService(hostId);
            if(stopped || std::chrono::steady_clock::now() - start > 5s) {
                queue->pushEvent<QuitEvent>(ServiceIdType{0});
                return;
            }
            std::this_thread::sleep_for(50us);
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, [&]() { busy(); });
        };
        queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 1s, [&]() {
            started = !dm.getStartedServices<IConnectionService>().empty() && !dm.getStartedServices<IHostService>().empty();
            start = std::chrono::steady_clock::now();
            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, connId, true);
            queue->pushEvent<StopServiceEvent>(ServiceIdType{0}, hostId, true);
            busy();
        });
        queue->start(CaptureSigInt);
    });
    t.join();
    ::close(sockets[1]);

    REQUIRE(started);
    REQUIRE(stopped);
}

TEST_CASE("TcpTests_uring: receiving more than fits in the buffers while busy") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }

    std::array<int, 2> sockets{};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    std::vector<uint8_t> sent(size_t{64} * 1024);
    for(size_t i = 0; i < sent.size(); i++) {
        sent[i] = static_cast<uint8_t>(i * 31 + i / 256);
    }
    std::vector<uint8_t> received{};
    uint64_t busyEvents{};
    std::atomic<bool> receiving{};
    bool deadlineChanged{};
    auto const start = std::chrono::steady_clock::now();

    std::thread t([&]() {
        auto queue = std::make_unique<QIMPL>(500, 100'000'000);
        REQUIRE(queue->createEventLoop());
        auto &dm = queue->getManager();
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}});
        auto const connId = dm.createServiceManager<CONNIMPL<IConnectionService>, IConnectionService>(Properties{{"Socket", Ichor::v1::make_any<int>(sockets[0])},
            {"BufferEntries", Ichor::v1::make_any<uint32_t>(4u)}, {"BufferEntrySize", Ichor::v1::make_any<uint32_t>(256u)}, {"Deadline", Ichor::v1::make_any<RelativeDeadline>(5ms)}})->getServiceId();

        // Always more urgent, so that what is received has to wait until there is nothing in the buffers left
        std::function<void()> const busy = [&]() {
            if(received.size() >= sent.size() || std::chrono::steady_clock::now() - start > 20s) {
                queue->pushEvent<QuitEvent>(ServiceIdType{0});
                return;
            }
            auto const conn = dm.getService<IConnectionService>(connId);
            if(conn && !deadlineChanged && received.size() > sent.size() / 2) {
                deadlineChanged = true;
                conn->first->setDeadline(1ms);
            }
            std::this_thread::sleep_for(50us);
            busyEvents++;
            queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 0ms, [&]() { busy(); });
        };
        queue->pushEventWithDeadline<RunFunctionEvent>(ServiceIdType{0}, 100ms, [&]() {
            auto conn = dm.getService<IConnectionService>(connId);
            REQUIRE(conn);
            conn->first->setReceiveHandler([&](std::span<uint8_t const> data) {
                received.insert(received.end(), data.begin(), data.end());
            });
            receiving = true;
            busy();
        });
        queue->start(CaptureSigInt);
    });
    std::thread sender([&]() {
        while(!receiving && std::chrono::steady_clock::now() - start < 20s) {
            std::this_thread::sleep_for(100us);
        }
        size_t done{};
        while(done < sent.size()) {
            auto const ret = ::send(sockets[1], sent.data() + done, sent.size() - done, MSG_NOSIGNAL);
            if(ret <= 0) {
                break;
            }
            done += static_cast<size_t>(ret);
        }
    });
    t.join();
    ::shutdown(sockets[1], SHUT_RDWR);
    sender.join();
    ::close(sockets[1]);

    REQUIRE(received.size() == sent.size());
    // Not compared in one go, that would print all of it
    auto const firstDifference = std::distance(sent.begin(), std::mismatch(sent.begin(), sent.end(), received.begin()).first);
    REQUIRE(std::cmp_equal(firstDifference, sent.size()));
    REQUIRE(deadlineChanged);
    REQUIRE(busyEvents > 0);
}

TEST_CASE("TcpTests_uring: changing the deadline of a host keeps it accepting") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }

    auto const port = freeTcpPort();
    auto queue = std::make_unique<QIMPL>(500, 100'000'000);
    auto &dm = queue->getManager();
    Ichor::v1::Detail::_local_dm = nullptr; // This thread doesn't run the queue
    std::atomic<bool> deadlineChanged{};
    std::atomic<size_t> connections{};
    auto const waitFor = [&](auto &&done) {
        auto const start = std::chrono::steady_clock::now();
        while(!done() && std::chrono::steady_clock::now() - start < 10s) {
            std::this_thread::sleep_for(500us);
        }
        return done();
    };

    std::thread t([&]() {
        REQUIRE(queue->createEventLoop());
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<NullFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_WARN)}});
        dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>("127.0.0.1"s)}, {"Port", Ichor::v1::make_any<uint16_t>(port)}});
        queue->start(CaptureSigInt);
    });

    waitForRunning(dm);
    bool const started = waitFor([&]() {
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            auto hosts = dm.getStartedServices<IHostService>();
            if(!hosts.empty() && !deadlineChanged) {
                hosts[0]->setDeadline(1ms);
                deadlineChanged = hosts[0]->getDeadline() == 1ms;
            }
        });
        return deadlineChanged.load();
    });
    std::array<int, 3> clients{};
    bool connected{started};
    for(auto &client : clients) {
        client = connectTo(port);
        connected = connected && client >= 0;
    }
    bool const accepted = connected && waitFor([&]() {
        queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
            size_t found{};
            for(auto &conn : dm.getStartedServices<IHostConnectionService>()) {
                found += conn->getDeadline() == 1ms ? 1 : 0;
            }
            connections = found;
        });
        return connections == clients.size();
    });
    queue->pushEvent<QuitEvent>(ServiceIdType{0});
    t.join();
    for(auto client : clients) {
        ::close(client);
    }
    REQUIRE(started);
    REQUIRE(connected);
    REQUIRE(accepted);
}
#endif
