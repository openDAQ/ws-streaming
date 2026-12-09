#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_cat.hpp>
#include <boost/beast/core/buffers_suffix.hpp>
#include <boost/signals2/signal.hpp>
#include <boost/system/error_code.hpp>

#include <nlohmann/json.hpp>

#include <ws-streaming/detail/base_peer.hpp>
#include <ws-streaming/detail/dynamic_buffer.hpp>
#include <ws-streaming/detail/streaming_protocol.hpp>
#include <ws-streaming/detail/websocket_protocol.hpp>

namespace wss::detail
{
    /**
     * Implements the transport layer of a WebSocket Streaming Protocol connection to a remote
     * peer. Transport connections are symmetric, and support asynchronous, bidirectional exchange
     * of WebSocket Streaming Protocol packets. To send packets, callers use the send_data() and
     * send_metadata() functions. To receive packets, callers connect to the on_data_received and
     * on_metadata_received signals. The on_closed signal can be used to detect when the
     * connection has been closed, either gracefully or due to an error.
     *
     * Peer objects are constructed with, and take ownership of, a connected Boost.Asio socket,
     * and must always be managed by a std::shared_ptr, following the normal Boost.Asio pattern.
     * When run() is called, the peer object performs asynchronous I/O operations using the
     * execution context of the provided socket. This execution context must provide sequential
     * execution, i.e. in the terminology of Boost.Asio, it must be an explicit or implicit
     * strand. In addition, the caller must ensure no member functions are called concurrently
     * with each other or with an asynchronous completion handler. More explicitly stated, this
     * class is not thread-safe.
     *
     * Because peer objects must always be managed by a std::shared_ptr, a caller cannot directly
     * destroy a peer object. Calling the stop() function begins the process of destroying a peer:
     * all pending asynchronous I/O operations are canceled, and the on_closed signal is raised.
     * The peer is then destroyed when the caller releases all shared-pointer references to it and
     * once all asynchronous completion handlers have been called.
     *
     * @todo This class is coupled with boost::asio::tcp and cannot currently be used with other
     *     stream socket types such as UNIX domain sockets. It should either be templated or use a
     *     polymorphic socket adapter so it can work with any stream socket type.
     */
    class peer : public base_peer
    {
        public:

            /**
             * Constructs a peer object, taking ownership of the specified socket. No asynchronous
             * operations are started until run() is called. Asynchronous socket operations will
             * be dispatched using the socket's execution context.
             *
             * @param socket A socket, which the constructed object takes ownership of. The socket
             *     should be connected to the remote peer.
             * @param is_client True if this object should act as a client. This determines
             *     whether transmitted WebSocket frames are masked according to section 5.3 of RFC
             *     6455.
             * @param use_tcp_protocol True to use the direct TCP protocol instead of the
             *     WebSocket-based protocol.
             * @param rx_buffer_size The maximum size of the receive buffer. The buffer starts out
             *     small and grows on demand up to this size, so the value sets an upper bound on
             *     the size of frames the peer can receive: larger frames will result in an error
             *     and cause the connection to be closed. Memory is only committed as incoming
             *     traffic actually requires it, which matters when many connections are open at
             *     once. Once grown, the buffer is not shrunk again for the lifetime of the peer.
             *     The specified value does not include the operating system's internal receive
             *     buffer.
             * @param tx_buffer_size The desired size of the transmit buffer. The transmit buffer
             *     does not grow, so this value sets an upper bound on the size of frames the peer
             *     can transmit: larger frames will result in an error and cause the connection to
             *     be closed. For maximum performance, the implementation will place as much as
             *     possible of the requested size in the operating system's internal transmit
             *     buffer, because this minimizes the likelihood of needing to additionally buffer
             *     data in user-space. Increasing the operating system's configured maximum
             *     transmit buffer size can often significantly improve performance.
             *
             * @throws boost::system::system_error The socket could not be placed into
             *     non-blocking mode.
             */
            peer(
                boost::asio::ip::tcp::socket&& socket,
                bool is_client,
                bool use_tcp_protocol = false,
                std::size_t rx_buffer_size = 1024 * 1024,
                std::size_t tx_buffer_size = 32 * 1024 * 1024);

            /**
             * Asynchronously sends signal data to the remote peer. This function directly
             * supports scatter-gather operations with no additional copy steps.
             *
             * @tparam ConstBufferSequence A type that satisfies the Boost.Asio requirements for
             *     a sequence of immutable buffers.
             *
             * @param signo The signal number to which the data applies.
             * @param data A sequence of Boost.Asio buffer descriptors for the data to send.
             */
            void send_data(
                unsigned signo,
                const boost::asio::const_buffer& data) override
            {
                send_packet(
                    signo,
                    detail::streaming_protocol::packet_type::DATA,
                    data,
                    std::nullopt);
            }

            /**
             * Asynchronously sends JSON-RPC metadata to the remote peer.
             *
             * @param signo The signal number to which the metadata applies, or zero for global
             *     metadata.
             * @param method The metadata method name.
             * @param params A JSON value containing the metadata parameters.
             */
            void send_metadata(
                unsigned signo,
                const std::string& method,
                const nlohmann::json& params) override;

