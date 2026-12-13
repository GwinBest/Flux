#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <future>
#include <utility>

#include "Utils/Error.hpp"

namespace Flux
{
    template<typename Operation>
    auto DispatchOperation(const boost::asio::any_io_executor& executor, Operation&& operation)
        -> std::future<Result>
    {
        std::packaged_task<Result()> task(
            [operation = std::forward<Operation>(
                 operation)]() mutable -> Result {   // NOLINT(*-redundant-lambda-parameter-list)
                try
                {
                    return operation();
                }
                catch (...)
                {
                    return std::unexpected(MakeErrorCode(Error::ConnectionException));
                }
            });
        auto future = task.get_future();
        boost::asio::dispatch(
            executor,
            [task = std::move(task)]() mutable       // NOLINT(*-redundant-lambda-parameter-list)
            -> void { task(); });
        return future;
    }
}   // namespace Flux
