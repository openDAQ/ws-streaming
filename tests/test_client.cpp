// Tests for establishing a connection with wss::client.

#include <chrono>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>

#include <gtest/gtest.h>

#include <ws-streaming/client.hpp>
#include <ws-streaming/connection.hpp>

using boost::asio::ip::tcp;

// The server resets the connection right after the upgrade. Where the socket then has no peer address any more (Linux),
// the connect handler reports the reset; where it keeps it (Windows), the connection reports it
TEST(Client, ReportsAConnectionResetRightAfterTheUpgrade)
{
    boost::asio::io_context server_ioc;
    tcp::acceptor acceptor{server_ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    std::promise<void> request_received;
    std::promise<void> client_paused;

    std::thread server{[&]
    {
        tcp::socket socket{server_ioc};
        acceptor.accept(socket);
        boost::asio::streambuf request;
        boost::asio::read_until(socket, request, "\r\n\r\n");
        request_received.set_value();
        client_paused.get_future().wait();

        boost::asio::write(socket, boost::asio::buffer(std::string{
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n\r\n"}));
        socket.set_option(tcp::socket::linger{true, 0});
        socket.close();
    }};

    boost::asio::io_context ioc;
    wss::client client{ioc.get_executor()};
    std::optional<boost::system::error_code> result;
    std::optional<boost::system::error_code> disconnected;
    wss::connection_ptr connection;
    client.async_connect(
        "ws://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/",
        [&](const boost::system::error_code& ec, wss::connection_ptr c)
        {
            result = ec;
            connection = c;
            if (connection)
                connection->on_disconnected.connect([&](const boost::system::error_code& close_ec) { disconnected = close_ec; });
        });

    // the client sends the request, then reads only once the response and the reset have both arrived
    auto received = request_received.get_future();
    while (received.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready)
        ioc.poll();
    client_paused.set_value();
    server.join();

    ioc.run_for(std::chrono::seconds(2));

    ASSERT_TRUE(result.has_value()) << "the connect handler was never called";
    if (!*result)
    {
        ASSERT_TRUE(disconnected.has_value()) << "the connection never reported the reset";
        EXPECT_TRUE(*disconnected);
    }
}

// Answers the upgrade of one client, sends it @p frames, and returns the first @p count bytes that the client then sends
static std::vector<unsigned char> first_bytes_from_client(const std::string& frames, std::size_t count, std::chrono::seconds timeout)
{
    boost::asio::io_context server_ioc;
    tcp::acceptor acceptor{server_ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    std::promise<std::vector<unsigned char>> sent;

    std::thread server{[&]
    {
        tcp::socket socket{server_ioc};
        acceptor.accept(socket);
        boost::asio::streambuf request;
        boost::asio::read_until(socket, request, "\r\n\r\n");
        boost::asio::write(socket, boost::asio::buffer(
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n\r\n" + frames));

        std::vector<unsigned char> bytes(count);
        boost::system::error_code ec;
        bytes.resize(boost::asio::read(socket, boost::asio::buffer(bytes), ec));
        sent.set_value(bytes);
    }};

    boost::asio::io_context ioc;
    wss::client client{ioc.get_executor()};
    wss::connection_ptr connection;
    client.async_connect(
        "ws://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/",
        [&](const boost::system::error_code&, wss::connection_ptr c) { connection = c; });

    auto received = sent.get_future();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (received.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready && std::chrono::steady_clock::now() < deadline)
        ioc.poll();

    // closing ends the read of a server that still waits for bytes
    if (connection)
        connection->close();
    ioc.run_for(std::chrono::seconds(1));
    server.join();
    return received.get();
}

// A client masks every frame that it sends: a device closes the connection on an unmasked one (CT3, digiBOX)
TEST(Client, MasksThePongThatAnswersAPing)
{
    // the server pings with the payload "hi"; the masking key is zero, so the pong carries the payload as it is
    const auto pong = first_bytes_from_client("\x89\x02hi", 8, std::chrono::seconds(5));
    EXPECT_EQ(pong, (std::vector<unsigned char>{0x8A, 0x82, 0, 0, 0, 0, 'h', 'i'}));
}

// A proxy in front of a device closes a stream that stays silent (the HBK T100 after 60 s), so an idle client sends pings
TEST(Client, SendsAPingWhileTheConnectionIsIdle)
{
    // the client sends nothing else to a peer that sends no greeting, so its first frame is the ping: masked, without a payload
    const auto ping = first_bytes_from_client("", 2, std::chrono::seconds(30));
    EXPECT_EQ(ping, (std::vector<unsigned char>{0x89, 0x80}));
}
