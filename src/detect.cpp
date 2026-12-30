#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "software.h"
#include "package.h"
#include "http.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <thread>

// ===========================================================================
// version feed
// ===========================================================================
namespace {

std::wstring ReplaceAll(std::wstring text, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return text;
    std::wstring out;
    size_t pos = 0;
    for (;;) {
        size_t hit = text.find(from, pos);
        if (hit == std::wstring::npos) { out += text.substr(pos); break; }
        out += text.substr(pos, hit - pos);
        out += to;
        pos = hit + from.size();
    }
    return out;
}

std::wstring TrimWhitespace(const std::wstring& text) {
    size_t a = 0, b = text.size();
    while (a < b && iswspace(text[a])) ++a;
    while (b > a && iswspace(text[b - 1])) --b;
    return text.substr(a, b - a);
}

// Decodes a JSON string body (the bytes between the quotes).
std::string JsonUnescape(const std::string& json, size_t begin, size_t end) {
    std::string out;
    for (size_t i = begin; i < end && i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < end && i + 1 < json.size()) {
            char n = json[++i];
            out.push_back(n == 'n' ? '\n' : n == 't' ? '\t' : n);
            continue;
        }
        out.push_back(c);
    }
    return out;
}

std::string JsonStringField(const std::string& json, const std::wstring& field) {
    std::string needle = "\"" + W2U8(field) + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return std::string();
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::string();
    ++pos;
    while (pos < json.size() && isspace((unsigned char)json[pos])) ++pos;
    if (pos >= json.size() || json[pos] != '"') return std::string();
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) { ++i; continue; }
        if (json[i] == '"') return JsonUnescape(json, pos + 1, i);
    }
    return std::string();
}

// Locates the value of `key` inside the region [from,to) of a JSON document and
// returns its span (quotes included for strings).  Strings are skipped while
// matching braces so a '{' inside a message cannot unbalance the walk.
bool JsonValueSpan(const std::string& json, size_t from, size_t to, const std::wstring& key,
                   size_t& begin, size_t& end) {
    const std::string needle = "\"" + W2U8(key) + "\"";
    size_t at = json.find(needle, from);
    if (at == std::string::npos || at + needle.size() > to) return false;
    size_t colon = json.find(':', at + needle.size());
    if (colon == std::string::npos || colon >= to) return false;
    size_t p = colon + 1;
    while (p < to && isspace((unsigned char)json[p])) ++p;
    if (p >= to) return false;
    begin = p;
    if (json[p] == '"') {
        for (size_t i = p + 1; i < to; ++i) {
            if (json[i] == '\\') { ++i; continue; }
            if (json[i] == '"') { end = i + 1; return true; }
        }
        return false;
    }
    if (json[p] == '{' || json[p] == '[') {
        const char open = json[p];
        const char close = open == '{' ? '}' : ']';
        int depth = 0;
        for (size_t i = p; i < to; ++i) {
            if (json[i] == '"') {
                for (++i; i < to; ++i) {
                    if (json[i] == '\\') { ++i; continue; }
                    if (json[i] == '"') break;
                }
                continue;
            }
            if (json[i] == open) ++depth;
            else if (json[i] == close && --depth == 0) { end = i + 1; return true; }
        }
        return false;
    }
    size_t i = p;
    while (i < to && json[i] != ',' && json[i] != '}' && json[i] != ']' && !isspace((unsigned char)json[i])) ++i;
    end = i;
    return end > begin;
}

std::string TrimJsonSelector(const std::string& text) {
    size_t a = text.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = text.find_last_not_of(" \t\r\n");
    return text.substr(a, b - a + 1);
}

// Returns the index just past the JSON string that starts at `pos`, or npos.
size_t SkipJsonString(const std::string& json, size_t pos, size_t limit) {
    if (pos >= limit || json[pos] != '"') return std::string::npos;
    for (size_t i = pos + 1; i < limit; ++i) {
        if (json[i] == '\\') { ++i; continue; }
        if (json[i] == '"') return i + 1;
    }
    return std::string::npos;
}

// Returns the index just past one JSON value (string, object, array or scalar).
size_t SkipJsonValue(const std::string& json, size_t pos, size_t limit) {
    while (pos < limit && isspace((unsigned char)json[pos])) ++pos;
    if (pos >= limit) return std::string::npos;
    if (json[pos] == '"') return SkipJsonString(json, pos, limit);
    if (json[pos] == '{' || json[pos] == '[') {
        int depth = 0;
        for (size_t i = pos; i < limit; ++i) {
            if (json[i] == '"') {
                size_t after = SkipJsonString(json, i, limit);
                if (after == std::string::npos) return std::string::npos;
                i = after - 1;
                continue;
            }
            if (json[i] == '{' || json[i] == '[') ++depth;
            else if (json[i] == '}' || json[i] == ']') {
                if (--depth == 0) return i + 1;
            }
        }
        return std::string::npos;
    }
    size_t i = pos;
    while (i < limit && json[i] != ',' && json[i] != '}' && json[i] != ']' &&
           !isspace((unsigned char)json[i])) ++i;
    return i > pos ? i : std::string::npos;
}

// One path step: an object key, optionally followed by an array selector.
// Supported forms: "packages[architecture=x64].downloadUrl" and "items[0].url".
struct JsonPathSegment {
    std::wstring key;
    std::wstring selector;
    bool hasSelector = false;
};

