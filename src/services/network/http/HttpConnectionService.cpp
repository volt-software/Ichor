#include <ichor/Assert.h>
#include <ichor/services/network/http/HttpConnectionService.h>
#include <ichor/stl/StringUtils.h>
#include <ichor/ScopedServiceProxy.h>

namespace {
    enum class ChunkParseStatus {
        NONE,
        LENGTH,
        CONTENT,
        DONE
    };
}

template <>
struct fmt::formatter<ChunkParseStatus> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.end();
    }

    template <typename FormatContext>
    auto format(const ChunkParseStatus& state, FormatContext& ctx) const {
        switch(state)
        {
            case ChunkParseStatus::NONE:
                return fmt::format_to(ctx.out(), "NONE");
            case ChunkParseStatus::LENGTH:
                return fmt::format_to(ctx.out(), "LENGTH");
            case ChunkParseStatus::CONTENT:
                return fmt::format_to(ctx.out(), "CONTENT");
            case ChunkParseStatus::DONE:
                return fmt::format_to(ctx.out(), "DONE");
        }
        return fmt::format_to(ctx.out(), "error, please file a bug in Ichor");
    }
};

Ichor::v1::HttpConnectionService::HttpConnectionService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    reg.registerDependency<ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<IEventQueue>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<IClientConnectionService>(this, DependencyFlags::REQUIRED, getProperties());
}

Ichor::Task<tl::expected<Ichor::v1::HttpResponse, Ichor::v1::HttpError>> Ichor::v1::HttpConnectionService::sendAsync(HttpMethod method, std::string_view route, unordered_map<std::string, std::string> &&headers, std::vector<uint8_t> &&msg) {
    if(_connection == nullptr || _connectionLost) {
        ICHOR_LOG_TRACE(_logger, "no connection");
        co_return tl::unexpected(HttpError::NO_CONNECTION);
    }
    if(method == HttpMethod::get && !msg.empty()) {
        co_return tl::unexpected(HttpError::GET_REQUESTS_CANNOT_HAVE_BODY);
    }

    std::vector<uint8_t> resp;
    resp.reserve(8192);
    auto methodText = ICHOR_REVERSE_METHOD_MATCHING.find(method);
    if (methodText == ICHOR_REVERSE_METHOD_MATCHING.end()) {
        co_return tl::unexpected(HttpError::WRONG_METHOD);
    }
    fmt::format_to(FmtU8Inserter(resp), "{} {} HTTP/1.1\r\n", methodText->second, route);
    for (auto const &[k, v] : headers) {
        if(k.empty() || k.front() == ' ' || k.back() == ' ') {
        co_return tl::unexpected(HttpError::UNABLE_TO_PARSE_HEADER);
        }
        if(v.empty() || v.front() == ' ' || v.back() == ' ') {
        co_return tl::unexpected(HttpError::UNABLE_TO_PARSE_HEADER);
        }
        fmt::format_to(FmtU8Inserter(resp), "{}: {}\r\n", k, v);
    }
    if (headers.find("Host") == headers.end() && _address != nullptr) {
        fmt::format_to(FmtU8Inserter(resp), "Host: {}\r\n", *_address);
    }
    if(!msg.empty()) {
        fmt::format_to(FmtU8Inserter(resp), "Content-Length: {}\r\n", msg.size());
    }
    fmt::format_to(FmtU8Inserter(resp), "\r\n");
    if(!msg.empty()) {
        resp.insert(resp.end(), msg.begin(), msg.end());
    }
    // ICHOR_LOG_TRACE(_logger, "HttpConnection {} sending\n{}\n===", getServiceId(), std::string_view{reinterpret_cast<const char *>(resp.data()), resp.size()});
    auto success = co_await _connection->sendAsync(std::move(resp));

    // It can also be lost while sending
    if(!success || _connection == nullptr || _connectionLost) {
        co_return tl::unexpected(HttpError::IO_ERROR);
    }

    auto &pending = _events.emplace_back();
    pending.method = method;

    auto &parseResp = co_await pending.evt;

    if(!parseResp) {
        ICHOR_LOG_TRACE(_logger, "HttpConnection {} Failed to parse response: {}", getServiceId(), parseResp.error());
        co_return tl::unexpected(HttpError::UNABLE_TO_PARSE_RESPONSE);
    }

    co_return *parseResp;
}

