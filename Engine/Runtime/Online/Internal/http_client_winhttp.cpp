// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "http_client.h"

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cwctype>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace AE::Online {
namespace {

inline constexpr DWORD kMaximumRedirects = 5U;
inline constexpr std::size_t kReadChunkBytes = 1U << 16U;
inline constexpr std::size_t kMaximumGetBodyBytes = 32U * 1024U * 1024U;
inline constexpr std::size_t kMaximumErrorBodyBytes = 64U * 1024U;
inline constexpr wchar_t kUserAgent[] = L"AfterlightEngine";
inline constexpr std::wstring_view kAuthorizationHeader = L"Authorization";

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

[[nodiscard]] std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

[[nodiscard]] std::string LastError(const char* what) {
    return std::string(what) + ": " + std::system_category().message(static_cast<int>(GetLastError()));
}

/// Owns a WinHTTP handle.
class WinHttpHandle final {
public:
    explicit WinHttpHandle(HINTERNET handle = nullptr) : m_handle(handle) {}
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    ~WinHttpHandle() {
        if (m_handle != nullptr) {
            WinHttpCloseHandle(m_handle);
        }
    }
    [[nodiscard]] HINTERNET Get() const noexcept { return m_handle; }

private:
    HINTERNET m_handle;
};

struct ParsedUrl final {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
};

[[nodiscard]] bool ParseHttpsUrl(const std::wstring& url, ParsedUrl& parsed) {
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components) || components.nScheme != INTERNET_SCHEME_HTTPS) {
        return false;
    }
    parsed.host.assign(components.lpszHostName, components.dwHostNameLength);
    parsed.path.assign(components.lpszUrlPath, components.dwUrlPathLength);
    parsed.path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    parsed.port = components.nPort;
    return true;
}

[[nodiscard]] std::wstring ResolveRedirectUrl(const ParsedUrl& base, const std::wstring& location) {
    if (location.find(L"://") != std::wstring::npos) {
        return location;
    }
    std::wstring authority = L"https://" + base.host;
    if (base.port != INTERNET_DEFAULT_HTTPS_PORT && base.port != 0) {
        authority += L":" + std::to_wstring(base.port);
    }
    if (location.starts_with(L"//")) {
        return L"https:" + location;
    }
    if (location.starts_with(L"/")) {
        return authority + location;
    }
    const std::size_t slash = base.path.rfind(L'/');
    const std::wstring prefix = slash == std::wstring::npos ? L"/" : base.path.substr(0, slash + 1U);
    return authority + prefix + location;
}

[[nodiscard]] std::uint64_t QueryContentLength64(HINTERNET handle) {
    DWORD bytes = 0U;
    WinHttpQueryHeaders(handle, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                        &bytes, WINHTTP_NO_HEADER_INDEX);
    if (bytes == 0U) {
        return 0U;
    }
    std::wstring wide(bytes / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                             wide.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) {
        return 0U;
    }
    std::string ascii;
    for (const wchar_t ch : wide) {
        if (ch >= L'0' && ch <= L'9') {
            ascii.push_back(static_cast<char>(ch));
        }
    }
    std::uint64_t total = 0U;
    if (!ascii.empty()) {
        std::from_chars(ascii.data(), ascii.data() + ascii.size(), total);
    }
    return total;
}

