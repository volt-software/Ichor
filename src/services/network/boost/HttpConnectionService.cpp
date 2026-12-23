#include <ichor/DependencyManager.h>
#include <ichor/events/RunFunctionEvent.h>
#include <ichor/services/network/boost/HttpConnectionService.h>
#include <ichor/services/network/http/HttpScopeGuards.h>
#include <ichor/ScopeGuard.h>
#include <fmt/format.h>
#include <ichor/ScopedServiceProxy.h>

Ichor::Boost::v1::HttpConnectionService::HttpConnectionService(DependencyRegister &reg, Properties props) : AdvancedService(std::move(props)) {
    reg.registerDependency<Ichor::v1::ILogger>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<IBoostAsioQueue>(this, DependencyFlags::REQUIRED);
    reg.registerDependency<Ichor::v1::IClock>(this, DependencyFlags::REQUIRED);
}

Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::Boost::v1::HttpConnectionService::start() {
    if (!_queue->fibersShouldStop()) {
        _quit = false;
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

        if(auto propIt = getProperties().find("TimeoutMs"); propIt != getProperties().end()) {
            _timeoutMs = Ichor::v1::any_cast<uint64_t>(propIt->second);
        }
        if(auto propIt = getProperties().find("TryConnectIntervalMs"); propIt != getProperties().end()) {
            _tryConnectIntervalMs = Ichor::v1::any_cast<uint64_t>(propIt->second);
        }
        if(auto propIt = getProperties().find("Deadline"); propIt != getProperties().end()) {
            _deadline = Ichor::v1::any_cast<RelativeDeadline>(propIt->second);
        }
        if(auto propIt = getProperties().find("Debug"); propIt != getProperties().end()) {
            _debug = Ichor::v1::any_cast<bool>(propIt->second);
        }
        if(auto propIt = getProperties().find("NoDelay"); propIt != getProperties().end()) {
            _tcpNoDelay = Ichor::v1::any_cast<bool>(propIt->second);
        }
        if(auto propIt = getProperties().find("ConnectOverSsl"); propIt != getProperties().end()) {
            _useSsl = Ichor::v1::any_cast<bool>(propIt->second);
        }
        if(_debug) {
            ICHOR_LOG_DEBUG(_logger, "connecting to {}:{}\n", Ichor::v1::any_cast<std::string const&>(addrIt->second), Ichor::v1::any_cast<uint16_t>(portIt->second));
        }

        boost::system::error_code ec;
        auto address = net::ip::make_address(Ichor::v1::any_cast<std::string const&>(addrIt->second), ec);
        auto port = Ichor::v1::any_cast<uint16_t>(portIt->second);

        if(ec) {
            ICHOR_LOG_ERROR(_logger, "Couldn't parse address \"{}\": {} {}", Ichor::v1::any_cast<std::string const&>(addrIt->second), ec.value(), ec.message());
            co_return tl::unexpected(StartError::FAILED);
        }

        _connecting = true;
        net::spawn(_queue->getContext(), [this, address = std::move(address), port](net::yield_context yield) {
            connect(tcp::endpoint{address, port}, std::move(yield));
        }ASIO_SPAWN_COMPLETION_TOKEN);
    }

    if (_queue->fibersShouldStop()) {
        co_return tl::unexpected(StartError::FAILED);
    }

    co_await _startStopEvent;
    _startStopEvent.reset();

    co_return {};
}

Ichor::Task<void> Ichor::Boost::v1::HttpConnectionService::stop() {
    _quit = true;
//    INTERNAL_DEBUG("----------------------------------------------- STOP");

    co_await close();

//    INTERNAL_DEBUG("----------------------------------------------- STOP DONE");

    co_return;
}

void Ichor::Boost::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::ILogger*> logger, IService &) {
    _logger = std::move(logger);
}

void Ichor::Boost::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::ILogger*> logger, IService&) {
    _logger = nullptr;
}

void Ichor::Boost::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<IBoostAsioQueue*> q, IService&) {
    _queue = std::move(q);
}

