#include "update/http.h"

#include <winhttp.h>

#include <algorithm>
#include <cctype>

namespace fd::update {
namespace {

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
    operator HINTERNET() const { return h; }
};

}  // namespace

std::string httpsHost(const std::string& url) {
    constexpr std::string_view scheme = "https://";
    if (url.rfind(scheme, 0) != 0) return {};
    const size_t end = url.find_first_of("/?#", scheme.size());
    std::string host = url.substr(scheme.size(), end == std::string::npos ? end : end - scheme.size());
    // user names in addresses only serve to mislead
    if (host.find('@') != std::string::npos) return {};
    for (char& c : host) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return host;
}

HttpResponse httpsExchange(const HttpRequest& request) {
    HttpResponse response;
    const std::wstring url = widen(request.url);
    URL_COMPONENTS parts{sizeof parts};
    wchar_t host[256], path[4096], extra[4096];
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 4096;
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return response;

    Handle session{WinHttpOpen(L"FeliDesk", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!session) return response;
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);
    Handle connection{WinHttpConnect(session, host, parts.nPort, 0)};
    if (!connection) return response;
    const std::wstring target = std::wstring(path) + extra;
    Handle call{WinHttpOpenRequest(connection, widen(request.method).c_str(), target.c_str(), nullptr,
                                   WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!call) return response;
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(call, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
    for (const auto& [name, value] : request.headers) {
        const std::wstring line = widen(name + ": " + value);
        WinHttpAddRequestHeaders(call, line.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
    }
    void* body = request.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data());
    const DWORD size = static_cast<DWORD>(request.body.size());
    if (!WinHttpSendRequest(call, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body, size, size, 0) ||
        !WinHttpReceiveResponse(call, nullptr))
        return response;
    DWORD status = 0, length = sizeof status;
    if (!WinHttpQueryHeaders(call, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &length,
                             nullptr))
        return response;
    if (status >= 300 && status < 400) {
        wchar_t location[8192];
        DWORD n = sizeof location;
        if (WinHttpQueryHeaders(call, WINHTTP_QUERY_LOCATION, nullptr, location, &n, nullptr))
            response.location = narrow(location);
        response.status = static_cast<int>(status);
        return response;
    }
    uint64_t expected = 0;
    wchar_t text[32];
    DWORD n = sizeof text;
    if (WinHttpQueryHeaders(call, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, text, &n, nullptr))
        expected = _wcstoui64(text, nullptr, 10);
    uint64_t received = 0;
    std::vector<char> block(64 * 1024);
    while (true) {
        DWORD got = 0;
        if (!WinHttpReadData(call, block.data(), static_cast<DWORD>(block.size()), &got)) return {};
        if (!got) break;
        received += got;
        if (received > request.limit) return {};
        if (request.file && status == 200) {
            DWORD written = 0;
            if (!WriteFile(request.file, block.data(), got, &written, nullptr) || written != got) return {};
        } else {
            response.body.append(block.data(), got);
        }
        if (request.progress && !request.progress(received, expected)) return {};
    }
    // a connection cut short is not a successful download
    if (expected && received != expected) return {};
    response.status = static_cast<int>(status);
    return response;
}

HttpResponse httpsFollow(HttpRequest request, const Transport& exchange) {
    for (int hop = 0; hop < 6; ++hop) {
        if (httpsHost(request.url).empty()) return {};
        HttpResponse response = exchange(request);
        const int s = response.status;
        if (s != 301 && s != 302 && s != 303 && s != 307 && s != 308) return response;
        if (httpsHost(response.location) != httpsHost(request.url))
            std::erase_if(request.headers, [](const auto& h) { return _stricmp(h.first.c_str(), "Authorization") == 0; });
        request.url = response.location;
        if (s == 303) {
            request.method = "GET";
            request.body.clear();
        }
    }
    return {};
}

}  // namespace fd::update
