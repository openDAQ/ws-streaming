#include <optional>

#include <ws-streaming/detail/peer_features.hpp>
#include <ws-streaming/detail/semver.hpp>

wss::detail::peer_features
wss::detail::peer_features::from_api_version(const std::optional<semver>& api_version) noexcept
{
    peer_features features;

    if (!api_version)
        return features;

    // API version 2 is this library, which sends a hello
    if (*api_version >= semver(2, 0, 0))
        features.bidirectional = true;

    // API version 2.0.x sends constant-rule data in the layout of an openDAQ constant packet; 2.1.0 is fixed and follows the specification
    if (*api_version >= semver(2, 0, 0) && *api_version < semver(2, 1, 0))
        features.constants_layout = constant_layout::unindexed;

    return features;
}