void Ichor::Boost::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<IBoostAsioQueue*>, IService&) {
    _queue = nullptr;
}

void Ichor::Boost::v1::HttpConnectionService::addDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::IClock*> clock, IService&) {
    _clock = std::move(clock);
}

void Ichor::Boost::v1::HttpConnectionService::removeDependencyInstance(Ichor::ScopedServiceProxy<Ichor::v1::IClock*>, IService&) {
    _clock = nullptr;
}

void Ichor::Boost::v1::HttpConnectionService::setDeadline(RelativeDeadline deadline) {
    _deadline = deadline;
}

Ichor::RelativeDeadline Ichor::Boost::v1::HttpConnectionService::getDeadline() {
    return _deadline;
}

Ichor::Task<tl::expected<Ichor::v1::HttpResponse, Ichor::v1::HttpError>> Ichor::Boost::v1::HttpConnectionService::sendAsync(Ichor::v1::HttpMethod method, std::string_view route, unordered_map<std::string, std::string> &&headers, std::vector<uint8_t> &&msg) {
    if(method == Ichor::v1::HttpMethod::get && !msg.empty()) {
        co_return tl::unexpected(Ichor::v1::HttpError::GET_REQUESTS_CANNOT_HAVE_BODY);
    }

    ICHOR_LOG_DEBUG(_logger, "sending to {}", route);

    if(_quit || _queue->fibersShouldStop()) {
        co_return tl::unexpected(Ichor::v1::HttpError::SVC_QUITTING);
    }

    AsyncReturningManualResetEvent<tl::expected<Ichor::v1::HttpResponse, Ichor::v1::HttpError>> event{};

    net::spawn(_queue->getContext(), [this, method, route, &event, &headers, &msg](net::yield_context yield) mutable {
        static_assert(std::is_trivially_copyable_v<Detail::ConnectionOutboxMessage>, "ConnectionOutboxMessage should be trivially copyable");
        Ichor::v1::ScopeGuardAtomicCount const guard{_finishedListenAndRead};

        if(_outbox.full()) {
            _outbox.set_capacity(std::max<uint64_t>(_outbox.capacity() * 2, 10ul));
        }
        _outbox.push_back({.method=method, .route=route, .event=&event, .headers=&headers, .body=&msg});
        if(_outbox.size() > 1) {
            // handled by existing net::spawn
            return;
        }
        while(!_outbox.empty()) {
            // Copy message, should be trivially copyable and prevents iterator invalidation
            auto next = _outbox.front();
            INTERNAL_DEBUG("Outbox {}", next.route);
            tl::expected<Ichor::v1::HttpResponse, Ichor::v1::HttpError> response;

            ScopeGuard const coroutineGuard{[this, &response, event = next.event]() {
                // use service id 0 to ensure event gets run, even if service is stopped. Otherwise, the coroutine will never complete.
                // Similarly, use a deadline of 0 to ensure these events run before any dependency changes, otherwise the service might be destroyed
                // before we can finish all the coroutines.
                event->set(response);
                _outbox.pop_front();
            }};

            // if the service has to quit, we still have to spool through all the remaining messages, to complete coroutines
            if(_quit) {
                response = tl::unexpected(Ichor::v1::HttpError::SVC_QUITTING);
                continue;
            }

            beast::error_code ec;
            http::request<http::vector_body<uint8_t>, http::basic_fields<std::allocator<uint8_t>>> req{
                static_cast<http::verb>(next.method),
                next.route,
                11,
                std::move(*next.body)
            };

            for (auto const &header : *next.headers) {
                req.set(header.first, header.second);
            }
            req.set(http::field::host, Ichor::v1::getProperty<std::string>(getProperties(), "Address"));
            req.prepare_payload();
            req.keep_alive();

            if(_useSsl) {
                // Set the timeout for this operation.
                // _sslStream should only be modified from the boost thread
                beast::get_lowest_layer(*_sslStream).expires_after(30s);
                INTERNAL_DEBUG("https::write");
                http::async_write(*_sslStream, req, yield[ec]);
            } else {
                // Set the timeout for this operation.
                // _httpStream should only be modified from the boost thread
                _httpStream->expires_after(30s);
                INTERNAL_DEBUG("http::write");
                http::async_write(*_httpStream, req, yield[ec]);
                INTERNAL_DEBUG("http::write done");
            }
            if (ec) {
                fail(ec, "HttpConnectionService::sendAsync write");
                response = tl::unexpected(Ichor::v1::HttpError::BOOST_READ_OR_WRITE_ERROR);
                continue;
            }

            // if the service has to quit, we still have to spool through all the remaining messages, to complete coroutines
            if(_quit) {
                response = tl::unexpected(Ichor::v1::HttpError::SVC_QUITTING);
                continue;
            }

            // This buffer is used for reading and must be persisted
            beast::basic_flat_buffer b{std::allocator<uint8_t>{}};

            // Declare a container to hold the response
            http::response<http::vector_body<uint8_t>, http::basic_fields<std::allocator<uint8_t>>> res;

            // Receive the HTTP response
            if(_useSsl) {
                INTERNAL_DEBUG("https::read");
                http::async_read(*_sslStream, b, res, yield[ec]);
            } else {
                INTERNAL_DEBUG("http::read");
                http::async_read(*_httpStream, b, res, yield[ec]);
                INTERNAL_DEBUG("http::read done");
            }
            if (ec) {
                fail(ec, "HttpConnectionService::sendAsync read");
                response = tl::unexpected(Ichor::v1::HttpError::BOOST_READ_OR_WRITE_ERROR);
                continue;
            }
            // rapidjson f.e. expects a null terminator
            if(!res.body().empty() && *res.body().rbegin() != 0) {
                res.body().push_back(0);
            }

            INTERNAL_DEBUG("received HTTP response {}", std::string_view(reinterpret_cast<char *>(res.body().data()), res.body().size()));
            // unset the timeout for the next operation.
            if(_useSsl) {
                beast::get_lowest_layer(*_sslStream).expires_never();
            } else {
                _httpStream->expires_never();
            }

            response = Ichor::v1::HttpResponse{};

            response->status = static_cast<Ichor::v1::HttpStatus>(static_cast<int>(res.result()));
            response->headers.reserve(static_cast<unsigned long>(std::distance(std::begin(res), std::end(res))));
            for (auto const &header: res) {
                Ichor::v1::addHttpField(response->headers, header.name_string(), header.value());
            }

            // need to use move iterator instead of std::move directly, to prevent leaks.
            response->body.insert(response->body.end(), std::make_move_iterator(res.body().begin()), std::make_move_iterator(res.body().end()));
        }
    }ASIO_SPAWN_COMPLETION_TOKEN);

    auto response = co_await event;

    co_return response;
}

