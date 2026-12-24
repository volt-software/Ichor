#include "Common.h"
#include <ichor/event_queues/CondVarQueue.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/logging/CoutLogger.h>
#include <fstream>
#include <filesystem>
#include <ranges>
#include <ichor/ichor_liburing.h>
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/services/io/IOUringAsyncFileIO.h>
#include <ichor/stl/LinuxUtils.h>
#include <catch2/generators/catch_generators.hpp>
#include "../examples/common/DebugService.h"
#include <fcntl.h>
#include <unistd.h>

#define IOIMPL IOUringAsyncFileIO
#define QIMPL IOUringQueue

struct AsyncFileIOExpensiveSetup {
    AsyncFileIOExpensiveSetup() {
        // Each test process starts in an empty directory of its own (test/Support/TestEnvironment.cpp), so this writes the whole file every time:
        // in one go, as a REQUIRE per line takes Catch2's assertion lock half a million times
        std::string contents;
        contents.reserve(8192ULL*1024ULL + 16);
        while(contents.size() < 8192ULL*1024ULL) {
            contents += "This is a test123";
        }
        std::ofstream out("BigFile.txt", std::ios::binary | std::ios::trunc);
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.close();
        REQUIRE(!out.fail());
        bigFileFilesize = static_cast<int64_t>(contents.size());
    }

    int64_t bigFileFilesize{};
};

namespace {
    tl::optional<Version> emulateKernelVersion;

    /// Every 16 bytes are different, so that it matters where a part of the file ends up. Not a multiple of the buffer size of the service.
    std::string numberedContents(size_t size) {
        std::string contents;
        contents.reserve(size + 16);
        for(uint64_t i = 0; contents.size() < size; i++) {
            fmt::format_to(std::back_inserter(contents), "{:015}\n", i);
        }
        contents.resize(size);
        return contents;
    }

    /// Reads of the file have to come from the disk afterwards, if it is on one: those complete in any order
    void dropFromPageCache(char const *file) {
        int const fd = ::open(file, O_RDONLY | O_CLOEXEC);
        REQUIRE(fd >= 0);
        REQUIRE(::fsync(fd) == 0);
        REQUIRE(::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0);
        ::close(fd);
    }

    /// Passes everything on to another queue, but if more than two requests are waiting for completion, the completions are held until all of them
    /// are there and then given in reverse: io_uring doesn't guarantee an order. (Two are left alone, for requests linked to each other.)
    class ReversingQueue final : public IIOUringQueue {
    public:
        explicit ReversingQueue(IIOUringQueue &queue) : _queue(queue) {}
        ~ReversingQueue() final = default;

        io_uring_sqe* getSqeWithData(IService *self, UringCallback fun) noexcept final {
            return getSqeWithData(self->getServiceId(), std::move(fun));
        }
        io_uring_sqe* getSqeWithData(ServiceIdType serviceId, UringCallback fun) noexcept final {
            _callbacks.emplace_back(std::make_unique<UringCallback>(std::move(fun)));
            _outstanding++;
            return _queue.getSqeWithData(serviceId, [this, callback = _callbacks.back().get()](io_uring_cqe *cqe) {
                if(_outstanding > 2) {
                    _reversing = true;
                }
                _held.push_back(Held{.callback = callback, .res = cqe->res});
                if(_reversing && _held.size() < _outstanding) {
                    return;
                }
                auto held = std::move(_held);
                _held.clear();
                _reversing = false;
                _outstanding = 0;
                reversed += held.size() > 1 ? 1 : 0;
                for(auto &completion : held | std::views::reverse) {
                    io_uring_cqe given{};
                    given.res = completion.res;
                    (*completion.callback)(&given);
                }
            });
        }

        io_uring_sqe* getSqeWithData(IService *self, RelativeDeadline, UringCallback fun) noexcept final { return getSqeWithData(self->getServiceId(), std::move(fun)); }
        io_uring_sqe* getSqeWithData(ServiceIdType serviceId, RelativeDeadline, UringCallback fun) noexcept final { return getSqeWithData(serviceId, std::move(fun)); }
        void setRequestDeadline(uint64_t, RelativeDeadline) noexcept final {}
        io_uring_sqe* getSqeWithImmediateCallback(ServiceIdType serviceId, UringCallback fun) noexcept final { return _queue.getSqeWithImmediateCallback(serviceId, std::move(fun)); }

