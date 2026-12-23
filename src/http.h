#pragma once
#include <windows.h>
#include <string>
#include <functional>
#include <cstdint>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Minimal HTTP client (WinHTTP, no third-party dependency).
//
// Only GET requests are needed: version feeds are small text/JSON responses and
// upgrade packages are streamed to a temporary file.  Every entry point also
// accepts a `file://` URL or a plain local path, so the whole detection and
// upgrade pipeline can be exercised offline by the automated tests.
// ---------------------------------------------------------------------------

struct HttpTextResult {
    bool ok = false;
    DWORD status = 0;
    std::string body;            // raw bytes (UTF-8 / JSON)
    std::wstring bodyText;       // body decoded as UTF-8 (best effort)
    std::wstring location;       // Location header of the first response, if any
    std::wstring effectiveUrl;   // final URL (after redirects, or the local file path)
    std::wstring contentType;
    std::wstring error;          // Chinese, user facing
    DWORD errorCode = 0;         // WinHTTP transport error code behind `error` (0 = none)
};

// GET a text resource.  Redirects are followed.  `file://`/local paths are read
// from disk.  `timeoutMs` applies to connect/send/receive.
bool HttpGetText(const std::wstring& url, HttpTextResult& result, int timeoutMs = 15000);

// GET without following redirects and report the first response: Location header,
// HTTP status and the request URL.  Used for version discovery from download
// redirects (e.g. Cursor/OpenCode embed the version in the final file name).
bool HttpProbeRedirect(const std::wstring& url, HttpTextResult& result, int timeoutMs = 15000);

using DownloadProgressFn = std::function<void(uint64_t received, uint64_t total)>;
using DownloadCancelFn = std::function<bool()>;

struct HttpDownloadResult {
    bool ok = false;
    bool cancelled = false;
    bool transient = false;      // safe to retry: transient transport/status failure
    DWORD errorCode = 0;         // WinHTTP transport error, 0 when none
    DWORD status = 0;
    uint64_t bytes = 0;
    uint64_t expected = 0;       // 0 when the server sent no Content-Length
    std::wstring error;          // Chinese, user facing
};

// Stream a URL into `destPath` (created/truncated by this call).  The caller owns
// the file and is responsible for deleting it.  `progress` is invoked from the
// downloading thread; `cancel` is polled between chunks.  Transient transport
// failures and retryable HTTP statuses (408/429/5xx) are retried up to three
// attempts with a short delay; permanent failures fail immediately.
bool HttpDownloadFile(const std::wstring& url, const std::wstring& destPath,
                      const DownloadProgressFn& progress, const DownloadCancelFn& cancel,
                      HttpDownloadResult& result, int timeoutMs = 30000);

// URL classification helpers (shared by download, version probe and validation).
bool HttpIsLocalUrl(const std::wstring& url);                 // file:// or plain path
std::wstring HttpLocalPathFromUrl(const std::wstring& url);    // decoded path, empty when not local
bool HttpUrlLooksUsable(const std::wstring& url);              // http(s):// or existing local file

// Retry classification.  A transport failure that usually clears up by itself
// (timeout, connection reset, DNS hiccup) or an HTTP status that is worth one
// retry (408, 429, 5xx) must not be treated like a permanently broken feed.
bool HttpErrorIsTransient(DWORD errorCode);
bool HttpStatusIsTransient(DWORD status);

// ---------------------------------------------------------------------------
// Proxy configuration (process-wide, shared by every HTTP entry point above).
//
// The default is the Windows system proxy (resolved live per request from the
// current user's Internet Settings: PAC, WPAD or static proxy).  Callers
// resolve the priority (explicit user setting >
// system proxy) and install the effective configuration once through
// HttpSetProxyConfig(); detection, version feeds, redirect probes and installer
// downloads all read that single configuration, so no network path is left
// behind.
//
// SOCKS5 is not supported by WinHTTP itself.  Http mode uses WinHTTP's named
// proxy directly; Socks5 mode starts a tiny in-process loopback HTTP proxy that
// tunnels each connection through the SOCKS5 server (Winsock, no third-party
// dependency), so WinHTTP still owns TLS and HTTP semantics.
// ---------------------------------------------------------------------------
enum class HttpProxyMode {
    System,   // Windows system proxy (static / PAC / WPAD)
    Http,     // explicit HTTP proxy (HTTPS tunnels via CONNECT)
    Socks5,   // explicit SOCKS5 proxy (no-auth or RFC 1929 username/password)
};

struct HttpProxyConfig {
    HttpProxyMode mode = HttpProxyMode::System;
    std::wstring host;          // without brackets for IPv6
    unsigned short port = 0;
    std::wstring username;      // optional proxy credentials (both empty = no auth)
    std::wstring password;
};

// Parses "system", "http://[user:pass@]host[:port]" or
// "socks5://[user:pass@]host[:port]" (socks5h:// and socks:// are accepted as
// aliases).  Credentials in the URL may be percent-encoded.  On failure fills
// `error` (Chinese).
bool HttpParseProxySpec(const std::wstring& text, HttpProxyConfig& config,
                        std::wstring& error);
bool HttpValidateProxyConfig(const HttpProxyConfig& config, std::wstring& error);
const wchar_t* HttpProxyModeToken(HttpProxyMode mode);
std::wstring HttpProxyEndpoint(const HttpProxyConfig& config);   // host:port, empty for system
std::wstring HttpProxyDescribe(const HttpProxyConfig& config);

// Process-wide effective proxy used by every HTTP call.  Default: System.
void HttpSetProxyConfig(const HttpProxyConfig& config);
HttpProxyConfig HttpGetProxyConfig();

// Environment variables to inject into child processes (official updaters) so
// they use the same explicit proxy.  System mode returns an empty list: the
// child inherits the host environment and its own system-proxy support.
std::vector<std::pair<std::wstring, std::wstring>> HttpProxyEnvVars(const HttpProxyConfig& config);
