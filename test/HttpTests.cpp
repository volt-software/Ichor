#include "Common.h"
#include <ichor/dependency_management/InternalService.h>
#include <ichor/services/network/http/HttpConnectionService.h>

// #include "FakeLifecycleManager.h"
// #include "Mocks/ServiceMock.h"
#include <ichor/services/network/http/HttpHostService.h>
#include <ichor/services/clock/ManualClock.h>
#include <ichor/dependency_management/LifecycleManager.h>
#include <ichor/services/network/http/HttpRequestParser.h>

#include <ichor/dependency_management/InternalServiceLifecycleManager.h>
#include <ichor/events/RunFunctionEvent.h>
#include "Mocks/QueueMock.h"
#include "Mocks/LoggerMock.h"
#include "Mocks/ConnectionServiceMock.h"
#include "Mocks/HostServiceMock.h"

TEST_CASE("HttpTests: addHttpField") {
    HttpHeaders headers;
    addHttpField(headers, "Vary", "Accept");
    addHttpField(headers, "vary", "Origin");
    addHttpField(headers, "Cookie", "a=1");
    addHttpField(headers, "COOKIE", "b=2");
    addHttpField(headers, "Set-Cookie", "c=3; Expires=Wed, 21 Oct 2026 07:28:00 GMT");
    addHttpField(headers, "set-cookie", "d=4");
    REQUIRE(headers.size() == 3);
    REQUIRE(headers.find("VARY")->second == "Accept, Origin");
    REQUIRE(headers.find("cookie")->second == "a=1; b=2");
    REQUIRE(headers.find("Set-Cookie")->second == "c=3; Expires=Wed, 21 Oct 2026 07:28:00 GMT\nd=4");
}

