#pragma once

#include <optional>

#include <ws-streaming/detail/semver.hpp>

namespace wss::detail
{
    /**
     * How a peer lays out the data of a constant-rule signal.
     * Both layouts do not tell how many samples a received value holds for.
     */
    enum class constant_layout
    {
        /**
         * The specification: each entry is the 64-bit value index from which the value holds,
         * followed by the value.
         */
        indexed,

        /**
         * API version 2.0.x (this library), against the specification: the raw data of an openDAQ constant
         * packet, which is the first value, then the sample position (uint32) and value of each change.
         */
        unindexed,
    };

    /**
     * The protocol behaviors of a peer, derived from the version it announces with "apiVersion".
     * This is the only place that interprets that version; everything else asks for a behavior.
     */
    struct peer_features
    {
        /**
         * Gets the protocol behaviors of a peer that announces the specified version.
         *
         * @param api_version The version the peer announced, or nullopt if it announced none or one that does not parse.
         *
         * @return The protocol behaviors of the peer.
         */
        static peer_features from_api_version(const std::optional<semver>& api_version) noexcept;

        /**
         * Whether the peer takes a hello ("apiVersion" and "init") from a client and exchanges
         * command interface requests in-band.
         */
        bool bidirectional = false;

        /**
         * How the peer lays out the data of a constant-rule signal.
         */
        constant_layout constants_layout = constant_layout::indexed;
    };
}