        [[nodiscard]] v1::NeverNull<io_uring*> getRing() noexcept final { return _queue.getRing(); }
        [[nodiscard]] unsigned int getMaxEntriesCount() const noexcept final { return _queue.getMaxEntriesCount(); }
        [[nodiscard]] uint32_t sqeSpaceLeft() const noexcept final { return _queue.sqeSpaceLeft(); }
        void submitIfNeeded() final { _queue.submitIfNeeded(); }
        void forceSubmit() final { _queue.forceSubmit(); }
        void submitAndWait(uint32_t waitNr) final { _queue.submitAndWait(waitNr); }
        [[nodiscard]] io_uring_sqe* getSqe() noexcept final { return _queue.getSqe(); }
        [[nodiscard]] v1::Version getKernelVersion() const noexcept final { return _queue.getKernelVersion(); }
        [[nodiscard]] tl::expected<IOUringBuf, v1::IOError> createProvidedBuffer(unsigned short entries, unsigned int entryBufferSize) noexcept final { return _queue.createProvidedBuffer(entries, entryBufferSize); }

        // Not used for events
        [[nodiscard]] bool empty() const final { return true; }
        [[nodiscard]] uint64_t size() const final { return 0; }
        [[nodiscard]] bool is_running() const noexcept final { return false; }
        [[nodiscard]] NameHashType get_queue_name_hash() const noexcept final { return typeNameHash<ReversingQueue>(); }
        bool start(bool) final { return false; }

        uint64_t reversed{}; // how many times completions were reversed

    private:
        bool shouldQuit() final { return false; }
        void quit() final {}
        void pushEventInternal(std::unique_ptr<Event> &&) final { std::terminate(); }

        struct Held final {
            UringCallback *callback;
            int res;
        };

        IIOUringQueue &_queue;
        std::vector<std::unique_ptr<UringCallback>> _callbacks; // kept until the end of the test
        std::vector<Held> _held;
        uint64_t _outstanding{};
        bool _reversing{};
    };

