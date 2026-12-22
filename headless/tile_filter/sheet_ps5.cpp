// SPDX-License-Identifier: GPL-3.0-or-later
#include "sheet_ps5.h"

#include "../update_check/console_curl.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <pthread.h>
#include <string>
#include <string_view>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#if defined(__PROSPERO__)
extern "C" int sceKernelDebugOutText(int, const char*);
#endif

namespace Eden::TileFilter {
namespace {

void Ps5LogLine(const std::string& line) {
    std::string text = line;
    text.push_back('\n');
    std::fputs(text.c_str(), stderr);
#if defined(__PROSPERO__)
    (void)sceKernelDebugOutText(0, text.c_str());
#endif
}

CaState CheckCaFile(const std::string& path) {
    CaState state;
    if (path.empty()) {
        return state;
    }
    struct stat info {};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        return state;
    }
    state.exists = true;
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file != nullptr) {
        state.readable = true;
        std::fclose(file);
    }
    return state;
}

pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
CURLcode g_curl_start = CURLE_FAILED_INIT;

void StartCurlOnce() {
    g_curl_start = curl_global_init(CURL_GLOBAL_DEFAULT);
}

struct TransferSink {
    ResponseBuffer* buffer = nullptr;
};

std::size_t OnBody(char* data, std::size_t size, std::size_t count, void* user) {
    if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
        return 0;
    }
    const std::size_t bytes = size * count;
    auto* sink = static_cast<TransferSink*>(user);
    if (sink == nullptr || sink->buffer == nullptr) {
        return 0;
    }
    return sink->buffer->Append(data, bytes) ? bytes : 0;
}

bool HeaderNameIs(std::string_view name, std::string_view expected) {
    if (name.size() != expected.size()) {
        return false;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (static_cast<char>(std::tolower(c)) != expected[i]) {
            return false;
        }
    }
    return true;
}

std::string_view TrimHeaderValue(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
        value.remove_suffix(1);
    }
    return value;
}

void StoreHeader(std::string& out, std::string_view value, std::size_t max_length = 2048) {
    value = TrimHeaderValue(value);
    if (value.size() > max_length) {
        value = value.substr(0, max_length);
    }
    out.assign(value.data(), value.size());
}

struct CapturedHeaders {
    std::string location;
    std::string retry_after;
    std::string etag;
    std::string last_modified;
};

std::size_t OnHeader(char* data, std::size_t size, std::size_t count, void* user) {
    if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
        return 0;
    }
    const std::size_t bytes = size * count;
    auto* headers = static_cast<CapturedHeaders*>(user);
    if (headers == nullptr) {
        return bytes;
    }
    std::string_view line(data, bytes);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0) {
        return bytes;
    }
    const std::string_view name = line.substr(0, colon);
    const std::string_view value = line.substr(colon + 1);
    if (HeaderNameIs(name, "location")) {
        StoreHeader(headers->location, value);
    } else if (HeaderNameIs(name, "retry-after")) {
        StoreHeader(headers->retry_after, value);
    } else if (HeaderNameIs(name, "etag")) {
        StoreHeader(headers->etag, value);
    } else if (HeaderNameIs(name, "last-modified")) {
        StoreHeader(headers->last_modified, value);
    }
    return bytes;
}

// Issue #249: the address of the last socket curl opened, and the errno of a failed socket().
struct SocketTrace {
    std::string peer;
    int socket_errno = 0;
};

std::string FormatPeer(const struct sockaddr* address) {
    char text[INET6_ADDRSTRLEN] = {};
    if (address->sa_family == AF_INET) {
        const auto* in = reinterpret_cast<const struct sockaddr_in*>(address);
        if (inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text)) == nullptr) {
            return "af2_unprintable";
        }
        return std::string(text) + ":" + std::to_string(ntohs(in->sin_port));
    }
    if (address->sa_family == AF_INET6) {
        const auto* in6 = reinterpret_cast<const struct sockaddr_in6*>(address);
        if (inet_ntop(AF_INET6, &in6->sin6_addr, text, sizeof(text)) == nullptr) {
            return "af28_unprintable";
        }
        return "[" + std::string(text) + "]:" + std::to_string(ntohs(in6->sin6_port));
    }
    return "af" + std::to_string(static_cast<int>(address->sa_family));
}