Ichor::Task<void> Ichor::v1::HttpConnectionService::close() {
    co_return;
}

Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::HttpConnectionService::start() {
    auto addrIt = getProperties().find("Address");
    auto portIt = getProperties().find("Port");

    if(addrIt == getProperties().end()) {
        ICHOR_LOG_ERROR(_logger, "Missing address");
        co_return tl::unexpected(StartError::FAILED);
    }
    if(portIt == getProperties().end()) {
        ICHOR_LOG_ERROR(_logger, "Missing port");
        co_return tl::unexpected(StartError::FAILED);
    }

    _address = &Ichor::v1::any_cast<std::string const &>(addrIt->second);

    if(auto propIt = getProperties().find("Priority"); propIt != getProperties().end()) {
        _priority = Ichor::v1::any_cast<uint64_t>(propIt->second);
    }
    if(auto propIt = getProperties().find("Debug"); propIt != getProperties().end()) {
        _debug = Ichor::v1::any_cast<bool>(propIt->second);
    }
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} started", getServiceId());

    co_return {};
}

Ichor::Task<void> Ichor::v1::HttpConnectionService::stop() {
    // Only when the requester didn't have to finish first, see IClientFactory::connect()
    failPendingRequests();
    _address = nullptr;
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} stopped", getServiceId());

    co_return;
}

void Ichor::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<ILogger*> logger, IService &) {
    _logger = std::move(logger);
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} got logger", getServiceId());
}

void Ichor::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<ILogger*>, IService &) {
    _logger = nullptr;
}

void Ichor::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<IEventQueue*> q, IService &) {
    _queue = std::move(q);
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} got queue", getServiceId());
}

void Ichor::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<IEventQueue*>, IService &) {
    _queue = nullptr;
}

void Ichor::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<IClientConnectionService*> client, IService &s) {
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} got connection {}", getServiceId(), s.getServiceId());
    if(!client->isClient()) {
        ICHOR_LOG_TRACE(_logger, "connection {} is not a client connection", s.getServiceId());
        return;
    }

    _connection = std::move(client);
    _connectionLost = false;
    _buffer.clear();
    _connection->setReceiveHandler([this](std::span<uint8_t const> buffer) {
        std::string_view msg{reinterpret_cast<char const*>(buffer.data()), buffer.size()};
        _buffer.append(msg.data(), msg.size());
        if(_buffer.size() > 1024ULL*1024*512) {
            ICHOR_LOG_TRACE(_logger, "HttpConnection {} buffer size {} too big", getServiceId(), _buffer.size());
            _buffer.clear();
            tl::expected<HttpResponse, HttpParseError> err = tl::unexpected(HttpParseError::BUFFEROVERFLOW);
            for(auto &pending : _events) {
                pending.evt.set(err);
            }
            return;
        }
        msg = _buffer;
        ICHOR_LOG_TRACE(_logger, "HttpConnection {} receive buffer {}", getServiceId(), msg);

        if(_events.empty()) {
            ICHOR_LOG_ERROR(_logger, "No events to set?");
        }

        auto pos = msg.find("\r\n\r\n");
        ICHOR_LOG_TRACE(_logger, "HttpConnection {} pos {} total {}", getServiceId(), pos, msg.size());

        while(pos != std::string_view::npos) {
            pos += 4;
            auto resp = parseResponse(msg, pos, !_events.empty() && _events.front().method == HttpMethod::head);

            if(!resp) {
                if(resp.error() == HttpParseError::INCOMPLETEREQUEST) {
                    ICHOR_LOG_TRACE(_logger, "HttpConnection {} incomplete buffer {} pos {}", getServiceId(), msg, pos);
                    break;
                }

                if(resp.error() == HttpParseError::CHUNKED) {
                    pos = msg.find("\r\n\r\n", pos);
                    continue;
                }

                while(!_events.empty()) {
                    {
                        auto &front = _events.front();
                        front.evt.set(resp);
                    }
                    _events.pop_front();
                }
                break;
            }

            if(!_events.empty()) {
                {
                    auto &front = _events.front();
                    front.evt.set(resp);
                }
                _events.pop_front();
            }

            if constexpr (DO_INTERNAL_DEBUG || DO_HARDENING) {
                if(pos > msg.length()) [[unlikely]] {
                    ICHOR_EMERGENCY_LOG2(_logger, "Position {} outside possible string length {}, Ichor bug.", pos, msg.length());
                    std::terminate();
                }
            }

            msg = msg.substr(pos);
            pos = msg.find("\r\n\r\n");
            ICHOR_LOG_TRACE(_logger, "HttpConnection {} new buffer {} pos {}", getServiceId(), msg, pos);
        }

        if(!msg.empty()) {
            _buffer = msg;
        } else {
            _buffer.clear();
        }
    });
    // Those requesting this service otherwise wait for a response before they let go of it, and this service of the connection
    _connection->setCloseHandler([this]() {
        ICHOR_LOG_TRACE(_logger, "HttpConnection {} lost its connection", getServiceId());
        _connectionLost = true;
        failPendingRequests();
    });
}

