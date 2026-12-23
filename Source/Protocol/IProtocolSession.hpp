#pragma once

#include <boost/beast/core.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Utils/Error.hpp"
#include "Utils/TokenBucketLimiter.hpp"

namespace Flux
{
    class IProtocolSession
    {
    public:
        using SendCallback = std::function<Result(std::vector<std::byte>&&, bool)>;
        using CloseAfterSendCallback = std::function<void()>;

    public:
        IProtocolSession() = default;
        IProtocolSession(const IProtocolSession&) = default;
        auto operator=(const IProtocolSession&) -> IProtocolSession& = default;
        IProtocolSession(IProtocolSession&&) = default;
        auto operator=(IProtocolSession&&) -> IProtocolSession& = default;
        virtual ~IProtocolSession() = default;

        virtual auto OnBytes(const std::span<const std::byte> bytes) -> bool = 0;
        virtual auto OnRequestSizeLimitExceeded() -> bool;
        virtual auto BeginDrain() -> bool;

        auto SetMaxRequestSize(const std::size_t maxRequestSize) noexcept -> void;

        [[nodiscard]] auto GetMaxRequestSize() const noexcept -> std::size_t;

        auto SetClientKey(std::string clientKey) -> void;
        [[nodiscard]] auto GetClientKey() const noexcept -> const std::string&;
        auto SetRateLimiter(std::shared_ptr<TokenBucketLimiter> rateLimiter) -> void;

        auto SetSendCallback(const SendCallback& sendCallback) -> void;
        auto SetSendCallback(const std::function<Result(std::vector<std::byte>&&)>& sendCallback)
            -> void;
        auto SetCloseAfterSendCallback(const CloseAfterSendCallback& closeCallback) -> void;

        auto SetIsDraining(const bool isDraining) noexcept -> void;
        [[nodiscard]] auto IsDraining() const noexcept -> bool;

    protected:
        auto BufferIncomingBytes(const std::span<const std::byte> bytes) -> bool;
        [[nodiscard]] auto GetRateLimiter() const noexcept
            -> const std::shared_ptr<TokenBucketLimiter>&;

        auto SendToClient(std::vector<std::byte>&& data, bool emergency = false) const -> Result;
        [[nodiscard]] auto CloseAfterSend() const -> Result;

    protected:
        boost::beast::flat_buffer _leftoverBuffer;

        SendCallback _sendCallback;
        CloseAfterSendCallback _closeAfterSendCallback;
        std::string _clientKey;
        std::shared_ptr<TokenBucketLimiter> _rateLimiter;

        bool _isDraining = false;
    };

    using SessionFactory = std::function<std::unique_ptr<IProtocolSession>()>;

}   // namespace Flux