    std::ptrdiff_t openFiles() {
        return std::distance(std::filesystem::directory_iterator{"/proc/self/fd"}, std::filesystem::directory_iterator{});
    }
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Reading non-existent file should error") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 1\n");
    ServiceIdType dbgSvcId{};
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        dbgSvcId = dm.createServiceManager<DebugService, IDebugService>()->getServiceId();
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        REQUIRE(async_io_svc);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("NonExistentFile.txt");
        if(!ret) {
            fmt::println("readWholeFile error {}", ret.error());
        } else {
            fmt::println("readWholeFile found an existing file.");
        }
        REQUIRE(!ret);
        REQUIRE(ret.error() == IOError::FILE_DOES_NOT_EXIST);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        if(now - start >= 20s) {
            queue->pushEvent<RunFunctionEvent>(ServiceIdType{0}, [&]() {
                auto dbgSvc = dm.getService<IDebugService>(dbgSvcId);
                REQUIRE(dbgSvc);
                dbgSvc->first->printServices();
            });
            std::this_thread::sleep_for(10ms);
            break;
        }
    }

    auto now = std::chrono::steady_clock::now();
    REQUIRE(now - start < 20s);

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Reading file without permissions should error") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 1\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        // moved to inside thread, because REQUIRE() isn't thread-safe -.-
        {
            std::remove("NoPermIO.txt"); // ignore error, each OS handles this differently and most of the time it's just because it didn't exist in the first place

            std::ofstream out("NoPermIO.txt");
            out << "This is a test";
            out.close();

            std::error_code ec;
            std::filesystem::permissions("NoPermIO.txt", std::filesystem::perms::none, ec);
            REQUIRE(!ec); // if running tests as root, this will fail
        }

        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("NoPermIO.txt");
        if(!ret) {
            fmt::println("readWholeFile error {}", ret.error());
        } else {
            fmt::println("readWholeFile found an existing file. {}", (*ret).size());
        }
        REQUIRE(!ret);
        REQUIRE(ret.error() == IOError::NO_PERMISSION);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();

    std::remove("NoPermIO.txt"); // ignore error, each OS handles this differently and most of the time it's just because it didn't exist in the first place
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Read whole file Small") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 2a\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        fmt::print("section 3a\n");
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::ofstream out("AsyncFileIO.txt");
        out << "This is a test";
        out.close();
    }

    fmt::print("section 4a\n");
    waitForRunning(dm);
    fmt::print("section 5a\n");

    runForOrQueueEmpty(dm);
    fmt::print("section 6a\n");

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        fmt::print("require\n");
        REQUIRE(ret == "This is a test");
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });
    fmt::print("section 7a\n");

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 2s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Read whole file large") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::println("section 2b");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::println("run function co_await");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("BigFile.txt");
        if(!ret) {
            fmt::println("readWholeFile error {}\n", ret.error());
        } else {
            fmt::println("readWholeFile found an existing file.");
        }
        REQUIRE(ret);
        REQUIRE((*ret).size() == (uint64_t)bigFileFilesize);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Copying non-existent file should error") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 3\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->copyFile("NonExistentFile.txt", "DestinationNull.txt");
        fmt::print("require\n");
        REQUIRE(!ret);
        REQUIRE(ret.error() == IOError::FILE_DOES_NOT_EXIST);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Copying file") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 4\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::ofstream out("AsyncFileIO.txt");
        out << "This is a test";
        out.close();

        std::remove("Destination.txt"); // ignore error, each OS handles this differently and most of the time it's just because it didn't exist in the first place
    }

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        {
            tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->copyFile("AsyncFileIO.txt", "Destination.txt");
            fmt::print("require\n");
            REQUIRE(ret);
        }
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("Destination.txt");
        REQUIRE(ret == "This is a test");
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Copying large file") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 5\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    std::remove("Destination.txt"); // ignore error, each OS handles this differently and most of the time it's just because it didn't exist in the first place

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        {
            tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->copyFile("BigFile.txt", "Destination.txt");
            fmt::print("require\n");
            REQUIRE(ret);
        }
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("Destination.txt");
        REQUIRE(ret);
        REQUIRE((*ret).size() == (uint64_t)bigFileFilesize);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE("AsyncFileIOTests_uring: copying and reading keep the contents in order, whatever order requests complete in, and close the files") {
    bool const reverse = GENERATE(false, true);

    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    // More than one batch of reads
    auto const contents = numberedContents(6 * 1024 * 1024 + 12'345);
    {
        std::ofstream out("Numbered.txt", std::ios::binary | std::ios::trunc);
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        out.close();
        REQUIRE(!out.fail());
    }

    auto queue = std::make_unique<QIMPL>(500, 100'000'000);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};
    IOIMPL *io{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
        auto svc = dm.createServiceManager<IOIMPL, IAsyncFileIO>();
        io = svc.get();
        ioSvcId = svc->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    // Not on the thread of the other queue: a thread can have one DependencyManager
    auto const reversingQueue = std::make_unique<ReversingQueue>(*queue);
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);
    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        if(reverse) {
            io->addDependencyInstance(Ichor::ScopedServiceProxy<IIOUringQueue*>{reversingQueue.get(), ioSvcId}, *io);
        }
        auto const openBefore = openFiles();
        uint32_t wrongCopies{};
        uint32_t wrongReads{};
        for(uint32_t i = 0; i < 10; i++) {
            dropFromPageCache("Numbered.txt");
            tl::expected<void, Ichor::v1::IOError> const copied = co_await async_io_svc->first->copyFile("Numbered.txt", "Copy.txt");
            REQUIRE(copied);
            {
                std::ifstream in("Copy.txt", std::ios::binary);
                std::string const copy{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
                wrongCopies += copy == contents ? 0 : 1;
            }
            dropFromPageCache("Numbered.txt");
            tl::expected<std::string, Ichor::v1::IOError> const read = co_await async_io_svc->first->readWholeFile("Numbered.txt");
            REQUIRE(read);
            wrongReads += *read == contents ? 0 : 1;
        }
        CHECK(reverse == (reversingQueue->reversed > 0));
        CHECK(wrongCopies == 0);
        CHECK(wrongReads == 0);
        CHECK(openFiles() == openBefore);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    t.join();
}

TEST_CASE("AsyncFileIOTests_uring: failing copies and writes say so, and leave the destination alone") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto queue = std::make_unique<QIMPL>(500, 100'000'000);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);
    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        auto &io = *dm.getService<IAsyncFileIO>(ioSvcId)->first;
        auto const openBefore = openFiles();

        // No co_await inside the assertion macros: gcc 12 also runs it in their unevaluated copy of the expression
        tl::expected<void, Ichor::v1::IOError> const written = co_await io.writeFile("Existing.txt", "first");
        REQUIRE(written);
        tl::expected<void, Ichor::v1::IOError> const appended = co_await io.appendFile("Existing.txt", " second");
        REQUIRE(appended);
        tl::expected<void, Ichor::v1::IOError> const missing = co_await io.copyFile("DoesNotExist.txt", "Existing.txt");
        REQUIRE(!missing);
        CHECK(missing.error() == IOError::FILE_DOES_NOT_EXIST);
        tl::expected<std::string, Ichor::v1::IOError> const kept = co_await io.readWholeFile("Existing.txt");
        // Separately, so that a failure shows what it was
        REQUIRE(kept);
        CHECK(*kept == "first second");

        // A device that is always full: opening it works, writing doesn't
        tl::expected<void, Ichor::v1::IOError> const fullWrite = co_await io.writeFile("/dev/full", "contents");
        CHECK(!fullWrite);
        tl::expected<void, Ichor::v1::IOError> const fullAppend = co_await io.appendFile("/dev/full", "contents");
        CHECK(!fullAppend);
        tl::expected<void, Ichor::v1::IOError> const fullCopy = co_await io.copyFile("Existing.txt", "/dev/full");
        CHECK(!fullCopy);

        CHECK(openFiles() == openBefore);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    t.join();
}

