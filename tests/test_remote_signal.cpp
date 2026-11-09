// Tests for the data handling of wss::detail::remote_signal_impl.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/remote_signal_impl.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

using wss::detail::remote_signal_impl;

// A constant-rule signal sends the value index of each change and the value from there on (the status signal of an HBK T100)
TEST(RemoteSignal, ConstantRuleEntryIsDeliveredAtTheDomainValueOfItsIndex)
{
    // a linear time signal that has sample index 100 at 5000 and adds 10 per sample
    auto time = std::make_shared<remote_signal_impl>("time");
    time->handle_metadata("subscribe", nlohmann::json::object());
    time->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "linear" }, { "linear", { { "delta", 10 } } }, { "dataType", "uint64" } } },
    });
    const wss::detail::streaming_protocol::linear_payload start{100, 5000};
    time->handle_data(&start, sizeof(start));

    auto status = std::make_shared<remote_signal_impl>("status");
    status->on_table_sought.connect([time](const std::string&) { return time; });
    status->handle_metadata("subscribe", nlohmann::json::object());
    status->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "constant" }, { "dataType", "int64" } } },
    });

    std::vector<std::pair<std::int64_t, std::int64_t>> received;
    status->on_data_received.connect(
        [&](std::int64_t domain_value, std::size_t, const void *value, std::size_t)
        {
            received.emplace_back(domain_value, *static_cast<const std::int64_t *>(value));
        });

    // two entries: the value 7 from index 104 and the value -3 from index 110
    const std::int64_t entries[] = {104, 7, 110, -3};
    status->handle_data(entries, sizeof(entries));

    EXPECT_EQ(received, (std::vector<std::pair<std::int64_t, std::int64_t>>{{5040, 7}, {5100, -3}}));
}

// A peer of version 2 is this library, which sends a constant-rule value without a value index (openDAQ LT servers up to 4.0)
TEST(RemoteSignal, ConstantRuleValueWithoutAnIndexIsDeliveredAsItIs)
{
    auto signal = std::make_shared<remote_signal_impl>("constant");
    signal->handle_metadata("subscribe", nlohmann::json::object());
    signal->handle_metadata("signal", { { "definition", { { "rule", "constant" }, { "dataType", "int64" } } } });

    std::vector<std::int64_t> received;
    signal->on_data_received.connect(
        [&](std::int64_t, std::size_t, const void *value, std::size_t)
        {
            received.push_back(*static_cast<const std::int64_t *>(value));
        });

    const std::int64_t value = 7;
    signal->handle_data(&value, sizeof(value), false);

    EXPECT_EQ(received, std::vector<std::int64_t>{7});
}
