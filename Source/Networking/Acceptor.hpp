#pragma once

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>

#include "Networking/ConnectionManager.hpp"
#include "Networking/IoContextPool.hpp"
#include "Utils/Error.hpp"

namespace Flux
{
    class Acceptor final : public std::enable_shared_from_this<Acceptor>
    {
    public:
        Acceptor(const Acceptor&) = delete;
        auto operator=(const Acceptor&) -> Acceptor& = delete;
        Acceptor(Acceptor&&) = delete;
        auto operator=(Acceptor&&) -> Acceptor& = delete;

        ~Acceptor() = default;

        static auto CreateAcceptor(const IoContextPool::Strand& strand,
                                   const boost::asio::ip::tcp::endpoint& endpoint,
                                   std::optional<std::size_t> maxConnections = std::nullopt,
                                   const ConnectionOptions& connectionOptions = {},
                                   SessionFactory sessionFactory = {})
            -> std::expected<std::shared_ptr<Acceptor>, ErrorCode>;

        auto AsyncStartAccepting() -> std::future<Result>;
        auto AsyncStopAccepting() -> std::future<Result>;
        auto StartDraining() const -> void;
        [[nodiscard]] auto WaitForConnections(std::chrono::milliseconds timeout) const -> bool;
        [[nodiscard]] auto CloseAllConnections() const -> Result;

        [[nodiscard]] auto GetMaxConnections() const noexcept -> std::size_t
        {
            return _connectionManager.GetMaxConnections();
        }

    private:
        enum class Status : std::uint8_t
        {
            NotInitialized,
            Initialized,
            Started,
            Failed,
            Stopped,
        };

    private:
        Acceptor(IoContextPool::Strand strand,
                 std::optional<std::size_t> maxConnections,
                 const ConnectionOptions& connectionOptions,
                 SessionFactory sessionFactory);

        auto Open(const boost::asio::ip::tcp::endpoint& endpoint) -> Result;

        auto StartAccepting() -> Result;
        auto StopAccepting() -> Result;

        auto DoAccept() -> void;
        auto OnAccept(const ErrorCode& errorCode, boost::asio::ip::tcp::socket acceptedSocket)
            -> void;
        auto HandleAcceptedSocket(boost::asio::ip::tcp::socket&& acceptedSocket) -> void;
        auto HandleAcceptError(const ErrorCode& errorCode) -> void;

    private:
        IoContextPool::Strand _strand;
        boost::asio::ip::tcp::acceptor _acceptor;

        boost::asio::steady_timer _retryTimer;
        std::size_t _consecutiveAcceptFailures = 0;

        ConnectionManager _connectionManager;

        Status _status = Status::NotInitialized;
    };

}   // namespace Flux