bool ParseJsonFieldPath(const std::wstring& field, std::vector<JsonPathSegment>& out) {
    size_t i = 0;
    if (field.empty()) return false;
    while (i < field.size()) {
        size_t start = i;
        while (i < field.size() && field[i] != L'.' && field[i] != L'[') ++i;
        if (i == start) return false;
        JsonPathSegment segment;
        segment.key = field.substr(start, i - start);
        if (i < field.size() && field[i] == L'[') {
            size_t close = field.find(L']', i + 1);
            if (close == std::wstring::npos) return false;
            segment.selector = field.substr(i + 1, close - i - 1);
            segment.hasSelector = true;
            if (segment.selector.empty()) return false;
            i = close + 1;
        }
        out.push_back(segment);
        if (i == field.size()) break;
        if (field[i] != L'.') return false;
        ++i;
        if (i == field.size()) return false;
    }
    return !out.empty();
}

// Selects one element from a JSON array (the region [from,to) excludes the brackets).
// Numeric selectors are zero-based indexes; "key=value" matches a string field of
// an object element (for example architecture=x64).
bool SelectJsonArrayElement(const std::string& json, size_t from, size_t to,
                            const std::wstring& selector, size_t& begin, size_t& end) {
    std::string sel = TrimJsonSelector(W2U8(selector));
    if (sel.empty()) return false;
    bool numeric = true;
    size_t wanted = 0;
    for (char c : sel) {
        if (c < '0' || c > '9') { numeric = false; break; }
        if (wanted > 100000) return false;
        wanted = wanted * 10 + (size_t)(c - '0');
    }
    std::string attr, expected;
    if (!numeric) {
        size_t eq = sel.find('=');
        if (eq == std::string::npos) return false;
        attr = TrimJsonSelector(sel.substr(0, eq));
        expected = TrimJsonSelector(sel.substr(eq + 1));
        if (attr.empty() || expected.empty()) return false;
    }
    std::wstring attrKey(attr.begin(), attr.end());
    size_t pos = from;
    size_t index = 0;
    while (pos < to) {
        while (pos < to && (isspace((unsigned char)json[pos]) || json[pos] == ',')) ++pos;
        if (pos >= to) break;
        size_t next = SkipJsonValue(json, pos, to);
        if (next == std::string::npos || next <= pos) return false;
        bool match = false;
        if (numeric) {
            match = index == wanted;
        } else if (json[pos] == '{') {
            size_t vb = 0, ve = 0;
            if (JsonValueSpan(json, pos + 1, next - 1, attrKey, vb, ve) &&
                json[vb] == '"' && ve > vb + 1) {
                match = JsonUnescape(json, vb + 1, ve - 1) == expected;
            }
        }
        if (match) { begin = pos; end = next; return true; }
        ++index;
        pos = next;
    }
    return false;
}

// Resolves object paths and array selectors; the final value must be a string.
bool ResolveJsonPath(const std::string& json, size_t from, size_t to,
                     const std::vector<JsonPathSegment>& segments, size_t index,
                     std::string& out) {
    if (from >= to || json[from] != '{') return false;
    size_t begin = 0, end = 0;
    const JsonPathSegment& segment = segments[index];
    if (!JsonValueSpan(json, from + 1, to - 1, segment.key, begin, end)) return false;
    if (index + 1 == segments.size()) {
        if (segment.hasSelector || json[begin] != '"') return false;
        out = JsonUnescape(json, begin + 1, end - 1);
        return true;
    }
    if (segment.hasSelector) {
        if (json[begin] != '[') return false;
        size_t eb = 0, ee = 0;
        if (!SelectJsonArrayElement(json, begin + 1, end - 1, segment.selector, eb, ee)) return false;
        begin = eb;
        end = ee;
    }
    return ResolveJsonPath(json, begin, end, segments, index + 1, out);
}

// Nested field access such as "platforms.win-x64.version" or
// "packages[architecture=x64].downloadUrl".
std::string JsonPathField(const std::string& json, const std::vector<JsonPathSegment>& segments) {
    std::string out;
    if (!ResolveJsonPath(json, 0, json.size(), segments, 0, out)) return std::string();
    return out;
}

// Reads a field from a JSON body, falling back to YAML/plain "field: value" text.
// Some update feeds (electron-updater yml) are not JSON but carry the same keys.
// A dotted field name addresses a nested object (e.g. "platforms.win-x64.version").
std::string TextFieldValue(const std::string& body, const std::wstring& field) {
    if (field.find(L'.') != std::wstring::npos || field.find(L'[') != std::wstring::npos) {
        std::vector<JsonPathSegment> segments;
        if (ParseJsonFieldPath(field, segments)) {
            std::string nested = JsonPathField(body, segments);
            if (!nested.empty()) return nested;
        }
    }
    std::string jsonValue = JsonStringField(body, field);
    if (!jsonValue.empty()) return jsonValue;

    const std::string key = W2U8(field);
    size_t pos = 0;
    while (pos < body.size()) {
        size_t eol = body.find('\n', pos);
        std::string line = body.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = (eol == std::string::npos) ? body.size() : eol + 1;
        size_t start = line.find_first_not_of(" \t\r");
        if (start == std::string::npos) continue;
        std::string text = line.substr(start);
        if (text.compare(0, key.size(), key) != 0) continue;
        if (text.size() <= key.size() || text[key.size()] != ':') continue;
        std::string value = text.substr(key.size() + 1);
        size_t vs = value.find_first_not_of(" \t\r");
        if (vs == std::string::npos) continue;
        value = value.substr(vs);
        while (!value.empty() && (value.back() == '\r' || value.back() == ' ' || value.back() == '\t'))
            value.pop_back();
        // YAML block scalar ("field: >-" / "|"): the value is on the next non-empty line.
        if (value == ">-" || value == ">" || value == "|" || value == "|-") {
            while (pos < body.size()) {
                size_t e2 = body.find('\n', pos);
                std::string nextLine =
                    body.substr(pos, e2 == std::string::npos ? std::string::npos : e2 - pos);
                pos = (e2 == std::string::npos) ? body.size() : e2 + 1;
                size_t ns = nextLine.find_first_not_of(" \t\r");
                if (ns == std::string::npos) continue;
                value = nextLine.substr(ns);
                while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
                    value.pop_back();
                break;
            }
        }
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        return value;
    }
    return std::string();
}

