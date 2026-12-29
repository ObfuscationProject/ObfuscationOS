// Network fixtures run only in a disposable guest. No test key goes in the store.
#include "fairness.hpp"
#include "support/pace_test.hpp"

#include <chrono>
#include <iostream>

#include <pace/crypto/certificates.hpp>
#include <pace/net/local.hpp>
#include <pace/tls.hpp>
#include <pace/websocket.hpp>

namespace
{
using pace::task;
using pace::test::require;
using namespace std::chrono_literals;

task<void> serve_echo(pace::tcp::listener& listener, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
    {
        auto socket = co_await listener.accept();
        const auto data = co_await pace::read_exact(socket, 4);
        co_await socket.write_all(data);
    }
}

task<void> clients(pace::io_context& io, pace::tcp::endpoint endpoint)
{
    // Each loopback connection consumes two entries in the same stream table.
    for (unsigned batch = 0; batch < 10; ++batch)
    {
        std::vector<pace::tcp::stream> sockets;
        for (unsigned i = 0; i < 10; ++i)
        {
            sockets.emplace_back(co_await pace::tcp::connect(endpoint, {.context = &io}));
        }
        for (auto& socket : sockets)
        {
            co_await pace::write(socket, "ping");
            require(pace::as_string_view(co_await pace::read_exact(socket, 4)) == "ping", "echo bytes");
        }
    }
    std::cout << "100 echoes verified\n";
    io.stop();
}

task<void> fairness(pace::io_context& io, std::vector<pace::tcp::stream>& sockets)
{
    pace::tcp::listener listener(io, {"127.0.0.1", 0});
    for (unsigned i = 0; i <= busy_readers; ++i)
    {
        auto client = co_await pace::tcp::connect(listener.local_endpoint(), {.context = &io});
        sockets.emplace_back(co_await listener.accept());
        co_await pace::write(client, reader_data(i == busy_readers));
        sockets.emplace_back(std::move(client));
    }
    for (unsigned i = 0; i <= busy_readers; ++i)
    {
        io.spawn(serve_reader(io, sockets[2 * i].native_handle(), i == busy_readers));
    }
}

task<void> ws_server(pace::tcp::listener& listener)
{
    auto ws = co_await pace::websocket::accept(co_await listener.accept());
    auto message = co_await ws.receive();
    require(message.has_value(), "missing WebSocket frame");
    co_await ws.send(std::move(*message));
    co_await ws.receive();
}

task<void> ws_client(pace::io_context& io, pace::tcp::endpoint endpoint)
{
    auto ws = co_await pace::websocket::connect(io, endpoint, "localhost", "/echo");
    co_await ws.send_text("fragmented echo", 4);
    const auto response = co_await ws.receive();
    require(response && std::get<std::string>(response->payload) == "fragmented echo", "WebSocket bytes");
    require(co_await ws.close_gracefully(1000, "done", 5s), "WebSocket close");
    std::cout << "WebSocket verified\n";
    io.stop();
}

task<void> tls_server(pace::tcp::listener& listener, const pace::tls::config& config)
{
    auto socket = co_await pace::tls::accept(co_await listener.accept(), config);
    co_await pace::write(socket, "verified");
    co_await socket.close_gracefully();
}

task<void> tls_client(pace::io_context& io, pace::tcp::endpoint endpoint, const pace::tls::config& config)
{
    auto socket = co_await pace::tls::connect(endpoint, "localhost", {.context = &io, .tls = &config});
    require(pace::as_string_view(co_await pace::read_exact(socket, 8)) == "verified", "TLS bytes");
    co_await socket.close_gracefully();
    std::cout << "TLS verified\n";
    io.stop();
}
} // namespace

TEST_CASE("OS backend")
{
    pace::io_context io;
    CHECK(io.backend() == pace::io_backend::temporary_epoll);
    CHECK(pace::local::peer_credentials_supported());
    CHECK_THROWS_AS(pace::io_context{pace::io_backend::obfuscation}, std::system_error);
}

TEST_CASE("OS reactor fairness")
{
    pace::io_context io;
    std::vector<pace::tcp::stream> sockets;
    io.spawn(fairness(io, sockets));
    io.run();
}

TEST_CASE("OS echo")
{
    pace::io_context io;
    pace::tcp::listener listener(io, {"127.0.0.1", 0});
    io.spawn(serve_echo(listener, 100));
    io.spawn(clients(io, listener.local_endpoint()));
    io.run();
}

TEST_CASE("OS WebSocket")
{
    pace::io_context io;
    pace::tcp::listener listener(io, {"127.0.0.1", 0});
    io.spawn(ws_server(listener));
    io.spawn(ws_client(io, listener.local_endpoint()));
    io.run();
}

TEST_CASE("OS TLS")
{
    const auto dir = pace::test::certificates();
    pace::tls::config server, client;
    pace::tls::use_certificate_chain(server, dir / "localhost.pem", dir / "localhost-key.pem");
    client.trust = pace::crypto::trust_store::system_default()->with_roots_from_pem_file(dir / "ca.pem");
    pace::io_context io;
    pace::tcp::listener listener(io, {"127.0.0.1", 0});
    io.spawn(tls_server(listener, server));
    io.spawn(tls_client(io, listener.local_endpoint(), client));
    io.run();
}
