#include "gtest/gtest.h"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <cstddef>
#include <memory>
#include <span>
#include <utility>

#include "Networking/ConnectionManager.hpp"
#include "Protocol/IProtocolSession.hpp"

namespace Flux::Test
{
    namespace
    {
        class ClientKeyTestSession final : public IProtocolSession
        {
        public:
            auto OnBytes(std::span<const std::byte>) -> bool override { return true; }
        };
    }   // namespace

    TEST(ConnectionClientKeyTest, UsesRemoteAddressAsProtocolClientKey)
    {
        using Tcp = boost::asio::ip::tcp;

        boost::asio::io_context ioContext;
        Tcp::acceptor acceptor(ioContext, {boost::asio::ip::address_v4::loopback(), 0});
        Tcp::socket peer(ioContext);
        peer.connect(acceptor.local_endpoint());
        auto acceptedSocket = acceptor.accept();

        ClientKeyTestSession* sessionPointer = nullptr;
        const auto sessionFactory = [&sessionPointer] -> std::unique_ptr<IProtocolSession> {
            auto session = std::make_unique<ClientKeyTestSession>();
            sessionPointer = session.get();
            return session;
        };
        const ConnectionManager manager(1, ConnectionOptions {}, sessionFactory);

        const auto connection = manager.CreateConnection(std::move(acceptedSocket));

        ASSERT_TRUE(connection.has_value());
        ASSERT_NE(sessionPointer, nullptr);
        EXPECT_EQ(sessionPointer->GetClientKey(), "127.0.0.1");
    }
}   // namespace Flux::Test