#include "Networking/Connection.hpp"

#include "gtest/gtest.h"

#include <array>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <cstddef>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "Networking/ConnectionManager.hpp"
#include "Protocol/Http/HttpProtocolSession.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Protocol/Http/HttpRouter.hpp"
#include "Support/Async.hpp"
#include "Support/Http.hpp"

namespace Flux::Test
{
    namespace
    {
        using Tcp = boost::asio::ip::tcp;
        using namespace std::chrono_literals;
        namespace Http = boost::beast::http;
        constexpr std::size_t PayloadPatternPeriod = 251;

        class ThrowingProtocolSession final : public IProtocolSession
        {
        public:
            auto OnBytes(std::span<const std::byte>) -> bool override
            {
                throw std::runtime_error("protocol callback failed");
            }
        };

        class ConnectionTest : public testing::Test
        {
        protected:
            boost::asio::io_context _context;
            boost::asio::strand<boost::asio::io_context::executor_type>
                _strand = boost::asio::make_strand(_context);
            ConnectionManager _manager {1};
            Tcp::socket _peer {_context};
            ConnectionManager::ConnectionPtr _connection;

            auto SetUp() -> void override
            {
                Tcp::acceptor listener(_context, {boost::asio::ip::address_v4::loopback(), 0});
                _peer.connect(listener.local_endpoint());
                Tcp::socket socket(_strand);
                listener.accept(socket);
                auto result = _manager.CreateConnection(std::move(socket));
                ASSERT_TRUE(result.has_value());
                _connection = std::move(*result);
                ASSERT_NE(_connection, nullptr);
            }

            auto TearDown() -> void override
            {
                if (_connection)
                {
                    EXPECT_TRUE(AwaitFuture(_context, _connection->AsyncClose()).has_value());
                }
                _context.restart();
                _context.poll();
            }

            auto Start() -> void
            {
                ASSERT_TRUE(AwaitFuture(_context, _connection->AsyncStart()).has_value());
            }
        };

        class HttpConnectionTest : public testing::Test
        {
        protected:
            boost::asio::io_context _context;
            boost::asio::strand<boost::asio::io_context::executor_type>
                _strand = boost::asio::make_strand(_context);
            std::shared_ptr<HttpRouter> _router = std::make_shared<HttpRouter>();
            ConnectionManager _manager {1,
                                        ConnectionOptions(),
                                        [router = _router] -> std::unique_ptr<IProtocolSession> {
                                            return std::make_unique<HttpProtocolSession>(router);
                                        }};
            Tcp::socket _peer {_context};
            boost::beast::flat_buffer _readBuffer;
            ConnectionManager::ConnectionPtr _connection;

            auto SetUp() -> void override
            {
                const HttpHandler handler = [](const HttpRequest&, HttpResponse& response) -> void {
                    response.Ok().Body("response body");
                };
                for (const auto path : {"/first", "/second", "/body"})
                    (void)_router->AddRoute({.Method = HttpMethod::Get, .Path = path}, handler);
                (void)_router->AddRoute({.Method = HttpMethod::Head, .Path = "/head"}, handler);

                Tcp::acceptor listener(_context, {boost::asio::ip::address_v4::loopback(), 0});
                _peer.connect(listener.local_endpoint());
                Tcp::socket socket(_strand);
                listener.accept(socket);
                auto result = _manager.CreateConnection(std::move(socket));
                ASSERT_TRUE(result.has_value());
                _connection = std::move(*result);
                ASSERT_TRUE(AwaitFuture(_context, _connection->AsyncStart()).has_value());
            }

            auto TearDown() -> void override
            {
                if (_connection)
                {
                    EXPECT_TRUE(AwaitFuture(_context, _connection->AsyncClose()).has_value());
                }
            }

            auto SendRequest(const std::string_view request) -> void
            {
                auto write = boost::asio::async_write(_peer,
                                                      boost::asio::buffer(request),
                                                      boost::asio::use_future);
                EXPECT_EQ(AwaitFuture(_context, std::move(write)), request.size());
            }

