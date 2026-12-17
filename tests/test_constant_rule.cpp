// Tests for publishing constant-rule signals with wss::server, in the layout of the specification.

#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <gtest/gtest.h>

#include <ws-streaming/client.hpp>
#include <ws-streaming/connection.hpp>
#include <ws-streaming/data_types.hpp>
#include <ws-streaming/local_signal.hpp>
#include <ws-streaming/metadata_builder.hpp>
#include <ws-streaming/remote_signal.hpp>
#include <ws-streaming/server.hpp>
#include <ws-streaming/detail/linear_table.hpp>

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

    // A server with a linear time signal (delta 10), a value signal and a constant-rule status signal of its table,
    // and a client connected to it
    struct ServerAndClient
    {
        boost::asio::io_context ioc{1};
        wss::local_signal time{"/Time", wss::metadata_builder{"Time"}
            .data_type(wss::data_types::int64_t).linear_rule(0, 10).table("/Time").build()};
        wss::local_signal value{"/Value", wss::metadata_builder{"Value"}
            .data_type(wss::data_types::real64_t).table("/Time").build()};
        wss::local_signal status{"/Status", wss::metadata_builder{"Status"}
            .data_type(wss::data_types::int32_t).constant_rule().table("/Time").build()};
        wss::server server{ioc.get_executor()};
        wss::client client{ioc.get_executor()};
        wss::connection_ptr connection;
        std::map<std::string, wss::remote_signal_ptr> remotes;
        std::vector<std::pair<std::int64_t, std::int32_t>> statusValues;  // domain value, value

        ServerAndClient()
        {
            const auto port = free_port();
            server.add_listener(port);
            server.add_local_signal(time);
            server.add_local_signal(value);
            server.add_local_signal(status);
            server.run();

            client.async_connect("ws://127.0.0.1:" + std::to_string(port) + "/",
                [this](const boost::system::error_code& ec, wss::connection_ptr c)
                {
                    if (ec)
                        return;
                    connection = c;
                    connection->on_available.connect([this](wss::remote_signal_ptr remote)
                    {
                        remotes[remote->id()] = remote;
                        if (remote->id() == "/Status")
                            remote->on_data_received.connect(
                                [this](std::int64_t domain_value, std::size_t, const void *data, std::size_t size)
                                {
                                    std::int32_t v = 0;
                                    if (size == sizeof(v))
                                        std::memcpy(&v, data, sizeof(v));
                                    statusValues.emplace_back(domain_value, v);
                                });
                    });
                });
        }

        ~ServerAndClient()
        {
            server.remove_local_signal(status);
            server.remove_local_signal(value);
            server.remove_local_signal(time);
            if (connection)
                connection->close();
            server.close();
            ioc.run_for(std::chrono::milliseconds(100));
        }

        bool subscribe(const std::string& id)
        {
            if (!run_until(ioc, [&] { return remotes.count(id) != 0; }))
                return false;
            remotes[id]->subscribe();
            return run_until(ioc, [&] { return remotes[id]->is_subscribed(); });
        }

        void publishValues(std::int64_t domainValue, std::size_t count)
        {
            const std::vector<double> samples(count, 1.0);
            value.publish_data(domainValue, count, samples.data(), samples.size() * sizeof(double));
        }

        void publishStatus(std::int64_t domainValue, std::int32_t v)
        {
            status.publish_constant_data(domainValue, &v, sizeof(v));
        }
    };
}

TEST(LinearTable, IndexOfIsTheInverseOfValueAt)
{
    wss::detail::linear_table table{wss::metadata_builder{"Time"}.linear_rule(0, 10).build()};
    table.set(100, 5000);

    EXPECT_EQ(table.index_of(5000), 100);
    EXPECT_EQ(table.index_of(5040), 104);
    EXPECT_EQ(table.index_of(5045), 104);   // between two indexes: the lower one
    EXPECT_EQ(table.index_of(4990), 99);
    EXPECT_EQ(table.index_of(4995), 99);
    for (std::int64_t index : { -3, 0, 99, 100, 250 })
        EXPECT_EQ(table.index_of(table.value_at(index)), index);
}

// Each value is sent once, with the value index from which it holds; the client reads it at the right domain value
TEST(ConstantRule, SendsEachChangedValueWithItsValueIndex)
{
    ServerAndClient t;
    ASSERT_TRUE(t.subscribe("/Value"));
    ASSERT_TRUE(t.subscribe("/Status"));

    t.publishValues(1000, 10);   // samples 1000 .. 1090
    t.publishStatus(1000, 7);
    t.publishStatus(1000, 7);    // the same value again: not sent
    t.publishStatus(1050, 3);
    t.publishValues(1100, 10);   // samples 1100 .. 1190
    t.publishStatus(1100, 3);    // the value of the next packet's first sample, unchanged: not sent
    t.publishStatus(1170, 9);

    const std::vector<std::pair<std::int64_t, std::int32_t>> expected{ { 1000, 7 }, { 1050, 3 }, { 1170, 9 } };
    EXPECT_TRUE(run_until(t.ioc, [&] { return t.statusValues.size() >= expected.size(); }));
    EXPECT_EQ(t.statusValues, expected);
}

// A client that subscribes again gets the current value with the next publish, even though it did not change
TEST(ConstantRule, SendsTheUnchangedValueAfterASubscribe)
{
    ServerAndClient t;
    ASSERT_TRUE(t.subscribe("/Value"));
    ASSERT_TRUE(t.subscribe("/Status"));

    t.publishValues(1000, 10);
    t.publishStatus(1000, 7);
    ASSERT_TRUE(run_until(t.ioc, [&] { return t.statusValues.size() == 1; }));

    t.remotes["/Status"]->unsubscribe();
    ASSERT_TRUE(run_until(t.ioc, [&] { return !t.remotes["/Status"]->is_subscribed(); }));
    ASSERT_TRUE(t.subscribe("/Status"));

    t.publishValues(1100, 10);
    t.publishStatus(1100, 7);

    const std::vector<std::pair<std::int64_t, std::int32_t>> expected{ { 1000, 7 }, { 1100, 7 } };
    EXPECT_TRUE(run_until(t.ioc, [&] { return t.statusValues.size() >= expected.size(); }));
    EXPECT_EQ(t.statusValues, expected);
}
