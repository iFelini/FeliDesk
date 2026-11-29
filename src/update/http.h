// Minimal HTTPS client on WinHTTP (system proxy, certificates checked by Windows), used to
// look for updates. Redirects are followed here so that the authorisation never travels to
// a different server.
#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include "core/util.h"

namespace fd::update {

struct HttpRequest {
    std::string method = "GET";
    std::string url;  // https only
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    HANDLE file = nullptr;  // a successful answer is written here instead of `body`
    size_t limit = 4 << 20;  // largest answer accepted
    // received and expected bytes; false stops the download
    std::function<bool(uint64_t, uint64_t)> progress;
};

struct HttpResponse {
    int status = 0;  // 0: no answer
    std::string body;
    std::string location;  // of a redirect
};

using Transport = std::function<HttpResponse(const HttpRequest&)>;

// One exchange, without following redirects.
HttpResponse httpsExchange(const HttpRequest& request);
// The exchange with its redirects (at most five), dropping "Authorization" as soon as the
// server changes.
HttpResponse httpsFollow(HttpRequest request, const Transport& exchange);
// Host part of an https address, lower case; empty if it is not one.
std::string httpsHost(const std::string& url);

}  // namespace fd::update