            auto ReadResponse(const bool head = false) -> Http::response<Http::string_body>
            {
                Http::response_parser<Http::string_body> parser;
                parser.skip(head);
                auto read = Http::async_read(_peer, _readBuffer, parser, boost::asio::use_future);
                (void)AwaitFuture(_context, std::move(read));
                return parser.release();
            }

            auto PeerClosed() -> bool
            {
                std::array<std::byte, 1> data {};
                auto read = _peer.async_read_some(boost::asio::buffer(data),
                                                  boost::asio::use_future);
                try
                {
                    return AwaitFuture(_context, std::move(read)) == 0;
                }
                catch (const boost::system::system_error& error)
                {
                    return error.code() == boost::asio::error::eof;
                }
                catch (const std::runtime_error&)
                {
                    return false;
                }
            }
        };
    }   // namespace

    TEST_F(HttpConnectionTest, Http10ResponseUsesRequestVersionAndClosesByDefault)
    {
        SendRequest("GET /first HTTP/1.0\r\n\r\n");

        const auto response = ReadResponse();
        EXPECT_EQ(response.version(), 10U);
        EXPECT_FALSE(response.keep_alive());
        EXPECT_EQ(response.body(), "response body");
        EXPECT_TRUE(PeerClosed());
    }

    TEST_F(HttpConnectionTest, Http11KeepAliveSupportsAnotherRequest)
    {
        SendRequest("GET /first HTTP/1.1\r\nHost: example.com\r\n\r\n");
        const auto firstResponse = ReadResponse();
        ASSERT_EQ(firstResponse.version(), 11U);
        ASSERT_TRUE(firstResponse.keep_alive());
        EXPECT_EQ(firstResponse.body(), "response body");

        SendRequest("GET /second HTTP/1.1\r\nHost: example.com\r\n\r\n");
        const auto secondResponse = ReadResponse();
        EXPECT_EQ(secondResponse.version(), 11U);
        EXPECT_TRUE(secondResponse.keep_alive());
        EXPECT_EQ(secondResponse.body(), "response body");
    }