TEST_CASE("HttpConnectionTests") {

    Properties props{};
    props.emplace("Address", Ichor::v1::make_any<std::string>("192.168.10.10"));
    props.emplace("Port", Ichor::v1::make_any<std::string>("8080"));
    QueueMock qm{};
    Ichor::v1::Detail::InternalServiceLifecycleManager<IEventQueue> q{&qm};
    Ichor::v1::Detail::DependencyLifecycleManager<LoggerMock, ILogger> logger{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<ConnectionServiceMock<IClientConnectionService>, IClientConnectionService> conn{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<HttpConnectionService, IHttpConnectionService> svc{std::move(props)};

    conn.getService().is_client = true;

    auto ret = svc.dependencyOnline(&q);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&logger);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&conn);
    REQUIRE(ret == StartBehaviour::STARTED);

    auto gen = svc.start();
    auto it = gen.begin();
    REQUIRE(it.get_finished());
    REQUIRE(qm.events.empty());
    // REQUIRE(logger.getService().logs.empty());
    REQUIRE(conn.getService().rcvHandler);

    SECTION("GET basic") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);
    }

    SECTION("responses to HEAD, 204 and 304 end after the header section") {
        auto send = [&](HttpMethod method) -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(method, "/some/route", {}, {});
        };
        auto headGen = send(HttpMethod::head);
        auto headIt = headGen.begin();
        auto noContentGen = send(HttpMethod::get);
        auto noContentIt = noContentGen.begin();
        auto notModifiedGen = send(HttpMethod::get);
        auto notModifiedIt = notModifiedGen.begin();
        auto getGen = send(HttpMethod::get);
        auto getIt = getGen.begin();
        REQUIRE(conn.getService().sentMessages.size() == 4);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "HEAD /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        // The header fields of a GET response, Content-Length included
        std::string resp{"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"
                         "HTTP/1.1 204 No Content\r\nContent-Length: 5\r\n\r\n"
                         "HTTP/1.1 304 Not Modified\r\nTransfer-Encoding: chunked\r\n\r\n"
                         "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(resp.data()), resp.size()});

        for(auto const &[pendingIt, expectedStatus] : {std::pair{&headIt, HttpStatus::ok}, std::pair{&noContentIt, HttpStatus::no_content}, std::pair{&notModifiedIt, HttpStatus::not_modified}}) {
            REQUIRE(pendingIt->get_finished());
            auto response = pendingIt->get_value<tl::expected<HttpResponse, HttpError>>();
            REQUIRE(response);
            REQUIRE(response->status == expectedStatus);
            REQUIRE(response->body.size() == 1);
        }
        REQUIRE(getIt.get_finished());
        auto response = getIt.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(response);
        REQUIRE(std::string_view{reinterpret_cast<char const*>(response->body.data()), response->body.size()} == std::string_view{"hello\0", 6});
    }

    SECTION("fields received more than once are one list, Set-Cookie fields are separated by LF") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        std::string req{"HTTP/1.1 200 OK\r\nSet-Cookie: a=1\r\nVary: Accept\r\nset-cookie: b=2\r\nvary: Origin\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 2);
        REQUIRE(resp->headers.find("set-cookie")->second == "a=1\nb=2");
        REQUIRE(resp->headers.find("VARY")->second == "Accept, Origin");
    }

    SECTION("GET basic in multiple receives") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("testheader", "test");
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", std::move(headers), {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(!it2.get_finished());
        req = "Content-Type: application/json\r\n\r\n";
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);
    }

    SECTION("GET multiple in buffer") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("testheader", "test");
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", std::move(headers), {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        auto gen3 = f();
        auto it3 = gen3.begin();
        REQUIRE(!it3.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 2);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n");
        sentMsg = std::string_view{reinterpret_cast<const char *>(conn.getService().sentMessages[1].data()), conn.getService().sentMessages[1].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: application/json2\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);

        REQUIRE(it3.get_finished());
        resp = it3.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json2");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);
    }

    SECTION("POST request with body") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("testheader", "test");
            std::string_view body_view = "<html><body>This is my basic webpa\r\n</body></html>";
            std::vector<uint8_t> body{body_view.begin(), body_view.end()};
            co_return co_await svc.getService().sendAsync(HttpMethod::post, "/some/route", std::move(headers), std::move(body));
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "POST /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\nContent-Length: 50\r\n\r\n<html><body>This is my basic webpa\r\n</body></html>");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);
    }

    SECTION("GET response with body") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 50\r\n\r\n<html><body>This is my basic webpa\r\n</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 2);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->headers["Content-Length"] == "50");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 51);
        std::string_view resBody{reinterpret_cast<const char *>(resp->body.data()), resp->body.size() - 1};
        REQUIRE(resBody == "<html><body>This is my basic webpa\r\n</body></html>");
    }

    SECTION("GET response with body in two packets") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Length: 50\r\nContent-Type: application/json\r\n\r\n<html><body>This is"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        req = " my basic webpage</body></html>";
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 2);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->headers["Content-Length"] == "50");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 51);
        std::string_view resBody{reinterpret_cast<const char *>(resp->body.data()), resp->body.size() - 1};
        REQUIRE(resBody == "<html><body>This is my basic webpage</body></html>");
    }

    SECTION("Bad HTTP version response") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("testheader", "test");
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", std::move(headers), {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(!resp);
        REQUIRE(resp.error() == HttpError::UNABLE_TO_PARSE_RESPONSE);
    }

    SECTION("Bad GET response with body missing content-length") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n<html><body>This is my basic webpage</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 1);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 1);
        REQUIRE(resp->body[0] == 0);
    }

    SECTION("Bad GET response with body double content-length") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Length: 20\r\nContent-Length: 40\r\nContent-Type: application/json\r\n\r\n<html><body>This is my basic webpage</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(!resp);
        REQUIRE(resp.error() == HttpError::UNABLE_TO_PARSE_RESPONSE);
    }

    SECTION("Empty HTTP response") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("testheader", "test");
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", std::move(headers), {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(!resp);
        REQUIRE(resp.error() == HttpError::UNABLE_TO_PARSE_RESPONSE);
    }

    SECTION("bad send request") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            unordered_map<std::string, std::string> headers;
            headers.emplace("", "");
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", std::move(headers), {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(!resp);
        REQUIRE(resp.error() == HttpError::UNABLE_TO_PARSE_HEADER);
    }

    SECTION("Chunked response basic") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(sentMsg == "GET /some/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n");

        std::string req{"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n1a\r\nabcdefghijklmnopqrstuvwxyz\r\n10\r\n1234567890abcdef\r\n0\r\nsome-footer: some-value\r\nanother-footer: another-value\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(resp);
        REQUIRE(resp->headers.size() == 4);
        REQUIRE(resp->headers["Content-Type"] == "application/json");
        REQUIRE(resp->headers["Transfer-Encoding"] == "chunked");
        REQUIRE(resp->headers["some-footer"] == "some-value");
        REQUIRE(resp->headers["another-footer"] == "another-value");
        REQUIRE(resp->status == HttpStatus::ok);
        REQUIRE(resp->body.size() == 43);
        std::string_view resBody{reinterpret_cast<const char *>(resp->body.data()), resp->body.size() - 1};
        REQUIRE(resBody == "abcdefghijklmnopqrstuvwxyz1234567890abcdef");
    }

    SECTION("Chunked response with a chunk length larger than what was received") {
        auto f = [&]() -> AsyncGenerator<tl::expected<HttpResponse, HttpError>> {
            co_return co_await svc.getService().sendAsync(HttpMethod::get, "/some/route", {}, {});
        };
        auto gen2 = f();
        auto it2 = gen2.begin();
        REQUIRE(!it2.get_finished());
        REQUIRE(conn.getService().sentMessages.size() == 1);

        // used to reserve the chunk length up front, ~256 TiB here (and truncate it on 32-bit). The invalid chunk length after it ends the request.
        std::string req{"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nffffffffffff\r\n\r\nzz\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});

        REQUIRE(it2.get_finished());
        auto resp = it2.get_value<tl::expected<HttpResponse, HttpError>>();
        REQUIRE(!resp);
        REQUIRE(resp.error() == HttpError::UNABLE_TO_PARSE_RESPONSE);
    }
}

