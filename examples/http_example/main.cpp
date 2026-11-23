#include "UsingHttpService.h"
#include "../common/TestMsgGlazeSerializer.h"
#include "../common/lyra.hpp"
#include <ichor/services/clock/ChronoClock.h>
#include <ichor/services/logging/NullLogger.h>
#include <ichor/services/logging/LoggerFactory.h>
#include <ichor/services/network/ClientFactory.h>
#include <ichor/ichor-mimalloc.h>

// Some compile time logic to instantiate a regular cout logger or to use the spdlog logger, if Ichor has been compiled with it.
#ifdef ICHOR_USE_SPDLOG
#include <ichor/services/logging/SpdlogSharedFrameworkLogger.h>
#include <ichor/services/logging/SpdlogLogger.h>
#define FRAMEWORK_LOGGER_TYPE SpdlogSharedFrameworkLogger
#define LOGGER_TYPE SpdlogLogger
#else
#include <ichor/services/logging/CoutFrameworkLogger.h>
#include <ichor/services/logging/CoutLogger.h>
#define FRAMEWORK_LOGGER_TYPE CoutFrameworkLogger
#define LOGGER_TYPE CoutLogger
#endif

#if defined(URING_EXAMPLE)
#include <ichor/event_queues/IOUringQueue.h>
#include <ichor/services/network/http/HttpHostService.h>
#include <ichor/services/network/http/HttpConnectionService.h>
#include <ichor/services/network/tcp/IOUringTcpHostService.h>
#include <ichor/services/network/tcp/IOUringTcpConnectionService.h>

#define QIMPL IOUringQueue
#define HOSTIMPL IOUringTcpHostService
#define CONNIMPL IOUringTcpConnectionService
#define HTTPHOSTIMPL HttpHostService
#define HTTPCONNIMPL HttpConnectionService
#else
#include <ichor/services/network/boost/HttpHostService.h>
#include <ichor/services/network/boost/HttpConnectionService.h>
#include <ichor/event_queues/BoostAsioQueue.h>

#define QIMPL BoostAsioQueue
#define HTTPHOSTIMPL Boost::v1::HttpHostService
#define HTTPCONNIMPL Boost::v1::HttpConnectionService
#endif

#include <chrono>
#include <iostream>

using namespace std::string_literals;
using namespace Ichor;

int main(int argc, char *argv[]) {
#if ICHOR_EXCEPTIONS_ENABLED
    try {
#endif
        std::locale::global(std::locale("en_US.UTF-8"));
#if ICHOR_EXCEPTIONS_ENABLED
    } catch(std::runtime_error const &e) {
        fmt::println("Couldn't set locale to en_US.UTF-8: {}", e.what());
    }
#endif

    uint64_t verbosity{};
    bool silent{};
    bool showHelp{};
    std::string address{"127.0.0.1"};

    auto cli = lyra::help(showHelp)
               | lyra::opt(address, "address")["-a"]["--address"]("Address to bind to, e.g. 127.0.0.1")
               | lyra::opt([&verbosity](bool) { verbosity++; })["-v"]["--verbose"]("Increase logging for each -v").cardinality(0, 4)
               | lyra::opt(silent)["-s"]["--silent"]("No output");

    auto result = cli.parse( { argc, argv } );
    if (!result) {
        fmt::print("Error in command line: {}\n", result.message());
        return 1;
    }

    if (showHelp) {
        std::cout << cli << "\n";
        return 0;
    }

    Ichor::LogLevel level{Ichor::LogLevel::LOG_ERROR};
    if(verbosity == 1) {
        level = Ichor::LogLevel::LOG_WARN;
    } else if(verbosity == 2) {
        level = Ichor::LogLevel::LOG_INFO;
    } else if(verbosity == 3) {
        level = Ichor::LogLevel::LOG_DEBUG;
    } else if(verbosity >= 4) {
        level = Ichor::LogLevel::LOG_TRACE;
    }

    auto start = std::chrono::steady_clock::now();
    auto queue = std::make_unique<QIMPL>(500);
    auto &dm = queue->getManager();
#ifdef URING_EXAMPLE
    if(!queue->createEventLoop()) {
        fmt::println("Couldn't create io_uring event loop");
        return -1;
    }
#endif
    dm.createServiceManager<ChronoClock, IClock>();
#ifdef ICHOR_USE_SPDLOG
    dm.createServiceManager<SpdlogSharedService, ISpdlogSharedService>();
#endif

    dm.createServiceManager<FRAMEWORK_LOGGER_TYPE, IFrameworkLogger>(Properties{{"LogLevel", Ichor::v1::make_any<LogLevel>(level)}});

    if(silent) {
        dm.createServiceManager<LoggerFactory<NullLogger>, ILoggerFactory>();
    } else {
        dm.createServiceManager<LoggerFactory<LOGGER_TYPE>, ILoggerFactory>(Properties{{"DefaultLogLevel", Ichor::v1::make_any<LogLevel>(level)}});
    }
    // Create the JSON serializer for the TestMsg class
    dm.createServiceManager<TestMsgGlazeSerializer, ISerializer<TestMsg>>();
#ifdef URING_EXAMPLE
    dm.createServiceManager<HOSTIMPL, IHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>(address)}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(8001))}});
    dm.createServiceManager<ClientFactory<CONNIMPL<IClientConnectionService>, IClientConnectionService>, IClientFactory<IClientConnectionService>>();
#endif
    // Create the HTTP server binding to the given address
    dm.createServiceManager<HTTPHOSTIMPL, IHttpHostService>(Properties{{"Address", Ichor::v1::make_any<std::string>(address)}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(8001))}});
    // Setup a factory which creates HTTP clients for every class requesting an IHttpConnectionService
    dm.createServiceManager<ClientFactory<HTTPCONNIMPL, IHttpConnectionService>, IClientFactory<IHttpConnectionService>>();
    // Create the class that we defined in this example, to setup a /test endpoint in the server, to request (and therefore create) an HTTP client and send a message to the /test endpoint using the serializer for TestMsg
    dm.createServiceManager<UsingHttpService>(Properties{{"Address", Ichor::v1::make_any<std::string>(address)}, {"Port", Ichor::v1::make_any<uint16_t>(static_cast<uint16_t>(8001))}});
    queue->start(CaptureSigInt);
    auto end = std::chrono::steady_clock::now();
    fmt::print("{} ran for {:L} µs\n", argv[0], std::chrono::duration_cast<std::chrono::microseconds>(end-start).count());

    return 0;
}