    TEST_F(HttpConnectionTest, Http10KeepAliveSupportsAnotherRequest)
    {
        SendRequest("GET /first HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
        const auto firstResponse = ReadResponse();
        ASSERT_EQ(firstResponse.version(), 10U);
        ASSERT_TRUE(firstResponse.keep_alive());
        EXPECT_EQ(firstResponse.body(), "response body");

        SendRequest("GET /second HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
        const auto secondResponse = ReadResponse();
        EXPECT_EQ(secondResponse.version(), 10U);
        EXPECT_TRUE(secondResponse.keep_alive());
        EXPECT_EQ(secondResponse.body(), "response body");
    }

    TEST_F(HttpConnectionTest, ExplicitConnectionCloseClosesAfterResponse)
    {
        SendRequest("GET /first HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n"
                    "GET /second HTTP/1.1\r\nHost: example.com\r\n\r\n");

        const auto response = ReadResponse();
        EXPECT_EQ(response.version(), 11U);
        EXPECT_FALSE(response.keep_alive());
        EXPECT_EQ(response.body(), "response body");
        EXPECT_TRUE(PeerClosed());
    }

    TEST_F(HttpConnectionTest, HeadResponseOmitsBodyAndKeepsConnectionUsable)
    {
        SendRequest("HEAD /head HTTP/1.1\r\nHost: example.com\r\n\r\n");

        const auto headResponse = ReadResponse(true);
        ASSERT_EQ(headResponse.version(), 11U);
        EXPECT_EQ(headResponse[Http::field::content_length], "13");
        EXPECT_TRUE(headResponse.body().empty());

        SendRequest("GET /body HTTP/1.1\r\nHost: example.com\r\n\r\n");
        const auto getResponse = ReadResponse();
        EXPECT_EQ(getResponse.body(), "response body");
    }

    TEST_F(ConnectionTest, RejectsSendBeforeStartIncludingEmptyPayload)
    {
        for (auto data : {std::vector<std::byte> {}, std::vector {std::byte {1}}})
        {
            const auto result = AwaitFuture(_context, _connection->Send(std::move(data)));
            ASSERT_FALSE(result.has_value());
            EXPECT_EQ(result.error(), MakeErrorCode(Error::ConnectionNotStarted));
        }
    }

    TEST_F(ConnectionTest, ConfigurationAccessorsPreserveZeroOneAndMaximumValues)
    {
        for (constexpr auto maximum = std::numeric_limits<std::size_t>::max();
             const auto value : {std::size_t {0}, std::size_t {1}, maximum})
        {
            SCOPED_TRACE(value);
            _connection->SetMaxRequestSize(value);
            _connection->SetMaxSendQueue(value);
            EXPECT_EQ(_connection->GetMaxRequestSize(), value);
            EXPECT_EQ(_connection->GetMaxSendQueue(), value);
        }
    }

    TEST_F(ConnectionTest, StartIsQueuedAndRepeatedStartIsRejected)
    {
        auto started = _connection->AsyncStart();
        EXPECT_EQ(started.wait_for(0s), std::future_status::timeout);
        ASSERT_TRUE(AwaitFuture(_context, std::move(started)).has_value());
        const auto repeated = AwaitFuture(_context, _connection->AsyncStart());
        ASSERT_FALSE(repeated.has_value());
        EXPECT_EQ(repeated.error(), MakeErrorCode(Error::ConnectionAlreadyStarted));
    }

    TEST_F(ConnectionTest, CommandsCompleteInlineOnTheConnectionStrand)
    {
        OnExecutor(_context, _strand, [&] -> void {
            auto started = _connection->AsyncStart();
            ASSERT_EQ(started.wait_for(0s), std::future_status::ready);
            EXPECT_TRUE(started.get().has_value());
            auto sent = _connection->Send({});
            ASSERT_EQ(sent.wait_for(0s), std::future_status::ready);
            EXPECT_TRUE(sent.get().has_value());
            auto closed = _connection->AsyncClose();
            ASSERT_EQ(closed.wait_for(0s), std::future_status::ready);
            EXPECT_TRUE(closed.get().has_value());
        });
    }

    TEST_F(ConnectionTest, QueuedCommandsObserveLifecycleOrder)
    {
        auto beforeStart = _connection->Send({});
        auto started = _connection->AsyncStart();
        auto afterStart = _connection->Send({});
        auto closed = _connection->AsyncClose();
        auto afterClose = _connection->Send({std::byte {1}});
        EXPECT_EQ(beforeStart.wait_for(0s), std::future_status::timeout);
        EXPECT_EQ(started.wait_for(0s), std::future_status::timeout);
        EXPECT_EQ(afterStart.wait_for(0s), std::future_status::timeout);
        EXPECT_EQ(closed.wait_for(0s), std::future_status::timeout);
        EXPECT_EQ(afterClose.wait_for(0s), std::future_status::timeout);

        const auto earlySend = AwaitFuture(_context, std::move(beforeStart));
        ASSERT_FALSE(earlySend.has_value());
        EXPECT_EQ(earlySend.error(), MakeErrorCode(Error::ConnectionNotStarted));
        EXPECT_TRUE(AwaitFuture(_context, std::move(started)).has_value());
        EXPECT_TRUE(AwaitFuture(_context, std::move(afterStart)).has_value());
        EXPECT_TRUE(AwaitFuture(_context, std::move(closed)).has_value());
        const auto lateSend = AwaitFuture(_context, std::move(afterClose));
        ASSERT_FALSE(lateSend.has_value());
        EXPECT_EQ(lateSend.error(), MakeErrorCode(Error::ConnectionClosed));
    }

    TEST_F(ConnectionTest, EmptySendSucceedsAndDoesNotPreventNextWrite)
    {
        Start();
        ASSERT_TRUE(AwaitFuture(_context, _connection->Send({})).has_value());
        const std::vector expected {std::byte {12}, std::byte {34}};
        std::vector<std::byte> received(expected.size());
        auto read = boost::asio::async_read(_peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        EXPECT_TRUE(AwaitFuture(_context, _connection->Send(std::vector(expected))).has_value());
        EXPECT_EQ(AwaitFuture(_context, std::move(read)), expected.size());
        EXPECT_EQ(received, expected);
    }

    TEST_F(ConnectionTest, QueuedWritesPreserveOrderAndOwnMovedPayloads)
    {
        Start();
        std::vector<std::byte> expected;
        std::vector<std::vector<std::byte>> messages;
        constexpr unsigned char messageCount = 8;
        constexpr std::size_t messageSize = (1024 * 1024) + 17;
        _connection->SetMaxSendQueue(messageCount * messageSize);
        messages.reserve(messageCount);
        expected.reserve(messageCount * messageSize);
        for (unsigned char index = 1; index <= messageCount; ++index)
        {
            messages.emplace_back(messageSize);
            for (std::size_t offset = 0; offset < messageSize; ++offset)
                messages.back().at(offset) = static_cast<std::byte>((offset + index)
                                                                    % PayloadPatternPeriod);
            expected.insert(expected.end(), messages.back().begin(), messages.back().end());
        }
        // All sends run inside one strand handler, before any write completion can run.
        OnExecutor(_context, _strand, [&] -> void {
            for (auto& message : messages)
                EXPECT_TRUE(_connection->Send(std::move(message)).get().has_value());
        });
        messages.clear();

        std::vector<std::byte> received(expected.size());
        auto read = boost::asio::async_read(_peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        EXPECT_EQ(AwaitFuture(_context, std::move(read)), expected.size());
        EXPECT_EQ(received, expected);
    }

    TEST_F(ConnectionTest, ReadsMoreThanOneBufferAndClosesOnPeerEof)
    {
        constexpr auto payloadSize = static_cast<std::size_t>(128 * 1024);
        _connection->SetMaxRequestSize(payloadSize);
        Start();
        const auto request = MakeHttpPostRequestWithSize(payloadSize);
        const auto data = std::as_bytes(std::span(request.data(), request.size()));
        auto write = boost::asio::async_write(_peer,
                                              boost::asio::buffer(data),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(_context, std::move(write)), data.size());
        _peer.shutdown(Tcp::socket::shutdown_send);
        const std::weak_ptr weakConnection = _connection;
        _connection.reset();
        // Expiration requires reading through the stream to EOF and removal by the manager.
        ASSERT_TRUE(PumpUntil(_context, [&] -> bool { return weakConnection.expired(); }));
        const auto replacement = _manager.CreateConnection(Tcp::socket(_strand));
        ASSERT_TRUE(replacement.has_value());
        EXPECT_TRUE(AwaitFuture(_context, (*replacement)->AsyncClose()).has_value());
    }

    TEST_F(ConnectionTest, AcceptsPipelinedHttpRequestsAndKeepsConnectionUsable)
    {
        Start();
        const std::string requests = "GET /first HTTP/1.1\r\nHost: example.com\r\n\r\n"
                                     "GET /second HTTP/1.1\r\nHost: example.com\r\n\r\n";
        auto write = boost::asio::async_write(_peer,
                                              boost::asio::buffer(requests),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(_context, std::move(write)), requests.size());
        boost::asio::steady_timer settle(_context, 20ms);
        AwaitFuture(_context, settle.async_wait(boost::asio::use_future));

        constexpr std::array response {std::byte {'o'}, std::byte {'k'}};
        const std::vector<std::byte> expected(response.begin(), response.end());
        std::array<std::byte, response.size()> received {};
        auto read = boost::asio::async_read(_peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);

        ASSERT_TRUE(AwaitFuture(_context, _connection->Send(std::vector(expected))).has_value());
        EXPECT_EQ(AwaitFuture(_context, std::move(read)), response.size());
        EXPECT_EQ(std::vector(received.begin(), received.end()), expected);
    }

    TEST_F(ConnectionTest, MalformedHttpRequestClosesConnection)
    {
        // Use a ConnectionManager with an HTTP protocol session so that malformed
        // requests are actually parsed and rejected.
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        const auto router = std::make_shared<HttpRouter>();
        const ConnectionManager manager(1,
                                        ConnectionOptions(),
                                        [router] -> std::unique_ptr<IProtocolSession> {
                                            return std::make_unique<HttpProtocolSession>(router);
                                        });

        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);
        auto result = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(result.has_value());
        const auto connection = std::move(*result);
        ASSERT_TRUE(AwaitFuture(context, connection->AsyncStart()).has_value());

        const std::string request = "G?T / HTTP/1.1\r\nHost: example.com\r\n\r\n";
        auto write = boost::asio::async_write(peer,
                                              boost::asio::buffer(request),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(write)), request.size());

        // Allow the server to process the malformed request and close the connection.
        boost::asio::steady_timer settle(context, 50ms);
        AwaitFuture(context, settle.async_wait(boost::asio::use_future));

        const auto sendResult = AwaitFuture(context, connection->Send({}));
        ASSERT_FALSE(sendResult.has_value());
        EXPECT_EQ(sendResult.error(), MakeErrorCode(Error::ConnectionClosed));
    }

    TEST(ConnectionAsyncTest, ProtocolCallbackExceptionClosesConnection)
    {
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        const ConnectionManager manager(1,
                                        ConnectionOptions(),
                                        [] -> std::unique_ptr<IProtocolSession> {
                                            return std::make_unique<ThrowingProtocolSession>();
                                        });
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);
        const auto result = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(result.has_value());
        const auto connection = *result;
        ASSERT_TRUE(AwaitFuture(context, connection->AsyncStart()).has_value());

        const std::array request {std::byte {1}};
        auto write = boost::asio::async_write(peer,
                                              boost::asio::buffer(request),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(write)), request.size());

        boost::asio::steady_timer settle(context, 20ms);
        AwaitFuture(context, settle.async_wait(boost::asio::use_future));

        const auto sendResult = AwaitFuture(context, connection->Send({}));
        ASSERT_FALSE(sendResult.has_value());
        EXPECT_EQ(sendResult.error(), MakeErrorCode(Error::ConnectionClosed));
    }

