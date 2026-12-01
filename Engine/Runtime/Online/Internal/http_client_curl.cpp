// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "http_client.h"

#if !defined(_WIN32) && !defined(__ANDROID__)

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string_view>
#include <system_error>

#include <curl/curl.h>

namespace AE::Online {
namespace {

/// The most redirects a request follows (release downloads redirect once, to storage).
inline constexpr long kMaximumRedirects = 5L;
/// Below this many bytes per second for the stall timeout, a transfer counts as stalled.
inline constexpr long kStallBytesPerSecond = 1L;
inline constexpr long kConnectTimeoutSeconds = 15L;
inline constexpr std::size_t kMaximumGetBodyBytes = 32U * 1024U * 1024U;
inline constexpr std::size_t kMaximumErrorBodyBytes = 64U * 1024U;

[[nodiscard]] bool IsValidHttpHeader(const HttpHeader& header) noexcept {
    if (header.name.empty()) {
        return false;
    }
    for (const char ch : header.name) {
        if (ch == '\r' || ch == '\n' || ch == '\0' || ch == ':') {
            return false;
        }
    }
    for (const char ch : header.value) {
        if (ch == '\r' || ch == '\n' || ch == '\0') {
            return false;
        }
    }
    return true;
}

void EnsureGlobalInit() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct BodyBufferSink final {
    std::string body;
    std::size_t limit = kMaximumGetBodyBytes;
    bool overflow = false;
};

struct DownloadSink final {
    std::filesystem::path tempPath;
    std::ofstream file;
    std::string* errorBody = nullptr;
    CURL* handle = nullptr;
    bool wroteFile = false;
    bool failed = false;
};

std::size_t AppendToBoundedString(char* data, const std::size_t size, const std::size_t count, void* user) {
    const std::size_t bytes = size * count;
    auto* sink = static_cast<BodyBufferSink*>(user);
    if (bytes > sink->limit - sink->body.size()) {
        sink->overflow = true;
        return 0U;
    }
    sink->body.append(data, bytes);
    return bytes;
}

std::size_t WriteDownload(char* data, const std::size_t size, const std::size_t count, void* user) {
    const std::size_t bytes = size * count;
    auto* sink = static_cast<DownloadSink*>(user);
    long status = 0;
    curl_easy_getinfo(sink->handle, CURLINFO_RESPONSE_CODE, &status);
    // An error page is kept (bounded) for the message rather than written as the file; redirect
    // intermediate bodies are ignored.
    if (IsHttpRedirectionStatus(status)) {
        return bytes;
    }
    if (!IsHttpSuccessStatus(status)) {
        if (sink->errorBody != nullptr && sink->errorBody->size() < kMaximumErrorBodyBytes) {
            const std::size_t take = std::min(bytes, kMaximumErrorBodyBytes - sink->errorBody->size());
            sink->errorBody->append(data, take);
        }
        return bytes;
    }
    if (!sink->file.is_open()) {
        sink->file.open(sink->tempPath, std::ios::binary | std::ios::trunc);
        if (!sink->file.is_open()) {
            sink->failed = true;
            return 0U;
        }
        sink->wroteFile = true;
    }
    sink->file.write(data, static_cast<std::streamsize>(bytes));
    if (!sink->file) {
        sink->failed = true;
        return 0U;
    }
    return bytes;
}

int ReportProgress(void* user, const curl_off_t total, const curl_off_t received, curl_off_t, curl_off_t) {
    const auto* progress = static_cast<const HttpProgress*>(user);
    if (progress != nullptr && *progress &&
        !(*progress)(static_cast<std::uint64_t>(received), static_cast<std::uint64_t>(total))) {
        return 1; // non-zero aborts the transfer
    }
    return 0;
}

/// One configured easy handle with its header list, released together.
class CurlRequest final {
public:
    explicit CurlRequest(const HttpRequest& request) : m_handle(curl_easy_init()) {
        if (m_handle == nullptr) {
            m_setupError = "Unable to start an HTTPS request.";
            return;
        }
        for (const HttpHeader& header : request.headers) {
            if (!IsValidHttpHeader(header)) {
                m_setupError = "Invalid HTTP header.";
                return;
            }
            curl_slist* const updated = curl_slist_append(m_headers, (header.name + ": " + header.value).c_str());
            if (updated == nullptr) {
                m_setupError = "Unable to allocate HTTP headers.";
                return;
            }
            m_headers = updated;
        }
        curl_easy_setopt(m_handle, CURLOPT_URL, request.url.c_str());
        curl_easy_setopt(m_handle, CURLOPT_HTTPHEADER, m_headers);
        curl_easy_setopt(m_handle, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(m_handle, CURLOPT_MAXREDIRS, kMaximumRedirects);
        // Never hand credentials to the host a redirect points at.
        curl_easy_setopt(m_handle, CURLOPT_UNRESTRICTED_AUTH, 0L);
        curl_easy_setopt(m_handle, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(m_handle, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        curl_easy_setopt(m_handle, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
        curl_easy_setopt(m_handle, CURLOPT_LOW_SPEED_LIMIT, kStallBytesPerSecond);
        curl_easy_setopt(m_handle, CURLOPT_LOW_SPEED_TIME, static_cast<long>(request.stallTimeout.count()));
        curl_easy_setopt(m_handle, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(m_handle, CURLOPT_ERRORBUFFER, m_error);
        m_ready = true;
    }
    CurlRequest(const CurlRequest&) = delete;
    CurlRequest& operator=(const CurlRequest&) = delete;
    ~CurlRequest() {
        curl_slist_free_all(m_headers);
        if (m_handle != nullptr) {
            curl_easy_cleanup(m_handle);
        }
    }

    [[nodiscard]] bool Ready() const noexcept { return m_ready; }
    [[nodiscard]] const std::string& SetupError() const noexcept { return m_setupError; }
    [[nodiscard]] CURL* Handle() const noexcept { return m_handle; }

    [[nodiscard]] HttpResponse Perform() {
        HttpResponse response;
        const CURLcode code = curl_easy_perform(m_handle);
        if (code != CURLE_OK) {
            response.error = m_error[0] != '\0' ? std::string(m_error) : std::string(curl_easy_strerror(code));
            return response;
        }
        response.reached = true;
        curl_easy_getinfo(m_handle, CURLINFO_RESPONSE_CODE, &response.status);
        return response;
    }

private:
    CURL* m_handle = nullptr;
    curl_slist* m_headers = nullptr;
    char m_error[CURL_ERROR_SIZE] = {};
    std::string m_setupError;
    bool m_ready = false;
};

class CurlHttpClient final : public IHttpClient {
public:
    CurlHttpClient() { EnsureGlobalInit(); }

    HttpResponse Get(const HttpRequest& request) override {
        CurlRequest curl(request);
        if (!curl.Ready()) {
            return {false, 0, {}, curl.SetupError()};
        }
        BodyBufferSink sink;
        curl_easy_setopt(curl.Handle(), CURLOPT_WRITEFUNCTION, &AppendToBoundedString);
        curl_easy_setopt(curl.Handle(), CURLOPT_WRITEDATA, &sink);
        HttpResponse response = curl.Perform();
        if (sink.overflow) {
            response.reached = false;
            response.error = "HTTPS response body exceeded maximum allowed size.";
            return response;
        }
        response.body = std::move(sink.body);
        return response;
    }

    HttpResponse Download(const HttpRequest& request, const std::filesystem::path& file,
                                const HttpProgress& progress) override {
        CurlRequest curl(request);
        if (!curl.Ready()) {
            return {false, 0, {}, curl.SetupError()};
        }
        std::filesystem::path tempPath = file;
        tempPath += ".part";
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);
        std::string errorBody;
        DownloadSink sink{tempPath, {}, &errorBody, curl.Handle(), false, false};
        curl_easy_setopt(curl.Handle(), CURLOPT_WRITEFUNCTION, &WriteDownload);
        curl_easy_setopt(curl.Handle(), CURLOPT_WRITEDATA, &sink);
        curl_easy_setopt(curl.Handle(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.Handle(), CURLOPT_XFERINFOFUNCTION, &ReportProgress);
        curl_easy_setopt(curl.Handle(), CURLOPT_XFERINFODATA, &progress);
        HttpResponse response = curl.Perform();
        if (sink.file.is_open()) {
            sink.file.close();
            if (!sink.file) {
                sink.failed = true;
            }
        }
        if (sink.failed) {
            std::filesystem::remove(tempPath, ec);
            response.reached = false;
            response.error = "Unable to write " + file.string();
        } else if (response.IsSuccess()) {
            if (!sink.wroteFile) {
                std::ofstream emptyOut(tempPath, std::ios::binary | std::ios::trunc);
                emptyOut.close();
            }
            std::filesystem::rename(tempPath, file, ec);
            if (ec) {
                std::filesystem::remove(tempPath, ec);
                response.reached = false;
                response.error = "Unable to write " + file.string();
            }
        } else {
            std::filesystem::remove(tempPath, ec);
        }
        response.body = std::move(errorBody);
        return response;
    }
};

} // namespace

std::unique_ptr<IHttpClient> CreatePlatformHttpClient() {
    return std::make_unique<CurlHttpClient>();
}

} // namespace AE::Online

#endif