Ichor::Task<void> Ichor::Boost::v1::HttpConnectionService::close() {
    if(_useSsl) {
        if(!_sslStream) {
            co_return;
        }
    } else {
        if(!_httpStream) {
            co_return;
        }
    }

    if(!_connecting) {
        _connecting = true;
        // _httpStream and _sslStream should only be modified from the boost thread
        if(_useSsl) {
            beast::get_lowest_layer(*_sslStream).cancel();
        } else {
            _httpStream->cancel();
        }

        _startStopEvent.set();
    }

    co_await _startStopEvent;
    _startStopEvent.reset();

    while(_finishedListenAndRead != 0) {
        _startStopEvent.reset();
        _queue->pushEvent<RunFunctionEvent>(getServiceId(), [this]() {
            _startStopEvent.set();
        });
        co_await _startStopEvent;
    }

    _connected = false;
    _connecting = false;
    _httpStream = nullptr;
    _sslStream = nullptr;

    co_return;
}

void Ichor::Boost::v1::HttpConnectionService::fail(beast::error_code ec, const char *what) {
    ICHOR_LOG_ERROR(_logger, "Boost.BEAST fail: {}, {}", what, ec.message());
    _queue->pushEventWithDeadline<StopServiceEvent>(getServiceId(), _deadline, getServiceId());
}