    TEST_F(ConnectionTest, PeerResetClosesAndReleasesConnection)
    {
        Start();
        _peer.set_option(boost::asio::socket_base::linger(true, 0));
        _peer.close();
        const std::weak_ptr weakConnection = _connection;
        _connection.reset();
        ASSERT_TRUE(PumpUntil(_context, [&] -> bool { return weakConnection.expired(); }));
        const auto replacement = _manager.CreateConnection(Tcp::socket(_strand));
        ASSERT_TRUE(replacement.has_value());
        EXPECT_TRUE(AwaitFuture(_context, (*replacement)->AsyncClose()).has_value());
    }

    TEST_F(ConnectionTest, CloseBeforeStartIsIdempotentAndRejectsFurtherOperations)
    {
        EXPECT_TRUE(AwaitFuture(_context, _connection->AsyncClose()).has_value());
        EXPECT_TRUE(AwaitFuture(_context, _connection->AsyncClose()).has_value());
        const auto start = AwaitFuture(_context, _connection->AsyncStart());
        const auto send = AwaitFuture(_context, _connection->Send({std::byte {1}}));
        const auto emptySend = AwaitFuture(_context, _connection->Send({}));
        ASSERT_FALSE(start.has_value());
        ASSERT_FALSE(send.has_value());
        ASSERT_FALSE(emptySend.has_value());
        EXPECT_EQ(start.error(), MakeErrorCode(Error::ConnectionClosed));
        EXPECT_EQ(send.error(), MakeErrorCode(Error::ConnectionClosed));
        EXPECT_EQ(emptySend.error(), MakeErrorCode(Error::ConnectionClosed));
    }