bool LooksLikeDownloadFile(const std::wstring& url) {
    std::wstring path = url;
    size_t q = path.find_first_of(L"?#");
    if (q != std::wstring::npos) path = path.substr(0, q);
    std::wstring lower = path;
    for (auto& c : lower) c = (wchar_t)towlower(c);
    const wchar_t* exts[] = { L".exe", L".zip", L".7z", L".msi", L".dmg", L".tar.gz" };
    for (const wchar_t* ext : exts) {
        size_t n = wcslen(ext);
        if (lower.size() >= n && lower.compare(lower.size() - n, n, ext) == 0) return true;
    }
    return false;
}

std::wstring GitHubBaseUrl(const std::wstring& versionUrl) {
    const std::wstring suffix = L"/releases/latest";
    std::wstring url = versionUrl;
    if (url.size() >= suffix.size() &&
        _wcsicmp(url.c_str() + (url.size() - suffix.size()), suffix.c_str()) == 0)
        url.erase(url.size() - suffix.size());
    while (!url.empty() && (url.back() == L'/' || url.back() == L'\\')) url.pop_back();
    return url;
}

// Splits a download-link template at its {version} placeholders.
std::vector<std::wstring> SplitLinkTemplate(const std::wstring& assetTemplate) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (;;) {
        size_t hit = assetTemplate.find(L"{version}", start);
        if (hit == std::wstring::npos) { parts.push_back(assetTemplate.substr(start)); break; }
        parts.push_back(assetTemplate.substr(start, hit - start));
        start = hit + 9;   // "{version}" is nine characters
    }
    return parts;
}

// Matches the template parts against the text starting at `begin`.  Every
// {version} placeholder matches a run of digits and dots, and all placeholders
// in one match must capture the same text.  Returns the end of the match
// (begin itself when there is no match) and the captured version.
size_t MatchLinkTemplate(const std::wstring& text, size_t begin,
                         const std::vector<std::wstring>& parts, std::wstring& version) {
    static const std::wstring kVersionChars = L"0123456789.";
    size_t pos = begin + parts[0].size();
    version.clear();
    for (size_t i = 1; i < parts.size(); ++i) {
        size_t runEnd = pos;
        while (runEnd < text.size() &&
               kVersionChars.find(text[runEnd]) != std::wstring::npos)
            ++runEnd;
        // Backtrack greedily: the run may have swallowed leading digits/dots of
        // the following literal.
        while (runEnd > pos) {
            if (text.compare(runEnd, parts[i].size(), parts[i]) == 0) break;
            --runEnd;
        }
        if (runEnd == pos) return begin;                           // no version captured
        std::wstring captured = text.substr(pos, runEnd - pos);
        if (version.empty()) version = captured;
        else if (version != captured) return begin;                // placeholders disagree
        pos = runEnd + parts[i].size();
    }
    if (version.empty() || version.find_first_not_of(kVersionChars) != std::wstring::npos)
        return begin;
    return pos;
}

constexpr DWORD kFeedRetryDelayMs = 400;

}  // namespace