TEST_CASE("AsyncFileIOTests_uring: a service that was stopped works again after starting it") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto queue = std::make_unique<QIMPL>(500, 100'000'000);
    auto &dm = queue->getManager();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>();
        auto const ioSvc = dm.createServiceManager<IOIMPL, IAsyncFileIO>();
        IOIMPL &io = *ioSvc.get();
        queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&dm, &io]() -> AsyncGenerator<IchorBehaviour> {
            auto &q = dm.getEventQueue();
            tl::expected<void, WaitError> const started = co_await dm.waitForServiceStarted(io.getServiceId());
            REQUIRE(started);
            tl::expected<void, Ichor::v1::IOError> const written = co_await io.writeFile("Stopped.txt", "contents");
            REQUIRE(written);

            q.pushEvent<StopServiceEvent>(ServiceIdType{0}, io.getServiceId());
            tl::expected<std::string, Ichor::v1::IOError> const whileStopping = co_await io.readWholeFile("Stopped.txt");
            REQUIRE(!whileStopping);
            REQUIRE(whileStopping.error() == IOError::SERVICE_STOPPED);
            tl::expected<void, WaitError> const stopped = co_await dm.waitForServiceStopped(io.getServiceId());
            REQUIRE(stopped);

            q.pushEvent<StartServiceEvent>(ServiceIdType{0}, io.getServiceId());
            tl::expected<void, WaitError> const restarted = co_await dm.waitForServiceStarted(io.getServiceId());
            REQUIRE(restarted);
            tl::expected<std::string, Ichor::v1::IOError> const read = co_await io.readWholeFile("Stopped.txt");
            REQUIRE(read);
            REQUIRE(*read == "contents");
            q.pushEvent<QuitEvent>(ServiceIdType{0});
            co_return {};
        });
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Removing non-existing file should error") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 6\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->removeFile("MissingFile.txt");
        REQUIRE(!ret);
        REQUIRE(ret.error() == IOError::FILE_DOES_NOT_EXIST);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Removing file") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 7\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::ofstream out("AsyncFileIO.txt");
        out << "This is a test";
        out.close();
    }

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        {
            tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->removeFile("AsyncFileIO.txt");
            fmt::print("require\n");
            REQUIRE(ret);
        }
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(!ret);
        REQUIRE(ret.error() == IOError::FILE_DOES_NOT_EXIST);
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Writing file") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 8\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::remove("AsyncFileIO.txt"); // ignore error, each OS handles this differently and most of the time it's just because it didn't exist in the first place
    }

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        {
            tl::expected<void, Ichor::v1::IOError> ret = co_await async_io_svc->first->writeFile("AsyncFileIO.txt", "This is a test");
            fmt::print("require\n");
            REQUIRE(ret);
        }
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(ret);
        REQUIRE(ret == "This is a test");
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: Writing file - overwrite") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 9\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::ofstream out("AsyncFileIO.txt");
        out << "This is a test";
        out.close();
    }

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(ret);
        {
            tl::expected<void, Ichor::v1::IOError> ret2 = co_await async_io_svc->first->writeFile("AsyncFileIO.txt", "Overwrite");
            fmt::print("require\n");
            REQUIRE(ret2);
        }
        ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(ret);
        REQUIRE(ret == "Overwrite");
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}

