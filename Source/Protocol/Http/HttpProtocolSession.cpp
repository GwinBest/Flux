#include "HttpProtocolSession.hpp"

#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "Protocol/Http/HttpRequest.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Utils/Log.hpp"

namespace
{
    constexpr std::uint32_t Http11Version = 11;

    auto SerializeResponse(const Flux::Detail::HttpResponse& response) -> std::vector<std::byte>
    {
        boost::beast::http::response_serializer<Flux::Detail::HttpResponse::body_type> serializer {
            response};

        boost::beast::flat_buffer buffer;

        while (!serializer.is_done())
        {
            boost::system::error_code errorCode;
            serializer.next(errorCode, [&](auto&, const auto& buffers) -> auto {
                const auto size = boost::asio::buffer_size(buffers);
                const auto dest = buffer.prepare(size);
                const auto count = boost::asio::buffer_copy(dest, buffers);

                buffer.commit(count);

                serializer.consume(count);

                return count;
            });

            if (errorCode)
                break;
        }

        const auto constBuffers = buffer.data();
        std::vector<std::byte> bytes(boost::asio::buffer_size(constBuffers));
        boost::asio::buffer_copy(boost::asio::buffer(bytes), constBuffers);

        return bytes;
    }

    auto GetParseErrorStatus(const boost::beast::error_code& errorCode) -> Flux::HttpStatus
    {
        if (errorCode == boost::beast::http::error::body_limit)
            return Flux::HttpStatus::PayloadTooLarge;

        if (errorCode == boost::beast::http::error::header_limit)
            return Flux::HttpStatus::RequestHeaderFieldsTooLarge;

        return Flux::HttpStatus::BadRequest;
    }

    auto CreateResponse(const std::shared_ptr<Flux::HttpRouter>& router,
                        const Flux::HttpRequest& httpRequest) -> Flux::HttpResponse
    {
        Flux::HttpResponse response;
        bool routeMatched = false;
        bool routeFailed = false;
        std::vector<Flux::HttpMethod> allowedMethods;
        try
        {
            routeMatched = router && router->MatchRoute(httpRequest, response, allowedMethods);
        }
        catch (const std::exception& exception)
        {
            Flux::ErrorLog("HTTP route handler threw an exception: {}", exception.what());
            routeFailed = true;
        }
        catch (...)
        {
            Flux::ErrorLog("HTTP route handler threw a non-standard exception");
            routeFailed = true;
        }

        if (routeFailed)
        {
            response = Flux::HttpResponse {};
            response.InternalServerError().Text("500 Internal Server Error");
        }
        else if (!routeMatched)
        {
            if (allowedMethods.empty())
            {
                response.NotFound().Text("404 Not Found");

                Flux::WarnLog("Endpoint not found (404): method={}, path={}",
                              httpRequest.MethodString(),
                              httpRequest.Path());
            }
            else
            {
                response.MethodNotAllowed().Text("405 Method Not Allowed");
                std::string allowHeader;
                for (const auto method : allowedMethods)
                {
                    if (!allowHeader.empty())
                        allowHeader += ", ";
                    allowHeader += Flux::ToString(method);
                }
                response.Set(Flux::HttpField::Allow, allowHeader);

                Flux::WarnLog("Method not allowed (405): method={}, path={}, allowed={}",
                              httpRequest.MethodString(),
                              httpRequest.Path(),
                              allowHeader);
            }
        }

        return response;
    }
}   // namespace

namespace Flux
{
    HttpProtocolSession::HttpProtocolSession(const std::shared_ptr<HttpRouter>& router)
        : _httpRouter(router)
    {}

    auto HttpProtocolSession::OnRequestSizeLimitExceeded() -> bool
    {
        return SendErrorResponse(HttpStatus::PayloadTooLarge);
    }

    auto HttpProtocolSession::BeginDrain() -> bool
    {
        SetIsDraining(true);
        return _requestParser.has_value() && !_requestParser->is_done();
    }

    auto HttpProtocolSession::OnBytes(const std::span<const std::byte> bytes) -> bool
    {
        if (!BufferIncomingBytes(bytes))
            return SendErrorResponse(HttpStatus::PayloadTooLarge);

        return ProcessBufferedBytes();
    }