void Ichor::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<IClientConnectionService*> client, IService &) {
    if(client != _connection) {
        return;
    }

    _connection = nullptr;
    failPendingRequests();
}

void Ichor::v1::HttpConnectionService::failPendingRequests() {
    while(!_events.empty()) {
        _events.front().evt.set(tl::unexpected(HttpParseError::QUITTING));
        _events.pop_front();
    }
}

void Ichor::v1::HttpConnectionService::setPriority(uint64_t priority) {
    _priority = priority;
}

uint64_t Ichor::v1::HttpConnectionService::getPriority() {
    return _priority;
}

tl::expected<Ichor::v1::HttpResponse, Ichor::v1::HttpParseError> Ichor::v1::HttpConnectionService::parseResponse(std::string_view complete, size_t& len, bool headRequest) const {
    HttpResponse resp{};
    uint64_t lineNo{};
    uint64_t crlfCounter{};
    uint64_t protocolLength{};
    uint64_t contentLength{};
    uint64_t chunkLength{};
    ChunkParseStatus chunkedStatus{};
    std::string_view partial = complete.substr(0, len);
    bool badRequest{};
    bool contentLengthHeader{};
    bool contentLengthSet{};
    bool transferEncodingHeader{};
    bool transferEncodingSet{};
    bool chunkedTransfer{};
    ICHOR_LOG_TRACE(_logger, "HttpConnection {} parseResponse len {} complete \"{}\" partial \"{}\"", getServiceId(), len, complete, partial);

    split(partial, "\r\n", false, [&](std::string_view line) {
        if(badRequest) {
            return;
        }

        if(lineNo == 0) {
            uint64_t wordNo{};
            bool matchedStatus{};
            split(line, " ", false, [&](std::string_view word) {
                if(badRequest) {
                    return;
                }

                if(wordNo == 0) {
                    if(word != ICHOR_HTTP_VERSION_MATCH) {
                        ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest version mismatch {} != {}", getServiceId(), word, ICHOR_HTTP_VERSION_MATCH);
                        badRequest = true;
                    }
                } else if(wordNo == 1) {
                    if(word.empty() || !std::ranges::all_of(word, ::isdigit)) {
                        ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest version !all_of digits {}", getServiceId(), word);
                        badRequest = true;
                    } else {
                        auto status = FastAtoiu(word);
                        if(status < 100 || status > 599) {
                            ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest HTTP status out of range {}", getServiceId(), status);
                            badRequest = true;
                        } else {
                            resp.status = static_cast<HttpStatus>(status);
                            matchedStatus = true;
                        }
                    }
                }
                wordNo++;
            });

            if(!matchedStatus) {
                ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest did not match status", getServiceId());
                badRequest = true;
            }
            crlfCounter++;
        } else if(!line.empty()) {
            uint64_t wordNo{};
            bool matchedValue{};
            std::string_view key;


            if(chunkedStatus == ChunkParseStatus::NONE || chunkedStatus == ChunkParseStatus::DONE) {
                split(line, ": ", false, [&](std::string_view word) {
                    if(badRequest) {
                        return;
                    }

                    if(wordNo == 0) {
                        key = word;
                        if(key == "Content-Length") {
                            if(contentLengthSet) {
                                ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest Content-Length already set", getServiceId());
                                badRequest = true;
                            }
                            contentLengthHeader = true;
                        } else if(key == "Transfer-Encoding") {
                            transferEncodingHeader = true;
                        }
                    } else if(wordNo == 1) {
                        addHttpField(resp.headers, key, word);
                        matchedValue = true;
                        if(contentLengthHeader) {
                            if(!IsOnlyDigits(word)) {
                                ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest Content-Length not digits {}", getServiceId(), word);
                                badRequest = true;
                            } else {
                                contentLength = FastAtoiu(word);
                                contentLengthSet = true;
                            }
                            contentLengthHeader = false;
                        } else if(transferEncodingHeader) {
                            if(word.find("chunked") != std::string_view::npos) {
                                chunkedTransfer = true;
                            }
                            transferEncodingHeader = false;
                            transferEncodingSet = true;
                        }

                        if(contentLengthSet && transferEncodingSet) {
                            ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest Content-Length and Transfer-Encoding cannot both be present.", getServiceId());
                            badRequest = true;
                        }
                    } else {
                        ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest header split error {}", getServiceId(), line);
                        badRequest = true;
                    }

                    wordNo++;
                });

                if(!matchedValue) {
                    ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest header did not match value {}", getServiceId(), line);
                    badRequest = true;
                }
            } else if(chunkedStatus == ChunkParseStatus::LENGTH) {
                auto length = SafeHexToUint(line);
                if(!length) {
                    ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest chunk length invalid {}", getServiceId(), line);
                    badRequest = true;
                } else {
                    chunkLength = *length;
                    ICHOR_LOG_TRACE(_logger, "HttpConnection {} chunk length {}", getServiceId(), chunkLength);
                    chunkedStatus = ChunkParseStatus::CONTENT;
                    if(chunkLength == 0) {
                        chunkedStatus = ChunkParseStatus::DONE;
                        resp.body.emplace_back(0);
                    } else {
                        chunkLength += 2;
                        // The chunk has to fit in what was received, don't let a bogus chunk length reserve a huge buffer (or get truncated on 32-bit)
                        if(chunkLength <= complete.size()) {
                            resp.body.reserve(resp.body.size() + static_cast<size_t>(chunkLength));
                        }
                    }
                }
            } else if(chunkedStatus == ChunkParseStatus::CONTENT) {
                ICHOR_LOG_TRACE(_logger, "HttpConnection {} chunk content {}", getServiceId(), line);
                resp.body.insert(resp.body.end(), line.begin(), line.end());
                if(chunkLength < line.size() + 2) {
                    ICHOR_LOG_TRACE(_logger, "HttpConnection {} BadRequest chunk body length invalid expected {} < {} for line {}", getServiceId(), chunkLength, line.size(), line);
                    badRequest = true;
                } else {
                    chunkLength -= line.size() + 2;
                    if(chunkLength == 0) {
                        chunkedStatus = ChunkParseStatus::LENGTH;
                    }
                }
            } else {
                ICHOR_ASSERT_ALWAYS(false, "HttpConnectionService {} parsing a chunk in state {}", getServiceId(), chunkedStatus);
            }

            crlfCounter = 1;
        } else if(line.empty()) {
            crlfCounter++;

            if(chunkedTransfer && chunkedStatus != ChunkParseStatus::DONE) {
                chunkedStatus = ChunkParseStatus::LENGTH;
            }
        }

        protocolLength += line.size() + 2;

        lineNo++;
    });

    if(crlfCounter < 2) {
        ICHOR_LOG_TRACE(_logger, "HttpConnection {} not enough crlf detected {}", getServiceId(), crlfCounter);
        badRequest = true;
    }

    if(badRequest) {
        if(contentLengthSet && complete.size() < protocolLength + contentLength) {
            len += static_cast<size_t>(contentLength);
        } else {
            len = partial.size();
        }
        return tl::unexpected(HttpParseError::BADREQUEST);
    }

    // Responses to HEAD, 1xx, 204 and 304 responses end after the header section, whatever their Content-Length or Transfer-Encoding say (RFC 9112 6.3)
    auto const status = static_cast<uint_fast16_t>(resp.status);
    if(headRequest || status < 200 || status == 204 || status == 304) {
        resp.body.clear();
        resp.body.emplace_back(0);
        return resp;
    }

    if(chunkedTransfer && chunkedStatus != ChunkParseStatus::DONE) {
        ICHOR_LOG_TRACE(_logger, "incomplete request due to not all chunks received {} {} {} {}", complete.size(), len, contentLength, chunkedStatus);
        return tl::unexpected(HttpParseError::CHUNKED);
    } else if(contentLengthSet && complete.size() < protocolLength + contentLength) {
        ICHOR_LOG_TRACE(_logger, "incomplete request due to not all content received {} {} {}", complete.size(), len, contentLength);
        return tl::unexpected(HttpParseError::INCOMPLETEREQUEST);
    } else if (!chunkedTransfer) {
        // fits in size_t, complete.size() >= protocolLength + contentLength
        auto const bodyLength = static_cast<size_t>(contentLength);
        std::string_view content{complete.data() + len, bodyLength};
        resp.body.reserve(bodyLength + 1);
        resp.body.assign(content.begin(), content.end());
        resp.body.emplace_back(0);
        len += bodyLength;
    }

    ICHOR_LOG_TRACE(_logger, "HttpConnection {} parsed \"{}\" {} {}", getServiceId(), partial, static_cast<uint_fast16_t>(resp.status), resp.body.size());

    return resp;
}
