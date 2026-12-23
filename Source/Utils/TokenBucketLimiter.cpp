#include "TokenBucketLimiter.hpp"

#include <algorithm>
#include <stdexcept>

namespace
{
    auto GetRefillRate(const Flux::TokenBucketOptions& options) -> double
    {
        if (options.Capacity == 0 || options.RefillTokens == 0
            || options.RefillPeriod <= std::chrono::milliseconds::zero()
            || options.MaxTrackedClients == 0)
        {
            throw std::invalid_argument("Token bucket options must be greater than zero");
        }

        return static_cast<double>(options.RefillTokens)
             / std::chrono::duration<double>(options.RefillPeriod).count();
    }
}   // namespace

namespace Flux
{
    TokenBucketLimiter::TokenBucketLimiter(const TokenBucketOptions& options)
        : _options(options)
        , _refillRate(GetRefillRate(options))
        , _capacity(static_cast<double>(options.Capacity))
    {}

    auto TokenBucketLimiter::TryConsume(const std::string_view clientKey) -> bool
    {
        const auto now = Clock::now();
        const std::scoped_lock lock(_mutex);

        if (now >= _nextCleanup)
        {
            RemoveExpiredBuckets(now);
            _nextCleanup = now + std::chrono::minutes(1);
        }

        const auto key = std::string(clientKey);
        auto bucketIterator = _buckets.find(key);
        if (bucketIterator == _buckets.end())
        {
            if (_buckets.size() >= _options.MaxTrackedClients)
                return false;

            bucketIterator = _buckets
                                 .emplace(key,
                                          Bucket {
                                              .Tokens = _capacity,
                                              .LastRefill = now,
                                              .LastSeen = now,
                                          })
                                 .first;
        }

        auto& bucket = bucketIterator->second;
        const auto elapsedSeconds = std::chrono::duration<double>(now - bucket.LastRefill).count();
        bucket.Tokens = std::min(_capacity, bucket.Tokens + (elapsedSeconds * _refillRate));
        bucket.LastRefill = now;
        bucket.LastSeen = now;

        if (bucket.Tokens < 1.0)
            return false;

        bucket.Tokens -= 1.0;
        return true;
    }

    auto TokenBucketLimiter::RemoveExpiredBuckets(const Clock::time_point now) -> void
    {
        const auto fullRefillSeconds = std::chrono::duration<double>(_options.RefillPeriod)
                                     * (static_cast<double>(_options.Capacity)
                                        / static_cast<double>(_options.RefillTokens));

        for (auto iterator = _buckets.begin(); iterator != _buckets.end();)
        {
            if (std::chrono::duration<double>(now - iterator->second.LastSeen) >= fullRefillSeconds)
            {
                iterator = _buckets.erase(iterator);
            }
            else
            {
                ++iterator;
            }
        }
    }
}   // namespace Flux
