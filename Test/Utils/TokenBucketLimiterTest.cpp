#include "Utils/TokenBucketLimiter.hpp"

#include "gtest/gtest.h"

#include <chrono>
#include <stdexcept>
#include <thread>

namespace Flux::Test
{
    TEST(TokenBucketLimiterTest, EnforcesBurstLimitForEachClient)
    {
        const TokenBucketOptions options {
            .Capacity = 2,
            .RefillTokens = 1,
            .RefillPeriod = std::chrono::hours(1),
            .MaxTrackedClients = 10,
        };
        TokenBucketLimiter limiter(options);

        EXPECT_TRUE(limiter.TryConsume("client-a"));
        EXPECT_TRUE(limiter.TryConsume("client-a"));
        EXPECT_FALSE(limiter.TryConsume("client-a"));
        EXPECT_TRUE(limiter.TryConsume("client-b"));
    }

    TEST(TokenBucketLimiterTest, RefillsTokensOverTime)
    {
        const TokenBucketOptions options {
            .Capacity = 1,
            .RefillTokens = 1,
            .RefillPeriod = std::chrono::milliseconds(10),
            .MaxTrackedClients = 10,
        };
        TokenBucketLimiter limiter(options);

        ASSERT_TRUE(limiter.TryConsume("client-a"));
        ASSERT_FALSE(limiter.TryConsume("client-a"));

        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        EXPECT_TRUE(limiter.TryConsume("client-a"));
    }

    TEST(TokenBucketLimiterTest, RejectsInvalidOptions)
    {
        EXPECT_THROW(TokenBucketLimiter(TokenBucketOptions {.Capacity = 0}), std::invalid_argument);
        EXPECT_THROW(TokenBucketLimiter(TokenBucketOptions {.RefillTokens = 0}),
                     std::invalid_argument);
        EXPECT_THROW(
            TokenBucketLimiter(TokenBucketOptions {.RefillPeriod = std::chrono::milliseconds(0)}),
            std::invalid_argument);
        EXPECT_THROW(TokenBucketLimiter(TokenBucketOptions {.MaxTrackedClients = 0}),
                     std::invalid_argument);
    }
}   // namespace Flux::Test