    TEST_F(ConnectionTest, CloseCancelsPendingReadAndQueuedWritesAndReleasesBuffers)
    {
        Start();
        OnExecutor(_context, _strand, [&] -> void {
            constexpr auto pendingPayloadSize = static_cast<std::size_t>(4 * 1024 * 1024);
            constexpr std::size_t queuedPayloadSize = 1024;
            _connection->SetMaxSendQueue(pendingPayloadSize + queuedPayloadSize);
            EXPECT_TRUE(_connection->Send(std::vector(pendingPayloadSize, std::byte {1}))
                            .get()
                            .has_value());
            EXPECT_TRUE(
                _connection->Send(std::vector(queuedPayloadSize, std::byte {2})).get().has_value());
            EXPECT_TRUE(_connection->AsyncClose().get().has_value());
        });
        const std::weak_ptr weakConnection = _connection;
        _connection.reset();
        EXPECT_TRUE(PumpUntil(_context, [&] -> bool { return weakConnection.expired(); }));
    }

    TEST(ConnectionAsyncTest, SmallSocketBuffersPreserveByteOrderAcrossUnevenMessagesAndEmptySends)
    {
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.open(Tcp::v4());
        constexpr int receiveBufferSize = 16384;
        peer.set_option(Tcp::socket::receive_buffer_size(receiveBufferSize));
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);
        constexpr int sendBufferSize = 1024;
        socket.set_option(Tcp::socket::send_buffer_size(sendBufferSize));
        socket.set_option(Tcp::no_delay(true));
        const ConnectionManager manager(1);
        const auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, (*connection)->AsyncStart()).has_value());

        constexpr std::array<std::size_t, 5> messageSizes {1, 65537, 3, 262161, 17};
        connection.value()->SetMaxSendQueue(
            std::accumulate(messageSizes.begin(), messageSizes.end(), std::size_t {0}));
        std::vector<std::byte> expected;
        OnExecutor(context, strand, [&] -> void {
            for (const auto size : messageSizes)
            {
                std::vector<std::byte> payload(size);
                for (std::size_t index = 0; index < size; ++index)
                    payload.at(index) = static_cast<std::byte>((expected.size() + index)
                                                               % PayloadPatternPeriod);
                expected.insert(expected.end(), payload.begin(), payload.end());
                ASSERT_TRUE((*connection)->Send(std::move(payload)).get().has_value());
                ASSERT_TRUE((*connection)->Send({}).get().has_value());
            }
        });

        // Let the small TCP buffers fill before the peer starts draining them.
        boost::asio::steady_timer backpressure(context, 100ms);
        AwaitFuture(context, backpressure.async_wait(boost::asio::use_future));
        std::vector<std::byte> received(expected.size());
        auto read = boost::asio::async_read(peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(read)), expected.size());
        EXPECT_EQ(received, expected);
        // A fresh write after draining the queue must start with an offset of zero.
        const std::vector tail {std::byte {9}, std::byte {8}, std::byte {7}};
        std::vector<std::byte> receivedTail(tail.size());
        auto tailRead = boost::asio::async_read(peer,
                                                boost::asio::buffer(receivedTail),
                                                boost::asio::use_future);
        EXPECT_TRUE(AwaitFuture(context, (*connection)->Send(std::vector(tail))).has_value());
        EXPECT_EQ(AwaitFuture(context, std::move(tailRead)), tail.size());
        EXPECT_EQ(receivedTail, tail);
        EXPECT_TRUE(AwaitFuture(context, (*connection)->AsyncClose()).has_value());
        context.restart();
        context.poll();
        EXPECT_TRUE(context.stopped());
    }

    TEST(ConnectionAsyncTest, WriteFailureClosesAndUnregistersConnection)
    {
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);
        // A real TCP half-close makes writing fail while reading remains possible.
        socket.shutdown(Tcp::socket::shutdown_send);
        const ConnectionManager manager(1);
        auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->Send({std::byte {1}})).has_value());
        const std::weak_ptr weakConnection = connection.value();
        connection.value().reset();
        ASSERT_TRUE(PumpUntil(context, [&] -> bool { return weakConnection.expired(); }));
        const auto replacement = manager.CreateConnection(Tcp::socket(strand));
        EXPECT_TRUE(AwaitFuture(context, (*replacement)->AsyncClose()).has_value());
    }

    TEST(ConnectionAsyncTest, QueuedOperationsKeepConnectionAliveAfterManagerDestruction)
    {
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        auto manager = std::make_unique<ConnectionManager>(1);
        auto connection = manager->CreateConnection(Tcp::socket(strand));
        ASSERT_TRUE(connection.has_value());
        const std::weak_ptr weakConnection = connection.value();
        auto start = connection.value()->AsyncStart();
        auto close = connection.value()->AsyncClose();
        manager.reset();
        connection.value().reset();
        EXPECT_FALSE(weakConnection.expired());
        const auto startResult = AwaitFuture(context, std::move(start));
        ASSERT_FALSE(startResult.has_value());
        EXPECT_EQ(startResult.error(), ErrorCode(boost::asio::error::bad_descriptor));
        EXPECT_TRUE(AwaitFuture(context, std::move(close)).has_value());
        EXPECT_TRUE(PumpUntil(context, [&] -> bool { return weakConnection.expired(); }));
    }

    TEST(ConnectionAsyncTest, FailedStartRemainsUnstartedUntilExplicitClose)
    {
        boost::asio::io_context context;
        const ConnectionManager manager(1);
        const auto connection = manager.CreateConnection(Tcp::socket(context));
        ASSERT_TRUE(connection.has_value());
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            const auto started = AwaitFuture(context, connection.value()->AsyncStart());
            ASSERT_FALSE(started.has_value());
            EXPECT_EQ(started.error(), ErrorCode(boost::asio::error::bad_descriptor));
        }
        const auto sent = AwaitFuture(context, connection.value()->Send({}));
        ASSERT_FALSE(sent.has_value());
        EXPECT_EQ(sent.error(), MakeErrorCode(Error::ConnectionNotStarted));
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncClose()).has_value());
        const auto restarted = AwaitFuture(context, connection.value()->AsyncStart());
        ASSERT_FALSE(restarted.has_value());
        EXPECT_EQ(restarted.error(), MakeErrorCode(Error::ConnectionClosed));
    }

    TEST(ConnectionAsyncTest, ActiveConnectionRemainsUsableAfterManagerDestruction)
    {
        boost::asio::io_context context;
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        ConnectionManager::ConnectionPtr connection;
        {
            const ConnectionManager manager(1);
            const auto result = OnExecutor(
                context,
                context.get_executor(),
                [&] -> std::expected<ConnectionManager::ConnectionPtr, ErrorCode> {
                    return manager.CreateAndStartConnection(listener.accept());
                });
            ASSERT_TRUE(result.has_value());
            connection = *result;
        }
        const std::vector payload {std::byte {1}, std::byte {2}, std::byte {3}};
        std::vector<std::byte> received(payload.size());
        auto read = boost::asio::async_read(peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        EXPECT_TRUE(AwaitFuture(context, connection->Send(std::vector(payload))).has_value());
        EXPECT_EQ(AwaitFuture(context, std::move(read)), payload.size());
        EXPECT_EQ(received, payload);
        EXPECT_TRUE(AwaitFuture(context, connection->AsyncClose()).has_value());
        const std::weak_ptr weakConnection = connection;
        connection.reset();
        EXPECT_TRUE(PumpUntil(context, [&] -> bool { return weakConnection.expired(); }));
    }

    TEST(ConnectionNoProtocolTest, ConnectionWithoutProtocolAcceptsAndIgnoresData)
    {
        using namespace std::chrono_literals;
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);

        const ConnectionManager manager(1);
        const auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());

        const std::string data = "GET / HTTP/1.1\r\nHost: example.com\r\n\r\n";
        auto write = boost::asio::async_write(peer,
                                              boost::asio::buffer(data),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(write)), data.size());

        boost::asio::steady_timer settle(context, 50ms);
        AwaitFuture(context, settle.async_wait(boost::asio::use_future));

        const std::vector<std::byte> response {std::byte {'o'}, std::byte {'k'}};
        std::vector<std::byte> received(response.size());
        auto read = boost::asio::async_read(peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        ASSERT_TRUE(
            AwaitFuture(context, connection.value()->Send(std::vector(response))).has_value());
        EXPECT_EQ(AwaitFuture(context, std::move(read)), response.size());
        EXPECT_EQ(received, response);

        EXPECT_TRUE(AwaitFuture(context, connection.value()->AsyncClose()).has_value());
    }

    TEST(ConnectionNoProtocolTest, ConnectionWithoutProtocolHandlesPeerEof)
    {
        using namespace std::chrono_literals;
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);

        const ConnectionManager manager(1);
        auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());

        const std::string data = "some data";
        auto write = boost::asio::async_write(peer,
                                              boost::asio::buffer(data),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(write)), data.size());
        peer.shutdown(Tcp::socket::shutdown_send);

        const std::weak_ptr weakConnection = connection.value();
        connection.value().reset();
        ASSERT_TRUE(PumpUntil(context, [&] -> bool { return weakConnection.expired(); }));
    }

    TEST(ConnectionNoProtocolTest, ConnectionWithoutProtocolSendsDataCorrectly)
    {
        using namespace std::chrono_literals;
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);

        const ConnectionManager manager(1);
        const auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());

        const std::vector<std::byte> payload {std::byte {1}, std::byte {2}, std::byte {3}};
        std::vector<std::byte> received(payload.size());
        auto read = boost::asio::async_read(peer,
                                            boost::asio::buffer(received),
                                            boost::asio::use_future);
        ASSERT_TRUE(
            AwaitFuture(context, connection.value()->Send(std::vector(payload))).has_value());
        EXPECT_EQ(AwaitFuture(context, std::move(read)), payload.size());
        EXPECT_EQ(received, payload);

        EXPECT_TRUE(AwaitFuture(context, connection.value()->AsyncClose()).has_value());
    }

    TEST(ConnectionNoProtocolTest, ConnectionWithoutProtocolRejectsOversizedData)
    {
        using namespace std::chrono_literals;
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);

        const ConnectionManager manager(1);
        auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());

        constexpr auto maxRequestSize = 10;
        connection.value()->SetMaxRequestSize(maxRequestSize);
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());

        const std::string data(20, 'A');
        auto write = boost::asio::async_write(peer,
                                              boost::asio::buffer(data),
                                              boost::asio::use_future);
        ASSERT_EQ(AwaitFuture(context, std::move(write)), data.size());

        const std::weak_ptr weakConnection = connection.value();
        connection.value().reset();
        ASSERT_TRUE(PumpUntil(context, [&] -> bool { return weakConnection.expired(); }));
    }

    TEST(ConnectionNoProtocolTest, ConnectionWithoutProtocolEmptySendSucceeds)
    {
        using namespace std::chrono_literals;
        boost::asio::io_context context;
        const auto strand = boost::asio::make_strand(context);
        Tcp::acceptor listener(context, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(context);
        peer.connect(listener.local_endpoint());
        Tcp::socket socket(strand);
        listener.accept(socket);

        const ConnectionManager manager(1);
        const auto connection = manager.CreateConnection(std::move(socket));
        ASSERT_TRUE(connection.has_value());
        ASSERT_TRUE(AwaitFuture(context, connection.value()->AsyncStart()).has_value());

        ASSERT_TRUE(AwaitFuture(context, connection.value()->Send({})).has_value());

        EXPECT_TRUE(AwaitFuture(context, connection.value()->AsyncClose()).has_value());
    }

}   // namespace Flux::Test
