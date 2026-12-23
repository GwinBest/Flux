#include "IProtocolSession.hpp"

#include <memory>
#include <utility>

#include "Utils/Log.hpp"

namespace Flux
{
    auto IProtocolSession::OnRequestSizeLimitExceeded() -> bool
    {
        return false;
    }

    auto IProtocolSession::BeginDrain() -> bool
    {
        SetIsDraining(true);
        return false;
    }

    auto IProtocolSession::SetMaxRequestSize(const std::size_t maxRequestSize) noexcept -> void
    {
        _leftoverBuffer.max_size(maxRequestSize);
    }

    auto IProtocolSession::GetMaxRequestSize() const noexcept -> std::size_t
    {
        return _leftoverBuffer.max_size();
    }

    auto IProtocolSession::SetClientKey(std::string clientKey) -> void
    {
        _clientKey = std::move(clientKey);
    }

    auto IProtocolSession::GetClientKey() const noexcept -> const std::string&
    {
        return _clientKey;
    }

    auto IProtocolSession::SetRateLimiter(std::shared_ptr<TokenBucketLimiter> rateLimiter) -> void
    {
        _rateLimiter = std::move(rateLimiter);
    }

    auto IProtocolSession::GetRateLimiter() const noexcept
        -> const std::shared_ptr<TokenBucketLimiter>&
    {
        return _rateLimiter;
    }

    auto IProtocolSession::SetSendCallback(const SendCallback& sendCallback) -> void
    {
        _sendCallback = sendCallback;
    }

    auto IProtocolSession::SetSendCallback(
        const std::function<Result(std::vector<std::byte>&&)>& sendCallback) -> void
    {
        if (!sendCallback)
        {
            _sendCallback = {};
            return;
        }

        _sendCallback = [sendCallback](std::vector<std::byte>&& data, bool) -> Result {
            return sendCallback(std::move(data));
        };
    }

    auto IProtocolSession::SetCloseAfterSendCallback(const CloseAfterSendCallback& closeCallback)
        -> void
    {
        _closeAfterSendCallback = closeCallback;
    }

    auto IProtocolSession::SetIsDraining(const bool isDraining) noexcept -> void
    {
        _isDraining = isDraining;
    }

    auto IProtocolSession::IsDraining() const noexcept -> bool
    {
        return _isDraining;
    }

    auto IProtocolSession::CloseAfterSend() const -> Result
    {
        try
        {
            if (_closeAfterSendCallback)
                _closeAfterSendCallback();
        }
        catch (...)
        {
            return std::unexpected(MakeErrorCode(Error::ConnectionException));
        }
        return {};
    }

    auto IProtocolSession::BufferIncomingBytes(const std::span<const std::byte> bytes) -> bool
    {
        if (bytes.empty())
            return true;

        const auto bufferedSize = _leftoverBuffer.size();
        const auto maxRequestSize = _leftoverBuffer.max_size();
        if (bufferedSize > maxRequestSize || bytes.size() > maxRequestSize - bufferedSize)
        {
            ErrorLog("HTTP request size limit exceeded: buffered={}, incoming={}, limit={}",
                     bufferedSize,
                     bytes.size(),
                     maxRequestSize);
            return false;
        }

        const auto writableSpace = _leftoverBuffer.prepare(bytes.size());
        std::memcpy(writableSpace.data(), bytes.data(), bytes.size());
        _leftoverBuffer.commit(bytes.size());

        return true;
    }

    auto IProtocolSession::SendToClient(std::vector<std::byte>&& data, const bool emergency) const
        -> Result
    {
        if (!_sendCallback)
        {
            ErrorLog("Attempted to send data, but send callback is not initialized");
            return std::unexpected(MakeErrorCode(Error::NoSendCallback));
        }

        if (data.empty())
        {
            return {};
        }

        Result result;
        try
        {
            result = _sendCallback(std::move(data), emergency);

            if (IsDraining())
            {
                const auto closeResult = CloseAfterSend();
                if (!closeResult && result)
                    result = std::unexpected(closeResult.error());
            }
        }
        catch (...)
        {
            return std::unexpected(MakeErrorCode(Error::ConnectionException));
        }

        if (!result)
        {
            ErrorLog("Failed to queue or write response data: {}", result.error().message());

            return result;
        }

        return {};
    }

}   // namespace Flux