// Opens the socket exactly as libcurl does by default, and records the target address.
curl_socket_t OnOpenSocket(void* user, curlsocktype purpose, struct curl_sockaddr* address) {
    (void)purpose;
    auto* trace = static_cast<SocketTrace*>(user);
    if (trace != nullptr) {
        trace->peer = FormatPeer(&address->addr);
    }
    const curl_socket_t socket_fd = socket(address->family, address->socktype, address->protocol);
    if (socket_fd == CURL_SOCKET_BAD && trace != nullptr) {
        trace->socket_errno = errno;
    }
    return socket_fd;
}

} // namespace

SheetConfig SheetPs5Config(SheetEndpoint endpoint, const std::string& spreadsheet_id,
                           const std::string& gid, const std::string& elf_sha256) {
    SheetConfig config = ReadSheetConfig(std::getenv(kFetchSwitch));
    config.export_url = BuildSheetUrl(endpoint, spreadsheet_id, gid);
    config.elf_sha256 = elf_sha256;
    const char* ca_file = console_curl_ca_file();
    if (ca_file != nullptr) {
        config.ca_source = ca_file;
    }
    return config;
}

Runtime SheetPs5Runtime(const SheetConfig& config, LogSink log) {
    Runtime runtime;
    runtime.transport = [](const TransportRequest& request) { return SheetPs5Transport(request); };
    const std::string ca_source = config.ca_source;
    runtime.ca_probe = [ca_source]() { return CheckCaFile(ca_source); };
    runtime.now_unix = []() -> std::int64_t {
        return static_cast<std::int64_t>(std::time(nullptr));
    };
    runtime.monotonic_ms = []() -> std::int64_t {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    runtime.log = log ? std::move(log) : LogSink(Ps5LogLine);
    return runtime;
}

TransportResponse SheetPs5Transport(const TransportRequest& request) {
    TransportResponse response;
    (void)pthread_once(&g_curl_once, StartCurlOnce);
    if (g_curl_start != CURLE_OK) {
        response.code = TransportCode::Other;
        response.detail = "curl_global_init";
        return response;
    }
    CURL* easy = curl_easy_init();
    if (easy == nullptr) {
        response.code = TransportCode::Other;
        response.detail = "curl_easy_init";
        return response;
    }

    // The console shim sets NOSIGNAL, CAINFO and the non-blocking socket callback.
    console_curl_setup(easy);

    // Fixed TLS and redirect policy. Never lower either verify value, and never
    // follow redirects inside libcurl: the caller checks each Location.
    (void)curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    (void)curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    (void)curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "https");
    (void)curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    (void)curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
    (void)curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 0L);
    if (!request.ca_source.empty()) {
        (void)curl_easy_setopt(easy, CURLOPT_CAINFO, request.ca_source.c_str());
    }
    (void)curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str());
    (void)curl_easy_setopt(easy, CURLOPT_USERAGENT, request.user_agent.c_str());
    (void)curl_easy_setopt(easy, CURLOPT_HTTP_VERSION,
                           static_cast<long>(CURL_HTTP_VERSION_1_1));
    (void)curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS,
                           static_cast<long>(request.connect_timeout_ms));
    (void)curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, static_cast<long>(request.total_timeout_ms));
    (void)curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "identity");
    (void)curl_easy_setopt(easy, CURLOPT_MAXFILESIZE_LARGE,
                           static_cast<curl_off_t>(request.max_response_bytes));

    // Conditional request headers (issue #240), sent only when the caller set a validator.
    struct curl_slist* request_headers = nullptr;
    if (!request.if_none_match.empty()) {
        const std::string line = "If-None-Match: " + request.if_none_match;
        struct curl_slist* const next = curl_slist_append(request_headers, line.c_str());
        request_headers = next != nullptr ? next : request_headers;
    }
    if (!request.if_modified_since.empty()) {
        const std::string line = "If-Modified-Since: " + request.if_modified_since;
        struct curl_slist* const next = curl_slist_append(request_headers, line.c_str());
        request_headers = next != nullptr ? next : request_headers;
    }
    if (request_headers != nullptr) {
        (void)curl_easy_setopt(easy, CURLOPT_HTTPHEADER, request_headers);
    }

    ResponseBuffer buffer;
    buffer.limit = request.max_response_bytes;
    TransferSink sink{&buffer};
    CapturedHeaders headers;
    (void)curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, OnBody);
    (void)curl_easy_setopt(easy, CURLOPT_WRITEDATA, &sink);
    (void)curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, OnHeader);
    (void)curl_easy_setopt(easy, CURLOPT_HEADERDATA, &headers);

    // Issue #249 diagnostics: target address, connect errno and curl's own error text.
    SocketTrace socket_trace;
    char error_text[CURL_ERROR_SIZE] = {};
    (void)curl_easy_setopt(easy, CURLOPT_OPENSOCKETFUNCTION, OnOpenSocket);
    (void)curl_easy_setopt(easy, CURLOPT_OPENSOCKETDATA, &socket_trace);
    (void)curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error_text);

    const CURLcode code = curl_easy_perform(easy);
    long status = 0;
    long verify_result = 0;
    long os_errno = 0;
    (void)curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
    (void)curl_easy_getinfo(easy, CURLINFO_SSL_VERIFYRESULT, &verify_result);
    (void)curl_easy_getinfo(easy, CURLINFO_OS_ERRNO, &os_errno);
    curl_easy_cleanup(easy);
    response.peer = std::move(socket_trace.peer);
    response.os_errno = os_errno != 0 ? os_errno : static_cast<long>(socket_trace.socket_errno);
    response.curl_error = error_text[0] != '\0' ? std::string(error_text)
                                                : std::string(curl_easy_strerror(code));
    curl_slist_free_all(request_headers);

    response.status = static_cast<int>(status);
    response.ssl_verify_result = static_cast<int>(verify_result);
    response.location = std::move(headers.location);
    response.retry_after = std::move(headers.retry_after);
    response.etag = std::move(headers.etag);
    response.last_modified = std::move(headers.last_modified);

    if (buffer.overflow || code == CURLE_FILESIZE_EXCEEDED) {
        response.too_large = true;
        response.code = TransportCode::Ok;
        return response;
    }
    response.body = std::move(buffer.bytes);
    switch (code) {
    case CURLE_OK:
        response.code = TransportCode::Ok;
        break;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
        response.code = TransportCode::CouldNotResolveHost;
        break;
    case CURLE_COULDNT_CONNECT:
        response.code = TransportCode::CouldNotConnect;
        break;
    case CURLE_OPERATION_TIMEDOUT:
        response.code = TransportCode::Timeout;
        break;
    case CURLE_RECV_ERROR:
        response.code = TransportCode::RecvError;
        break;
    case CURLE_SEND_ERROR:
        response.code = TransportCode::SendError;
        break;
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_ISSUER_ERROR:
        response.code = TransportCode::TlsVerifyFailed;
        break;
    case CURLE_SSL_CONNECT_ERROR:
        response.code = TransportCode::SslConnectError;
        break;
    case CURLE_SSL_CERTPROBLEM:
        response.code = TransportCode::SslCertProblem;
        break;
    case CURLE_SSL_CACERT_BADFILE:
        response.code = TransportCode::SslCacertBadfile;
        break;
    default:
        response.code = TransportCode::Other;
        break;
    }
    if (code != CURLE_OK) {
        response.detail = "curl_" + std::to_string(static_cast<int>(code));
    }
    return response;
}

} // namespace Eden::TileFilter