void Ichor::Boost::v1::HttpConnectionService::connect(tcp::endpoint const &endpoint, net::yield_context yield) {
    Ichor::v1::ScopeGuardAtomicCount guard{_finishedListenAndRead};
    beast::error_code ec;

    tcp::resolver resolver(_queue->getContext());

    auto const results = resolver.resolve(endpoint, ec);
    if(ec) {
        return fail(ec, "HttpConnectionService::connect resolve");
    }

    if (_useSsl) {
        // _sslContext and _sslStream should only be modified from the boost thread
        _sslContext = std::make_unique<net::ssl::context>(net::ssl::context::tlsv12);
        _sslContext->set_verify_mode(net::ssl::verify_peer);

        if(auto propIt = getProperties().find("RootCA"); propIt != getProperties().end()) {
            auto &ca = Ichor::v1::any_cast<std::string const&>(propIt->second);
            _sslContext->add_certificate_authority(boost::asio::const_buffer(ca.c_str(), ca.size()), ec);
        }

        _sslStream = std::make_unique<beast::ssl_stream<beast::tcp_stream>>(_queue->getContext(), *_sslContext);

        if(!SSL_set_tlsext_host_name(_sslStream->native_handle(), endpoint.address().to_string().c_str())) {
            ec.assign(static_cast<int>(::ERR_get_error()), net::error::get_ssl_category());
            return fail(ec, "HttpConnectionService::connect ssl set host name");
        }

        // Never expire until we actually have an operation.
        beast::get_lowest_layer(*_sslStream).expires_never();

        // Make the connection on the IP address we get from a lookup
        bool connected{};
        auto const connectStart = _clock->steadyNow();
        while(!_quit && !_queue->fibersShouldStop() && !Ichor::v1::timeoutPassed(connectStart, _clock->steadyNow(), _timeoutMs)) {
            beast::get_lowest_layer(*_sslStream).async_connect(results, yield[ec]);
            if (ec) {
                net::steady_timer t{_queue->getContext()};
                t.expires_after(std::chrono::milliseconds(_tryConnectIntervalMs));
                t.async_wait(yield);
            } else {
                connected = true;
                break;
            }
        }

        if(!connected) {
            return fail(ec, fmt::format("HttpConnectionService::connect ssl couldn't connect within {:L} ms", _timeoutMs).c_str());
        }

        if(_debug) {
            fmt::print("--- ssl tcpNoDelay: {} ---\n", _tcpNoDelay);
        }
        beast::get_lowest_layer(*_sslStream).socket().set_option(tcp::no_delay(_tcpNoDelay));

        _sslStream->async_handshake(net::ssl::stream_base::client, yield[ec]);
        if(ec) {
            return fail(ec, "HttpConnectionService::connect ssl handshake");
        }
    } else {
        // _httpStream should only be modified from the boost thread
        _httpStream = std::make_unique<beast::tcp_stream>(_queue->getContext());

        // Never expire until we actually have an operation.
        _httpStream->expires_never();

        // Make the connection on the IP address we get from a lookup
        bool connected{};
        auto const connectStart = _clock->steadyNow();
        while(!_quit && !_queue->fibersShouldStop() && !Ichor::v1::timeoutPassed(connectStart, _clock->steadyNow(), _timeoutMs)) {
            _httpStream->async_connect(results, yield[ec]);
            if (ec) {
                net::steady_timer t{_queue->getContext()};
                t.expires_after(std::chrono::milliseconds(_tryConnectIntervalMs));
                t.async_wait(yield);
            } else {
                connected = true;
                break;
            }
        }

        if(!connected) {
            return fail(ec, fmt::format("HttpConnectionService::connect ssl couldn't connect within {:L} ms", _timeoutMs).c_str());
        }

        _httpStream->socket().set_option(tcp::no_delay(_tcpNoDelay));
    }

    if(ec) {
        // see below for why _connecting has to be set last
        _quit = true;
        _connecting = false;
        return fail(ec, "HttpConnectionService::connect connect");
    }

    // set connected before connecting, or races with the start() function may occur.
    _startStopEvent.set();
    _connected = true;
    _connecting = false;
}
