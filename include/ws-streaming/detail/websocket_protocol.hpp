#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

namespace wss::detail
{
    /**
     * Contains constants and other definitions related to the WebSocket protocol.
     */
    namespace websocket_protocol
    {
        /**
         * The maximum possible frame header size, in bytes.
         */
        constexpr std::size_t MAX_HEADER_SIZE = 14;

        /**
         * The magic key string to be used for calculating the value of the Sec-WebSocket-Accept
         * HTTP negotiation header.
         */
        constexpr const char MAGIC_KEY[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

        /**
         * Constants used in the WebSocket frame header to specify flags.
         */
        namespace flags
        {
            constexpr unsigned FIN = 0x80;  /**< Identifies the last fragment in a sequence. */
        }

        /**
         * Constants used to specify WebSocket operations (frame types).
         */
        namespace opcodes
        {
            constexpr unsigned TEXT = 1;    /**< Identifies a frame containing UTF-8 text. */
            constexpr unsigned BINARY = 2;  /**< Identifies a frame containing opaque binary data. */
            constexpr unsigned CLOSE = 8;   /**< Identifies a close frame. */
            constexpr unsigned PING = 9;    /**< Identifies a ping frame. */
            constexpr unsigned PONG = 10;   /**< Identifies a pong frame. */
        }

        /**
         * Populates a WebSocket frame header.
         *
         * @perfcrit This function is called once for every transmitted WebSocket frame.
         *
         * @param header A pointer to memory to populate with the header. The pointed-to area must
         *     be large enough to hold the largest possible header (MAX_HEADER_SIZE).
         * @param opcode The WebSocket opcode.
         * @param flags A combination of WebSocket flag values.
         * @param payload_size The size of the payload in bytes.
         * @param masked True for a frame that a client sends, which section 5.3 of RFC 6455
         *     requires to be masked. The masking key is zero, so the payload is sent as it is.
         *
         * @return The size of the generated header in bytes.
         */
        inline std::size_t generate_header(std::uint8_t *header,
            unsigned opcode, unsigned flags, std::size_t payload_size, bool masked = false)
        {
            header[0] = static_cast<std::uint8_t>(opcode | flags);
            std::uint64_t payload_size_64 = payload_size;
            std::size_t size = 2;

            if (payload_size <= 125)
            {
                header[1] = static_cast<std::uint8_t>(payload_size_64);
            }

            else if (payload_size_64 <= 65535)
            {
                header[1] = 126;
                header[2] = static_cast<std::uint8_t>(payload_size_64 >> 8);
                header[3] = static_cast<std::uint8_t>(payload_size_64);
                size = 4;
            }

            else
            {
                header[1] = 127;
                header[2] = static_cast<std::uint8_t>(payload_size_64 >> 56);
                header[3] = static_cast<std::uint8_t>(payload_size_64 >> 48);
                header[4] = static_cast<std::uint8_t>(payload_size_64 >> 40);
                header[5] = static_cast<std::uint8_t>(payload_size_64 >> 32);
                header[6] = static_cast<std::uint8_t>(payload_size_64 >> 24);
                header[7] = static_cast<std::uint8_t>(payload_size_64 >> 16);
                header[8] = static_cast<std::uint8_t>(payload_size_64 >> 8);
                header[9] = static_cast<std::uint8_t>(payload_size_64);
                size = 10;
            }

            if (masked)
            {
                header[1] |= 0x80;
                std::memset(header + size, 0, 4);
                size += 4;
            }

            return size;
        }

        /**
         * A structure containing values from a decoded WebSocket frame header. The
         * decode_header() function populates and returns an instance of this structure.
         */
        struct decoded_header
        {
            std::size_t header_size;                    /**< The size of the header in bytes. */
            unsigned flags;                             /**< The value of the header's flags vield. */
            unsigned opcode;                            /**< The value of the header's opcode field. */
            std::size_t payload_size;                   /**< The claimed payload size in bytes. */
            bool is_masked;                             /**< True if the payload data is masked. */
            std::array<std::uint8_t, 4> masking_key;    /**< The masking key, if the payload data is masked. */
        };

        /**
         * Decodes a WebSocket frame header.
         *
         * @param data A pointer to the WebSocket frame data. The data may be truncated; i.e., it
         *     is safe to call this function even if it's not known whether the data contains a
         *     complete and valid frame. In this case the returned decoded_header::header_size
         *     member is set to 0 (see the Returns description).
         * @param size The size of the data pointed to by @p data in bytes.
         *
         * @return A decoded_header structure containing the values of the header's fields. If the
         *     pointed-to data contains a complete frame (including payload), the returned
         *     decoded_header::header_size member is set to the actual size of the header. If the
         *     data is truncated, the returned decoded_header::header_size member is set to 0.
         */
        decoded_header decode_header(const std::uint8_t *data, std::size_t size) noexcept;

        /**
         * Calculates the correct Sec-WebSocket-Accept HTTP header value for an HTTP WebSocket
         * upgrade request.
         *
         * @param sec_websocket_key The value of the Sec-WebSocket-Key header provided by the
         *     client.
         *
         * @return The value of the Sec-WebSocket-Accept header which the server should return to
         *     the client.
         */
        std::string get_response_key(const std::string& sec_websocket_key);
    }
}
