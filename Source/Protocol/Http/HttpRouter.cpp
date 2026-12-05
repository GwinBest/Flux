#include "HttpRouter.hpp"

#include <boost/beast/http/verb.hpp>
#include <utility>

#include "Protocol/Http/HttpRequest.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Utils/Log.hpp"

namespace Flux
{
    auto HttpRouter::AddRoute(const HttpRouteKey& key, const HttpHandler& handler) -> bool
    {
        bool inserted = false;
        {
            const std::unique_lock lock(_mutex);
            inserted = _route.try_emplace(key, handler).second;
        }

        if (!inserted)
        {
            WarnLog("Route conflict: {} '{}' is already registered!",
                    ToString(key.Method),
                    key.Path);
        }

        return inserted;
    }

    auto HttpRouter::MatchRoute(const HttpRequest& request, HttpResponse& response) const -> bool
    {
        const HttpRouteKey key {
            .Method = request.Method(),
            .Path = std::string(request.Path()),
        };

        HttpHandler handler;
        {
            const std::shared_lock lock(_mutex);
            const auto it = _route.find(key);   // NOLINT(*-identifier-length)
            if (it == _route.end())
                return false;
            handler = it->second;
        }

        handler(request, response);
        return true;
    }
}   // namespace Flux
