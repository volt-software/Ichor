#include <fmt/chrono.h>
#include "Common.h"
#include "Support/FreePort.h"
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/coroutines/AsyncManualResetEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/services/logging/CoutLogger.h>
#include "TestServices/TcpService.h"

using namespace Ichor;

std::unique_ptr<Ichor::AsyncManualResetEvent> testEvt;
std::atomic<uint64_t> evtGate;

#ifdef TEST_URING
#include <ichor/services/network/tcp/IOUringTcpConnectionService.h>
#include <ichor/services/network/tcp/IOUringTcpHostService.h>
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/stl/LinuxUtils.h>
#include <catch2/generators/catch_generators.hpp>
#include <ichor/services/logging/NullFrameworkLogger.h>
#include <algorithm>
#include <array>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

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

#ifdef TEST_URING
TEST_CASE("TcpTests_uring: receiving more than fits in the buffers while busy") {
    auto version = Ichor::v1::kernelVersion();
    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
    }

    std::array<int, 2> sockets{};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) == 0);
    std::vector<uint8_t> sent(64 * 1024);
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
        client = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        connected = connected && ::connect(client, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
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
