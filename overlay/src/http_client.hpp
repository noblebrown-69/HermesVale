#pragma once
// Tiny HTTP client abstraction.
//   Linux/macOS: libcurl
//   Windows:     WinHTTP (system library, no extra DLLs)

#include <string>
#include <utility>
#include <vector>

namespace hv {

struct HttpRequest {
    std::string url;
    std::string method = "POST";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    int timeoutSeconds = 60;
};

struct HttpResponse {
    bool ok = false;       // transport succeeded (any HTTP status)
    long status = 0;       // HTTP status code
    std::string body;
    std::string error;     // transport error, if !ok
};

HttpResponse httpRequest(const HttpRequest& req);

// Name of the backend in use, for diagnostics.
const char* httpBackendName();

}  // namespace hv
