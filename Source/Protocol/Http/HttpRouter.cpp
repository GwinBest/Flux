#include "HttpRouter.hpp"

#include <algorithm>
#include <boost/beast/http/verb.hpp>
#include <utility>

#include "Protocol/Http/HttpRequest.hpp"
#include "Protocol/Http/HttpResponse.hpp"
#include "Utils/Log.hpp"

namespace Flux
{
    auto HttpRouter::AddRoute(const HttpRouteKey& key, const HttpHandler& handler) -> bool
    {
        if (!handler)
        {
            WarnLog("Route handler is empty: {} '{}'", ToString(key.Method), key.Path);
            return false;
        }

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
        std::vector<HttpMethod> allowedMethods;
        return MatchRoute(request, response, allowedMethods);
    }

    auto HttpRouter::MatchRoute(const HttpRequest& request,
                                HttpResponse& response,
                                std::vector<HttpMethod>& allowedMethods) const -> bool
    {
        const HttpRouteKey key {
            .Method = request.Method(),
            .Path = std::string(request.Path()),
        };

        HttpHandler handler;
        bool routeMatched = false;
        {
            const std::shared_lock lock(_mutex);
            const auto it = _route.find(key);   // NOLINT(*-identifier-length)
            if (it == _route.end())
            {
                allowedMethods.clear();
                for (const auto& [routeKey, routeHandler] : _route)
                {
                    static_cast<void>(routeHandler);
                    if (routeKey.Path == key.Path && routeKey.Method != HttpMethod::Unknown)
                        allowedMethods.push_back(routeKey.Method);
                }
            }
            else
            {
                allowedMethods.clear();
                routeMatched = true;
                handler = it->second;
            }
        }

        if (!routeMatched)
        {
            std::ranges::sort(allowedMethods,
                              [](const HttpMethod lhs, const HttpMethod rhs) -> bool {
                                  return ToString(lhs) < ToString(rhs);
                              });
            return false;
        }

        handler(request, response);
        return true;
    }
}   // namespace Flux
