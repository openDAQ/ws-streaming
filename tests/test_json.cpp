// Tests for the JSON helpers in wss::detail.

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/json.hpp>

// MessagePack nested deeper than the limit is rejected before from_msgpack, which recurses once per level, parses it
TEST(Json, RejectsMsgpackNestedTooDeeply)
{
    // fixarray of one element per level, around nil
    std::vector<std::uint8_t> msgpack(100000, 0x91);
    msgpack.push_back(0xc0);
    EXPECT_FALSE(wss::detail::is_json_depth_within_limit(msgpack.begin(), msgpack.end(), nlohmann::json::input_format_t::msgpack));

    std::vector<std::uint8_t> shallow(wss::detail::max_json_depth, 0x91);
    shallow.push_back(0xc0);
    EXPECT_TRUE(wss::detail::is_json_depth_within_limit(shallow.begin(), shallow.end(), nlohmann::json::input_format_t::msgpack));
}
