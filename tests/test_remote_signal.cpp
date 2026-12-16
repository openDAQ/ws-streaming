// Tests for the data handling of wss::detail::remote_signal_impl.

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/peer_features.hpp>
#include <ws-streaming/detail/remote_signal_impl.hpp>
#include <ws-streaming/detail/semver.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

using wss::detail::constant_layout;
using wss::detail::peer_features;
using wss::detail::remote_signal_impl;
using wss::detail::semver;

// A peer that announces no version or one below 2.0.0 follows the specification; API version 2 is this library,
// of which 2.0.x sends constant-rule data against the specification
TEST(PeerFeatures, AreDerivedFromTheAnnouncedApiVersion)
{
    for (const auto& version : std::initializer_list<std::optional<semver>>{ std::nullopt, semver(1, 2, 8) })
    {
        const auto features = peer_features::from_api_version(version);
        EXPECT_FALSE(features.bidirectional);
        EXPECT_EQ(features.constants_layout, constant_layout::indexed);
    }

    for (const auto& version : { semver(2, 0, 0), semver(2, 0, 7) })
    {
        const auto features = peer_features::from_api_version(version);
        EXPECT_TRUE(features.bidirectional);
        EXPECT_EQ(features.constants_layout, constant_layout::unindexed);
    }

    for (const auto& version : { semver(2, 1, 0), semver(2, 5, 1), semver(3, 0, 0) })
    {
        const auto features = peer_features::from_api_version(version);
        EXPECT_TRUE(features.bidirectional);
        EXPECT_EQ(features.constants_layout, constant_layout::indexed);
    }
}

// A constant-rule signal sends the value index of each change and the value from there on (the status signal of an HBK T100)
TEST(RemoteSignal, ConstantRuleEntryIsDeliveredAtTheDomainValueOfItsIndex)
{
    const auto features = std::make_shared<const peer_features>();

    // a linear time signal that has sample index 100 at 5000 and adds 10 per sample
    auto time = std::make_shared<remote_signal_impl>("time", features);
    time->handle_metadata("subscribe", nlohmann::json::object());
    time->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "linear" }, { "linear", { { "delta", 10 } } }, { "dataType", "uint64" } } },
    });
    const wss::detail::streaming_protocol::linear_payload start{100, 5000};
    time->handle_data(&start, sizeof(start));

    auto status = std::make_shared<remote_signal_impl>("status", features);
    status->on_table_sought.connect([time](const std::string&) { return time; });
    status->handle_metadata("subscribe", nlohmann::json::object());
    status->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "constant" }, { "dataType", "int64" } } },
    });

    std::vector<std::tuple<std::int64_t, std::size_t, std::int64_t>> received;
    status->on_data_received.connect(
        [&](std::int64_t domain_value, std::size_t sample_count, const void *value, std::size_t)
        {
            received.emplace_back(domain_value, sample_count, *static_cast<const std::int64_t *>(value));
        });

    // two entries: the value 7 from index 104 and the value -3 from index 110, for an untold number of samples
    const std::int64_t entries[] = {104, 7, 110, -3};
    status->handle_data(entries, sizeof(entries));

    EXPECT_EQ(received, (std::vector<std::tuple<std::int64_t, std::size_t, std::int64_t>>{{5040, 0, 7}, {5100, 0, -3}}));
}

// API version 2.0.x (this library, as in openDAQ servers with the modern LT streaming modules) sends the raw data of an openDAQ constant packet, against the specification;
// its values are delivered at their sample positions from the index the domain was driven to
TEST(RemoteSignal, ConstantRuleChangesWithoutAnIndexAreDeliveredAtTheirPositions)
{
    // a peer that announces API version 2.0.x
    const auto features = std::make_shared<const peer_features>(peer_features::from_api_version(semver(2, 0, 0)));

    // a linear time signal that has sample index 100 at 5000 and adds 10 per sample
    auto time = std::make_shared<remote_signal_impl>("time", features);
    time->handle_metadata("subscribe", nlohmann::json::object());
    time->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "linear" }, { "linear", { { "delta", 10 } } }, { "dataType", "uint64" } } },
    });
    const wss::detail::streaming_protocol::linear_payload start{100, 5000};
    time->handle_data(&start, sizeof(start));

    auto status = std::make_shared<remote_signal_impl>("status", features);
    status->on_table_sought.connect([time](const std::string&) { return time; });
    status->handle_metadata("subscribe", nlohmann::json::object());
    status->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "constant" }, { "dataType", "int32" } } },
    });

    std::vector<std::tuple<std::int64_t, std::size_t, std::int32_t>> received;
    status->on_data_received.connect(
        [&](std::int64_t domain_value, std::size_t sample_count, const void *value, std::size_t)
        {
            std::int32_t v;
            std::memcpy(&v, value, sizeof(v));
            received.emplace_back(domain_value, sample_count, v);
        });

    // the value 7 from the start of the packet, 3 from sample 5 and 2 from sample 8
    const std::int32_t packet[] = {7, 5, 3, 8, 2};
    status->handle_data(packet, sizeof(packet));

    EXPECT_EQ(received, (std::vector<std::tuple<std::int64_t, std::size_t, std::int32_t>>{{5000, 0, 7}, {5050, 0, 3}, {5080, 0, 2}}));
}

// A signal description without valueIndex starts the signal at the beginning of its table, also when an earlier
// description gave one (a device can describe the signal again after a resubscribe)
TEST(RemoteSignal, DescriptionWithoutValueIndexStartsAtTheBeginningOfTheTable)
{
    const auto features = std::make_shared<const peer_features>();

    // a linear time signal that has sample index 100 at 5000 and adds 10 per sample
    auto time = std::make_shared<remote_signal_impl>("time", features);
    time->handle_metadata("subscribe", nlohmann::json::object());
    time->handle_metadata("signal", {
        { "tableId", "table" },
        { "definition", { { "rule", "linear" }, { "linear", { { "delta", 10 } } }, { "dataType", "uint64" } } },
    });
    const wss::detail::streaming_protocol::linear_payload start{100, 5000};
    time->handle_data(&start, sizeof(start));

    auto value = std::make_shared<remote_signal_impl>("value", features);
    value->on_table_sought.connect([time](const std::string&) { return time; });
    value->handle_metadata("subscribe", nlohmann::json::object());

    std::vector<std::pair<std::int64_t, std::size_t>> received;
    value->on_data_received.connect(
        [&](std::int64_t domain_value, std::size_t sample_count, const void *, std::size_t)
        {
            received.emplace_back(domain_value, sample_count);
        });

    const nlohmann::json definition = { { "rule", "explicit" }, { "dataType", "int32" } };
    const std::int32_t samples[] = {1, 2};

    // first described from index 104, then described again without valueIndex
    value->handle_metadata("signal", { { "tableId", "table" }, { "valueIndex", 104 }, { "definition", definition } });
    value->handle_data(samples, sizeof(samples));
    value->handle_metadata("signal", { { "tableId", "table" }, { "definition", definition } });
    value->handle_data(samples, sizeof(samples));

    EXPECT_EQ(received, (std::vector<std::pair<std::int64_t, std::size_t>>{{5040, 2}, {4000, 2}}));
}
