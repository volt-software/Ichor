#include "Common.h"
#include <ichor/event_queues/PriorityQueue.h>
#include <ichor/services/logging/CoutLogger.h>
#include <ichor/ScopedServiceProxy.h>
#include <iostream>
#include <streambuf>
#include <string>
#ifdef ICHOR_USE_SPDLOG
#include <mutex>
#include <ichor/services/logging/SpdlogLogger.h>
#include <ichor/services/logging/SpdlogSharedService.h>
#include <ichor/services/logging/SpdlogSeparateFrameworkLogger.h>
#include <ichor/services/logging/SpdlogSharedFrameworkLogger.h>
#include <spdlog/sinks/base_sink.h>
#endif

// A logger's error() flushes what it logged: the emergency logs call it right before terminating, which doesn't flush anything

namespace {
    struct CountingStreambuf final : std::streambuf {
        std::string written;
        uint64_t syncs{};

    protected:
        int_type overflow(int_type c) final {
            if(!traits_type::eq_int_type(c, traits_type::eof())) {
                written.push_back(traits_type::to_char_type(c));
            }
            return traits_type::not_eof(c);
        }

        std::streamsize xsputn(char const *s, std::streamsize n) final {
            written.append(s, static_cast<size_t>(n));
            return n;
        }

        int sync() final {
            syncs++;
            return 0;
        }
    };

    /// Catch2 can write to std::cout as well: no assertions while it is redirected
    struct CoutRedirect final {
        explicit CoutRedirect(std::streambuf *buf) : _previous(std::cout.rdbuf(buf)) {
        }
        ~CoutRedirect() {
            std::cout.rdbuf(_previous);
        }
        CoutRedirect(CoutRedirect const &) = delete;
        CoutRedirect &operator=(CoutRedirect const &) = delete;

    private:
        std::streambuf *_previous;
    };

    struct CoutSyncs {
        uint64_t afterWarn{};
        uint64_t afterError{};
        std::string written;
    };

    template <typename LoggerT>
    CoutSyncs coutSyncsOf(LoggerT *logger) {
        CountingStreambuf buf{};
        CoutSyncs syncs{};
        {
            CoutRedirect redirect{&buf};
            ICHOR_LOG_WARN(logger, "warning {}", 1);
            syncs.afterWarn = buf.syncs;
            ICHOR_LOG_ERROR(logger, "error {}", 2);
            syncs.afterError = buf.syncs;
        }
        syncs.written = std::move(buf.written);
        return syncs;
    }
}

TEST_CASE("Loggers: CoutFrameworkLogger flushes std::cout in error()") {
    CoutFrameworkLogger logger{Properties{}};
    IFrameworkLogger *frameworkLogger = &logger;

    auto const syncs = coutSyncsOf(frameworkLogger);

    REQUIRE(syncs.afterWarn == 0);
    REQUIRE(syncs.afterError == 1);
    REQUIRE(syncs.written.find("error 2\n") != std::string::npos);
}

TEST_CASE("Loggers: CoutLogger flushes std::cout in error()") {
    CoutLogger logger{Properties{}};
    ILogger *iLogger = &logger;

    auto const syncs = coutSyncsOf(iLogger);

    REQUIRE(syncs.afterWarn == 0);
    REQUIRE(syncs.afterError == 1);
    REQUIRE(syncs.written.find("error 2\n") != std::string::npos);
}

#ifdef ICHOR_USE_SPDLOG
namespace {
    struct CountingSink final : spdlog::sinks::base_sink<std::mutex> {
        uint64_t errors{};
        uint64_t flushes{};

    protected:
        void sink_it_(spdlog::details::log_msg const &msg) final {
            if(msg.level == spdlog::level::err) {
                errors++;
            }
        }

        void flush_() final {
            flushes++;
        }
    };

    std::shared_ptr<CountingSink> spdlogSharedServiceSink{};

    struct CountingSpdlogSharedService final : public ISpdlogSharedService, public AdvancedService<CountingSpdlogSharedService> {
        CountingSpdlogSharedService() = default;
        ~CountingSpdlogSharedService() final = default;

