#pragma once

#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "Protocol/Http/HttpRouter.hpp"
#include "Protocol/Http/HttpStatus.hpp"
#include "Protocol/IProtocolSession.hpp"

namespace Flux
{
    class HttpProtocolSession final : public IProtocolSession
    {
    public:
        explicit HttpProtocolSession(const std::shared_ptr<HttpRouter>& router);

        auto OnBytes(const std::span<const std::byte> bytes) -> bool override;
        auto OnRequestSizeLimitExceeded() -> bool override;
        auto BeginDrain() -> bool override;

    private:
        using RequestParser = boost::beast::http::request_parser<boost::beast::http::string_body>;

        enum class RequestProcessingResult : std::uint8_t
        {
            Continue,
            Stop,
            Failed,
        };

        [[nodiscard]] auto SendErrorResponse(HttpStatus status) const -> bool;
        auto ProcessBufferedBytes() -> bool;
        auto ProcessCompleteRequest() -> RequestProcessingResult;

        std::shared_ptr<HttpRouter> _httpRouter;
        std::optional<RequestParser> _requestParser;
        std::size_t _currentRequestSize = 0;
    };
}   // namespace Flux