TEST_CASE_METHOD(AsyncFileIOExpensiveSetup, "AsyncFileIOTests_uring: appending file") {
    auto version = Ichor::v1::kernelVersion();

    REQUIRE(version);
    if(version < v1::Version{.major=5, .minor=18, .patch=0}) {
        SKIP("Kernel version too old to run test.");
        return;
    }

    auto gen_i = GENERATE(1, 2);

    if(gen_i == 2) {
        emulateKernelVersion = v1::Version{.major=5, .minor=18, .patch=0};
        fmt::println("emulating kernel version {}", *emulateKernelVersion);
    } else {
        fmt::println("kernel version {}", *version);
    }

    fmt::print("section 10\n");
    auto queue = std::make_unique<QIMPL>(500, 100'000'000, emulateKernelVersion);
    auto &dm = queue->getManager();
    ServiceIdType ioSvcId{};

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        REQUIRE(queue->createEventLoop());
        dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>();
        dm.createServiceManager<LoggerFactory<CoutLogger>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE)}});
        ioSvcId = dm.createServiceManager<IOIMPL, IAsyncFileIO>()->getServiceId();
        queue->start(CaptureSigInt);
    });
    Ichor::v1::Detail::_local_dm = nullptr;

    {
        std::ofstream out("AsyncFileIO.txt");
        out << "This is a test";
        out.close();
    }

    waitForRunning(dm);

    runForOrQueueEmpty(dm);

    queue->pushEvent<RunFunctionEventAsync>(ServiceIdType{0}, [&]() -> AsyncGenerator<IchorBehaviour> {
        fmt::print("run function co_await\n");
        auto async_io_svc = dm.getService<IAsyncFileIO>(ioSvcId);
        tl::expected<std::string, Ichor::v1::IOError> ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(ret);
        {
            tl::expected<void, Ichor::v1::IOError> ret2 = co_await async_io_svc->first->appendFile("AsyncFileIO.txt", "Overwrite");
            fmt::print("require\n");
            REQUIRE(ret2);
        }
        ret = co_await async_io_svc->first->readWholeFile("AsyncFileIO.txt");
        REQUIRE(ret);
        REQUIRE(ret == "This is a testOverwrite");
        queue->pushEvent<QuitEvent>(ServiceIdType{0});
        co_return {};
    });

    auto start = std::chrono::steady_clock::now();
    while(queue->is_running()) {
        std::this_thread::sleep_for(10ms);
        auto now = std::chrono::steady_clock::now();
        REQUIRE(now - start < 20s);
    }

    t.join();
}
