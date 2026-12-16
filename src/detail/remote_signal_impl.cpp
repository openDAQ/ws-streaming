#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include <boost/endian/conversion.hpp>
#include <boost/multiprecision/cpp_int.hpp>

#include <nlohmann/json.hpp>

#include <ws-streaming/data_types.hpp>
#include <ws-streaming/endianness.hpp>
#include <ws-streaming/metadata_builder.hpp>
#include <ws-streaming/remote_signal.hpp>
#include <ws-streaming/rule_types.hpp>
#include <ws-streaming/detail/json.hpp>
#include <ws-streaming/detail/linear_table.hpp>
#include <ws-streaming/detail/remote_signal_impl.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

wss::detail::remote_signal_impl::remote_signal_impl(
        const std::string& id,
        std::shared_ptr<const peer_features> peer_features)
    : remote_signal(id)
    , _peer_features(std::move(peer_features))
{
}

void wss::detail::remote_signal_impl::subscribe()
{
    if (_subscription_count++ != 0)
        return;

    on_subscribe_requested();
}

void wss::detail::remote_signal_impl::unsubscribe()
{
    if (--_subscription_count != 0)
        return;

    on_unsubscribe_requested();
}

void wss::detail::remote_signal_impl::handle_data(
    const void *data,
    std::size_t size)
{
    if (!_is_subscribed)
        return;

    std::int64_t domain_value = 0;
    std::int64_t sample_count = 0;

    if (_tcp_delta)
    {
        if (_sample_size)
            sample_count = size / _sample_size;

        domain_value = _tcp_time;
        _tcp_time += _tcp_delta * sample_count;
    }

    else if (_table)
    {
        if (size >= sizeof(streaming_protocol::linear_payload))
            _table->update(*static_cast<const streaming_protocol::linear_payload *>(data));
    }

    else if (_is_explicit)
    {
        if (_sample_size)
            sample_count = size / _sample_size;
        else if (_metadata.data_type() == data_types::binary_t)
            sample_count = 1;

        auto domain_table = _domain_table.lock();
        if (domain_table)
            domain_value = domain_table->value_at(_value_index);

        _value_index += sample_count;

        if (domain_table)
            domain_table->drive_to(_value_index);
    }

    else if (_metadata.rule() == rule_types::constant_rule)
    {
        // no peer tells how many samples a value holds for, so each value goes out with a sample count of 0
        if (_peer_features->constants_layout == constant_layout::unindexed)
            handle_unindexed_constants(data, size);
        else
            handle_indexed_constants(data, size);

        return;
    }

    else
    {
        if (size >= _sample_size)
        {
            sample_count = 1;
            size = _sample_size;
        }

        if (auto domain_table = _domain_table.lock(); domain_table)
            domain_value = domain_table->driven_value();
    }

    on_data_received(
        domain_value,
        sample_count,
        data,
        size);
}

// the specification: each entry is the 64-bit value index from which the value holds, followed by the value.
// Example: the domain is linear with start 5000 at index 100 and delta 10.
// The payload [uint64 104][int32 7][uint64 110][int32 3] gives 7 at 5040 and 3 at 5100.
void wss::detail::remote_signal_impl::handle_indexed_constants(
    const void *data,
    std::size_t size)
{
    const auto *entry = static_cast<const std::uint8_t *>(data);
    const auto entry_size = sizeof(std::uint64_t) + _sample_size;
    auto domain_table = _domain_table.lock();

    for (; _sample_size && size >= entry_size; entry += entry_size, size -= entry_size)
    {
        std::uint64_t index;
        std::memcpy(&index, entry, sizeof(index));
        index = boost::endian::little_to_native(index);

        on_data_received(
            domain_table ? domain_table->value_at(static_cast<std::int64_t>(index)) : 0,
            0,
            entry + sizeof(index),
            _sample_size);
    }
}

// API version 2.0.x, against the specification: the raw data of an openDAQ constant packet,
// [value][uint32 position][value][uint32 position][value]..., where each position is the sample
// offset of a change from the start of the packet. The packet start is not sent, so it is taken
// to be the index the domain table has been driven to.
// Example: the domain is linear with start 5000 at index 100 and delta 10, and the value signals
// on it have driven it to index 120. The payload [int32 7][uint32 5][int32 3] gives 7 at
// 5000 + 20 * 10 = 5200 and 3 at 5000 + 25 * 10 = 5250.
void wss::detail::remote_signal_impl::handle_unindexed_constants(
    const void *data,
    std::size_t size)
{
    const auto *entry = static_cast<const std::uint8_t *>(data);
    auto domain_table = _domain_table.lock();
    const auto start = domain_table ? domain_table->driven_index() : 0;
    std::uint32_t position = 0;

    while (_sample_size && size >= _sample_size)
    {
        on_data_received(
            domain_table ? domain_table->value_at(start + position) : 0,
            0,
            entry,
            _sample_size);

        entry += _sample_size;
        size -= _sample_size;

        if (size < sizeof(position) + _sample_size)
            break;

        std::memcpy(&position, entry, sizeof(position));
        position = boost::endian::little_to_native(position);
        entry += sizeof(position);
        size -= sizeof(position);
    }
}