/// Responses have a Date, which changes, this checks and removes it
std::string withoutDate(std::string_view msg) {
    auto const start = msg.find("\r\nDate: ");
    REQUIRE(start != std::string_view::npos);
    auto const end = msg.find("\r\n", start + 2);
    REQUIRE(Ichor::v1::Detail::parseHttpDate(msg.substr(start + 8, end - start - 8), std::chrono::system_clock::now()));
    return std::string{msg.substr(0, start)} + std::string{msg.substr(end)};
}

TEST_CASE("HttpHostTests Missing properties") {

    Properties props{};
    props.emplace("Address", Ichor::v1::make_any<std::string>("192.168.10.10"));
    props.emplace("Port", Ichor::v1::make_any<std::string>("8080"));
    QueueMock qm{};
    Ichor::v1::Detail::InternalServiceLifecycleManager<IEventQueue> q{&qm};
    Ichor::v1::Detail::DependencyLifecycleManager<LoggerMock, ILogger> logger{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<ConnectionServiceMock<IHostConnectionService>, IHostConnectionService> conn{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<HostServiceMock, IHostService> host{Properties{props}};
    Ichor::v1::Detail::LifecycleManager<ManualClock, IClock> clock{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<HttpHostService, IHttpHostService> svc{std::move(props)};

    conn.getService().is_client = false;

    auto ret = svc.dependencyOnline(&q);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&logger);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&clock);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&host);
    REQUIRE(ret == StartBehaviour::STARTED);
    ret = svc.dependencyOnline(&conn);
    REQUIRE(ret == StartBehaviour::STARTED);

    auto gen = svc.start();
    auto it = gen.begin();
    REQUIRE(it.get_finished());
    REQUIRE(qm.events.empty());
    REQUIRE(!conn.getService().rcvHandler);
}

