// Tests for publishing signals with wss::server.

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/endian/conversion.hpp>

#include <gtest/gtest.h>

#include <ws-streaming/client.hpp>
#include <ws-streaming/connection.hpp>
#include <ws-streaming/data_types.hpp>
#include <ws-streaming/local_signal.hpp>
#include <ws-streaming/metadata_builder.hpp>
#include <ws-streaming/remote_signal.hpp>
#include <ws-streaming/server.hpp>
#include <ws-streaming/detail/peer.hpp>

using boost::asio::ip::tcp;

namespace
{
    std::uint16_t free_port()
    {
        boost::asio::io_context ioc;
        tcp::acceptor acceptor{ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
        return acceptor.local_endpoint().port();
    }

    template <typename Predicate>
    bool run_until(boost::asio::io_context& ioc, Predicate predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!predicate() && std::chrono::steady_clock::now() < deadline)
            ioc.run_for(std::chrono::milliseconds(10));
        return predicate();
    }
}

// A write that fails closes its client at once, while the server goes through its clients to announce a signal
TEST(Server, AnnouncesASignalPastAClientWhoseWriteFails)
{
    boost::asio::io_context ioc{1};
    wss::local_signal signal{"/Value", wss::metadata_builder{"Value"}.data_type(wss::data_types::real64_t).build()};
    std::size_t connected = 0;
    wss::connection_ptr client_connection;
    bool announced = false;

    const auto port = free_port();
    wss::server server{ioc.get_executor()};
    server.add_listener(port);
    server.run();
    server.on_client_connected.connect([&](wss::connection_ptr&) { ++connected; });

    // the first client is a bare socket, so that the test can reset it
    tcp::socket broken{ioc};
    broken.connect({boost::asio::ip::make_address("127.0.0.1"), port});
    boost::asio::write(broken, boost::asio::buffer(std::string{
        "GET / HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"}));
    ASSERT_TRUE(run_until(ioc, [&] { return connected == 1; }));

    wss::client client{ioc.get_executor()};
    client.async_connect("ws://127.0.0.1:" + std::to_string(port) + "/",
        [&](const boost::system::error_code& ec, wss::connection_ptr connection)
        {
            if (ec)
                return;
            client_connection = connection;
            client_connection->on_available.connect([&](wss::remote_signal_ptr remote)
            {
                if (remote->id() == signal.id())
                    announced = true;
            });
        });
    ASSERT_TRUE(run_until(ioc, [&] { return connected == 2 && client_connection; }));

    // the reset reaches the server's socket while the I/O context is not run, so the server's next write to it fails
    broken.set_option(tcp::socket::linger{true, 0});
    broken.close();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    server.add_local_signal(signal);
    EXPECT_TRUE(run_until(ioc, [&] { return announced; }));

    server.remove_local_signal(signal);
    client_connection->close();
    server.close();
    ioc.run_for(std::chrono::milliseconds(100));
}