void wss::detail::remote_signal_impl::handle_metadata(
    const std::string& method,
    const nlohmann::json& params)
{
    if (method == "subscribe")
        handle_subscribe();

    else if (method == "unsubscribe")
        handle_unsubscribe();

    else if (method == "signal")
        handle_signal(params);

    else if (method == "signalRate")
        handle_signal_rate(params);

    else if (method == "data")
        handle_data(params);

    else if (method == "time")
        handle_time(params);
}

void wss::detail::remote_signal_impl::detach()
{
    if (_is_subscribed)
    {
        _is_subscribed = false;
        _signo = 0;

        on_unsubscribed();
    }

    on_unavailable();

    on_subscribed.disconnect_all_slots();
    on_unsubscribed.disconnect_all_slots();
    on_metadata_changed.disconnect_all_slots();
    on_data_received.disconnect_all_slots();
    on_unavailable.disconnect_all_slots();

    _domain_signal.reset();
}

void wss::detail::remote_signal_impl::signo(unsigned signo)
{
    _signo = signo;
}

const std::shared_ptr<wss::detail::linear_table>& wss::detail::remote_signal_impl::table() const noexcept
{
    return _table;
}

void wss::detail::remote_signal_impl::handle_subscribe()
{
    if (_is_subscribed)
        return;

    _is_subscribed = true;
    on_subscribed();
}

void wss::detail::remote_signal_impl::handle_unsubscribe()
{
    if (!_is_subscribed)
        return;

    _is_subscribed = false;
    on_unsubscribed();
}

void wss::detail::remote_signal_impl::handle_signal(
    const nlohmann::json& params)
{
    _metadata = wss::metadata(params);
    _sample_size = metadata().sample_size();

    if (_metadata.rule() == rule_types::linear_rule)
    {
        if (_table)
            _table->update(_metadata);
        else
            _table = std::make_shared<linear_table>(_metadata);
    }

    else
    {
        _table.reset();
    }

    _is_explicit = _metadata.rule() == rule_types::explicit_rule;
    // a description without valueIndex starts the signal at the beginning of its table (specification, "Signal Description")
    _value_index = _metadata.value_index().value_or(0);

    auto table_id = _metadata.table_id();

    if (!table_id.empty() && table_id != id())
    {
        _domain_signal = on_table_sought(table_id).value_or(nullptr);

        // A signal whose table id is an abstract name (not a signal id) can resolve to itself:
        // storing that shared_ptr would create a self-reference cycle and leak the object.
        if (_domain_signal.get() == this)
            _domain_signal.reset();

        if (_domain_signal)
            _domain_table = _domain_signal->_table;
        else
            _domain_table.reset();
    }

    else
    {
        _domain_signal.reset();
        _domain_table.reset();
    }

    on_metadata_changed();
}

void wss::detail::remote_signal_impl::handle_signal_rate(
    const nlohmann::json& params)
{
    _metadata = wss::metadata(
        metadata_builder{from_json, _metadata.json()}
            .tcp_signal_rate(params)
            .build());

    _tcp_delta = _metadata.tcp_signal_rate_ticks(1, 1000000000);

    on_metadata_changed();
}

void wss::detail::remote_signal_impl::handle_data(
    const nlohmann::json& params)
{
    _metadata = wss::metadata(
        metadata_builder{from_json, _metadata.json()}
            .data_type(json_ptr<std::string>(params, "/valueType", data_types::unknown_t))
            .endian(json_ptr<std::string>(params, "/endian", endianness::unknown))
            .build());

    _sample_size = metadata().sample_size();

    on_metadata_changed();
}

void wss::detail::remote_signal_impl::handle_time(
    const nlohmann::json& params)
{
    std::uint32_t seconds = detail::json_ptr(params, "/stamp/seconds", std::uint32_t{0});
    std::uint32_t fraction = detail::json_ptr(params, "/stamp/fraction", std::uint32_t{0});

    boost::multiprecision::cpp_int two_31 = 1;
    two_31 <<= 31;

    boost::multiprecision::cpp_rational y{two_31 + fraction, two_31 * 2};
    _tcp_time = static_cast<std::uint64_t>((y + seconds + 946684800) * 1000000000);
}