        [[nodiscard]] std::vector<std::shared_ptr<spdlog::sinks::sink>> const& getSinks() const noexcept final {
            return _sinks;
        }

    private:
        std::vector<std::shared_ptr<spdlog::sinks::sink>> _sinks{spdlogSharedServiceSink};
    };

    struct LogsAnErrorService final : public AdvancedService<LogsAnErrorService> {
        LogsAnErrorService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
            reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
        }
        ~LogsAnErrorService() final = default;

    private:
        Task<tl::expected<void, Ichor::StartError>> start() final {
            ICHOR_LOG_ERROR(_logger, "error {}", 1);
            GetThreadLocalEventQueue().pushEvent<QuitEvent>(getServiceId());
            co_return {};
        }

        void addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService&) {
            _logger = std::move(logger);
        }

        void removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService&) {
            _logger = nullptr;
        }

        friend DependencyRegister;

        Ichor::ScopedServiceProxy<ILogger*> _logger{};
    };

    Properties separateLoggerProperties(std::shared_ptr<CountingSink> const &sink) {
        // A logger of the user's, which isn't set to flush on errors
        auto spdlogLogger = make_reference_counted<spdlog::logger>("counting", sink);
        Properties props{};
        props.emplace("SpdlogLog", Ichor::v1::make_unformattable_any<ReferenceCountedPointer<spdlog::logger>>(std::move(spdlogLogger)));
        return props;
    }
}

TEST_CASE("Loggers: SpdlogSeparateFrameworkLogger") {
    auto sink = std::make_shared<CountingSink>();

    SECTION("uses the given LogLevel") {
        auto props = separateLoggerProperties(sink);
        props.emplace("LogLevel", Ichor::v1::make_any<LogLevel>(LogLevel::LOG_TRACE));
        SpdlogSeparateFrameworkLogger logger{std::move(props)};

        REQUIRE(logger.getLogLevel() == LogLevel::LOG_TRACE);
    }

    SECTION("keeps its LogLevel without one given") {
        SpdlogSeparateFrameworkLogger logger{separateLoggerProperties(sink)};

        REQUIRE(logger.getLogLevel() == LogLevel::LOG_WARN);
    }

    SECTION("flushes in error()") {
        SpdlogSeparateFrameworkLogger logger{separateLoggerProperties(sink)};
        IFrameworkLogger *frameworkLogger = &logger;

        ICHOR_LOG_WARN(frameworkLogger, "warning {}", 1);
        REQUIRE(sink->flushes == 0);
        ICHOR_LOG_ERROR(frameworkLogger, "error {}", 2);
        REQUIRE(sink->errors == 1);
        REQUIRE(sink->flushes == 1);
    }
}

TEST_CASE("Loggers: SpdlogSharedFrameworkLogger flushes in error()") {
    SpdlogSharedFrameworkLogger logger{Properties{}};
    IFrameworkLogger *frameworkLogger = &logger;
    // It logs to spdlog's default logger, which it set up in its constructor
    auto const previousDefault = spdlog::default_logger();
    auto sink = std::make_shared<CountingSink>();
    spdlog::set_default_logger(std::make_shared<spdlog::logger>("counting", sink));

    ICHOR_LOG_ERROR(frameworkLogger, "error {}", 1);
    auto const errors = sink->errors;
    auto const flushes = sink->flushes;
    spdlog::set_default_logger(previousDefault);

    REQUIRE(errors == 1);
    REQUIRE(flushes == 1);
}

TEST_CASE("Loggers: SpdlogLogger flushes in error()") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    spdlogSharedServiceSink = std::make_shared<CountingSink>();

    std::thread t([&]() {
        Ichor::v1::Detail::_local_dm = &dm;
        dm.createServiceManager<CountingSpdlogSharedService, ISpdlogSharedService>();
        dm.createServiceManager<SpdlogLogger, ILogger>();
        dm.createServiceManager<LogsAnErrorService>();
        queue->start(CaptureSigInt);
    });

    t.join();

    REQUIRE(spdlogSharedServiceSink->errors == 1);
    REQUIRE(spdlogSharedServiceSink->flushes == 1);
    spdlogSharedServiceSink.reset();
}
#endif
