// ---------------------------------------------------------------------------
// Minimal HTTP client for electron-builder-checked (implemented against http.h).
//
// Only GET is needed: version feeds are small text/JSON responses and upgrade
// packages are streamed to a temporary file.  Every entry point also accepts a
// file:// URL or a plain local path, so the whole detection/upgrade pipeline can
// be exercised offline by the automated tests.
//
// Design notes
//   * One WinHTTP session per call.  Every handle is released through a small
//     RAII wrapper on all paths, including every early return.
//   * Redirects: WinHTTP is asked to follow them (HttpGetText,
//     HttpDownloadFile) or explicitly not to (HttpProbeRedirect), so the
//     Location header of the very first response stays readable.
//   * Proxy: sessions use WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, i.e. the proxy
//     the current user configured in Windows (static proxy, PAC or WPAD).
//     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY only applies the machine-wide WinHTTP
//     setting, which is "direct access" unless an administrator changed it, so
//     it silently ignores the system proxy.
//   * A missing Content-Length (chunked) is reported as total 0 and the stream
//     is consumed until WinHttpReadData returns 0 bytes.
//   * No exception ever crosses the public API: allocation failures and
//     throwing callbacks are converted into a Chinese error string.
//   * No global mutable state; each call is self-contained.
// ---------------------------------------------------------------------------

#include "http.h"

#include <winhttp.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

// Windows system component; linking it here keeps the build script free of
// extra libraries (it is idempotent when the caller adds winhttp.lib as well).
#pragma comment(lib, "winhttp.lib")

namespace {

// ---------------------------------------------------------------- constants

constexpr size_t kIoChunk = 64u * 1024u;                        // read/write window
constexpr uint64_t kMaxTextBytes = 64ull * 1024ull * 1024ull;   // text response cap
constexpr DWORD kMaxHeaderBytes = 1024u * 1024u;                // header value cap
const wchar_t kUserAgent[] = L"electron-builder-checked/1.0 (WinHTTP)";

// ---------------------------------------------------------------- text utils

bool IsSpaceW(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f';
}

bool IsDriveLetter(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

wchar_t ToLowerOne(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

std::wstring TrimW(const std::wstring& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && IsSpaceW(text[begin])) ++begin;
    while (end > begin && IsSpaceW(text[end - 1])) --end;
    return text.substr(begin, end - begin);
}

std::wstring ToLowerCopy(const std::wstring& text) {
    std::wstring out = text;
    for (wchar_t& c : out) c = ToLowerOne(c);
    return out;
}

bool StartsWithNoCase(const std::wstring& text, const wchar_t* prefix) {
    const size_t length = std::wcslen(prefix);
    if (text.size() < length) return false;
    for (size_t i = 0; i < length; ++i) {
        if (ToLowerOne(text[i]) != ToLowerOne(prefix[i])) return false;
    }
    return true;
}

std::string W2U8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                             static_cast<int>(text.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return std::string();
    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                          &out[0], needed, nullptr, nullptr);
    return out;
}

std::wstring U82W(const std::string& text) {
    if (text.empty()) return std::wstring();
    // Flags 0 = best effort: malformed sequences become U+FFFD instead of failing.
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                          &out[0], needed);
    return out;
}

std::wstring DecodeUtf8BestEffort(const std::string& bytes) {
    size_t offset = 0;
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        offset = 3;  // skip a UTF-8 BOM so JSON parsers see a clean first byte
    }
    return U82W(bytes.substr(offset));
}

bool IsHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

unsigned HexValue(char c) {
    if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
    return static_cast<unsigned>(c - 'A' + 10);
}

// Percent-decoding happens on UTF-8 bytes so that %E4%B8%AD style escapes in a
// file URL survive the trip back to std::wstring.
std::wstring PercentDecodeToWide(const std::wstring& text) {
    const std::string utf8 = W2U8(text);
    std::string decoded;
    decoded.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size(); ++i) {
        if (utf8[i] == '%' && i + 2 < utf8.size() &&
            IsHexDigit(utf8[i + 1]) && IsHexDigit(utf8[i + 2])) {
            const unsigned value = (HexValue(utf8[i + 1]) << 4) | HexValue(utf8[i + 2]);
            decoded.push_back(static_cast<char>(value));
            i += 2;
        } else {
            decoded.push_back(utf8[i]);
        }
    }
    return U82W(decoded);
}