TEST_CASE("HttpHostTests") {

    Properties props{};
    props.emplace("Address", Ichor::v1::make_any<std::string>("192.168.10.10"));
    props.emplace("Port", Ichor::v1::make_any<std::string>("8080"));
    QueueMock qm{};
    Ichor::v1::Detail::InternalServiceLifecycleManager<IEventQueue> q{&qm};
    Ichor::v1::Detail::DependencyLifecycleManager<LoggerMock, ILogger> logger{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<HostServiceMock, IHostService> host{Properties{props}};
    Ichor::v1::Detail::DependencyLifecycleManager<ConnectionServiceMock<IHostConnectionService>, IHostConnectionService> conn{{{"TcpHostService", Ichor::v1::make_any<ServiceIdType>(host.getService().getServiceId())}}};
    Ichor::v1::Detail::LifecycleManager<ManualClock, IClock> clock{{}};
    Ichor::v1::Detail::DependencyLifecycleManager<HttpHostService, IHttpHostService> svc{std::move(props)};

    conn.getService().is_client = false;

    auto ret = svc.dependencyOnline(&q);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&logger);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&clock);
    REQUIRE(ret == StartBehaviour::DONE);
    ret = svc.dependencyOnline(&host);
    REQUIRE(ret == StartBehaviour::STARTED);
    ret = svc.dependencyOnline(&conn);
    REQUIRE(ret == StartBehaviour::STARTED);

    auto gen = svc.start();
    auto it = gen.begin();
    REQUIRE(it.get_finished());
    REQUIRE(qm.events.empty());
    REQUIRE(conn.getService().rcvHandler);

    SECTION("GET basic") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::get, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

        REQUIRE(reqCopy.headers.size() == 2);
        auto testheader = reqCopy.headers.find("testheader");
        REQUIRE(testheader != reqCopy.headers.end());
        REQUIRE(testheader->second == "test");
        auto hostheader = reqCopy.headers.find("Host");
        REQUIRE(hostheader != reqCopy.headers.end());
        REQUIRE(hostheader->second == "192.168.10.10");

        REQUIRE(route == "/some/route");
        REQUIRE(reqCopy.method == HttpMethod::get);
        REQUIRE(address == "");
        REQUIRE(reqCopy.body.size() == 1);
        REQUIRE(reqCopy.body[0] == '\0');
    }

    SECTION("GET host basic in multiple receives") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::get, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"GET /some/route HTTP/1.1\r\ntestheader: test\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        {
            auto *evt = qm.events[0].get();
            auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
            auto it2 = gen2.begin();
            REQUIRE(it2.get_finished());
            auto _ = it2.get_value<IchorBehaviour>();
            REQUIRE(conn.getService().sentMessages.empty());
        }
        req = "Host: 192.168.10.10\r\n\r\n";
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 2);
        REQUIRE(qm.events[1]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[1].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

        REQUIRE(reqCopy.headers.size() == 2);
        auto testheader = reqCopy.headers.find("testheader");
        REQUIRE(testheader != reqCopy.headers.end());
        REQUIRE(testheader->second == "test");
        auto hostheader = reqCopy.headers.find("Host");
        REQUIRE(hostheader != reqCopy.headers.end());
        REQUIRE(hostheader->second == "192.168.10.10");

        REQUIRE(route == "/some/route");
        REQUIRE(reqCopy.method == HttpMethod::get);
        REQUIRE(address == "");
        REQUIRE(reqCopy.body.size() == 1);
        REQUIRE(reqCopy.body[0] == '\0');
    }

    SECTION("GET basic multiple in buffer") {
        HttpRequest reqCopy{};
        HttpRequest reqCopy2{};
        std::string address{};
        std::string address2{};
        std::string route{};
        std::string route2{};
        auto reg = svc.getService().addRoute(HttpMethod::get, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        auto reg2 = svc.getService().addRoute(HttpMethod::get, "/some/route2", [&reqCopy2, &address2, &route2](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy2 = req;
            address2 = req.address;
            route2 = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\nGET /some/route2 HTTP/1.1\r\ntestheader: test2\r\nHost: 192.168.10.11\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 2);
        {
            std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
            REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

            REQUIRE(reqCopy.headers.size() == 2);
            auto testheader = reqCopy.headers.find("testheader");
            REQUIRE(testheader != reqCopy.headers.end());
            REQUIRE(testheader->second == "test");
            auto hostheader = reqCopy.headers.find("Host");
            REQUIRE(hostheader != reqCopy.headers.end());
            REQUIRE(hostheader->second == "192.168.10.10");

            REQUIRE(route == "/some/route");
            REQUIRE(reqCopy.method == HttpMethod::get);
            REQUIRE(address == "");
            REQUIRE(reqCopy.body.size() == 1);
            REQUIRE(reqCopy.body[0] == '\0');
        }
        {
            std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[1].data()), conn.getService().sentMessages[1].size()};
            REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

            REQUIRE(reqCopy2.headers.size() == 2);
            auto testheader = reqCopy2.headers.find("testheader");
            REQUIRE(testheader != reqCopy2.headers.end());
            REQUIRE(testheader->second == "test2");
            auto hostheader = reqCopy2.headers.find("Host");
            REQUIRE(hostheader != reqCopy2.headers.end());
            REQUIRE(hostheader->second == "192.168.10.11");

            REQUIRE(route2 == "/some/route2");
            REQUIRE(reqCopy2.method == HttpMethod::get);
            REQUIRE(address2 == "");
            REQUIRE(reqCopy2.body.size() == 1);
            REQUIRE(reqCopy2.body[0] == '\0');
        }
    }

    SECTION("GET advanced") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::get, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            HttpHeaders resHeaders{{"testres", "buzz"}};
            reqCopy = req;
            address = req.address;
            route = req.route;
            std::string_view body_view = "<html><body>This is my basic webpage</body></html>";
            std::vector<uint8_t> body{body_view.begin(), body_view.end()};
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body=std::move(body), .headers=std::move(resHeaders)};
        });
        std::string req{"GET /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\ntestres: buzz\r\nContent-Type: text/plain\r\nContent-Length: 50\r\n\r\n<html><body>This is my basic webpage</body></html>");

        REQUIRE(reqCopy.headers.size() == 2);
        auto testheader = reqCopy.headers.find("testheader");
        REQUIRE(testheader != reqCopy.headers.end());
        REQUIRE(testheader->second == "test");
        auto hostheader = reqCopy.headers.find("Host");
        REQUIRE(hostheader != reqCopy.headers.end());
        REQUIRE(hostheader->second == "192.168.10.10");

        REQUIRE(route == "/some/route");
        REQUIRE(reqCopy.method == HttpMethod::get);
        REQUIRE(address == "");
        REQUIRE(reqCopy.body.size() == 1);
        REQUIRE(reqCopy.body[0] == '\0');
    }

    SECTION("POST basic") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::post, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"POST /some/route HTTP/1.1\r\ntestheader: test\r\nContent-Length: 50\r\nHost: 192.168.10.10\r\n\r\n<html><body>This is my basic webpage</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

        REQUIRE(reqCopy.headers.size() == 3);
        auto testheader = reqCopy.headers.find("testheader");
        REQUIRE(testheader != reqCopy.headers.end());
        REQUIRE(testheader->second == "test");
        auto contentLengthHeader = reqCopy.headers.find("Content-Length");
        REQUIRE(contentLengthHeader != reqCopy.headers.end());
        REQUIRE(contentLengthHeader->second == "50");
        auto hostheader = reqCopy.headers.find("Host");
        REQUIRE(hostheader != reqCopy.headers.end());
        REQUIRE(hostheader->second == "192.168.10.10");

        REQUIRE(route == "/some/route");
        REQUIRE(reqCopy.method == HttpMethod::post);
        REQUIRE(address == "");
        REQUIRE(reqCopy.body.size() == 51);
        std::string_view reqBody{reinterpret_cast<const char *>(reqCopy.body.data()), reqCopy.body.size() - 1};
        REQUIRE(reqBody == "<html><body>This is my basic webpage</body></html>");
    }

    SECTION("POST body with crlf") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::post, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"POST /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\nContent-Length: 50\r\n\r\n<html><body>This is my basic webpa\r\n</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

        REQUIRE(reqCopy.headers.size() == 3);
        auto testheader = reqCopy.headers.find("testheader");
        REQUIRE(testheader != reqCopy.headers.end());
        REQUIRE(testheader->second == "test");
        auto contentLengthHeader = reqCopy.headers.find("Content-Length");
        REQUIRE(contentLengthHeader != reqCopy.headers.end());
        REQUIRE(contentLengthHeader->second == "50");
        auto hostheader = reqCopy.headers.find("Host");
        REQUIRE(hostheader != reqCopy.headers.end());
        REQUIRE(hostheader->second == "192.168.10.10");

        REQUIRE(route == "/some/route");
        REQUIRE(reqCopy.method == HttpMethod::post);
        REQUIRE(address == "");
        REQUIRE(reqCopy.body.size() == 51);
        std::string_view reqBody{reinterpret_cast<const char *>(reqCopy.body.data()), reqCopy.body.size() - 1};
        REQUIRE(reqBody == "<html><body>This is my basic webpa\r\n</body></html>");
    }

    SECTION("POST basic in two packets") {
        HttpRequest reqCopy{};
        std::string address{};
        std::string route{};
        auto reg = svc.getService().addRoute(HttpMethod::post, "/some/route", [&reqCopy, &address, &route](HttpRequest &req) -> Task<HttpResponse> {
            reqCopy = req;
            address = req.address;
            route = req.route;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"POST /some/route HTTP/1.1\r\ntestheader: test\r\nHost: 192.168.10.10\r\nContent-Length: 50\r\n\r\n<html><body>This"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        {
            auto *evt = qm.events[0].get();
            auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
            auto it2 = gen2.begin();
            REQUIRE(it2.get_finished());
            auto _ = it2.get_value<IchorBehaviour>();
            REQUIRE(conn.getService().sentMessages.empty());
        }
        req = " is my basic webpage</body></html>";
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 2);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        REQUIRE(qm.events[1]->get_type() == RunFunctionEventAsync::TYPE);
        {
            auto *evt = qm.events[1].get();
            auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
            auto it2 = gen2.begin();
            REQUIRE(it2.get_finished());
            auto _ = it2.get_value<IchorBehaviour>();
            REQUIRE(conn.getService().sentMessages.size() == 1);
            std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
            REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\r\n");

            REQUIRE(reqCopy.headers.size() == 3);
            auto testheader = reqCopy.headers.find("testheader");
            REQUIRE(testheader != reqCopy.headers.end());
            REQUIRE(testheader->second == "test");
            auto contentLengthHeader = reqCopy.headers.find("Content-Length");
            REQUIRE(contentLengthHeader != reqCopy.headers.end());
            REQUIRE(contentLengthHeader->second == "50");
            auto hostheader = reqCopy.headers.find("Host");
            REQUIRE(hostheader != reqCopy.headers.end());
            REQUIRE(hostheader->second == "192.168.10.10");

            REQUIRE(route == "/some/route");
            REQUIRE(reqCopy.method == HttpMethod::post);
            REQUIRE(address == "");
            REQUIRE(reqCopy.body.size() == 51);
            std::string_view reqBody{reinterpret_cast<const char *>(reqCopy.body.data()), reqCopy.body.size() - 1};
            REQUIRE(reqBody == "<html><body>This is my basic webpage</body></html>");
        }
    }

    SECTION("POST double Content-Length") {
        bool handlerActivated{};
        auto reg = svc.getService().addRoute(HttpMethod::post, "/some/route", [&handlerActivated](HttpRequest &req) -> Task<HttpResponse> {
            handlerActivated = true;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"POST /some/route HTTP/1.1\r\ntestheader: test\r\nContent-Length: 50\r\nContent-Length: 50\r\nHost: 192.168.10.10\r\n\r\n<html><body>This is my basic webpage</body></html>"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 400 Bad Request\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 78\r\nConnection: close\r\n\r\nThe request is malformed or ambiguous, sending it again unchanged won't help.\n");

        REQUIRE(!handlerActivated);
    }

    SECTION("GET route without handler, while the method has one") {
        bool handlerActivated{};
        auto reg = svc.getService().addRoute(HttpMethod::get, "/some/route", [&handlerActivated](HttpRequest &req) -> Task<HttpResponse> {
            handlerActivated = true;
            co_return HttpResponse{.status=HttpStatus::ok, .contentType="text/plain", .body={}, .headers={}};
        });
        std::string req{"GET /other/route HTTP/1.1\r\nHost: 192.168.10.10\r\n\r\n"};
        conn.getService().rcvHandler(std::span<uint8_t const>{reinterpret_cast<uint8_t*>(req.data()), req.size()});
        REQUIRE(qm.events.size() == 1);
        REQUIRE(qm.events[0]->get_type() == RunFunctionEventAsync::TYPE);
        auto *evt = qm.events[0].get();
        auto gen2 = static_cast<RunFunctionEventAsync*>(evt)->fun();
        auto it2 = gen2.begin();
        REQUIRE(it2.get_finished());
        auto _ = it2.get_value<IchorBehaviour>();
        REQUIRE(conn.getService().sentMessages.size() == 1);
        std::string_view sentMsg{reinterpret_cast<const char *>(conn.getService().sentMessages[0].data()), conn.getService().sentMessages[0].size()};
        REQUIRE(withoutDate(sentMsg) == "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 33\r\n\r\nThere is nothing at this target.\n");

        REQUIRE(!handlerActivated);
    }

}
