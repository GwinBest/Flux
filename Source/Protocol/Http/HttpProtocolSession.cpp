#include "HttpProtocolSession.hpp"

#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <exception>
#include <string>
#include <vector>

#include "Protocol/Http/HttpRequest.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Utils/Log.hpp"

namespace
{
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

    auto HttpProtocolSession::OnBytes(const std::span<const std::byte> bytes) -> bool
    {
        if (!BufferIncomingBytes(bytes))
            return SendErrorResponse(HttpStatus::PayloadTooLarge);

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
                const auto status = errorCode == boost::beast::http::error::body_limit
                                      ? HttpStatus::PayloadTooLarge
                                  : errorCode == boost::beast::http::error::header_limit
                                      ? HttpStatus::RequestHeaderFieldsTooLarge
                                      : HttpStatus::BadRequest;
                return SendErrorResponse(status);
            }

            if (!_requestParser->is_done())
                break;

            const auto rawRequest = _requestParser->release();
            _requestParser.reset();
            _currentRequestSize = 0;
            const HttpRequest httpRequest(rawRequest);
            HttpResponse response;

            bool routeMatched = false;
            bool routeFailed = false;
            std::vector<HttpMethod> allowedMethods;
            try
            {
                routeMatched = _httpRouter
                            && _httpRouter->MatchRoute(httpRequest, response, allowedMethods);
            }
            catch (const std::exception& exception)
            {
                ErrorLog("HTTP route handler threw an exception: {}", exception.what());
                routeFailed = true;
            }
            catch (...)
            {
                ErrorLog("HTTP route handler threw a non-standard exception");
                routeFailed = true;
            }

            if (routeFailed)
            {
                response = HttpResponse {};
                response.InternalServerError().Text("500 Internal Server Error");
            }
            else if (!routeMatched)
            {
                if (allowedMethods.empty())
                {
                    response.NotFound().Text("404 Not Found");

                    WarnLog("Endpoint not found (404): method={}, path={}",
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
                        allowHeader += ToString(method);
                    }
                    response.Set(HttpField::Allow, allowHeader);

                    WarnLog("Method not allowed (405): method={}, path={}, allowed={}",
                            httpRequest.MethodString(),
                            httpRequest.Path(),
                            allowHeader);
                }
            }

            response.Version(httpRequest.Version()).KeepAlive(httpRequest.KeepAlive());
            if (httpRequest.Method() == HttpMethod::Head)
            {
                const auto payloadSize = response.PayloadSize();
                response.ClearBody().ContentLength(payloadSize);
            }

            auto serializedData = SerializeResponse(response.Raw());
            if (const auto sendResult = SendToClient(std::move(serializedData)); !sendResult)
            {
                ErrorLog("Failed to send HTTP response: {}", sendResult.error().message());
                if (sendResult.error() == MakeErrorCode(Error::SendQueueFull))
                    return SendErrorResponse(HttpStatus::ServiceUnavailable);
                return false;
            }

            if (!httpRequest.KeepAlive())
            {
                if (!CloseAfterSend())
                    return false;

                break;
            }
        }

        return true;
    }

    auto HttpProtocolSession::SendErrorResponse(const HttpStatus status) const -> bool
    {
        HttpResponse response;
        response.Status(status).Version(11).KeepAlive(false);
        response.Text(std::string(response.Reason()));

        if (const auto sendResult = SendToClient(SerializeResponse(response.Raw())); sendResult)
        {
            if (!CloseAfterSend())
                return false;

            return true;
        }
        else if (sendResult.error() != MakeErrorCode(Error::SendQueueFull))
        {
            return false;
        }

        HttpResponse unavailableResponse;
        unavailableResponse.ServiceUnavailable().Version(11).KeepAlive(false).PreparePayload();
        if (const auto sendResult = SendToClient(SerializeResponse(unavailableResponse.Raw()),
                                                 true);
            !sendResult)
        {
            return false;
        }

        return CloseAfterSend().has_value();
    }
}   // namespace Flux
