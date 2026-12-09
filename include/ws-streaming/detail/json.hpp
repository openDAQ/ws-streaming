#pragma once

#include <cstddef>
#include <string>

#include <nlohmann/json.hpp>

namespace wss::detail
{
    /**
     * Accesses a sub-value inside a JSON value, returning a default value if the specified
     * sub-value does not exist or its own type is incompatible.
     *
     * @tparam Value The type of the value to return.
     *
     * @param json The JSON value to consider.
     * @param json_ptr The JSON Pointer path to the desired sub-value.
     * @param fallback The fallback value to return if the access is not successful.
     *
     * @return The converted value of the sub-value, or @p fallback if not successful.
     */
    template <typename Value>
    Value json_ptr(const nlohmann::json& json, const std::string& json_ptr, const Value& fallback)
    {
        try
        {
            return json.value<nlohmann::json>(
                    nlohmann::json::json_pointer(json_ptr),
                    nullptr)
                .get<Value>();
        }

        catch (const nlohmann::json::type_error&)
        {
            return fallback;
        }
    }

    /**
     * The deepest nesting of objects and arrays accepted from a peer. Parsing MessagePack and
     * copying a JSON value recurse once per level, so deeper input could overflow the stack.
     */
    constexpr std::size_t max_json_depth = 64;

    /**
     * Checks that JSON or MessagePack input nests objects and arrays no deeper than
     * max_json_depth. Invalid input passes, so that parsing it reports the error.
     *
     * @param first An iterator to the first byte of the input.
     * @param last An iterator past the last byte of the input.
     * @param format The format of the input.
     *
     * @return False if the input is nested deeper than max_json_depth.
     */
    template <typename Iterator>
    bool is_json_depth_within_limit(Iterator first, Iterator last, nlohmann::json::input_format_t format)
    {
        struct depth_counter : nlohmann::json_sax<nlohmann::json>
        {
            std::size_t depth = 0;
            bool too_deep = false;

            bool enter()
            {
                too_deep = ++depth > max_json_depth;
                return !too_deep;
            }

            bool null() override { return true; }
            bool boolean(bool) override { return true; }
            bool number_integer(number_integer_t) override { return true; }
            bool number_unsigned(number_unsigned_t) override { return true; }
            bool number_float(number_float_t, const string_t&) override { return true; }
            bool string(string_t&) override { return true; }
            bool binary(binary_t&) override { return true; }
            bool start_object(std::size_t) override { return enter(); }
            bool key(string_t&) override { return true; }
            bool end_object() override { --depth; return true; }
            bool start_array(std::size_t) override { return enter(); }
            bool end_array() override { --depth; return true; }
            bool parse_error(std::size_t, const std::string&, const nlohmann::json::exception&) override { return false; }
        } counter;

        // Returning false from start_object or start_array stops the parser before it recurses deeper
        nlohmann::json::sax_parse(first, last, &counter, format);
        return !counter.too_deep;
    }
}
