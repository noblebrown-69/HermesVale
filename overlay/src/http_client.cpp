#include "http_client.hpp"

#include <algorithm>
#include <cctype>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#include <mutex>
#endif

namespace hv {

#if defined(_WIN32)

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

}  // namespace

const char* httpBackendName() { return "WinHTTP"; }

HttpResponse httpRequest(const HttpRequest& req) {
    HttpResponse res;
    const std::wstring url = widen(req.url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength =
        static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        res.error = "invalid URL";
        return res;
    }
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;

    Handle session{WinHttpOpen(L"HermesVale/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) { res.error = "WinHttpOpen failed"; return res; }
    const int ms = std::max(1, req.timeoutSeconds) * 1000;
    WinHttpSetTimeouts(session.h, ms, ms, ms, ms);

    Handle conn{WinHttpConnect(session.h, host.c_str(), uc.nPort, 0)};
    if (!conn.h) { res.error = "connect failed"; return res; }
    const std::wstring method = widen(req.method);
    Handle request{WinHttpOpenRequest(conn.h, method.c_str(), path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      https ? WINHTTP_FLAG_SECURE : 0)};
    if (!request.h) { res.error = "open request failed"; return res; }

    std::wstring headers;
    for (const auto& [k, v] : req.headers) headers += widen(k + ": " + v + "\r\n");

    if (!WinHttpSendRequest(request.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            headers.empty() ? 0 : static_cast<DWORD>(-1),
                            req.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                             : const_cast<char*>(req.body.data()),
                            static_cast<DWORD>(req.body.size()),
                            static_cast<DWORD>(req.body.size()), 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) {
        res.error = "request failed (WinHTTP error " + std::to_string(GetLastError()) + ")";
        return res;
    }
    DWORD status = 0, len = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
    res.status = static_cast<long>(status);
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail) || avail == 0) break;
        std::string buf(avail, '\0');
        DWORD got = 0;
        if (!WinHttpReadData(request.h, buf.data(), avail, &got)) break;
        res.body.append(buf.data(), got);
        if (res.body.size() > 16u * 1024u * 1024u) break;
    }
    res.ok = true;
    return res;
}

#else

namespace {
std::once_flag g_curlInit;
std::size_t writeBody(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    const std::size_t n = size * nmemb;
    if (out->size() + n > 16u * 1024u * 1024u) return 0;
    out->append(ptr, n);
    return n;
}
}  // namespace

const char* httpBackendName() { return "libcurl"; }

HttpResponse httpRequest(const HttpRequest& req) {
    HttpResponse res;
    std::call_once(g_curlInit, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    CURL* curl = curl_easy_init();
    if (!curl) { res.error = "curl_easy_init failed"; return res; }

    curl_slist* headers = nullptr;
    for (const auto& [k, v] : req.headers) headers = curl_slist_append(headers, (k + ": " + v).c_str());

    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    if (req.method != "GET") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(std::max(1, req.timeoutSeconds)));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "HermesVale/1.0");

    const CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
        res.ok = true;
    } else {
        res.error = curl_easy_strerror(rc);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return res;
}

#endif

}  // namespace hv