bool ResolveLatestVersion(const SoftwareConfigEntry& entry, VersionFeedResult& out, const LogFn& log) {
    out = VersionFeedResult();
    switch (entry.versionSource) {
    case VersionSourceKind::Static: {
        out.downloadUrl = entry.downloadUrl;
        out.source = L"固定下载地址";
        out.error = L"版本来源为固定下载地址，最新版本未知";
        if (log) log(L"[版本] " + entry.name + L": " + out.error);
        return false;
    }
    case VersionSourceKind::UrlRedirect: {
        if (entry.versionUrl.empty()) {
            out.error = L"未配置版本探测地址";
            return false;
        }
        HttpTextResult probe;
        if (!HttpProbeRedirect(entry.versionUrl, probe)) {
            out.error = probe.error.empty() ? L"版本探测失败" : probe.error;
            out.transient = HttpErrorIsTransient(probe.errorCode);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring target = probe.location.empty() ? probe.effectiveUrl : probe.location;
        std::wstring version = ExtractVersionFromUrl(target);
        if (version.empty()) {
            out.error = L"无法从下载地址解析版本号: " + target;
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        out.latest = version;
        out.downloadUrl = LooksLikeDownloadFile(target)
                              ? target
                              : (entry.downloadUrl.empty() ? entry.versionUrl : entry.downloadUrl);
        out.source = L"下载地址重定向";
        out.ok = true;
        if (log) log(L"[版本] " + entry.name + L": " + version + L"（" + out.source + L"）");
        return true;
    }
    case VersionSourceKind::JsonApi: {
        if (entry.versionUrl.empty()) {
            out.error = L"未配置版本接口地址";
            return false;
        }
        HttpTextResult resp;
        if (!HttpGetText(entry.versionUrl, resp)) {
            out.error = resp.error.empty() ? L"版本接口请求失败" : resp.error;
            out.transient = HttpErrorIsTransient(resp.errorCode) || HttpStatusIsTransient(resp.status);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring field = entry.jsonVersionField.empty() ? L"version" : entry.jsonVersionField;
        std::wstring version = U82W(TextFieldValue(resp.body, field));
        if (version.empty()) {
            out.error = L"版本接口未返回字段 " + field;
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring url;
        if (!entry.jsonUrlField.empty()) url = U82W(TextFieldValue(resp.body, entry.jsonUrlField));
        if (url.empty()) url = entry.downloadUrl;
        out.latest = version;
        out.downloadUrl = url;
        out.source = L"版本接口 " + field;
        out.ok = true;
        if (log) log(L"[版本] " + entry.name + L": " + version + L"（" + out.source + L"）");
        return true;
    }
    case VersionSourceKind::GitHubLatest: {
        if (entry.versionUrl.empty()) {
            out.error = L"未配置 GitHub releases 页面";
            return false;
        }
        HttpTextResult probe;
        if (!HttpProbeRedirect(entry.versionUrl, probe)) {
            out.error = probe.error.empty() ? L"GitHub 版本探测失败" : probe.error;
            out.transient = HttpErrorIsTransient(probe.errorCode);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring target = probe.location.empty() ? probe.effectiveUrl : probe.location;
        const std::wstring tagMarker = L"/releases/tag/";
        size_t pos = target.find(tagMarker);
        if (pos == std::wstring::npos) {
            out.error = L"GitHub 未返回 releases/tag 重定向: " + target;
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring tag = target.substr(pos + tagMarker.size());
        while (!tag.empty() && (tag.back() == L'/' || tag.back() == L'?')) tag.pop_back();
        std::wstring version = tag;
        if (!entry.tagPrefix.empty() && version.size() >= entry.tagPrefix.size() &&
            _wcsnicmp(version.c_str(), entry.tagPrefix.c_str(), entry.tagPrefix.size()) == 0) {
            version.erase(0, entry.tagPrefix.size());
        } else if (!version.empty() && (version[0] == L'v' || version[0] == L'V')) {
            version.erase(0, 1);
        }
        if (!LooksLikeVersionToken(version)) {
            out.error = L"无法从 GitHub tag 解析版本号: " + tag;
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring download;
        if (!entry.downloadUrl.empty()) {
            download = entry.downloadUrl;  // version-only source (e.g. Hermes Setup)
        } else {
            std::wstring asset = ReplaceAll(entry.assetTemplate, L"{version}", version);
            download = GitHubBaseUrl(entry.versionUrl) + L"/releases/download/" + tag + L"/" + asset;
        }
        out.latest = version;
        out.tag = tag;
        out.downloadUrl = download;
        out.source = L"GitHub releases/latest";
        out.ok = true;
        if (log) log(L"[版本] " + entry.name + L": " + version + L"（" + out.source + L"）");
        return true;
    }
    case VersionSourceKind::WebDownloadLinks: {
        if (entry.versionUrl.empty() || entry.assetTemplate.empty()) {
            out.error = L"未配置版本页面地址或下载链接模板";
            return false;
        }
        HttpTextResult resp;
        if (!HttpGetText(entry.versionUrl, resp)) {
            out.error = resp.error.empty() ? L"版本页面请求失败" : resp.error;
            out.transient = HttpErrorIsTransient(resp.errorCode) || HttpStatusIsTransient(resp.status);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::vector<std::wstring> parts = SplitLinkTemplate(entry.assetTemplate);
        if (parts.size() < 2) {
            out.error = L"下载链接模板缺少 {version} 占位符";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        // The page embeds the download link of every released version (and often
        // several times over); the newest one is the latest release.
        const std::wstring& body = resp.bodyText;
        std::wstring bestVersion, bestUrl;
        for (size_t pos = body.find(parts.front()); pos != std::wstring::npos;
             pos = body.find(parts.front(), pos + 1)) {
            std::wstring version;
            size_t end = MatchLinkTemplate(body, pos, parts, version);
            if (end == pos) continue;
            if (bestVersion.empty() || CompareVersions(version, bestVersion) > 0) {
                bestVersion = version;
                bestUrl = body.substr(pos, end - pos);
            }
        }
        if (bestVersion.empty()) {
            out.error = L"版本页面中未找到匹配下载链接模板的地址";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        out.latest = bestVersion;
        out.downloadUrl = bestUrl;
        out.source = L"官网下载页";
        out.ok = true;
        if (log) log(L"[版本] " + entry.name + L": " + bestVersion + L"（" + out.source + L"）");
        return true;
    }
    case VersionSourceKind::WindowsStoreMsix: {
        if (entry.versionUrl.empty() || entry.releaseFeedUrl.empty()) {
            out.error = L"未配置 Windows 商店更新清单或 MSIX 发布清单地址";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        // 1) The Store update manifest carries the release version the app reports
        //    (owl-app.ini [Owl] AppVersion) and the package buildVersion it expects.
        HttpTextResult store;
        if (!HttpGetText(entry.versionUrl, store)) {
            out.error = store.error.empty() ? L"商店更新清单请求失败" : store.error;
            out.transient = HttpErrorIsTransient(store.errorCode) || HttpStatusIsTransient(store.status);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring releaseVersion = U82W(TextFieldValue(store.body, L"releaseVersion"));
        std::wstring buildVersion = U82W(TextFieldValue(store.body, L"buildVersion"));
        if (releaseVersion.empty() || buildVersion.empty()) {
            out.error = L"商店更新清单缺少字段 releaseVersion 或 buildVersion";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        if (!LooksLikeVersionToken(releaseVersion) || !LooksLikeVersionToken(buildVersion)) {
            out.error = L"商店更新清单返回的版本号格式异常";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        // 2) The official MSIX release manifest supplies the build and the package URL.
        HttpTextResult feed;
        if (!HttpGetText(entry.releaseFeedUrl, feed)) {
            out.error = feed.error.empty() ? L"MSIX 发布清单请求失败" : feed.error;
            out.transient = HttpErrorIsTransient(feed.errorCode) || HttpStatusIsTransient(feed.status);
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring packageVersion = U82W(TextFieldValue(feed.body, L"packageVersion"));
        if (packageVersion.empty()) {
            out.error = L"MSIX 发布清单缺少字段 packageVersion";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        if (packageVersion != buildVersion) {
            out.error = L"商店更新清单 buildVersion " + buildVersion +
                        L" 与 MSIX 发布清单 packageVersion " + packageVersion + L" 不一致";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        std::wstring arch = TrimWhitespace(entry.architecture);
        if (arch.empty()) arch = L"x64";
        std::wstring selector = L"packages[architecture=" + arch + L"].downloadUrl";
        std::wstring url = U82W(TextFieldValue(feed.body, selector));
        if (url.empty()) {
            out.error = L"MSIX 发布清单中未找到架构 " + arch + L" 的下载地址";
            if (log) log(L"[版本] " + entry.name + L": " + out.error);
            return false;
        }
        out.latest = releaseVersion;
        out.downloadUrl = url;
        out.tag = packageVersion;
        out.source = L"Windows 商店 MSIX 发布源";
        out.ok = true;
        if (log) {
            log(L"[版本] " + entry.name + L": " + releaseVersion + L"（软件包 " +
                packageVersion + L"，" + arch + L"，" + out.source + L"）");
        }
        return true;
    }
    }
    out.error = L"未知的版本来源类型";
    return false;
}

// ===========================================================================
// detection
// ===========================================================================
namespace {

bool HasUpgradeSource(const SoftwareConfigEntry& e) {
    // A delegated (official-updater) entry needs no download URL: the app's own
    // updater performs the work, so the executable path is the only requirement.
    if (e.mechanism == UpgradeMechanism::OfficialUpdater) {
        return !e.updaterPath.empty();
    }
    switch (e.versionSource) {
    case VersionSourceKind::Static:
        return !e.downloadUrl.empty();
    case VersionSourceKind::JsonApi:
        return !e.versionUrl.empty() && (!e.jsonUrlField.empty() || !e.downloadUrl.empty());
    case VersionSourceKind::UrlRedirect:
        return !e.versionUrl.empty() || !e.downloadUrl.empty();
    case VersionSourceKind::GitHubLatest:
        return !e.versionUrl.empty() && (!e.assetTemplate.empty() || !e.downloadUrl.empty());
    case VersionSourceKind::WebDownloadLinks:
        return !e.versionUrl.empty() && !e.assetTemplate.empty();
    case VersionSourceKind::WindowsStoreMsix:
        return !e.versionUrl.empty() && !e.releaseFeedUrl.empty() &&
               !TrimWhitespace(e.architecture).empty();
    }
    return false;
}

std::wstring LowerKey(const std::wstring& text) {
    std::wstring out = text;
    for (auto& c : out) c = (wchar_t)towlower(c);
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return out;
}

// Discovery depth and scan budget: an opt-in recursive scan of a custom
// detection path must never turn into an unbounded walk of a whole drive.
constexpr uint32_t kMaxDiscoveryDepth = 6;
constexpr uint64_t kMaxDiscoveryDirs = 40000;

std::wstring PathCategorySuffix(const std::wstring& exePath) {
    std::wstring lower = LowerKey(exePath);
    // "Install for all users" in an electron-builder NSIS setup lands in Program Files.
    if (lower.find(L"\\program files\\") != std::wstring::npos ||
        lower.find(L"\\program files (x86)\\") != std::wstring::npos)
        return L"（全用户安装）";
    if (lower.find(L"\\appdata\\local\\programs\\") != std::wstring::npos)
        return L"（默认安装）";
    if (lower.rfind(L"d:\\common\\codetools\\", 0) == 0) return L"（便携目录）";
    return std::wstring();
}

std::wstring FindAppExecutable(const std::wstring& dir) {
    std::wstring dirName = FileNameOf(dir);
    std::wstring direct = JoinPath(dir, dirName + L".exe");
    if (FileExists(direct)) return direct;
    std::vector<std::wstring> candidates;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(JoinPath(dir, L"*.exe")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring name = fd.cFileName;
            std::wstring lower = LowerKey(name);
            if (lower.find(L"unins") != std::wstring::npos ||
                lower.find(L"uninstall") != std::wstring::npos ||
                lower.find(L"update") != std::wstring::npos ||
                lower.find(L"setup") != std::wstring::npos ||
                lower.find(L"elevate") != std::wstring::npos ||
                lower.find(L"crash") != std::wstring::npos ||
                lower.find(L"repair") != std::wstring::npos ||
                lower.find(L"helper") != std::wstring::npos)
                continue;
            candidates.push_back(JoinPath(dir, name));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (candidates.empty()) return std::wstring();
    std::sort(candidates.begin(), candidates.end());
    return candidates.front();
}

SoftwareRow MakeFailedRow(const SoftwareConfigEntry& entry, int configIndex, const std::wstring& error) {
    SoftwareRow row;
    row.id = entry.id;
    row.configIndex = configIndex;
    row.name = entry.name.empty() ? entry.id : entry.name;
    row.key = entry.id + L"#<config>";
    row.detectionFailed = true;
    row.error = error;
    row.canUpgrade = false;
    row.button = UpgradeButton::DetectFailed;
    return row;
}

}  // namespace

DetectionStatus DetectSoftware(const DetectionConfig& config,
                               const std::vector<std::wstring>& ignoredIds,
                               bool includeIgnored, bool resolveLatest,
                               std::vector<SoftwareRow>& rows, DetectionStats& stats,
                               const LogFn& log) {
    rows.clear();
    stats = DetectionStats();
    stats.ignoredCount = (int)ignoredIds.size();

    std::vector<std::wstring> coveredDirs;   // install dirs already represented by catalogue rows
    std::vector<SoftwareRow> catalogueRows;

    // Directories that belong to a configured software entry are reserved from
    // discovery even when the entry is ignored or currently undetected; otherwise
    // an ignored software would come back as an automatically discovered row.
    std::set<std::wstring> reservedDirs;
    for (const auto& entry : config.software) {
        for (const auto& configuredPath : entry.exePaths) {
            std::wstring path = ExpandEnvVars(configuredPath);
            if (FileExists(path)) reservedDirs.insert(LowerKey(ParentDir(path)));
        }
        if (!entry.portableDir.empty()) {
            std::wstring dir = ExpandEnvVars(entry.portableDir);
            if (DirExists(dir)) reservedDirs.insert(LowerKey(dir));
        }
    }

    for (size_t ci = 0; ci < config.software.size(); ++ci) {
        const SoftwareConfigEntry& entry = config.software[ci];
        bool ignored = IsSoftwareIdIgnored(ignoredIds, entry.id);
        if (ignored && !includeIgnored) continue;
        if (log) log(L"[检测] " + (entry.name.empty() ? entry.id : entry.name) + L" ...");

        if (entry.exePaths.empty()) {
            SoftwareRow failedRow = MakeFailedRow(entry, (int)ci, L"未配置检测路径");
            if (log) log(L"[检测失败] " + failedRow.name + L": " + failedRow.error);
            catalogueRows.push_back(failedRow);
            continue;
        }
        std::vector<std::wstring> existing;
        std::set<std::wstring> seenPaths;
        std::set<std::wstring> seenDirs;
        for (const auto& configuredPath : entry.exePaths) {
            std::wstring path = ExpandEnvVars(configuredPath);
            if (!FileExists(path)) continue;
            if (!seenPaths.insert(LowerKey(path)).second) continue;
            // New and legacy layouts can coexist in one directory after an in-place
            // upgrade (e.g. OpenCode 2.6+ opencode-desktop.exe next to leftovers of
            // OpenCode.exe); keep only the first configured executable per directory.
            if (!seenDirs.insert(LowerKey(ParentDir(path))).second) continue;
            // A leftover partial copy (exe + app.asar without the Chromium runtime)
            // cannot start; listing it would show a second, unupgradable row for the
            // same application.  Mark the directory as handled so discovery does not
            // re-add it either.
            if (LooksLikeIncompleteElectronInstall(ParentDir(path))) {
                coveredDirs.push_back(LowerKey(ParentDir(path)));
                if (log) log(L"[检测] 跳过不完整的安装（缺少 Chromium 运行时文件）: " + ParentDir(path));
                continue;
            }
            existing.push_back(path);
        }
        if (existing.empty()) {
            if (log) log(L"[检测] 未安装（所有检测路径都不存在）");
            continue;
        }
        std::vector<std::wstring> usedSuffixes;
        for (size_t pi = 0; pi < existing.size(); ++pi) {
            const std::wstring& exePath = existing[pi];
            std::wstring installDir = ParentDir(exePath);
            std::wstring displayName = entry.name.empty() ? BaseNameNoExt(exePath) : entry.name;
            if (existing.size() > 1) {
                std::wstring suffix = PathCategorySuffix(exePath);
                if (suffix.empty() || std::count(usedSuffixes.begin(), usedSuffixes.end(), suffix) > 0)
                    suffix = L"（路径" + std::to_wstring(pi + 1) + L"）";
                usedSuffixes.push_back(suffix);
                displayName += suffix;
            }

            if (entry.requireElectron && !LooksLikeElectronPayload(installDir)) {
                SoftwareRow failed;
                failed.id = entry.id;
                failed.configIndex = (int)ci;
                failed.name = displayName;
                failed.exePath = exePath;
                failed.installDir = installDir;
                failed.key = entry.id + L"#" + LowerKey(exePath);
                failed.detectionFailed = true;
                failed.error = L"未检测到 Electron 特征（resources\\app.asar 等），请检查检测路径或关闭 requireElectron";
                failed.canUpgrade = false;
                failed.button = UpgradeButton::DetectFailed;
                if (log) log(L"[检测失败] " + failed.name + L": " + failed.error);
                catalogueRows.push_back(failed);
                continue;
            }

            SoftwareRow row;
            row.id = entry.id;
            row.configIndex = (int)ci;
            row.name = displayName;
            row.exePath = exePath;
            row.installDir = installDir;
            row.portableDir = entry.portableDir.empty() ? installDir : ExpandEnvVars(entry.portableDir);
            row.key = entry.id + L"#" + LowerKey(exePath);
            row.ignored = ignored;
            row.canUpgrade = HasUpgradeSource(entry);
            row.version.current = DetectCurrentVersion(installDir, exePath);
            row.version.currentStatus = row.version.current.empty() ? VersionStatus::Unknown : VersionStatus::Known;
            coveredDirs.push_back(LowerKey(installDir));
            catalogueRows.push_back(row);
        }
    }

    // --- discovery: scan roots for Electron apps not listed in the catalogue -----
    std::vector<SoftwareRow> discoveredRows;
    if (config.discover) {
        // Applications that are already known by executable name keep their
        // catalogue entry (and therefore their upgrade source) even when they
        // were installed outside the registered folders.
        std::map<std::wstring, size_t> byExeName;
        for (size_t i = 0; i < config.software.size(); i++) {
            const SoftwareConfigEntry& entry = config.software[i];
            if (!HasUpgradeSource(entry)) continue;
            for (const auto& configuredPath : entry.exePaths) {
                std::wstring name = LowerKey(FileNameOf(ExpandEnvVars(configuredPath)));
                if (!name.empty()) byExeName.emplace(name, i);
            }
        }
        struct RootSpec { std::wstring path; uint32_t depth; };
        std::vector<RootSpec> roots;
        std::set<std::wstring> seenRoots;
        auto addRoot = [&](const std::wstring& configuredRoot, uint32_t depth) {
            std::wstring root = ExpandEnvVars(configuredRoot);
            if (root.empty() || !seenRoots.insert(LowerKey(root)).second) return;
            roots.push_back(RootSpec{ root, depth });
        };
        for (const auto& configuredRoot : config.defaultRoots) addRoot(configuredRoot, 1);
        const uint32_t customDepth = config.recursiveCustomRoots ? kMaxDiscoveryDepth : 1;
        for (const auto& configuredRoot : config.customRoots) addRoot(configuredRoot, customDepth);

        std::set<std::wstring> seenDirs(reservedDirs.begin(), reservedDirs.end());
        seenDirs.insert(coveredDirs.begin(), coveredDirs.end());
        uint64_t scannedDirs = 0;

        auto addDiscoveredRow = [&](const std::wstring& dir, const std::wstring& dirName,
                                    const std::wstring& key) {
            std::wstring exe = FindAppExecutable(dir);
            if (exe.empty()) return;
            const SoftwareConfigEntry* mapped = nullptr;
            size_t mappedIndex = 0;
            auto it = byExeName.find(LowerKey(FileNameOf(exe)));
            if (it != byExeName.end()) {
                mapped = &config.software[it->second];
                mappedIndex = it->second;
            }
            SoftwareRow row;
            row.id = mapped ? mapped->id : L"auto:" + SanitizeNameForFile(dirName);
            bool autoIgnored = IsSoftwareIdIgnored(ignoredIds, row.id);
            if (autoIgnored && !includeIgnored) return;   // ignored software stays hidden
            row.configIndex = mapped ? (int)mappedIndex : -1;
            row.name = mapped ? mapped->name + L"（扫描发现）" : BaseNameNoExt(exe);
            row.exePath = exe;
            row.installDir = dir;
            row.portableDir = dir;
            row.key = row.id + L"#" + key;
            row.ignored = autoIgnored;
            row.canUpgrade = mapped ? HasUpgradeSource(*mapped) : false;
            row.version.current = DetectCurrentVersion(dir, exe);
            row.version.currentStatus = row.version.current.empty() ? VersionStatus::Unknown : VersionStatus::Known;
            discoveredRows.push_back(row);
        };

        // Roots are walked at most `depth` levels deep. An Electron application
        // directory ends the walk: its own tree never holds another app.
        std::function<void(const std::wstring&, uint32_t)> scanDir =
            [&](const std::wstring& dir, uint32_t depth) {
            if (!depth || scannedDirs >= kMaxDiscoveryDirs) return;
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(FixLongPath(JoinPath(dir, L"*")).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            std::vector<std::wstring> pending;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (fd.cFileName[0] == L'.' || fd.cFileName[0] == L'$') continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // junctions/symlinks
                std::wstring child = JoinPath(dir, fd.cFileName);
                std::wstring key = LowerKey(child);
                if (!seenDirs.insert(key).second) continue;
                ++scannedDirs;
                if (LooksLikeElectronPayload(child)) {
                    if (LooksLikeIncompleteElectronInstall(child)) {
                        if (log) log(L"[检测] 跳过不完整的安装（缺少 Chromium 运行时文件）: " + child);
                        continue;
                    }
                    addDiscoveredRow(child, fd.cFileName, key);
                    continue;
                }
                if (depth > 1) pending.push_back(child);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            for (const std::wstring& child : pending) scanDir(child, depth - 1);
        };
        for (const RootSpec& root : roots) {
            if (!DirExists(root.path)) continue;
            scanDir(root.path, root.depth);
        }
        std::sort(discoveredRows.begin(), discoveredRows.end(),
                  [](const SoftwareRow& a, const SoftwareRow& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
        if (log && !discoveredRows.empty()) {
            size_t recognized = 0;
            for (const SoftwareRow& row : discoveredRows)
                if (row.id.compare(0, 5, L"auto:") != 0) ++recognized;
            log(L"[检测] 扫描发现 " + std::to_wstring(discoveredRows.size()) + L" 个未列入检测路径的 Electron 软件" +
                (recognized ? L"（其中 " + std::to_wstring(recognized) + L" 个匹配内置目录，已关联升级源）" : L""));
        }
    }

    rows = catalogueRows;
    rows.insert(rows.end(), discoveredRows.begin(), discoveredRows.end());

    // --- latest versions (network, parallel, failures are isolated) ----------
    if (resolveLatest) {
        std::map<std::wstring, const SoftwareConfigEntry*> entriesById;
        for (const auto& entry : config.software) entriesById[LowerKey(entry.id)] = &entry;

        std::map<std::wstring, VersionFeedResult> feeds;
        std::vector<std::wstring> wanted;
        std::set<std::wstring> wantedSet;
        for (const auto& row : rows) {
            if (row.detectionFailed || row.ignored || !row.canUpgrade) continue;
            std::wstring key = LowerKey(row.id);
            if (!entriesById.count(key)) continue;
            if (wantedSet.insert(key).second) wanted.push_back(key);
        }
        if (!wanted.empty()) {
            std::mutex logMutex;
            LogFn safeLog = [&](const std::wstring& s) {
                std::lock_guard<std::mutex> lock(logMutex);
                if (log) log(s);
            };
            std::mutex resultMutex;
            std::atomic<size_t> next{ 0 };
            // Retries are budgeted per detection pass: the first two transient
            // failures get a second attempt, after that the network is treated
            // as down so an offline machine does not wait twice for every feed.
            std::atomic<int> transientRetries{ 0 };
            size_t workers = std::min<size_t>(wanted.size(), 4);
            std::vector<std::thread> threads;
            for (size_t t = 0; t < workers; ++t) {
                threads.emplace_back([&]() {
                    for (;;) {
                        size_t i = next.fetch_add(1);
                        if (i >= wanted.size()) break;
                        VersionFeedResult feed;
                        auto it = entriesById.find(wanted[i]);
                        if (it == entriesById.end()) continue;
                        ResolveLatestVersion(*it->second, feed, safeLog);
                        // One timeout or connection reset must not turn a row into
                        // "未知" (and wrongly offer an upgrade) when the feed is
                        // otherwise reachable.
                        if (!feed.ok && feed.transient && transientRetries.fetch_add(1) < 2) {
                            safeLog(L"[版本] " + it->second->name + L": 临时故障，正在重试...");
                            Sleep(kFeedRetryDelayMs);
                            ResolveLatestVersion(*it->second, feed, safeLog);
                        }
                        std::lock_guard<std::mutex> lock(resultMutex);
                        feeds[wanted[i]] = feed;
                    }
                });
            }
            for (auto& th : threads) th.join();
        }

        for (auto& row : rows) {
            if (row.detectionFailed || row.ignored || !row.canUpgrade) continue;
            auto it = feeds.find(LowerKey(row.id));
            if (it == feeds.end()) continue;
            const VersionFeedResult& feed = it->second;
            row.downloadUrl = feed.downloadUrl;
            if (feed.ok && !feed.latest.empty()) {
                row.version.latest = feed.latest;
                row.version.latestStatus = VersionStatus::Known;
                row.version.latestSource = feed.source;
            } else {
                row.version.latestStatus = VersionStatus::Unknown;
                row.version.latestSource = feed.error.empty() ? L"未知" : feed.error;
            }
        }
    } else {
        for (auto& row : rows) {
            if (row.ignored) continue;
            row.version.latestStatus = VersionStatus::Unknown;
            row.version.latestSource = L"离线模式，未查询最新版本";
        }
    }

    // --- stats / status ------------------------------------------------------
    for (const auto& row : rows) {
        if (row.detectionFailed) ++stats.failedCount;
        else if (!row.ignored) ++stats.successCount;
    }
    DetectionStatus status;
    if (rows.empty() && stats.failedCount == 0) status = DetectionStatus::Empty;
    else if (stats.failedCount > 0 && stats.successCount > 0) status = DetectionStatus::PartialFailure;
    else if (stats.failedCount > 0) status = DetectionStatus::TotalFailure;
    else if (stats.successCount == 0) status = DetectionStatus::Empty;
    else status = DetectionStatus::Ready;
    return status;
}