            /**
             * Gets the underlying socket.
             *
             * @return The underlying socket.
             */
            boost::asio::ip::tcp::socket& socket() override
            {
                return _socket;
            }

        private:

            void set_send_buffer_size(std::size_t size);

            void do_read() override;
            void shutdown_and_close() override;
            void send_control_frame(
                unsigned opcode,
                const boost::asio::const_buffer& payload,
                std::size_t size,
                bool shutdown_after) override;

            void do_wait_tx();

            void finish_wait_rx(const boost::system::error_code& wait_ec);
            void finish_wait_tx(const boost::system::error_code& wait_ec);

            template <typename ConstBufferSequence>
            void send_packet(
                unsigned signo,
                unsigned type,
                const ConstBufferSequence& payload,
                const std::optional<std::size_t>& payload_size)
            {
                std::array<std::uint8_t, detail::streaming_protocol::MAX_HEADER_SIZE> streaming_header;

                std::size_t calculated_payload_size
                    = payload_size.has_value()
                        ? payload_size.value()
                        : boost::asio::buffer_size(payload);

                auto streaming_header_size = detail::streaming_protocol::generate_header(
                    streaming_header.data(),
                    signo,
                    type,
                    calculated_payload_size);

                if (_use_tcp_protocol)
                    write(
                        boost::beast::buffers_cat(
                            boost::asio::buffer(
                                streaming_header.data(),
                                streaming_header_size),
                            payload),
                        streaming_header_size + calculated_payload_size,
                        false);
                else
                    send_websocket_frame(
                        detail::websocket_protocol::opcodes::BINARY,
                        boost::beast::buffers_cat(
                            boost::asio::buffer(
                                streaming_header.data(),
                                streaming_header_size),
                            payload),
                        streaming_header_size + calculated_payload_size);
            }

            template <typename ConstBufferSequence>
            void send_websocket_frame(
                unsigned opcode,
                const ConstBufferSequence& payload,
                const std::optional<std::size_t>& payload_size,
                bool do_shutdown_after = false)
            {
                std::array<std::uint8_t, detail::websocket_protocol::MAX_HEADER_SIZE> ws_header;

                std::size_t calculated_payload_size
                    = payload_size.has_value()
                        ? payload_size.value()
                        : boost::asio::buffer_size(payload);

                auto ws_header_size = detail::websocket_protocol::generate_header(
                    ws_header.data(),
                    opcode,
                    detail::websocket_protocol::flags::FIN,
                    calculated_payload_size,
                    _is_client);

                write(
                    boost::beast::buffers_cat(
                        boost::asio::buffer(
                            ws_header.data(),
                            ws_header_size),
                        payload),
                    ws_header_size + calculated_payload_size,
                    do_shutdown_after);
            }

            template <typename ConstBufferSequence>
            void write(
                const ConstBufferSequence& buffers,
                const std::optional<std::size_t>& size,
                bool do_shutdown_after)
            {
                std::size_t calculated_size
                    = size.has_value()
                        ? size.value()
                        : boost::asio::buffer_size(buffers);

                // If we already have user-space buffered data and are waiting for the socket to
                // become writeable, we just need to add the additional data to the user-space
                // buffer; the wait completion handler will see the additional data along with
                // whatever was previously buffered.
                if (_waiting_tx)
                    return enqueue(buffers, calculated_size, do_shutdown_after);

                // Otherwise, send as much as we can synchronously.
                boost::system::error_code send_ec;
                std::size_t bytes_sent = _socket.send(buffers, 0, send_ec);

                // Did a genuine error occur?
                if (send_ec && send_ec != boost::asio::error::would_block)
                    return close(send_ec);

                // Did we synchronously send all the requested data?
                if (bytes_sent == calculated_size)
                {
                    if (do_shutdown_after)
                        return close();
                    return;
                }

                // There is leftover data that could not be sent synchronously. Buffer up the
                // remaining data and start an asynchronous wait for the socket to become
                // writeable.
                boost::beast::buffers_suffix suffix{buffers};
                suffix.consume(bytes_sent);
                return enqueue(suffix, calculated_size - bytes_sent, do_shutdown_after);
            }

            template <typename ConstBufferSequence>
            void enqueue(
                const ConstBufferSequence& buffers,
                std::size_t size,
                bool do_shutdown_after)
            {
                // If the buffer could not take everything, the frame stream would be truncated,
                // so the connection cannot continue.
                if (_tx_buffer.write(buffers) < size)
                    return close(boost::asio::error::no_buffer_space);

                if (do_shutdown_after)
                    _shutdown_when_empty = true;

                if (!_waiting_tx)
                    do_wait_tx();
            }

        private:

            boost::asio::ip::tcp::socket _socket;

            detail::dynamic_buffer _tx_buffer;

            bool _waiting_tx = false;
            bool _shutdown_when_empty = false;

            boost::system::error_code _close_ec;
    };
}
