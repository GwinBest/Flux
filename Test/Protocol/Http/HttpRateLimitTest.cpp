#include "gtest/gtest.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Protocol/Http/HttpProtocolSession.hpp"
#include "Protocol/Http/HttpRequest.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Protocol/Http/HttpRouter.hpp"

namespace Flux::Test
{
    namespace
    {
        auto SendRequest(HttpProtocolSession& session, std::string& response) -> bool
        {
            constexpr std::string_view
                request = "GET /limited HTTP/1.1\r\nHost: example.com\r\n\r\n";
            session.SetSendCallback([&response](std::vector<std::byte>&& data) -> Result {
                response.assign(reinterpret_cast<const char*>(data.data()), data.size());
                return {};
            });
            return session.OnBytes(std::as_bytes(std::span(request.data(), request.size())));
        }
    }   // namespace

    TEST(HttpRateLimitTest, RejectsExceededClientBeforeCallingHandlerAndSeparatesClients)
    {
        const auto router = std::make_shared<HttpRouter>();
        std::size_t handlerCalls = 0;
        ASSERT_TRUE(
            router->AddRoute({.Method = HttpMethod::Get, .Path = "/limited"},
                             [&handlerCalls](const HttpRequest&, HttpResponse& response) -> void {
                                 ++handlerCalls;
                                 response.Ok();
                             }));

        const TokenBucketOptions options {
            .Capacity = 1,
            .RefillTokens = 1,
            .RefillPeriod = std::chrono::hours(1),
            .MaxTrackedClients = 10,
        };
        const auto limiter = std::make_shared<TokenBucketLimiter>(options);
        HttpProtocolSession firstSession(router);
        firstSession.SetRateLimiter(limiter);
        firstSession.SetClientKey("client-a");
        std::string firstResponse;
        ASSERT_TRUE(SendRequest(firstSession, firstResponse));
        EXPECT_NE(firstResponse.find("HTTP/1.1 200 OK"), std::string::npos);

        HttpProtocolSession secondSession(router);
        secondSession.SetRateLimiter(limiter);
        secondSession.SetClientKey("client-a");
        std::string limitedResponse;
        ASSERT_TRUE(SendRequest(secondSession, limitedResponse));
        EXPECT_NE(limitedResponse.find("HTTP/1.1 429 Too Many Requests"), std::string::npos);
        EXPECT_EQ(handlerCalls, 1U);

        HttpProtocolSession otherClientSession(router);
        otherClientSession.SetRateLimiter(limiter);
        otherClientSession.SetClientKey("client-b");
        std::string otherClientResponse;
        ASSERT_TRUE(SendRequest(otherClientSession, otherClientResponse));
        EXPECT_NE(otherClientResponse.find("HTTP/1.1 200 OK"), std::string::npos);
        EXPECT_EQ(handlerCalls, 2U);
    }
}   // namespace Flux::Test
