#pragma once

#include <chrono>
#include <cstddef>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Flux
{
    struct TokenBucketOptions final
    {
        static constexpr std::size_t DefaultCapacity = 10;
        static constexpr std::size_t DefaultRefillTokens = 60;
        static constexpr auto DefaultRefillPeriod = std::chrono::minutes(1);
        static constexpr std::size_t
            DefaultMaxTrackedClients = std::numeric_limits<std::uint16_t>::max();

        std::size_t Capacity = DefaultCapacity;
        std::size_t RefillTokens = DefaultRefillTokens;
        std::chrono::milliseconds RefillPeriod = DefaultRefillPeriod;
        std::size_t MaxTrackedClients = DefaultMaxTrackedClients;
    };

    class TokenBucketLimiter final
    {
    public:
        explicit TokenBucketLimiter(const TokenBucketOptions& options = {});

        [[nodiscard]] auto TryConsume(std::string_view clientKey) -> bool;

    private:
        using Clock = std::chrono::steady_clock;

        struct Bucket final
        {
            double Tokens {};
            Clock::time_point LastRefill;
            Clock::time_point LastSeen;
        };

        auto RemoveExpiredBuckets(Clock::time_point now) -> void;

        const TokenBucketOptions _options;
        const double _refillRate;
        const double _capacity;
        std::unordered_map<std::string, Bucket> _buckets;
        std::mutex _mutex;
        Clock::time_point _nextCleanup = Clock::now();
    };
}   // namespace Flux