/// Performs one request. Redirects are followed by hand so the Authorization header is dropped
/// whenever the host changes. `sink` receives successful body bytes; error bodies go to the response.
template <class Sink>
[[nodiscard]] HttpResponse Perform(const HttpRequest& request, Sink&& sink, const HttpProgress* progress) {
    HttpResponse response;
    for (const HttpHeader& header : request.headers) {
        if (!IsValidHttpHeader(header)) {
            response.error = "Invalid HTTP header.";
            return response;
        }
    }
    WinHttpHandle session(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                         WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.Get() == nullptr) {
        response.error = LastError("Unable to start WinHTTP");
        return response;
    }
    const int timeoutMs =
        static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(request.stallTimeout).count());
    WinHttpSetTimeouts(session.Get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    std::wstring url = Widen(request.url);
    std::wstring originalHost;
    for (DWORD redirect = 0U; redirect <= kMaximumRedirects; ++redirect) {
        ParsedUrl parsed;
        if (!ParseHttpsUrl(url, parsed)) {
            response.error = "Only https addresses are allowed.";
            return response;
        }
        if (originalHost.empty()) {
            originalHost = parsed.host;
        }
        WinHttpHandle connection(WinHttpConnect(session.Get(), parsed.host.c_str(), parsed.port, 0));
        WinHttpHandle handle(connection.Get() == nullptr
                                    ? nullptr
                                    : WinHttpOpenRequest(connection.Get(), L"GET", parsed.path.c_str(), nullptr,
                                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                         WINHTTP_FLAG_SECURE));
        if (handle.Get() == nullptr) {
            response.error = LastError("Unable to open the request");
            return response;
        }
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(handle.Get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        std::wstring headers;
        const bool sameHost = _wcsicmp(parsed.host.c_str(), originalHost.c_str()) == 0;
        for (const HttpHeader& header : request.headers) {
            const std::wstring name = Widen(header.name);
            if (!sameHost && _wcsicmp(name.c_str(), kAuthorizationHeader.data()) == 0) {
                continue;
            }
            headers += name + L": " + Widen(header.value) + L"\r\n";
        }
        if (!WinHttpSendRequest(handle.Get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                headers.empty() ? 0 : static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(handle.Get(), nullptr)) {
            response.error = LastError("The request failed");
            return response;
        }
        DWORD status = 0U;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(handle.Get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (IsHttpRedirectionStatus(static_cast<long>(status))) {
            DWORD locationBytes = 0U;
            WinHttpQueryHeaders(handle.Get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                                &locationBytes, WINHTTP_NO_HEADER_INDEX);
            std::wstring location(locationBytes / sizeof(wchar_t), L'\0');
            if (locationBytes == 0U ||
                !WinHttpQueryHeaders(handle.Get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                     location.data(), &locationBytes, WINHTTP_NO_HEADER_INDEX)) {
                response.error = "A redirect had no location.";
                return response;
            }
            location.resize(locationBytes / sizeof(wchar_t));
            while (!location.empty() && location.back() == L'\0') {
                location.pop_back();
            }
            url = ResolveRedirectUrl(parsed, location);
            continue;
        }
        response.reached = true;
        response.status = static_cast<long>(status);
        const std::uint64_t total = QueryContentLength64(handle.Get());
        std::array<char, kReadChunkBytes> chunk{};
        std::uint64_t received = 0U;
        while (true) {
            DWORD read = 0U;
            if (!WinHttpReadData(handle.Get(), chunk.data(), static_cast<DWORD>(chunk.size()), &read)) {
                response.reached = false;
                response.error = LastError("The transfer failed");
                return response;
            }
            if (read == 0U) {
                break;
            }
            if (response.IsSuccess()) {
                if (!sink(chunk.data(), read)) {
                    response.reached = false;
                    response.error = "Unable to store the downloaded data.";
                    return response;
                }
            } else if (response.body.size() < kMaximumErrorBodyBytes) {
                const std::size_t take = std::min<std::size_t>(read, kMaximumErrorBodyBytes - response.body.size());
                response.body.append(chunk.data(), take);
            }
            received += read;
            if (progress != nullptr && *progress && !(*progress)(received, total)) {
                response.reached = false;
                response.error = "Cancelled.";
                return response;
            }
        }
        return response;
    }
    response.error = "Too many redirects.";
    return response;
}

class WinHttpClient final : public IHttpClient {
public:
    HttpResponse Get(const HttpRequest& request) override {
        std::string body;
        bool overflow = false;
        HttpResponse response = Perform(
            request,
            [&body, &overflow](const char* data, const DWORD size) {
                if (static_cast<std::size_t>(size) > kMaximumGetBodyBytes - body.size()) {
                    overflow = true;
                    return false;
                }
                body.append(data, size);
                return true;
            },
            nullptr);
        if (overflow) {
            response.reached = false;
            response.error = "HTTPS response body exceeded maximum allowed size.";
            return response;
        }
        if (response.IsSuccess()) {
            response.body = std::move(body);
        }
        return response;
    }

    HttpResponse Download(const HttpRequest& request, const std::filesystem::path& file,
                                const HttpProgress& progress) override {
        std::filesystem::path tempPath = file;
        tempPath += L".part";
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);
        std::ofstream output;
        bool wroteFile = false;
        HttpResponse response = Perform(
            request,
            [&output, &tempPath, &wroteFile](const char* data, const DWORD size) {
                if (!output.is_open()) {
                    output.open(tempPath, std::ios::binary | std::ios::trunc);
                    if (!output.is_open()) {
                        return false;
                    }
                    wroteFile = true;
                }
                output.write(data, static_cast<std::streamsize>(size));
                return static_cast<bool>(output);
            },
            &progress);
        if (output.is_open()) {
            output.close();
            if (!output) {
                std::filesystem::remove(tempPath, ec);
                response.reached = false;
                response.error = "Unable to write " + file.string();
                return response;
            }
        }
        if (response.IsSuccess()) {
            if (!wroteFile) {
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
        return response;
    }
};

} // namespace

std::unique_ptr<IHttpClient> CreatePlatformHttpClient() {
    return std::make_unique<WinHttpClient>();
}

} // namespace AE::Online

#endif