// ---------------------------------------------------------------- path utils

// CreateFileW needs the \\?\ prefix for paths beyond MAX_PATH.
std::wstring LongPath(const std::wstring& path) {
    if (path.size() < MAX_PATH) return path;
    if (path.compare(0, 4, L"\\\\?\\") == 0) return path;
    if (path.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + path.substr(2);
    if (path.size() >= 2 && IsDriveLetter(path[0]) && path[1] == L':') {
        return L"\\\\?\\" + path;
    }
    return path;
}

std::wstring FullPathOf(const std::wstring& path) {
    const std::wstring longPath = LongPath(path);
    const DWORD needed = ::GetFullPathNameW(longPath.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return std::wstring();
    std::wstring buffer(static_cast<size_t>(needed) + 1, L'\0');
    const DWORD written = ::GetFullPathNameW(longPath.c_str(), needed, &buffer[0], nullptr);
    if (written == 0 || written >= needed) return std::wstring();
    buffer.resize(static_cast<size_t>(written));
    return buffer;
}

bool SameFile(const std::wstring& left, const std::wstring& right) {
    if (left.empty() || right.empty()) return false;
    const std::wstring a = FullPathOf(left);
    const std::wstring b = FullPathOf(right);
    if (a.empty() || b.empty() || a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ToLowerOne(a[i]) != ToLowerOne(b[i])) return false;
    }
    return true;
}

bool PathExistsAsFile(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = ::GetFileAttributesW(LongPath(path).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    return (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// ---------------------------------------------------------------- RAII guards

class WinHttpHandle {
public:
    WinHttpHandle() = default;
    ~WinHttpHandle() { Close(); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;

    void Reset(HINTERNET value) {
        Close();
        handle = value;
    }

    void Close() {
        if (handle != nullptr) {
            ::WinHttpCloseHandle(handle);
            handle = nullptr;
        }
    }

    explicit operator bool() const { return handle != nullptr; }

    HINTERNET handle = nullptr;
};

class FileHandle {
public:
    FileHandle() = default;
    ~FileHandle() { Close(); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    void Close() {
        if (handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    HANDLE handle = INVALID_HANDLE_VALUE;
};

// ---------------------------------------------------------------- error text

std::wstring SysErrSuffix(DWORD code) {
    return L"（错误码 " + std::to_wstring(code) + L"）";
}

const wchar_t* HttpErrorHint(DWORD code) {
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT:
        return L"请求超时";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return L"域名解析失败";
    case ERROR_WINHTTP_CANNOT_CONNECT:
        return L"无法连接到服务器";
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return L"连接被重置或中断";
    case ERROR_WINHTTP_SECURE_FAILURE:
        return L"TLS 握手或证书校验失败";
    case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:
        return L"服务器返回了无效响应";
    case ERROR_WINHTTP_INVALID_URL:
        return L"请求地址无效";
    default:
        return nullptr;
    }
}

std::wstring HttpTransportError(DWORD code) {
    std::wstring message = L"网络请求失败（错误码 " + std::to_wstring(code);
    const wchar_t* hint = HttpErrorHint(code);
    if (hint != nullptr) {
        message += L"：";
        message += hint;
    }
    message += L"）";
    return message;
}

int ClampTimeoutMs(int timeoutMs) {
    if (timeoutMs <= 0) return 15000;
    if (timeoutMs < 1000) return 1000;
    if (timeoutMs > 600000) return 600000;
    return timeoutMs;
}

// ---------------------------------------------------------------- URL parsing

struct ParsedUrl {
    bool secure = false;
    INTERNET_PORT port = 0;
    std::wstring host;
    std::wstring target;   // path + query, always starts with '/'
};

bool ParsePort(const std::wstring& text, INTERNET_PORT& port) {
    if (text.empty() || text.size() > 5) return false;
    unsigned value = 0;
    for (const wchar_t c : text) {
        if (c < L'0' || c > L'9') return false;
        value = value * 10u + static_cast<unsigned>(c - L'0');
    }
    if (value == 0 || value > 65535) return false;
    port = static_cast<INTERNET_PORT>(value);
    return true;
}

// Splits an http(s) URL into the pieces WinHttpConnect/WinHttpOpenRequest need.
bool ParseHttpUrl(const std::wstring& url, ParsedUrl& parsed) {
    const size_t schemeEnd = url.find(L"://");
    if (schemeEnd == std::wstring::npos || schemeEnd == 0) return false;
    const std::wstring scheme = ToLowerCopy(url.substr(0, schemeEnd));
    if (scheme == L"https") {
        parsed.secure = true;
        parsed.port = 443;
    } else if (scheme == L"http") {
        parsed.secure = false;
        parsed.port = 80;
    } else {
        return false;
    }

    const size_t authorityStart = schemeEnd + 3;
    size_t authorityEnd = url.find_first_of(L"/?#", authorityStart);
    if (authorityEnd == std::wstring::npos) authorityEnd = url.size();

    std::wstring authority = url.substr(authorityStart, authorityEnd - authorityStart);
    const size_t at = authority.rfind(L'@');
    if (at != std::wstring::npos) authority = authority.substr(at + 1);  // drop userinfo
    if (authority.empty()) return false;

    std::wstring host = authority;
    if (authority[0] == L'[') {
        const size_t close = authority.find(L']');
        if (close == std::wstring::npos) return false;
        host = authority.substr(0, close + 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != L':') return false;
            if (!ParsePort(authority.substr(close + 2), parsed.port)) return false;
        }
    } else {
        const size_t colon = authority.find(L':');
        if (colon != std::wstring::npos) {
            if (authority.find(L':', colon + 1) != std::wstring::npos) return false;
            if (!ParsePort(authority.substr(colon + 1), parsed.port)) return false;
            host = authority.substr(0, colon);
        }
    }
    if (host.empty()) return false;
    for (const wchar_t c : host) {
        if (c <= 0x20 || c == 0x7F || c == L'/' || c == L'\\') return false;
    }
    parsed.host = host;

    std::wstring target = (authorityEnd < url.size()) ? url.substr(authorityEnd) : std::wstring();
    const size_t fragment = target.find(L'#');
    if (fragment != std::wstring::npos) target.erase(fragment);
    if (target.empty()) {
        target = L"/";
    } else if (target[0] == L'?') {
        target.insert(target.begin(), L'/');
    } else if (target[0] != L'/') {
        return false;
    }
    parsed.target = target;
    return true;
}

// A colon that is not preceded by a drive letter means "there is a scheme".
bool HasNonLocalScheme(const std::wstring& url) {
    const size_t colon = url.find(L':');
    if (colon == std::wstring::npos || colon < 2) return false;  // "C:" is a drive
    for (size_t i = 0; i < colon; ++i) {
        const wchar_t c = url[i];
        const bool alpha = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        const bool extra = (c >= L'0' && c <= L'9') || c == L'+' || c == L'-' || c == L'.';
        if (i == 0) {
            if (!alpha) return false;
        } else if (!alpha && !extra) {
            return false;
        }
    }
    return true;
}

bool IsDrivePath(const std::wstring& path) {
    return path.size() >= 2 && IsDriveLetter(path[0]) && path[1] == L':';
}

// ---------------------------------------------------------------- HTTP calls

// Queries a string header; tolerates the documented byte/character ambiguity of
// the lpdwBufferLength parameter by over-allocating once.
std::wstring QueryHeaderString(HINTERNET request, DWORD info) {
    DWORD size = 0;
    (void)::WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX,
                                WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (size == 0 || size > kMaxHeaderBytes) return std::wstring();
    std::wstring buffer(static_cast<size_t>(size) + 8, L'\0');
    DWORD capacity = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (!::WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX, &buffer[0],
                               &capacity, WINHTTP_NO_HEADER_INDEX)) {
        return std::wstring();
    }
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    return TrimW(buffer);
}

std::wstring QueryStringOption(HINTERNET handle, DWORD option) {
    DWORD size = 0;
    (void)::WinHttpQueryOption(handle, option, nullptr, &size);
    if (size == 0 || size > kMaxHeaderBytes) return std::wstring();
    std::wstring buffer(static_cast<size_t>(size) + 8, L'\0');
    DWORD capacity = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (!::WinHttpQueryOption(handle, option, &buffer[0], &capacity)) return std::wstring();
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    return buffer;
}

bool QueryStatus(HINTERNET request, DWORD& status) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (!::WinHttpQueryHeaders(request,
                               WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX, &value, &size,
                               WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    status = value;
    return true;
}

// Fails for chunked responses; the caller then reports total 0.
bool QueryContentLength(HINTERNET request, uint64_t& total) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (!::WinHttpQueryHeaders(request,
                               WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX, &value, &size,
                               WINHTTP_NO_HEADER_INDEX)) {
        total = 0;
        return false;
    }
    total = static_cast<uint64_t>(value);
    return true;
}

struct HttpRequest {
    WinHttpHandle session;
    WinHttpHandle connection;
    WinHttpHandle request;   // destroyed first: children before parents
    DWORD status = 0;
    DWORD errorCode = 0;     // WinHTTP transport error when OpenGet fails
    std::wstring effectiveUrl;
};

// Opens the session, sends the GET and receives the first response.
bool OpenGet(const ParsedUrl& parsed, bool followRedirects, int timeoutMs,
             HttpRequest& request, std::wstring& error) {
    auto fail = [&](DWORD code) {
        request.errorCode = code;
        error = HttpTransportError(code);
        return false;
    };
    // Follow the proxy the user configured in Windows (static proxy, PAC or
    // WPAD).  DEFAULT_PROXY only applies the machine-wide WinHTTP setting,
    // which is "direct access" by default; hosts that are only reachable
    // through the system proxy (GitHub behind a local proxy, for example) then
    // time out intermittently.
    request.session.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!request.session) {
        // Windows 8.0 and older reject the automatic access type.
        request.session.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!request.session) return fail(::GetLastError());
    }

    const int timeout = ClampTimeoutMs(timeoutMs);
    if (!::WinHttpSetTimeouts(request.session.handle, timeout, timeout, timeout, timeout))
        return fail(::GetLastError());

    DWORD policy = followRedirects ? WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS
                                   : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    // Best effort on the session handle; the authoritative switch is per request.
    (void)::WinHttpSetOption(request.session.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                             &policy, sizeof(policy));
    request.connection.Reset(::WinHttpConnect(request.session.handle, parsed.host.c_str(),
                                              parsed.port, 0));
    if (!request.connection) return fail(::GetLastError());

    request.request.Reset(::WinHttpOpenRequest(
        request.connection.handle, L"GET", parsed.target.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        static_cast<DWORD>(parsed.secure ? WINHTTP_FLAG_SECURE : 0)));
    if (!request.request) return fail(::GetLastError());
    (void)::WinHttpSetOption(request.request.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                             &policy, sizeof(policy));
    // Ask for an uncompressed body so Content-Length matches the byte count and
    // a gzip stream is never mistaken for UTF-8 text.
    (void)::WinHttpAddRequestHeaders(request.request.handle, L"Accept-Encoding: identity\r\n",
                                     static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);

    if (!::WinHttpSendRequest(request.request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                              WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        return fail(::GetLastError());
    if (!::WinHttpReceiveResponse(request.request.handle, nullptr)) return fail(::GetLastError());
    if (!QueryStatus(request.request.handle, request.status)) return fail(::GetLastError());
    request.effectiveUrl = QueryStringOption(request.request.handle, WINHTTP_OPTION_URL);
    return true;
}

bool ReadAllBytes(HINTERNET request, std::string& body, std::wstring& error) {
    body.clear();
    std::vector<char> buffer(kIoChunk);
    for (;;) {
        DWORD read = 0;
        if (!::WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()),
                               &read)) {
            const DWORD code = ::GetLastError();
            if (code == ERROR_HANDLE_EOF) break;
            error = HttpTransportError(code);
            return false;
        }
        if (read == 0) break;
        if (static_cast<uint64_t>(body.size()) + read > kMaxTextBytes) {
            error = L"响应内容过大（超过 " + std::to_wstring(kMaxTextBytes >> 20) + L" MB）";
            return false;
        }
        body.append(buffer.data(), read);
    }
    return true;
}

// ---------------------------------------------------------------- callbacks

// A throwing callback must not escape the API: progress -> treated as cancel.
bool ReportProgress(const DownloadProgressFn& progress, uint64_t received, uint64_t total) {
    if (!progress) return true;
    try {
        progress(received, total);
    } catch (...) {
        return false;
    }
    return true;
}

bool IsCancelled(const DownloadCancelFn& cancel) {
    if (!cancel) return false;
    try {
        return cancel();
    } catch (...) {
        return true;
    }
}

void DeletePartial(const std::wstring& path) {
    if (!path.empty()) (void)::DeleteFileW(LongPath(path).c_str());
}

bool ReadWholeFile(const std::wstring& path, std::string& bytes, DWORD& errorCode) {
    FileHandle file;
    file.handle = ::CreateFileW(LongPath(path).c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) {
        errorCode = ::GetLastError();
        return false;
    }
    LARGE_INTEGER size = {};
    if (!::GetFileSizeEx(file.handle, &size)) {
        errorCode = ::GetLastError();
        return false;
    }
    bytes.clear();
    if (size.QuadPart > 0) {
        const uint64_t hint = static_cast<uint64_t>(size.QuadPart);
        bytes.reserve(static_cast<size_t>(hint < kMaxTextBytes ? hint : kMaxTextBytes));
    }
    std::vector<char> buffer(kIoChunk);
    for (;;) {
        DWORD read = 0;
        if (!::ReadFile(file.handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                        &read, nullptr)) {
            errorCode = ::GetLastError();
            return false;
        }
        if (read == 0) break;
        if (static_cast<uint64_t>(bytes.size()) + read > kMaxTextBytes) {
            errorCode = ERROR_FILE_TOO_LARGE;
            return false;
        }
        bytes.append(buffer.data(), read);
    }
    return true;
}

// ---------------------------------------------------------------- local I/O

bool GetTextLocal(const std::wstring& url, HttpTextResult& result) {
    const std::wstring path = HttpLocalPathFromUrl(url);
    if (path.empty()) {
        result.error = L"本地文件地址无效：" + url;
        return false;
    }
    std::string bytes;
    DWORD code = 0;
    if (!ReadWholeFile(path, bytes, code)) {
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            result.error = L"本地文件不存在：" + path;
        } else {
            result.error = L"读取本地文件失败：" + path + SysErrSuffix(code);
        }
        return false;
    }
    result.ok = true;
    result.status = 200;
    result.body = std::move(bytes);
    result.bodyText = DecodeUtf8BestEffort(result.body);
    result.effectiveUrl = path;
    return true;
}

bool DownloadHttp(const ParsedUrl& parsed, const std::wstring& destPath,
                  const DownloadProgressFn& progress, const DownloadCancelFn& cancel,
                  HttpDownloadResult& result, int timeoutMs, bool& createdPartial) {
    HttpRequest request;
    std::wstring error;
    if (!OpenGet(parsed, /*followRedirects=*/true, timeoutMs, request, error)) {
        result.error = error;
        return false;
    }
    result.status = request.status;
    if (request.status < 200 || request.status >= 300) {
        result.error = L"HTTP 状态 " + std::to_wstring(request.status);
        return false;
    }

    uint64_t total = 0;
    (void)QueryContentLength(request.request.handle, total);
    result.expected = total;

    FileHandle file;
    file.handle = ::CreateFileW(LongPath(destPath).c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) {
        result.error = L"写入临时文件失败: " + destPath + SysErrSuffix(::GetLastError());
        return false;
    }
    createdPartial = true;

    bool cancelled = !ReportProgress(progress, 0, total);
    bool failed = false;
    uint64_t received = 0;
    std::vector<char> buffer(kIoChunk);
    for (;;) {
        if (cancelled) break;
        if (IsCancelled(cancel)) {
            cancelled = true;
            break;
        }
        DWORD read = 0;
        if (!::WinHttpReadData(request.request.handle, buffer.data(),
                               static_cast<DWORD>(buffer.size()), &read)) {
            const DWORD code = ::GetLastError();
            if (code == ERROR_HANDLE_EOF) break;
            result.error = HttpTransportError(code);
            failed = true;
            break;
        }
        if (read == 0) break;
        DWORD written = 0;
        if (!::WriteFile(file.handle, buffer.data(), read, &written, nullptr) ||
            written != read) {
            result.error = L"写入临时文件失败: " + destPath + SysErrSuffix(::GetLastError());
            failed = true;
            break;
        }
        received += read;
        result.bytes = received;
        if (!ReportProgress(progress, received, total)) {
            cancelled = true;
            break;
        }
    }
    file.Close();

    if (cancelled) {
        DeletePartial(destPath);
        result.ok = false;
        result.cancelled = true;
        result.error.clear();   // cancellation is not an error
        return false;
    }
    if (failed) {
        DeletePartial(destPath);
        result.ok = false;
        return false;
    }
    if (total > 0 && received < total) {
        result.error = L"下载不完整：已接收 " + std::to_wstring(received) + L" / " +
                       std::to_wstring(total) + L" 字节";
        DeletePartial(destPath);
        result.ok = false;
        return false;
    }
    result.ok = true;
    result.bytes = received;
    result.error.clear();
    return true;
}

bool DownloadLocal(const std::wstring& sourcePath, const std::wstring& destPath,
                   const DownloadProgressFn& progress, const DownloadCancelFn& cancel,
                   HttpDownloadResult& result, bool& createdPartial) {
    if (SameFile(sourcePath, destPath)) {
        result.error = L"源文件与目标文件相同: " + destPath;
        return false;
    }
    FileHandle source;
    source.handle = ::CreateFileW(LongPath(sourcePath).c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (source.handle == INVALID_HANDLE_VALUE) {
        const DWORD code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            result.error = L"本地文件不存在：" + sourcePath;
        } else {
            result.error = L"读取本地文件失败：" + sourcePath + SysErrSuffix(code);
        }
        return false;
    }
    LARGE_INTEGER size = {};
    if (!::GetFileSizeEx(source.handle, &size)) {
        result.error = L"读取本地文件失败：" + sourcePath + SysErrSuffix(::GetLastError());
        return false;
    }
    const uint64_t total = size.QuadPart > 0 ? static_cast<uint64_t>(size.QuadPart) : 0;
    result.expected = total;
    result.status = 200;

    FileHandle dest;
    dest.handle = ::CreateFileW(LongPath(destPath).c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dest.handle == INVALID_HANDLE_VALUE) {
        result.error = L"写入临时文件失败: " + destPath + SysErrSuffix(::GetLastError());
        return false;
    }
    createdPartial = true;

    bool cancelled = !ReportProgress(progress, 0, total);
    bool failed = false;
    uint64_t copied = 0;
    std::vector<char> buffer(kIoChunk);
    for (;;) {
        if (cancelled) break;
        if (IsCancelled(cancel)) {
            cancelled = true;
            break;
        }
        DWORD read = 0;
        if (!::ReadFile(source.handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                        &read, nullptr)) {
            result.error = L"读取本地文件失败：" + sourcePath + SysErrSuffix(::GetLastError());
            failed = true;
            break;
        }
        if (read == 0) break;
        DWORD written = 0;
        if (!::WriteFile(dest.handle, buffer.data(), read, &written, nullptr) ||
            written != read) {
            result.error = L"写入临时文件失败: " + destPath + SysErrSuffix(::GetLastError());
            failed = true;
            break;
        }
        copied += read;
        result.bytes = copied;
        if (!ReportProgress(progress, copied, total)) {
            cancelled = true;
            break;
        }
    }
    dest.Close();
    source.Close();

    if (cancelled) {
        DeletePartial(destPath);
        result.ok = false;
        result.cancelled = true;
        result.error.clear();
        return false;
    }
    if (failed) {
        DeletePartial(destPath);
        result.ok = false;
        return false;
    }
    if (total > 0 && copied < total) {
        result.error = L"本地文件读取不完整：已复制 " + std::to_wstring(copied) + L" / " +
                       std::to_wstring(total) + L" 字节";
        DeletePartial(destPath);
        result.ok = false;
        return false;
    }
    result.ok = true;
    result.bytes = copied;
    result.error.clear();
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// URL classification helpers
// ---------------------------------------------------------------------------

bool HttpIsLocalUrl(const std::wstring& url) {
    const std::wstring trimmed = TrimW(url);
    if (trimmed.empty()) return false;
    if (StartsWithNoCase(trimmed, L"file:")) return true;
    if (StartsWithNoCase(trimmed, L"http://") || StartsWithNoCase(trimmed, L"https://")) {
        return false;
    }
    return !HasNonLocalScheme(trimmed);
}

std::wstring HttpLocalPathFromUrl(const std::wstring& url) {
    const std::wstring trimmed = TrimW(url);
    if (!HttpIsLocalUrl(trimmed)) return std::wstring();

    const bool fromFileUrl = StartsWithNoCase(trimmed, L"file:");
    std::wstring path;
    if (fromFileUrl) {
        std::wstring rest = trimmed.substr(5);
        // A literal '?'/'#' delimits a query/fragment; a real one in a file
        // name has to be percent-encoded.
        const size_t delim = rest.find_first_of(L"?#");
        if (delim != std::wstring::npos) rest.erase(delim);

        if (rest.size() >= 2 &&
            (rest[0] == L'/' || rest[0] == L'\\') &&
            (rest[1] == L'/' || rest[1] == L'\\')) {
            std::wstring tail = rest.substr(2);
            if (StartsWithNoCase(tail, L"localhost/") || StartsWithNoCase(tail, L"localhost\\")) {
                tail.erase(0, 10);
            }
            if (IsDrivePath(tail)) {
                path = tail;                                        // file://C:/x
            } else if (!tail.empty() && (tail[0] == L'/' || tail[0] == L'\\')) {
                path = tail;                                        // file:///C:/x
                if (IsDrivePath(path.substr(1))) path.erase(0, 1);
            } else if (!tail.empty()) {
                path = L"\\\\" + tail;                              // file://server/share/x
            }
        } else {
            path = rest;                                            // file:C:/x
        }
    } else {
        path = trimmed;
    }

    for (wchar_t& c : path) {
        if (c == L'/') c = L'\\';
    }
    if (!fromFileUrl) return path;   // plain paths are not URL-encoded
    return PercentDecodeToWide(path);
}

bool HttpUrlLooksUsable(const std::wstring& url) {
    const std::wstring trimmed = TrimW(url);
    if (trimmed.empty()) return false;
    ParsedUrl parsed;
    if (ParseHttpUrl(trimmed, parsed)) return true;   // any well-formed http(s) URL
    if (!HttpIsLocalUrl(trimmed)) return false;
    const std::wstring path = HttpLocalPathFromUrl(trimmed);
    return !path.empty() && PathExistsAsFile(path);
}

// ---------------------------------------------------------------------------
// Retry classification
// ---------------------------------------------------------------------------

bool HttpErrorIsTransient(DWORD errorCode) {
    // ERROR_WINHTTP_CONNECTION_RESET (12031) has no macro in the SDK headers.
    constexpr DWORD kWinHttpConnectionReset = 12031;
    switch (errorCode) {
    case ERROR_WINHTTP_TIMEOUT:
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR:
    case kWinHttpConnectionReset:
        return true;
    default:
        return false;
    }
}

bool HttpStatusIsTransient(DWORD status) {
    return status == 408 || status == 429 || (status >= 500 && status <= 599);
}

// ---------------------------------------------------------------------------
// Text / redirect probe
// ---------------------------------------------------------------------------

bool HttpGetText(const std::wstring& url, HttpTextResult& result, int timeoutMs) {
    result = HttpTextResult();
    try {
        const std::wstring trimmed = TrimW(url);
        if (trimmed.empty()) {
            result.error = L"请求地址无效：" + url;
            return false;
        }
        if (HttpIsLocalUrl(trimmed)) return GetTextLocal(trimmed, result);

        ParsedUrl parsed;
        if (!ParseHttpUrl(trimmed, parsed)) {
            result.error = L"请求地址无效：" + url;
            return false;
        }
        HttpRequest request;
        std::wstring error;
        if (!OpenGet(parsed, /*followRedirects=*/true, timeoutMs, request, error)) {
            result.error = error;
            result.errorCode = request.errorCode;
            return false;
        }
        result.status = request.status;
        result.effectiveUrl = request.effectiveUrl.empty() ? trimmed : request.effectiveUrl;
        result.location = QueryHeaderString(request.request.handle, WINHTTP_QUERY_LOCATION);
        result.contentType = QueryHeaderString(request.request.handle, WINHTTP_QUERY_CONTENT_TYPE);
        if (!ReadAllBytes(request.request.handle, result.body, error)) {
            result.error = error;
            return false;
        }
        result.bodyText = DecodeUtf8BestEffort(result.body);
        if (request.status < 200 || request.status >= 300) {
            result.error = L"HTTP 状态 " + std::to_wstring(request.status);
            return false;
        }
        result.ok = true;
        return true;
    } catch (...) {
        result.ok = false;
        result.error = L"网络请求失败：内存不足或发生未知错误";
        return false;
    }
}

bool HttpProbeRedirect(const std::wstring& url, HttpTextResult& result, int timeoutMs) {
    result = HttpTextResult();
    try {
        const std::wstring trimmed = TrimW(url);
        if (trimmed.empty()) {
            result.error = L"请求地址无效：" + url;
            return false;
        }
        if (HttpIsLocalUrl(trimmed)) {
            const std::wstring path = HttpLocalPathFromUrl(trimmed);
            if (path.empty()) {
                result.error = L"本地文件地址无效：" + url;
                return false;
            }
            if (!PathExistsAsFile(path)) {
                result.error = L"本地文件不存在：" + path;
                return false;
            }
            // A local file never redirects; report it like a 200 response.
            result.ok = true;
            result.status = 200;
            result.effectiveUrl = path;
            return true;
        }

        ParsedUrl parsed;
        if (!ParseHttpUrl(trimmed, parsed)) {
            result.error = L"请求地址无效：" + url;
            return false;
        }
        HttpRequest request;
        std::wstring error;
        if (!OpenGet(parsed, /*followRedirects=*/false, timeoutMs, request, error)) {
            result.error = error;
            result.errorCode = request.errorCode;
            return false;
        }
        result.status = request.status;
        result.effectiveUrl = request.effectiveUrl.empty() ? trimmed : request.effectiveUrl;
        result.location = QueryHeaderString(request.request.handle, WINHTTP_QUERY_LOCATION);
        result.contentType = QueryHeaderString(request.request.handle, WINHTTP_QUERY_CONTENT_TYPE);
        // Any response is an answer here: a 3xx is the normal outcome for
        // release/latest style URLs, and other statuses stay visible to the
        // caller instead of being flattened into an error.
        result.ok = true;
        return true;
    } catch (...) {
        result.ok = false;
        result.error = L"网络请求失败：内存不足或发生未知错误";
        return false;
    }
}

// ---------------------------------------------------------------------------
// Streaming download
// ---------------------------------------------------------------------------

bool HttpDownloadFile(const std::wstring& url, const std::wstring& destPath,
                      const DownloadProgressFn& progress, const DownloadCancelFn& cancel,
                      HttpDownloadResult& result, int timeoutMs) {
    result = HttpDownloadResult();
    bool createdPartial = false;
    try {
        const std::wstring trimmed = TrimW(url);
        if (trimmed.empty()) {
            result.error = L"下载地址无效：" + url;
            return false;
        }
        if (destPath.empty()) {
            result.error = L"下载目标路径为空";
            return false;
        }
        if (HttpIsLocalUrl(trimmed)) {
            const std::wstring path = HttpLocalPathFromUrl(trimmed);
            if (path.empty()) {
                result.error = L"下载地址无效：" + url;
                return false;
            }
            return DownloadLocal(path, destPath, progress, cancel, result, createdPartial);
        }
        ParsedUrl parsed;
        if (!ParseHttpUrl(trimmed, parsed)) {
            result.error = L"下载地址无效：" + url;
            return false;
        }
        return DownloadHttp(parsed, destPath, progress, cancel, result, timeoutMs,
                            createdPartial);
    } catch (...) {
        // Highest-severity guard: never leak a half-written file to the caller.
        if (createdPartial) DeletePartial(destPath);
        result = HttpDownloadResult();
        result.error = L"下载失败：内存不足或发生未知错误";
        return false;
    }
}