// A constant-rule value is sent as the specification's entry, at the value index of its first sample, and the client of
// this library reads it at the domain value it holds from
TEST(Server, PublishesAConstantRuleValueAtTheValueIndexOfItsFirstSample)
{
    boost::asio::io_context ioc{1};
    wss::local_signal time{"/Time",
        wss::metadata_builder{"Time"}.data_type(wss::data_types::int64_t).linear_rule(0, 10).table("/Time").build()};
    wss::local_signal status{"/Status",
        wss::metadata_builder{"Status"}.data_type(wss::data_types::int64_t).constant_rule().table("/Time").build()};

    wss::server server{ioc.get_executor()};
    const auto port = free_port();
    server.add_listener(port);
    server.add_local_signal(time);
    server.add_local_signal(status);
    server.run();

    wss::connection_ptr connection;
    wss::remote_signal_ptr remote;
    bool subscribed = false;
    std::vector<std::tuple<std::int64_t, std::size_t, std::int64_t>> received;

    wss::client client{ioc.get_executor()};
    client.async_connect("ws://127.0.0.1:" + std::to_string(port) + "/",
        [&](const boost::system::error_code& ec, wss::connection_ptr connected)
        {
            if (ec)
                return;
            connection = connected;
            connection->on_available.connect([&](wss::remote_signal_ptr signal)
            {
                if (signal->id() != status.id())
                    return;
                remote = signal;
                remote->on_subscribed.connect([&] { subscribed = true; });
                remote->on_data_received.connect(
                    [&](std::int64_t domain_value, std::size_t sample_count, const void *value, std::size_t)
                    {
                        std::int64_t held;
                        std::memcpy(&held, value, sizeof(held));
                        received.emplace_back(domain_value, sample_count, held);
                    });
                remote->subscribe();
            });
        });
    ASSERT_TRUE(run_until(ioc, [&] { return subscribed; }));

    // 100 samples from 5000, the one sample that follows them, and 2 samples after a gap in the domain; the client is
    // not told how many samples a value holds for
    for (const auto& [domain_value, sample_count, value] : decltype(received){{5000, 100, 7}, {6000, 1, -3}, {9000, 2, 5}})
        status.publish_data(domain_value, sample_count, &value, sizeof(value));

    EXPECT_TRUE(run_until(ioc, [&] { return received.size() == 3; }));
    EXPECT_EQ(received, (decltype(received){{5000, 0, 7}, {6000, 0, -3}, {9000, 0, 5}}));

    connection->close();
    server.close();
    ioc.run_for(std::chrono::milliseconds(100));
}

