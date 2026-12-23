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
//   * Proxy: the effective proxy is a single process-wide setting shared by
//     every entry point (default: the proxy the current user configured in
//     Windows — PAC, WPAD or static Internet Settings — resolved explicitly per
//     request so a stale auto-proxy cache cannot keep using an old proxy).
//     An explicit HTTP proxy uses WinHTTP's named proxy.  WinHTTP has no SOCKS
//     support, so an explicit SOCKS5 proxy is reached through a small in-process
//     loopback HTTP proxy that tunnels connections over Winsock; TLS and HTTP
//     still run inside WinHTTP end to end.
//   * A missing Content-Length (chunked) is reported as total 0 and the stream
//     is consumed until WinHttpReadData returns 0 bytes.
//   * No exception ever crosses the public API: allocation failures and
//     throwing callbacks are converted into a Chinese error string.
//   * Apart from the single mutex-protected proxy configuration, no global
//     mutable state is shared between calls.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include "http.h"

#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Windows system component; linking it here keeps the build script free of
// extra libraries (it is idempotent when the caller adds winhttp.lib as well).
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")

namespace {

// ---------------------------------------------------------------- constants

constexpr size_t kIoChunk = 64u * 1024u;                        // read/write window
constexpr uint64_t kMaxTextBytes = 64ull * 1024ull * 1024ull;   // text response cap
constexpr DWORD kMaxHeaderBytes = 1024u * 1024u;                // header value cap
const wchar_t kUserAgent[] = L"electron-builder-checked/1.0 (WinHTTP)";

// Process-wide effective proxy (read by every HTTP request; default = system).
std::mutex g_proxyMutex;
HttpProxyConfig g_proxyConfig;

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

std::string Base64Encode(const std::string& bytes) {
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= bytes.size()) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) |
                           (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                           static_cast<unsigned char>(bytes[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    const size_t remain = bytes.size() - i;
    if (remain == 1) {
        const unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (remain == 2) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) |
                           (static_cast<unsigned char>(bytes[i + 1]) << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::wstring PercentEncodeUserInfo(const std::wstring& text) {
    const std::string utf8 = W2U8(text);
    static const wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    for (unsigned char c : utf8) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                                c == '_' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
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

// ------------------------------------------------- Windows system proxy lookup

struct ResolvedSystemProxy {
    enum class Kind { Direct, Http, Socks5 };
    Kind kind = Kind::Direct;
    std::wstring host;
    unsigned short port = 0;
    std::wstring bypass;
};

std::wstring BuildProxyLookupUrl(const ParsedUrl& parsed) {
    std::wstring url = parsed.secure ? L"https://" : L"http://";
    url += parsed.host;
    const INTERNET_PORT defaultPort = parsed.secure ? 443 : 80;
    if (parsed.port != defaultPort) {
        url += L":";
        url += std::to_wstring(static_cast<unsigned>(parsed.port));
    }
    url += parsed.target;
    return url;
}

bool ParseProxyListEntry(const std::wstring& rawValue, bool socksKey,
                         const std::wstring& bypass, ResolvedSystemProxy& out) {
    const std::wstring value = TrimW(rawValue);
    if (value.empty()) return false;
    std::wstring spec;
    if (StartsWithNoCase(value, L"https://")) {
        // In Windows proxy strings "https=host:port" is an HTTP proxy used for
        // HTTPS targets (CONNECT), not a TLS connection to the proxy itself.
        spec = L"http://" + value.substr(8);
    } else if (StartsWithNoCase(value, L"http://") ||
               StartsWithNoCase(value, L"socks5://") ||
               StartsWithNoCase(value, L"socks5h://") ||
               StartsWithNoCase(value, L"socks://")) {
        spec = value;
    } else {
        spec = (socksKey ? L"socks5://" : L"http://") + value;
    }
    HttpProxyConfig parsed;
    std::wstring parseError;
    if (!HttpParseProxySpec(spec, parsed, parseError)) return false;
    if (parsed.mode != HttpProxyMode::Http && parsed.mode != HttpProxyMode::Socks5) {
        return false;
    }
    out.kind = parsed.mode == HttpProxyMode::Socks5
                   ? ResolvedSystemProxy::Kind::Socks5
                   : ResolvedSystemProxy::Kind::Http;
    out.host = parsed.host;
    out.port = parsed.port;
    out.bypass = bypass;
    return true;
}

// Parses the Internet Settings ProxyServer value.  Formats seen in the wild:
//   "host:port"
//   "http=host:port;https=host:port;socks=host:port"
//   "http://host:port" (some third-party tools write full URLs)
bool SelectSystemProxySpec(const std::wstring& rawProxy, bool secure,
                           const std::wstring& bypass, ResolvedSystemProxy& out) {
    const std::wstring proxy = TrimW(rawProxy);
    if (proxy.empty()) return false;
    std::wstring defaultEntry;
    std::wstring httpEntry;
    std::wstring httpsEntry;
    std::wstring socksEntry;
    bool hasKeyed = false;
    size_t pos = 0;
    while (pos <= proxy.size()) {
        size_t end = proxy.find(L';', pos);
        if (end == std::wstring::npos) end = proxy.size();
        const std::wstring item = TrimW(proxy.substr(pos, end - pos));
        if (!item.empty()) {
            const size_t eq = item.find(L'=');
            if (eq == std::wstring::npos) {
                if (defaultEntry.empty()) defaultEntry = item;
            } else {
                hasKeyed = true;
                const std::wstring key = ToLowerCopy(TrimW(item.substr(0, eq)));
                const std::wstring val = TrimW(item.substr(eq + 1));
                if (key == L"http") httpEntry = val;
                else if (key == L"https") httpsEntry = val;
                else if (key == L"socks") socksEntry = val;
            }
        }
        if (end == proxy.size()) break;
        pos = end + 1;
    }
    if (!hasKeyed && !defaultEntry.empty()) {
        return ParseProxyListEntry(defaultEntry, false, bypass, out);
    }
    if (secure) {
        if (!httpsEntry.empty()) return ParseProxyListEntry(httpsEntry, false, bypass, out);
        if (!httpEntry.empty()) return ParseProxyListEntry(httpEntry, false, bypass, out);
        if (!socksEntry.empty()) return ParseProxyListEntry(socksEntry, true, bypass, out);
        if (!defaultEntry.empty()) return ParseProxyListEntry(defaultEntry, false, bypass, out);
    } else {
        if (!httpEntry.empty()) return ParseProxyListEntry(httpEntry, false, bypass, out);
        if (!socksEntry.empty()) return ParseProxyListEntry(socksEntry, true, bypass, out);
        if (!defaultEntry.empty()) return ParseProxyListEntry(defaultEntry, false, bypass, out);
    }
    return false;
}

void FreeWinHttpProxyInfo(WINHTTP_PROXY_INFO& info) {
    if (info.lpszProxy) {
        ::GlobalFree(info.lpszProxy);
        info.lpszProxy = nullptr;
    }
    if (info.lpszProxyBypass) {
        ::GlobalFree(info.lpszProxyBypass);
        info.lpszProxyBypass = nullptr;
    }
}

// Evaluates the PAC script URL or WPAD auto-detection for one target URL.
bool QueryAutoProxy(const ParsedUrl& parsed, const std::wstring& autoConfigUrl,
                    bool autoDetect, const std::wstring& fallbackBypass,
                    ResolvedSystemProxy& out, bool& resolved) {
    resolved = false;
    WinHttpHandle resolver;
    resolver.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!resolver) {
        resolver.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    }
    if (!resolver) return false;

    WINHTTP_AUTOPROXY_OPTIONS options{};
    if (!autoConfigUrl.empty()) {
        options.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
        options.lpszAutoConfigUrl = autoConfigUrl.c_str();
    } else if (autoDetect) {
        options.dwFlags = WINHTTP_AUTOPROXY_AUTO_DETECT;
        options.dwAutoDetectFlags = WINHTTP_AUTO_DETECT_TYPE_DHCP |
                                    WINHTTP_AUTO_DETECT_TYPE_DNS_A;
    } else {
        return false;
    }
    options.fAutoLogonIfChallenged = TRUE;

    const std::wstring url = BuildProxyLookupUrl(parsed);
    WINHTTP_PROXY_INFO info{};
    if (!::WinHttpGetProxyForUrl(resolver.handle, url.c_str(), &options, &info)) {
        FreeWinHttpProxyInfo(info);
        return false;
    }
    bool applied = false;
    if (info.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY && info.lpszProxy &&
        *info.lpszProxy) {
        const std::wstring bypass =
            info.lpszProxyBypass ? info.lpszProxyBypass : fallbackBypass;
        if (SelectSystemProxySpec(info.lpszProxy, parsed.secure, bypass, out)) {
            applied = true;
            resolved = true;
        }
    } else if (info.dwAccessType == WINHTTP_ACCESS_TYPE_NO_PROXY ||
               info.dwAccessType == WINHTTP_ACCESS_TYPE_DEFAULT_PROXY) {
        // The PAC script answered DIRECT, so do not fall back to a static proxy.
        out = ResolvedSystemProxy();
        applied = true;
        resolved = true;
    }
    FreeWinHttpProxyInfo(info);
    return applied;
}

// Resolves the current user's system proxy for one request.  The static proxy
// is read straight from the user's Internet Settings on every request instead
// of relying on WinHTTP's AUTOMATIC_PROXY cache, which can keep routing through
// an old port after the proxy client changed its listening port (connection
// failures with error 12029).
ResolvedSystemProxy ResolveSystemProxy(const ParsedUrl& parsed) {
    ResolvedSystemProxy resolved;
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    std::wstring autoConfigUrl;
    std::wstring staticProxy;
    std::wstring staticBypass;
    bool autoDetect = false;
    if (::WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        autoDetect = ie.fAutoDetect != FALSE;
        if (ie.lpszAutoConfigUrl) autoConfigUrl = ie.lpszAutoConfigUrl;
        if (ie.lpszProxy) staticProxy = ie.lpszProxy;
        if (ie.lpszProxyBypass) staticBypass = ie.lpszProxyBypass;
    }
    if (ie.lpszAutoConfigUrl) ::GlobalFree(ie.lpszAutoConfigUrl);
    if (ie.lpszProxy) ::GlobalFree(ie.lpszProxy);
    if (ie.lpszProxyBypass) ::GlobalFree(ie.lpszProxyBypass);

    // 1. Configured PAC script.
    if (!autoConfigUrl.empty()) {
        bool pacResolved = false;
        if (QueryAutoProxy(parsed, autoConfigUrl, false, staticBypass, resolved,
                           pacResolved) && pacResolved) {
            return resolved;
        }
    }
    // 2. WPAD auto-detection when the user enabled it.
    if (autoDetect) {
        bool wpadResolved = false;
        if (QueryAutoProxy(parsed, L"", true, staticBypass, resolved,
                           wpadResolved) && wpadResolved) {
            return resolved;
        }
    }
    // 3. Static proxy from the current user's Internet Settings.
    if (!staticProxy.empty()) {
        if (SelectSystemProxySpec(staticProxy, parsed.secure, staticBypass, resolved)) {
            return resolved;
        }
    }
    // 4. Machine-wide WinHTTP proxy (netsh winhttp set proxy), if any.
    WINHTTP_PROXY_INFO machine{};
    if (::WinHttpGetDefaultProxyConfiguration(&machine)) {
        if (machine.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY &&
            machine.lpszProxy && *machine.lpszProxy) {
            const std::wstring bypass =
                machine.lpszProxyBypass ? machine.lpszProxyBypass : L"";
            if (SelectSystemProxySpec(machine.lpszProxy, parsed.secure, bypass, resolved)) {
                FreeWinHttpProxyInfo(machine);
                return resolved;
            }
        }
        FreeWinHttpProxyInfo(machine);
    }
    return ResolvedSystemProxy();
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

// ------------------------------------------------------- SOCKS5 loopback bridge
//
// WinHTTP supports HTTP proxies (and CONNECT tunnelling) natively, but has no
// SOCKS support at all.  To keep a single HTTP stack for every feature (TLS,
// redirects, Content-Length, timeouts, progress) while supporting SOCKS5, this
// bridge listens on 127.0.0.1 and speaks ordinary HTTP proxy protocol to
// WinHTTP, then relays every connection through the user's SOCKS5 server using
// Winsock (UDP ASSOCIATE is not needed for HTTP/HTTPS).  No third-party
// dependency is introduced.

bool SendAll(SOCKET socket, const char* data, size_t size) {
    size_t sent = 0;
    while (sent < size) {
        const int chunk = ::send(socket, data + sent,
                                 static_cast<int>(std::min<size_t>(size - sent, 1 << 20)), 0);
        if (chunk <= 0) return false;
        sent += static_cast<size_t>(chunk);
    }
    return true;
}

bool RecvExact(SOCKET socket, char* data, size_t size) {
    size_t got = 0;
    while (got < size) {
        const int chunk = ::recv(socket, data + got, static_cast<int>(size - got), 0);
        if (chunk <= 0) return false;
        got += static_cast<size_t>(chunk);
    }
    return true;
}

SOCKET ConnectTcp(const std::string& host, unsigned short port, int& wsaError) {
    wsaError = 0;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    const std::string portText = std::to_string(static_cast<unsigned>(port));
    addrinfo* results = nullptr;
    const int rc = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
    if (rc != 0) {
        wsaError = WSAHOST_NOT_FOUND;
        return INVALID_SOCKET;
    }
    SOCKET connected = INVALID_SOCKET;
    for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
        SOCKET candidate = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (candidate == INVALID_SOCKET) {
            wsaError = ::WSAGetLastError();
            continue;
        }
        if (::connect(candidate, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
            connected = candidate;
            break;
        }
        wsaError = ::WSAGetLastError();
        ::closesocket(candidate);
    }
    ::freeaddrinfo(results);
    return connected;
}

struct SocksClientConnection {
    SOCKET socket = INVALID_SOCKET;
    std::mutex mutex;
    std::thread worker;
};

class Socks5Bridge {
public:
    Socks5Bridge(std::wstring proxyHost, unsigned short proxyPort,
                 const std::wstring& username, const std::wstring& password)
        : proxyHostA_(W2U8(proxyHost)), proxyPort_(proxyPort),
          usernameA_(W2U8(username)), passwordA_(W2U8(password)) {}

    ~Socks5Bridge() { Stop(); }

    Socks5Bridge(const Socks5Bridge&) = delete;
    Socks5Bridge& operator=(const Socks5Bridge&) = delete;

    bool Start(std::wstring& error) {
        WSADATA wsa{};
        const int startup = ::WSAStartup(MAKEWORD(2, 2), &wsa);
        if (startup != 0) {
            error = L"无法初始化 Winsock（SOCKS5 代理需要，错误 " +
                    std::to_wstring(startup) + L"）";
            return false;
        }
        wsaStarted_ = true;
        SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) {
            error = L"无法创建本地 SOCKS5 桥接套接字（错误 " +
                    std::to_wstring(::WSAGetLastError()) + L"）";
            Stop();
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            ::listen(listener, SOMAXCONN) != 0) {
            error = L"无法监听本地 SOCKS5 桥接端口（错误 " +
                    std::to_wstring(::WSAGetLastError()) + L"）";
            ::closesocket(listener);
            Stop();
            return false;
        }
        int nameLength = static_cast<int>(sizeof(address));
        if (::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &nameLength) != 0) {
            error = L"无法读取本地 SOCKS5 桥接端口（错误 " +
                    std::to_wstring(::WSAGetLastError()) + L"）";
            ::closesocket(listener);
            Stop();
            return false;
        }
        listenSocket_ = listener;
        listenPort_ = ntohs(address.sin_port);
        acceptThread_ = std::thread([this] { AcceptLoop(); });
        return true;
    }

    unsigned short Port() const { return listenPort_; }

private:
    void Stop() {
        stopping_.store(true);
        if (listenSocket_ != INVALID_SOCKET) {
            ::closesocket(listenSocket_);
            listenSocket_ = INVALID_SOCKET;
        }
        if (acceptThread_.joinable()) acceptThread_.join();
        std::vector<std::shared_ptr<SocksClientConnection>> clients;
        {
            std::lock_guard<std::mutex> lock(clientsMutex_);
            clients.swap(clients_);
        }
        for (const auto& client : clients) {
            {
                std::lock_guard<std::mutex> lock(client->mutex);
                if (client->socket != INVALID_SOCKET) ::shutdown(client->socket, SD_BOTH);
            }
        }
        for (const auto& client : clients) {
            if (client->worker.joinable()) client->worker.join();
            std::lock_guard<std::mutex> lock(client->mutex);
            if (client->socket != INVALID_SOCKET) {
                ::closesocket(client->socket);
                client->socket = INVALID_SOCKET;
            }
        }
        if (wsaStarted_) {
            ::WSACleanup();
            wsaStarted_ = false;
        }
    }

    void AcceptLoop() {
        while (!stopping_.load()) {
            SOCKET accepted = ::accept(listenSocket_, nullptr, nullptr);
            if (accepted == INVALID_SOCKET) {
                if (stopping_.load()) break;
                ::Sleep(10);
                continue;
            }
            auto client = std::make_shared<SocksClientConnection>();
            client->socket = accepted;
            {
                std::lock_guard<std::mutex> lock(clientsMutex_);
                if (stopping_.load()) {
                    ::closesocket(accepted);
                    break;
                }
                clients_.push_back(client);
            }
            client->worker = std::thread([this, client] { HandleClient(client); });
        }
    }

    static void CloseClient(const std::shared_ptr<SocksClientConnection>& client) {
        std::lock_guard<std::mutex> lock(client->mutex);
        if (client->socket != INVALID_SOCKET) {
            ::closesocket(client->socket);
            client->socket = INVALID_SOCKET;
        }
    }

    static void SendHttpError(SOCKET socket, const char* status) {
        const std::string response = std::string("HTTP/1.1 ") + status +
                                     "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)SendAll(socket, response.data(), response.size());
    }

    SOCKET ConnectThroughSocks(const std::string& targetHost, unsigned short targetPort) {
        int wsaError = 0;
        if (proxyHostA_.empty()) return INVALID_SOCKET;
        SOCKET upstream = ConnectTcp(proxyHostA_, proxyPort_, wsaError);
        if (upstream == INVALID_SOCKET) return INVALID_SOCKET;

        const bool hasAuth = !usernameA_.empty();
        std::string greeting;
        greeting.push_back(0x05);  // VER
        if (hasAuth) {
            greeting.push_back(0x02);  // offer no-auth and username/password (RFC 1929)
            greeting.push_back(0x00);
            greeting.push_back(0x02);
        } else {
            greeting.push_back(0x01);
            greeting.push_back(0x00);
        }
        char reply[2] = {};
        if (!SendAll(upstream, greeting.data(), greeting.size()) ||
            !RecvExact(upstream, reply, sizeof(reply)) || reply[0] != 0x05) {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }
        if (reply[1] == 0x02) {
            // RFC 1929 username/password sub-negotiation.
            if (!hasAuth || usernameA_.size() > 255 || passwordA_.size() > 255) {
                ::closesocket(upstream);
                return INVALID_SOCKET;
            }
            std::string authRequest;
            authRequest.push_back(0x01);  // sub-negotiation version
            authRequest.push_back(static_cast<char>(usernameA_.size()));
            authRequest.append(usernameA_);
            authRequest.push_back(static_cast<char>(passwordA_.size()));
            authRequest.append(passwordA_);
            char authReply[2] = {};
            if (!SendAll(upstream, authRequest.data(), authRequest.size()) ||
                !RecvExact(upstream, authReply, sizeof(authReply)) ||
                authReply[0] != 0x01 || authReply[1] != 0x00) {
                ::closesocket(upstream);
                return INVALID_SOCKET;
            }
        } else if (reply[1] != 0x00) {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }

        std::string request;
        request.push_back(static_cast<char>(0x05));  // VER
        request.push_back(static_cast<char>(0x01));  // CONNECT
        request.push_back(static_cast<char>(0x00));  // RSV
        in_addr ipv4{};
        in6_addr ipv6{};
        if (::inet_pton(AF_INET, targetHost.c_str(), &ipv4) == 1) {
            request.push_back(static_cast<char>(0x01));
            request.append(reinterpret_cast<const char*>(&ipv4), sizeof(ipv4));
        } else if (::inet_pton(AF_INET6, targetHost.c_str(), &ipv6) == 1) {
            request.push_back(static_cast<char>(0x04));
            request.append(reinterpret_cast<const char*>(&ipv6), sizeof(ipv6));
        } else {
            if (targetHost.empty() || targetHost.size() > 255) {
                ::closesocket(upstream);
                return INVALID_SOCKET;
            }
            request.push_back(static_cast<char>(0x03));
            request.push_back(static_cast<char>(targetHost.size()));
            request.append(targetHost);
        }
        request.push_back(static_cast<char>((targetPort >> 8) & 0xFF));
        request.push_back(static_cast<char>(targetPort & 0xFF));
        if (!SendAll(upstream, request.data(), request.size())) {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }

        unsigned char head[4] = {};
        if (!RecvExact(upstream, reinterpret_cast<char*>(head), sizeof(head)) ||
            head[0] != 0x05 || head[1] != 0x00) {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }
        size_t addressBytes = 0;
        if (head[3] == 0x01) {
            addressBytes = 4;
        } else if (head[3] == 0x04) {
            addressBytes = 16;
        } else if (head[3] == 0x03) {
            char length = 0;
            if (!RecvExact(upstream, &length, 1)) {
                ::closesocket(upstream);
                return INVALID_SOCKET;
            }
            addressBytes = static_cast<unsigned char>(length);
        } else {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }
        std::vector<char> skip(addressBytes + 2);
        if (!RecvExact(upstream, skip.data(), skip.size())) {
            ::closesocket(upstream);
            return INVALID_SOCKET;
        }
        return upstream;
    }

    static bool SplitHostPort(const std::string& authority, std::string& host,
                              unsigned short& port, unsigned short defaultPort) {
        std::string text = authority;
        const size_t at = text.rfind('@');
        if (at != std::string::npos) text = text.substr(at + 1);
        if (text.empty()) return false;
        if (text[0] == '[') {
            const size_t close = text.find(']');
            if (close == std::string::npos) return false;
            host = text.substr(1, close - 1);
            if (close + 1 < text.size()) {
                if (text[close + 1] != ':') return false;
                const std::string portText = text.substr(close + 2);
                if (portText.empty()) return false;
                const int parsed = _wtoi(U82W(portText).c_str());
                if (parsed == 0 || parsed > 65535) return false;
                port = static_cast<unsigned short>(parsed);
            } else {
                port = defaultPort;
            }
            return !host.empty();
        }
        const size_t firstColon = text.find(':');
        if (firstColon == std::string::npos) {
            host = text;
            port = defaultPort;
            return true;
        }
        if (text.find(':', firstColon + 1) != std::string::npos) {
            return false;  // bare IPv6 without brackets is ambiguous
        }
        host = text.substr(0, firstColon);
        const std::string portText = text.substr(firstColon + 1);
        if (host.empty() || portText.empty()) return false;
        const int parsed = _wtoi(U82W(portText).c_str());
        if (parsed == 0 || parsed > 65535) return false;
        port = static_cast<unsigned short>(parsed);
        return true;
    }

    static bool StartsWithHttpScheme(const std::string& text) {
        return text.size() >= 7 && _strnicmp(text.c_str(), "http://", 7) == 0;
    }

    static void Relay(SOCKET a, SOCKET b) {
        char buffer[16384];
        while (true) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(a, &readable);
            FD_SET(b, &readable);
            timeval timeout{1, 0};
            const int ready = ::select(0, &readable, nullptr, nullptr, &timeout);
            if (ready == SOCKET_ERROR) break;
            if (ready == 0) continue;
            if (FD_ISSET(a, &readable)) {
                const int got = ::recv(a, buffer, static_cast<int>(sizeof(buffer)), 0);
                if (got <= 0) break;
                if (!SendAll(b, buffer, static_cast<size_t>(got))) break;
            }
            if (FD_ISSET(b, &readable)) {
                const int got = ::recv(b, buffer, static_cast<int>(sizeof(buffer)), 0);
                if (got <= 0) break;
                if (!SendAll(a, buffer, static_cast<size_t>(got))) break;
            }
        }
        ::shutdown(a, SD_BOTH);
        ::shutdown(b, SD_BOTH);
    }

    void HandleClient(const std::shared_ptr<SocksClientConnection>& client) {
        SOCKET downstream = INVALID_SOCKET;
        {
            std::lock_guard<std::mutex> lock(client->mutex);
            downstream = client->socket;
        }
        if (downstream == INVALID_SOCKET) return;
        DWORD timeout = 30000;
        (void)::setsockopt(downstream, SOL_SOCKET, SO_RCVTIMEO,
                           reinterpret_cast<const char*>(&timeout), sizeof(timeout));

        std::string received;
        char chunk[4096];
        size_t headerEnd = std::string::npos;
        while ((headerEnd = received.find("\r\n\r\n")) == std::string::npos) {
            if (received.size() > 65536) {
                SendHttpError(downstream, "431 Request Header Fields Too Large");
                CloseClient(client);
                return;
            }
            const int got = ::recv(downstream, chunk, static_cast<int>(sizeof(chunk)), 0);
            if (got <= 0) {
                CloseClient(client);
                return;
            }
            received.append(chunk, static_cast<size_t>(got));
        }
        const size_t lineEnd = received.find("\r\n");
        if (lineEnd == std::string::npos || lineEnd > headerEnd) {
            SendHttpError(downstream, "400 Bad Request");
            CloseClient(client);
            return;
        }
        const std::string firstLine = received.substr(0, lineEnd);
        const size_t firstSpace = firstLine.find(' ');
        const size_t secondSpace = firstSpace == std::string::npos
                                       ? std::string::npos
                                       : firstLine.find(' ', firstSpace + 1);
        if (firstSpace == std::string::npos || secondSpace == std::string::npos) {
            SendHttpError(downstream, "400 Bad Request");
            CloseClient(client);
            return;
        }
        const std::string method = firstLine.substr(0, firstSpace);
        const std::string target = firstLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
        const std::string version = firstLine.substr(secondSpace + 1);
        const std::string rest = received.substr(headerEnd + 4);

        std::string targetHost;
        unsigned short targetPort = 0;
        std::string requestToSend;
        if (method == "CONNECT") {
            if (!SplitHostPort(target, targetHost, targetPort, 443)) {
                SendHttpError(downstream, "400 Bad Request");
                CloseClient(client);
                return;
            }
        } else {
            if (!StartsWithHttpScheme(target)) {
                SendHttpError(downstream, "400 Bad Request");
                CloseClient(client);
                return;
            }
            const size_t authorityStart = 7;
            const size_t slash = target.find_first_of("/?", authorityStart);
            const std::string authority = target.substr(
                authorityStart, slash == std::string::npos ? std::string::npos : slash - authorityStart);
            if (!SplitHostPort(authority, targetHost, targetPort, 80)) {
                SendHttpError(downstream, "400 Bad Request");
                CloseClient(client);
                return;
            }
            std::string path = "/";
            if (slash != std::string::npos) {
                path = target[slash] == '?' ? "/" + target.substr(slash) : target.substr(slash);
            }
            requestToSend = method + " " + path + " " + version + "\r\n" +
                            received.substr(lineEnd + 2, headerEnd + 4 - (lineEnd + 2)) + rest;
        }

        SOCKET upstream = ConnectThroughSocks(targetHost, targetPort);
        if (upstream == INVALID_SOCKET) {
            SendHttpError(downstream, "502 Bad Gateway");
            CloseClient(client);
            return;
        }
        (void)::setsockopt(upstream, SOL_SOCKET, SO_RCVTIMEO,
                           reinterpret_cast<const char*>(&timeout), sizeof(timeout));

        if (method == "CONNECT") {
            const char established[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
            if (!SendAll(downstream, established, sizeof(established) - 1)) {
                ::closesocket(upstream);
                CloseClient(client);
                return;
            }
            if (!rest.empty() && !SendAll(upstream, rest.data(), rest.size())) {
                ::closesocket(upstream);
                CloseClient(client);
                return;
            }
        } else {
            if (!SendAll(upstream, requestToSend.data(), requestToSend.size())) {
                ::closesocket(upstream);
                SendHttpError(downstream, "502 Bad Gateway");
                CloseClient(client);
                return;
            }
        }
        Relay(downstream, upstream);
        ::closesocket(upstream);
        CloseClient(client);
    }

    std::string proxyHostA_;
    unsigned short proxyPort_ = 0;
    std::string usernameA_;
    std::string passwordA_;
    SOCKET listenSocket_ = INVALID_SOCKET;
    unsigned short listenPort_ = 0;
    bool wsaStarted_ = false;
    std::atomic<bool> stopping_{false};
    std::thread acceptThread_;
    std::mutex clientsMutex_;
    std::vector<std::shared_ptr<SocksClientConnection>> clients_;
};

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
    // Declared first so it is destroyed last: WinHTTP handles referencing the
    // loopback bridge must be closed before the bridge shuts down.
    std::unique_ptr<Socks5Bridge> socksBridge;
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
    const HttpProxyConfig proxy = HttpGetProxyConfig();
    std::wstring proxyName;
    std::wstring proxyBypass;
    bool useNamedProxy = false;
    if (proxy.mode == HttpProxyMode::System) {
        // Resolve the current user's Windows proxy live for every request
        // (PAC / WPAD / static Internet Settings).  This honors the user's
        // static proxy immediately and cannot stay pinned to a stale port in
        // WinHTTP's auto-proxy cache (which surfaced as 12029 failures).
        const ResolvedSystemProxy system = ResolveSystemProxy(parsed);
        if (system.kind == ResolvedSystemProxy::Kind::Http) {
            HttpProxyConfig resolvedHttp;
            resolvedHttp.mode = HttpProxyMode::Http;
            resolvedHttp.host = system.host;
            resolvedHttp.port = system.port;
            proxyName = HttpProxyEndpoint(resolvedHttp);
            proxyBypass = system.bypass;
            useNamedProxy = true;
        } else if (system.kind == ResolvedSystemProxy::Kind::Socks5) {
            auto bridge = std::make_unique<Socks5Bridge>(system.host, system.port, L"", L"");
            std::wstring bridgeError;
            if (!bridge->Start(bridgeError)) {
                request.errorCode = ERROR_WINHTTP_CANNOT_CONNECT;
                error = bridgeError;
                return false;
            }
            proxyName = L"127.0.0.1:" + std::to_wstring(bridge->Port());
            proxyBypass = system.bypass;
            request.socksBridge = std::move(bridge);
            useNamedProxy = true;
        }
    } else if (proxy.mode == HttpProxyMode::Socks5) {
            auto bridge = std::make_unique<Socks5Bridge>(proxy.host, proxy.port,
                                                        proxy.username, proxy.password);
            std::wstring bridgeError;
            if (!bridge->Start(bridgeError)) {
                request.errorCode = ERROR_WINHTTP_CANNOT_CONNECT;
                error = bridgeError;
                return false;
            }
            proxyName = L"127.0.0.1:" + std::to_wstring(bridge->Port());
            request.socksBridge = std::move(bridge);
            useNamedProxy = true;
    } else {
        proxyName = HttpProxyEndpoint(proxy);
        useNamedProxy = true;
    }
    if (useNamedProxy) {
        // Explicit proxies have an empty bypass list (every target, including
        // loopback test servers, goes through the proxy); system proxies keep
        // the user's ProxyOverride bypass rules.
        const wchar_t* bypass = proxyBypass.empty() ? WINHTTP_NO_PROXY_BYPASS
                                                    : proxyBypass.c_str();
        request.session.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                            proxyName.c_str(), bypass, 0));
        if (!request.session) return fail(::GetLastError());
    } else {
        request.session.Reset(::WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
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

    const bool httpAuth = proxy.mode == HttpProxyMode::Http && !proxy.username.empty();
    if (httpAuth) {
        // Preemptive proxy credentials for plain HTTP requests; CONNECT tunnels
        // fall back to WinHttpSetCredentials below if the proxy challenges.
        const std::wstring token = L"Proxy-Authorization: Basic " +
                                   U82W(Base64Encode(W2U8(proxy.username) + ":" +
                                                     W2U8(proxy.password))) +
                                   L"\r\n";
        (void)::WinHttpAddRequestHeaders(request.request.handle, token.c_str(),
                                         static_cast<DWORD>(-1),
                                         WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    bool received = false;
    DWORD sendError = 0;
    if (::WinHttpSendRequest(request.request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                             WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        if (::WinHttpReceiveResponse(request.request.handle, nullptr)) {
            received = true;
        } else {
            sendError = ::GetLastError();
        }
    } else {
        sendError = ::GetLastError();
    }
    if (!received && httpAuth && sendError == ERROR_WINHTTP_LOGIN_FAILURE) {
        // The proxy demanded authentication (e.g. CONNECT for HTTPS).  Supply
        // the credentials explicitly and retry once.
        if (::WinHttpSetCredentials(request.request.handle, WINHTTP_AUTH_TARGET_PROXY,
                                    WINHTTP_AUTH_SCHEME_BASIC, proxy.username.c_str(),
                                    proxy.password.c_str(), nullptr)) {
            if (::WinHttpSendRequest(request.request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                     WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                ::WinHttpReceiveResponse(request.request.handle, nullptr)) {
                received = true;
            } else {
                sendError = ::GetLastError();
            }
        }
    }
    if (!received) return fail(sendError ? sendError : ::GetLastError());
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
        result.errorCode = request.errorCode;
        result.transient = HttpErrorIsTransient(request.errorCode);
        return false;
    }
    result.status = request.status;
    if (request.status < 200 || request.status >= 300) {
        result.error = L"HTTP 状态 " + std::to_wstring(request.status);
        result.transient = HttpStatusIsTransient(request.status);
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
            result.errorCode = code;
            result.transient = HttpErrorIsTransient(code);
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
        result.transient = true;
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
        constexpr int kMaxDownloadAttempts = 3;
        constexpr int kRetryDelayStepMs = 100;
        for (int attempt = 1; ; ++attempt) {
            result = HttpDownloadResult();
            createdPartial = false;
            if (DownloadHttp(parsed, destPath, progress, cancel, result, timeoutMs,
                             createdPartial)) {
                return true;
            }
            if (result.cancelled || !result.transient ||
                attempt >= kMaxDownloadAttempts) {
                return false;
            }
            // Back off briefly before retrying a transient failure, but keep
            // polling cancellation so the user can stop the download promptly.
            const int delayMs = 400 * attempt;
            bool cancelledDuringDelay = false;
            for (int waited = 0; waited < delayMs; waited += kRetryDelayStepMs) {
                if (IsCancelled(cancel)) {
                    cancelledDuringDelay = true;
                    break;
                }
                ::Sleep(kRetryDelayStepMs);
            }
            if (cancelledDuringDelay) {
                if (createdPartial) DeletePartial(destPath);
                result = HttpDownloadResult();
                result.cancelled = true;
                return false;
            }
        }
    } catch (...) {
        // Highest-severity guard: never leak a half-written file to the caller.
        if (createdPartial) DeletePartial(destPath);
        result = HttpDownloadResult();
        result.error = L"下载失败：内存不足或发生未知错误";
        return false;
    }
}

// ---------------------------------------------------------------------------
// Proxy configuration
// ---------------------------------------------------------------------------

namespace {

const wchar_t* const kInvalidProxyCharacters = L"/\\?#@[]";

bool IsAsciiSpaceOrControl(wchar_t c) {
    return c <= 0x20 || c == 0x7f;
}

bool ParsePortNumber(const std::wstring& text, unsigned short& port) {
    if (text.empty() || text.size() > 5) return false;
    unsigned long value = 0;
    for (wchar_t c : text) {
        if (c < L'0' || c > L'9') return false;
        value = value * 10 + static_cast<unsigned long>(c - L'0');
    }
    if (value == 0 || value > 65535) return false;
    port = static_cast<unsigned short>(value);
    return true;
}

}  // namespace

bool HttpValidateProxyConfig(const HttpProxyConfig& config, std::wstring& error) {
    error.clear();
    if (config.mode == HttpProxyMode::System) return true;
    if (config.host.empty()) {
        error = L"代理服务器地址不能为空";
        return false;
    }
    for (wchar_t c : config.host) {
        if (IsAsciiSpaceOrControl(c) || wcschr(kInvalidProxyCharacters, c) != nullptr) {
            error = L"代理服务器地址包含无效字符：" + config.host;
            return false;
        }
    }
    if (config.host.find(L':') != std::wstring::npos) {
        in6_addr address{};
        if (::InetPtonW(AF_INET6, config.host.c_str(), &address) != 1) {
            error = L"IPv6 代理地址无效（需使用方括号），示例：[::1]:8080";
            return false;
        }
    }
    if (config.port == 0) {
        error = L"代理端口无效（范围 1-65535）";
        return false;
    }
    const bool hasUser = !config.username.empty();
    const bool hasPass = !config.password.empty();
    if (hasUser != hasPass) {
        error = L"代理用户名和密码必须同时填写或同时留空";
        return false;
    }
    if (hasUser) {
        for (wchar_t c : config.username) {
            if (c < 0x20 || c == 0x7f || c == L':') {
                error = L"代理用户名不能包含控制字符或冒号";
                return false;
            }
        }
        for (wchar_t c : config.password) {
            if (c < 0x20 || c == 0x7f) {
                error = L"代理密码不能包含控制字符";
                return false;
            }
        }
        if (config.mode == HttpProxyMode::Socks5) {
            const size_t userBytes = W2U8(config.username).size();
            const size_t passBytes = W2U8(config.password).size();
            if (userBytes == 0 || userBytes > 255 || passBytes == 0 || passBytes > 255) {
                error = L"SOCKS5 用户名和密码的 UTF-8 长度须为 1-255 字节";
                return false;
            }
        }
    }
    return true;
}

bool HttpParseProxySpec(const std::wstring& text, HttpProxyConfig& config,
                        std::wstring& error) {
    config = HttpProxyConfig();
    error.clear();
    const std::wstring trimmed = TrimW(text);
    if (trimmed.empty()) {
        error = L"代理地址为空";
        return false;
    }
    const std::wstring lower = ToLowerCopy(trimmed);
    if (lower == L"system" || lower == L"auto" || lower == L"default") {
        config.mode = HttpProxyMode::System;
        return true;
    }
    const size_t separator = trimmed.find(L"://");
    if (separator == std::wstring::npos) {
        error = L"代理地址必须为 system、http://host:port 或 socks5://host:port";
        return false;
    }
    const std::wstring scheme = ToLowerCopy(trimmed.substr(0, separator));
    HttpProxyConfig parsed;
    unsigned short defaultPort = 0;
    if (scheme == L"http") {
        parsed.mode = HttpProxyMode::Http;
        defaultPort = 80;
    } else if (scheme == L"socks5" || scheme == L"socks5h" || scheme == L"socks") {
        parsed.mode = HttpProxyMode::Socks5;
        defaultPort = 1080;
    } else {
        error = L"不支持的代理协议：" + scheme + L"（仅支持 http:// 与 socks5://）";
        return false;
    }
    const std::wstring rawRest = trimmed.substr(separator + 3);
    if (rawRest.empty()) {
        error = L"代理服务器地址不能为空";
        return false;
    }
    for (wchar_t c : rawRest) {
        if (IsAsciiSpaceOrControl(c)) {
            error = L"代理地址不能包含空白字符";
            return false;
        }
        if (c == L'/' || c == L'\\' || c == L'?' || c == L'#') {
            error = L"代理地址不能包含路径或查询";
            return false;
        }
    }
    std::wstring userinfo;
    std::wstring rest = rawRest;
    const size_t at = rest.rfind(L'@');
    if (at != std::wstring::npos) {
        userinfo = rest.substr(0, at);
        rest = rest.substr(at + 1);
        if (rest.empty()) {
            error = L"代理服务器地址不能为空";
            return false;
        }
    }
    std::wstring host;
    std::wstring portText;
    if (rest[0] == L'[') {
        const size_t close = rest.find(L']');
        if (close == std::wstring::npos) {
            error = L"IPv6 代理地址缺少右方括号";
            return false;
        }
        host = rest.substr(1, close - 1);
        const std::wstring tail = rest.substr(close + 1);
        if (!tail.empty()) {
            if (tail[0] != L':') {
                error = L"代理地址格式无效，应为 [IPv6]:端口";
                return false;
            }
            portText = tail.substr(1);
            if (portText.empty()) {
                error = L"代理端口不能为空";
                return false;
            }
        }
    } else {
        const size_t colon = rest.find(L':');
        if (colon == std::wstring::npos) {
            host = rest;
        } else {
            if (rest.find(L':', colon + 1) != std::wstring::npos) {
                error = L"IPv6 代理地址需使用方括号，示例：[::1]:8080";
                return false;
            }
            host = rest.substr(0, colon);
            portText = rest.substr(colon + 1);
            if (portText.empty()) {
                error = L"代理端口不能为空";
                return false;
            }
        }
    }
    parsed.host = host;
    if (!userinfo.empty()) {
        const size_t colon = userinfo.find(L':');
        const std::wstring rawUser =
            colon == std::wstring::npos ? userinfo : userinfo.substr(0, colon);
        const std::wstring rawPass =
            colon == std::wstring::npos ? std::wstring() : userinfo.substr(colon + 1);
        parsed.username = PercentDecodeToWide(rawUser);
        parsed.password = PercentDecodeToWide(rawPass);
    }
    if (portText.empty()) {
        parsed.port = defaultPort;
    } else if (!ParsePortNumber(portText, parsed.port)) {
        error = L"代理端口无效（范围 1-65535）：" + portText;
        return false;
    }
    if (!HttpValidateProxyConfig(parsed, error)) return false;
    config = parsed;
    return true;
}

const wchar_t* HttpProxyModeToken(HttpProxyMode mode) {
    switch (mode) {
        case HttpProxyMode::Http: return L"http";
        case HttpProxyMode::Socks5: return L"socks5";
        case HttpProxyMode::System:
        default: return L"system";
    }
}

std::wstring HttpProxyEndpoint(const HttpProxyConfig& config) {
    if (config.mode == HttpProxyMode::System || config.host.empty() || config.port == 0)
        return std::wstring();
    const std::wstring host = config.host.find(L':') != std::wstring::npos
                                  ? L"[" + config.host + L"]"
                                  : config.host;
    return host + L":" + std::to_wstring(static_cast<unsigned>(config.port));
}

std::wstring HttpProxyDescribe(const HttpProxyConfig& config) {
    std::wstring description;
    switch (config.mode) {
        case HttpProxyMode::Http:
            description = L"HTTP 代理 " + HttpProxyEndpoint(config);
            break;
        case HttpProxyMode::Socks5:
            description = L"SOCKS5 代理 " + HttpProxyEndpoint(config);
            break;
        case HttpProxyMode::System:
        default:
            return L"系统代理（Windows 默认，自动检测/PAC）";
    }
    if (!config.username.empty()) description += L"（已启用认证）";
    return description;
}

void HttpSetProxyConfig(const HttpProxyConfig& config) {
    std::lock_guard<std::mutex> lock(g_proxyMutex);
    g_proxyConfig = config;
}

HttpProxyConfig HttpGetProxyConfig() {
    std::lock_guard<std::mutex> lock(g_proxyMutex);
    return g_proxyConfig;
}

std::vector<std::pair<std::wstring, std::wstring>> HttpProxyEnvVars(
    const HttpProxyConfig& config) {
    std::vector<std::pair<std::wstring, std::wstring>> vars;
    if (config.mode == HttpProxyMode::System) return vars;
    const std::wstring scheme = config.mode == HttpProxyMode::Socks5 ? L"socks5://" : L"http://";
    std::wstring value = scheme;
    if (!config.username.empty()) {
        value += PercentEncodeUserInfo(config.username) + L":" +
                 PercentEncodeUserInfo(config.password) + L"@";
    }
    value += HttpProxyEndpoint(config);
    vars.emplace_back(L"HTTP_PROXY", value);
    vars.emplace_back(L"HTTPS_PROXY", value);
    vars.emplace_back(L"ALL_PROXY", value);
    return vars;
}
