#pragma once

#include <cstdint>
#include <string>

#include <ws-streaming/metadata.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>

namespace wss::detail
{
    class linear_table
    {
        public:

            linear_table(const metadata& metadata);

            void update(const metadata& metadata);

            void update(const streaming_protocol::linear_payload& payload);

            std::int64_t driven_value() const noexcept;

            std::int64_t value_at(std::int64_t index) const noexcept;

            /**
             * Gets the index at which the table reaches the specified value, the inverse of value_at().
             * A value between two indexes gives the lower one. A table with a delta of 0 gives its index.
             */
            std::int64_t index_of(std::int64_t value) const noexcept;

            void set(std::int64_t index, std::int64_t value) noexcept;

            void drive_to(std::int64_t index) noexcept;

            std::int64_t driven_index() const noexcept;

            const std::string& id() const noexcept;

        private:

            std::string _id;
            std::int64_t _index = 0;
            std::int64_t _value = 0;
            std::int64_t _delta = 0;
            std::int64_t _driven_index = 0;
    };
}