    auto HttpProtocolSession::ProcessBufferedBytes() -> bool
    {
        while (_leftoverBuffer.size() > 0)
        {
            if (!_requestParser)
                _requestParser.emplace();

            boost::beast::error_code errorCode;

            const auto bytesConsumed = _requestParser->put(_leftoverBuffer.data(), errorCode);
            _leftoverBuffer.consume(bytesConsumed);
            const auto maxRequestSize = GetMaxRequestSize();
            if (_currentRequestSize > maxRequestSize
                || bytesConsumed > maxRequestSize - _currentRequestSize)
            {
                return SendErrorResponse(HttpStatus::PayloadTooLarge);
            }
            _currentRequestSize += bytesConsumed;

            if (errorCode && errorCode != boost::beast::http::error::need_more)
            {
                ErrorLog("Failed to parse HTTP request. Error: {} (code: {})",
                         errorCode.message(),
                         errorCode.value());
                return SendErrorResponse(GetParseErrorStatus(errorCode));
            }

            if (!_requestParser->is_done())
                break;

            const auto result = ProcessCompleteRequest();
            if (result == RequestProcessingResult::Failed)
                return false;
            if (result == RequestProcessingResult::Stop)
                return true;
        }

        return true;
    }

    auto HttpProtocolSession::ProcessCompleteRequest() -> RequestProcessingResult
    {
        if (!_requestParser || !_requestParser->is_done())
            return RequestProcessingResult::Failed;

        const auto rawRequest = _requestParser->release();
        _requestParser.reset();
        _currentRequestSize = 0;
        const HttpRequest httpRequest(rawRequest);

        const auto& rateLimiter = GetRateLimiter();
        if (rateLimiter && !rateLimiter->TryConsume(GetClientKey()))
        {
            if (!SendErrorResponse(HttpStatus::TooManyRequests))
                return RequestProcessingResult::Failed;
            return RequestProcessingResult::Stop;
        }

        auto response = CreateResponse(_httpRouter, httpRequest);

        response.Version(httpRequest.Version()).KeepAlive(httpRequest.KeepAlive());
        if (httpRequest.Method() == HttpMethod::Head)
        {
            const auto payloadSize = response.PayloadSize();
            response.ClearBody().ContentLength(payloadSize);
        }

        if (IsDraining())
            response.KeepAlive(false);

        auto serializedData = SerializeResponse(response.Raw());
        if (const auto sendResult = SendToClient(std::move(serializedData)); !sendResult)
        {
            ErrorLog("Failed to send HTTP response: {}", sendResult.error().message());
            if (sendResult.error() == MakeErrorCode(Error::SendQueueFull))
            {
                if (!SendErrorResponse(HttpStatus::ServiceUnavailable))
                    return RequestProcessingResult::Failed;
                return RequestProcessingResult::Stop;
            }
            return RequestProcessingResult::Failed;
        }

        if (IsDraining())
            return RequestProcessingResult::Stop;

        if (!httpRequest.KeepAlive())
        {
            if (!CloseAfterSend())
                return RequestProcessingResult::Failed;
            return RequestProcessingResult::Stop;
        }

        return RequestProcessingResult::Continue;
    }

    auto HttpProtocolSession::SendErrorResponse(const HttpStatus status) const -> bool
    {
        HttpResponse response;
        response.Status(status).Version(Http11Version).KeepAlive(false);
        response.Text(std::string(response.Reason()));

        const auto sendResult = SendToClient(SerializeResponse(response.Raw()));
        if (sendResult)
        {
            return static_cast<bool>(CloseAfterSend());
        }

        if (sendResult.error() != MakeErrorCode(Error::SendQueueFull))
        {
            return false;
        }

        HttpResponse unavailableResponse;
        unavailableResponse.ServiceUnavailable()
            .Version(Http11Version)
            .KeepAlive(false)
            .PreparePayload();
        if (const auto result = SendToClient(SerializeResponse(unavailableResponse.Raw()), true);
            !result)
        {
            return false;
        }

        return CloseAfterSend().has_value();
    }
}   // namespace Flux
