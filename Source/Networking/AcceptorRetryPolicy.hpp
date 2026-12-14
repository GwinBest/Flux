#pragma once

#include <algorithm>
#include <boost/asio/error.hpp>
#include <boost/system/error_code.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace Flux::Detail
{
    inline constexpr std::size_t AcceptFailureLogFrequency = 10;

    enum class AcceptErrorPolicy : std::uint8_t
    {
        Cancelled,
        RetryImmediately,
        RetryWithBackoff,
        StopRetrying,
    };

    [[nodiscard]] inline auto ClassifyAcceptError(const boost::system::error_code& error) noexcept
        -> AcceptErrorPolicy
    {
        if (error == boost::asio::error::operation_aborted)
            return AcceptErrorPolicy::Cancelled;

        if (error == boost::asio::error::connection_aborted
            || error == boost::asio::error::connection_reset)
            return AcceptErrorPolicy::RetryImmediately;

        if (error == boost::asio::error::would_block || error == boost::asio::error::try_again
            || error == boost::asio::error::no_descriptors
            || error == boost::asio::error::no_buffer_space
            || error == boost::asio::error::no_memory || error == boost::asio::error::network_down
            || error == boost::asio::error::network_reset
            || error == boost::asio::error::network_unreachable
            || error == boost::asio::error::host_unreachable)
        {
            return AcceptErrorPolicy::RetryWithBackoff;
        }

        return AcceptErrorPolicy::StopRetrying;
    }

    [[nodiscard]] inline auto GetAcceptRetryDelay(const std::size_t consecutiveFailures) noexcept
        -> std::chrono::milliseconds
    {
        constexpr auto initialRetryInterval = std::chrono::milliseconds(100);
        constexpr auto maximumRetryInterval = std::chrono::milliseconds(5000);

        auto interval = initialRetryInterval;
        for (std::size_t attempt = 1;
             attempt < consecutiveFailures && interval < maximumRetryInterval;
             ++attempt)
        {
            interval = std::min(interval * 2, maximumRetryInterval);
        }

        return interval;
    }

    [[nodiscard]] constexpr auto
        ShouldLogAcceptFailure(const std::size_t consecutiveFailures) noexcept -> bool
    {
        return consecutiveFailures > 0
            && (consecutiveFailures == 1 || consecutiveFailures % AcceptFailureLogFrequency == 0);
    }
}   // namespace Flux::Detail
