// Tests for the data handling of wss::detail::remote_signal_impl.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/remote_signal_impl.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

using wss::detail::remote_signal_impl;
using layout = remote_signal_impl::constant_layout;

namespace
{
    // the domain value, the sample count and the value of each call to on_data_received
    using received = std::vector<std::tuple<std::int64_t, std::size_t, std::int64_t>>;

    // What a 64-bit constant-rule signal delivers for a data packet; its linear time signal has index 100 at 5000 and adds 10 per sample
    received deliver(layout how, const void *data, std::size_t size)
    {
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

        received result;
        status->on_data_received.connect(
            [&](std::int64_t domain_value, std::size_t sample_count, const void *value, std::size_t)
            {
                std::int64_t held;
                std::memcpy(&held, value, sizeof(held));
                result.emplace_back(domain_value, sample_count, held);
            });

        status->handle_data(data, size, how);
        return result;
    }
}

// A constant-rule signal sends the value index of each change and the value from there on (the status signal of an HBK T100)
TEST(RemoteSignal, ConstantRuleEntryIsDeliveredAtTheDomainValueOfItsIndex)
{
    // the value 7 from index 104 and the value -3 from index 110; nothing tells how many samples they hold for
    const std::int64_t entries[] = {104, 7, 110, -3};

    EXPECT_EQ(deliver(layout::indexed, entries, sizeof(entries)), (received{{5040, 0, 7}, {5100, 0, -3}}));
}

// Version 2.1 of this library repeats a value at the last sample it holds for, which tells the sample count
TEST(RemoteSignal, ConstantRuleEntriesThatRepeatAValueAreOneBlock)
{
    // the value 7 for the samples 100 to 104 and the value -3 for the sample 105
    const std::int64_t entries[] = {100, 7, 104, 7, 105, -3};

    EXPECT_EQ(deliver(layout::blocks, entries, sizeof(entries)), (received{{5000, 5, 7}, {5050, 1, -3}}));
}

// Version 2.0 of this library sends an openDAQ constant packet as it is (openDAQ LT servers up to 4.0)
TEST(RemoteSignal, ConstantRulePacketWithoutIndicesIsDeliveredAtItsSamplePositions)
{
#pragma pack(push, 1)
    // the value 7 from the block's first sample and the value -3 from its fourth
    const struct { std::int64_t first; std::uint32_t position; std::int64_t value; } packet{7, 3, -3};
#pragma pack(pop)

    EXPECT_EQ(deliver(layout::unindexed, &packet, sizeof(packet)), (received{{5000, 0, 7}, {5030, 0, -3}}));
}
