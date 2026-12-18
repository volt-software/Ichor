#include <ichor/services/logging/CoutLogger.h>
#include <ichor/stl/StringUtils.h>
#include <fmt/format.h>
#include <iostream>
static constexpr size_t INLINE_BUFFER_SIZE = 1024;

Ichor::v1::CoutLogger::CoutLogger(Properties props) : AdvancedService(std::move(props)) {
    auto logLevelProp = getProperties().find("LogLevel");
    if(logLevelProp != end(getProperties())) {
        setLogLevel(Ichor::v1::any_cast<LogLevel>(logLevelProp->second));
    }
}

void Ichor::v1::CoutLogger::trace(const char * ICHOR_RESTRICT filename_in, int line_in, const char * ICHOR_RESTRICT funcname_in,
                                         std::string_view format_str, fmt::format_args args) ICHOR_RESTRICT_THIS {
    ICHOR_CONTRACT_ASSERT(_level <= LogLevel::LOG_TRACE);

    fmt::basic_memory_buffer<char, INLINE_BUFFER_SIZE> buf{};
#ifndef ICHOR_REMOVE_SOURCE_NAMES_FROM_LOGGING
    if(filename_in != nullptr) {
        const char *base = Ichor::v1::basename(filename_in);
        fmt::vformat_to(std::back_inserter(buf), "[{}:{}] ", fmt::make_format_args(base, line_in));
    }
#endif
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    std::cout.write(buf.data(), static_cast<ptrdiff_t>(buf.size())) << "\n";
}

void Ichor::v1::CoutLogger::debug(const char * ICHOR_RESTRICT filename_in, int line_in, const char * ICHOR_RESTRICT funcname_in,
                                         std::string_view format_str, fmt::format_args args) ICHOR_RESTRICT_THIS {
    ICHOR_CONTRACT_ASSERT(_level <= LogLevel::LOG_DEBUG);

    fmt::basic_memory_buffer<char, INLINE_BUFFER_SIZE> buf{};
#ifndef ICHOR_REMOVE_SOURCE_NAMES_FROM_LOGGING
    if(filename_in != nullptr) {
        const char *base = Ichor::v1::basename(filename_in);
        fmt::vformat_to(std::back_inserter(buf), "[{}:{}] ", fmt::make_format_args(base, line_in));
    }
#endif
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    std::cout.write(buf.data(), static_cast<ptrdiff_t>(buf.size())) << "\n";
}

void Ichor::v1::CoutLogger::info(const char * ICHOR_RESTRICT filename_in, int line_in, const char * ICHOR_RESTRICT funcname_in,
                                        std::string_view format_str, fmt::format_args args) ICHOR_RESTRICT_THIS {
    ICHOR_CONTRACT_ASSERT(_level <= LogLevel::LOG_INFO);

    fmt::basic_memory_buffer<char, INLINE_BUFFER_SIZE> buf{};
#ifndef ICHOR_REMOVE_SOURCE_NAMES_FROM_LOGGING
    if(filename_in != nullptr) {
        const char *base = Ichor::v1::basename(filename_in);
        fmt::vformat_to(std::back_inserter(buf), "[{}:{}] ", fmt::make_format_args(base, line_in));
    }
#endif
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    std::cout.write(buf.data(), static_cast<ptrdiff_t>(buf.size())) << "\n";
}

void Ichor::v1::CoutLogger::warn(const char * ICHOR_RESTRICT filename_in, int line_in, const char * ICHOR_RESTRICT funcname_in,
                                        std::string_view format_str, fmt::format_args args) ICHOR_RESTRICT_THIS {
    ICHOR_CONTRACT_ASSERT(_level <= LogLevel::LOG_WARN);

    fmt::basic_memory_buffer<char, INLINE_BUFFER_SIZE> buf{};
#ifndef ICHOR_REMOVE_SOURCE_NAMES_FROM_LOGGING
    if(filename_in != nullptr) {
        const char *base = Ichor::v1::basename(filename_in);
        fmt::vformat_to(std::back_inserter(buf), "[{}:{}] ", fmt::make_format_args(base, line_in));
    }
#endif
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    std::cout.write(buf.data(), static_cast<ptrdiff_t>(buf.size())) << "\n";
}

void Ichor::v1::CoutLogger::error(const char * ICHOR_RESTRICT filename_in, int line_in, const char * ICHOR_RESTRICT funcname_in,
                                         std::string_view format_str, fmt::format_args args) ICHOR_RESTRICT_THIS {
    ICHOR_CONTRACT_ASSERT(_level <= LogLevel::LOG_ERROR);

    fmt::basic_memory_buffer<char, INLINE_BUFFER_SIZE> buf{};
#ifndef ICHOR_REMOVE_SOURCE_NAMES_FROM_LOGGING
    if(filename_in != nullptr) {
        const char *base = Ichor::v1::basename(filename_in);
        fmt::vformat_to(std::back_inserter(buf), "[{}:{}] ", fmt::make_format_args(base, line_in));
    }
#endif
    fmt::vformat_to(std::back_inserter(buf), format_str, args);
    std::cout.write(buf.data(), static_cast<ptrdiff_t>(buf.size())) << "\n" << std::flush;
}

void Ichor::v1::CoutLogger::setLogLevel(LogLevel level) noexcept {
    _level = level;
}

void Ichor::v1::CoutLogger::onPropertiesChanged(Properties const &changed) {
    setLogLevel(getPropertyOr<LogLevel>(changed, "LogLevel", getLogLevel()));
}

Ichor::LogLevel Ichor::v1::CoutLogger::getLogLevel() const noexcept {
    return _level;
}