// On the wire, the server announces API version 2.1.0 and sends each constant-rule value as the specification's entry:
// the 64-bit value index of its first sample, then the value
TEST(Server, SendsAConstantRuleValueAsAValueIndexAndTheValue)
{
    boost::asio::io_context ioc{1};
    wss::local_signal time{"/Time",
        wss::metadata_builder{"Time"}.data_type(wss::data_types::int64_t).linear_rule(0, 10).table("/Time").build()};
    wss::local_signal status{"/Status",
        wss::metadata_builder{"Status"}.data_type(wss::data_types::int64_t).constant_rule().table("/Time").build()};

    tcp::acceptor acceptor{ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    tcp::socket server_socket{ioc};
    tcp::socket peer_socket{ioc};
    peer_socket.connect(acceptor.local_endpoint());
    acceptor.accept(server_socket);

    auto connection = std::make_shared<wss::connection>(std::move(server_socket), false, "server");
    connection->add_local_signal(time);
    connection->add_local_signal(status);

    // a peer that records what the server sends
    auto peer = std::make_shared<wss::detail::peer>(std::move(peer_socket), true);
    std::string api_version;
    unsigned status_signo = 0;
    std::vector<std::vector<std::uint8_t>> status_data;
    peer->on_metadata_received.connect(
        [&](unsigned signo, const std::string& method, const nlohmann::json& params)
        {
            if (method == "apiVersion")
                api_version = params.value("version", std::string());
            else if (method == "subscribe" && params.value("signalId", std::string()) == status.id())
                status_signo = signo;
        });
    peer->on_data_received.connect(
        [&](unsigned signo, const std::uint8_t *data, std::size_t size)
        {
            if (signo && signo == status_signo)
                status_data.emplace_back(data, data + size);
        });

    connection->run();
    peer->run();
    ASSERT_TRUE(run_until(ioc, [&] { return !api_version.empty(); }));
    EXPECT_EQ(api_version, "2.1.0");

    peer->send_metadata(0, "request", {
        { "jsonrpc", "2.0" }, { "id", 1 }, { "method", "server.subscribe" }, { "params", { status.id() } } });
    ASSERT_TRUE(run_until(ioc, [&] { return status_signo != 0; }));

    // 100 samples of 7, then one of -3
    const std::int64_t first = 7, second = -3;
    status.publish_data(5000, 100, &first, sizeof(first));
    status.publish_data(6000, 1, &second, sizeof(second));
    ASSERT_TRUE(run_until(ioc, [&] { return status_data.size() == 2; }));

    const auto entry = [](std::uint64_t index, std::int64_t value)
    {
        std::vector<std::uint8_t> bytes(sizeof(index) + sizeof(value));
        index = boost::endian::native_to_little(index);
        value = boost::endian::native_to_little(value);
        std::memcpy(bytes.data(), &index, sizeof(index));
        std::memcpy(bytes.data() + sizeof(index), &value, sizeof(value));
        return bytes;
    };
    EXPECT_EQ(status_data[0], entry(0, 7));
    EXPECT_EQ(status_data[1], entry(100, -3));

    peer->stop();
    connection->close();
    ioc.run_for(std::chrono::milliseconds(100));
}

// The parser's error message quotes the body, so a body that is neither JSON nor UTF-8 must still get its error response
TEST(Server, AnswersAPostWhoseBodyIsNotUtf8)
{
    boost::asio::io_context ioc{1};
    const auto port = free_port();
    wss::server server{ioc.get_executor()};
    server.add_listener(port);
    server.run();

    tcp::socket socket{ioc};
    socket.connect({boost::asio::ip::make_address("127.0.0.1"), port});
    const std::string body{"\xac\xed\x00\x05", 4};
    boost::asio::write(socket, boost::asio::buffer(
        "POST / HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 4\r\n\r\n" + body));

    std::string response;
    char buffer[512];
    socket.async_read_some(boost::asio::buffer(buffer),
        [&](const boost::system::error_code& ec, std::size_t size)
        {
            if (!ec)
                response.assign(buffer, size);
        });
    ASSERT_NO_THROW(run_until(ioc, [&] { return !response.empty(); }));
    EXPECT_EQ(response.rfind("HTTP/1.1 500", 0), 0u) << response;

    socket.close();
    server.close();
    ioc.run_for(std::chrono::milliseconds(100));
}

// A command interface request whose params are not an object gets an error response
TEST(Server, AnswersARequestWhoseParamsAreNotAnObject)
{
    boost::asio::io_context ioc{1};
    tcp::acceptor acceptor{ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    tcp::socket client_socket{ioc};
    tcp::socket server_socket{ioc};
    client_socket.connect(acceptor.local_endpoint());
    acceptor.accept(server_socket);

    const auto server_connection = std::make_shared<wss::connection>(std::move(server_socket), false, "server");
    const auto client = std::make_shared<wss::detail::peer>(std::move(client_socket), true);
    nlohmann::json response;
    client->on_metadata_received.connect([&](unsigned, const std::string& method, const nlohmann::json& params)
    {
        if (method == "response")
            response = params;
    });
    server_connection->run();
    client->run();

    client->send_metadata(0, "request", "x");
    ASSERT_NO_THROW(run_until(ioc, [&] { return !response.is_null(); }));
    EXPECT_TRUE(response.contains("error")) << response;

    server_connection->close();
    ioc.run_for(std::chrono::milliseconds(100));
}

// A POST whose params nest deeper than the limit is rejected before anything copies it recursively
TEST(Server, RejectsAPostNestedTooDeeply)
{
    boost::asio::io_context ioc{1};
    const auto port = free_port();
    wss::server server{ioc.get_executor()};
    server.add_listener(port);
    server.run();

    tcp::socket socket{ioc};
    socket.connect({boost::asio::ip::make_address("127.0.0.1"), port});
    const std::string body = R"({"method":"x","params":)" + std::string(100000, '[') + std::string(100000, ']') + "}";
    boost::asio::write(socket, boost::asio::buffer(
        "POST / HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body));

    std::string response;
    char buffer[512];
    socket.async_read_some(boost::asio::buffer(buffer),
        [&](const boost::system::error_code& ec, std::size_t size)
        {
            if (!ec)
                response.assign(buffer, size);
        });
    ASSERT_NO_THROW(run_until(ioc, [&] { return !response.empty(); }));
    EXPECT_EQ(response.rfind("HTTP/1.1 400", 0), 0u) << response;

    socket.close();
    server.close();
    ioc.run_for(std::chrono::milliseconds(100));
}
