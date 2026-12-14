#pragma once

#include <cstddef>

namespace Flux::Detail
{
    [[nodiscard]] constexpr auto WouldExceedSendQueueLimit(const std::size_t pendingBytes,
                                                           const std::size_t incomingBytes,
                                                           const std::size_t maxSendQueue) noexcept
        -> bool
    {
        return incomingBytes > maxSendQueue || pendingBytes > maxSendQueue - incomingBytes;
    }
}   // namespace Flux::Detail
