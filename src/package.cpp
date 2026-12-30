#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "package.h"
#include "util.h"
#include "resource.h"
#include "inno.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <algorithm>
#include <cwchar>

// ---------------------------------------------------------------------------
// detection / extraction
// ---------------------------------------------------------------------------

static bool LooksLikeInstalledElectronApp(const std::wstring& exePath) {
    std::wstring dir = ParentDir(exePath);
    return FileExists(JoinPath(dir, L"resources\\app.asar")) ||
           DirExists(JoinPath(dir, L"resources\\app")) ||
           FileExists(JoinPath(dir, L"LICENSE.electron.txt"));
}

static bool LooksElectronInno(const std::vector<InnoEngine::File>& files) {
    bool runtime = false, resources = false;
    for (const auto& file : files) {
        if (file.relPath.empty()) continue;
        std::wstring p = file.relPath;
        for (auto& c : p) c = (wchar_t)towlower(c);
        if (p == L"resources\\app.asar" || p == L"resources\\electron.asar" ||
            p == L"license.electron.txt" || p.find(L"resources\\app.asar.unpacked\\") == 0)
            return true;
        if (p == L"resources\\app\\package.json" || p.find(L"resources\\app\\") == 0) resources = true;
        if (p == L"ffmpeg.dll" || p == L"resources.pak" || p == L"icudtl.dat" ||
            p == L"v8_context_snapshot.bin") runtime = true;
        if (runtime && resources) return true;
    }
    return false;
}

bool InspectExtracted(const std::wstring& dir, PackageInfo& info) {
    info.isElectron = FileExists(JoinPath(dir, L"resources\\app.asar")) ||
                      DirExists(JoinPath(dir, L"resources\\app")) ||
                      FileExists(JoinPath(dir, L"LICENSE.electron.txt")) ||
                      FileExists(JoinPath(dir, L"resources\\electron.asar"));
    if (!info.isElectron) return false;

    // Electron runtime version ("version" text file at app root)
    std::wstring verFile = JoinPath(dir, L"version");
    if (FileExists(verFile)) {
        HANDLE h = CreateFileW(FixLongPath(verFile).c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            char buf[64] = {};
            DWORD read = 0;
            ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
            CloseHandle(h);
            std::string s(buf, read);
            while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
            info.electronVersion = U82W(s);
        }
    }

    // Application version/name from resources/app.asar or resources/app/package.json
    std::wstring asar = JoinPath(dir, L"resources\\app.asar");
    std::wstring plain = JoinPath(dir, L"resources\\app\\package.json");
    std::string pkgJson;
    if (FileExists(plain)) {
        HANDLE h = CreateFileW(FixLongPath(plain).c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD size = GetFileSize(h, nullptr);
            if (size != INVALID_FILE_SIZE && size < 8 * 1024 * 1024) {
                pkgJson.resize(size);
                DWORD read = 0;
                ReadFile(h, &pkgJson[0], size, &read, nullptr);
                pkgJson.resize(read);
            }
            CloseHandle(h);
        }
    } else if (FileExists(asar)) {
        HANDLE h = CreateFileW(FixLongPath(asar).c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            unsigned char hdr[16] = {};
            DWORD read = 0;
            if (ReadFile(h, hdr, 16, &read, nullptr) && read == 16) {
                uint32_t jsonSize = (uint32_t)hdr[12] | ((uint32_t)hdr[13] << 8) |
                                    ((uint32_t)hdr[14] << 16) | ((uint32_t)hdr[15] << 24);
                if (jsonSize > 0 && jsonSize < 64u * 1024 * 1024) {
                    std::string header(jsonSize, '\0');
                    if (ReadFile(h, &header[0], jsonSize, &read, nullptr) && read == jsonSize) {
                        std::string key = "\"package.json\"";
                        size_t k = header.find(key);
                        if (k != std::string::npos) {
                            size_t objEnd = header.find('}', k);
                            std::string obj = header.substr(k, (objEnd == std::string::npos) ? 800 : objEnd - k);
                            size_t offPos = obj.find("\"offset\":\"");
                            size_t sizePos = obj.find("\"size\":");
                            uint64_t offset = 0;
                            uint64_t size = 0;
                            if (offPos != std::string::npos)
                                offset = strtoull(obj.c_str() + offPos + 10, nullptr, 10);
                            if (sizePos != std::string::npos)
                                size = strtoull(obj.c_str() + sizePos + 7, nullptr, 10);
                            uint64_t base = 16ull + jsonSize;
                            if (base % 4) base += 4 - (base % 4);
                            if (size > 0 && size < 8 * 1024 * 1024) {
                                LARGE_INTEGER pos{};
                                pos.QuadPart = (LONGLONG)(base + offset);
                                if (SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) {
                                    pkgJson.resize((size_t)size);
                                    if (ReadFile(h, &pkgJson[0], (DWORD)size, &read, nullptr))
                                        pkgJson.resize(read);
                                    else
                                        pkgJson.clear();
                                }
                            }
                        }
                    }
                }
            }
            CloseHandle(h);
        }
    }

    auto extractJsonString = [](const std::string& json, const char* key) -> std::string {
        std::string needle = std::string("\"") + key + "\"";
        size_t p = json.find(needle);
        if (p == std::string::npos) return std::string();
        p = json.find(':', p + needle.size());
        if (p == std::string::npos) return std::string();
        ++p;
        while (p < json.size() && isspace((unsigned char)json[p])) ++p;
        if (p >= json.size() || json[p] != '"') return std::string();
        size_t e = json.find('"', p + 1);
        if (e == std::string::npos) return std::string();
        return json.substr(p + 1, e - p - 1);
    };
    if (!pkgJson.empty()) {
        info.appVersion = U82W(extractJsonString(pkgJson, "version"));
        std::wstring name = U82W(extractJsonString(pkgJson, "productName"));
        if (name.empty()) name = U82W(extractJsonString(pkgJson, "name"));
        info.appName = name;
    }
    return true;
}

bool InspectInput(const std::wstring& input, SevenZipEngine* z7, PackageInfo& info,
                  const std::function<void(const std::wstring&)>& log) {
    info = PackageInfo();
    if (input.empty()) { info.error = L"Input path is empty"; return false; }
    if (DirExists(input)) {
        info.kind = L"directory";
        info.isInstalledApp = true;
        if (InspectExtracted(input, info)) {
            info.kind = L"unpacked Electron app directory";
            if (log) log(L"Electron app directory detected; app " + info.appVersion +
                         L", Electron " + info.electronVersion);
            return true;
        }
        info.error = L"No Electron markers found in the directory";
        return false;
    }
    if (!FileExists(input)) { info.error = L"File not found: " + input; return false; }

    if (LooksLikeInstalledElectronApp(input)) {
        info.isInstalledApp = true;
        info.kind = L"installed Electron app";
        std::wstring dir = ParentDir(input);
        InspectExtracted(dir, info);
        if (log) log(L"Installed Electron app detected; app " + info.appVersion +
                     L", Electron " + info.electronVersion);
        return true;
    }

    if (!z7) { info.error = L"7z engine is not ready"; return false; }
    DetectInfo di;
    if (!z7->Detect(input, di)) {
        // 7-Zip has no Inno Setup handler; recognise and parse it ourselves.
        InnoEngine inno;
        std::wstring innoError;
        if (inno.Open(input, z7, log, innoError)) {
            const InnoEngine::Info& ii = inno.GetInfo();
            info.isArchive = true;
            info.handler = L"Inno Setup";
            info.items = ii.fileCount;
            info.kind = ii.supported ? L"Inno Setup installer (extractable)" : L"Inno Setup installer (unsupported)";
            info.isElectron = LooksElectronInno(inno.Files());
            info.appName = ii.appName.empty() ? ii.appVerName : ii.appName;
            info.appVersion = ii.appVersion;
            if (log) {
                log(L"Archive: " + info.kind + L", data version " + ii.version +
                    L", items " + std::to_wstring(info.items) +
                    (info.isElectron ? L", contains Electron payload" : L""));
                if (!ii.note.empty()) log(ii.note);
            }
            return true;
        }
        info.error = L"无法作为 7z / NSIS / Inno Setup 归档打开";
        if (!di.error.empty() && !innoError.empty()) info.error += L"（" + innoError + L"）";
        return false;
    }
    info.isArchive = true;
    info.handler = di.handlerName;
    info.items = di.items;
    info.isElectron = di.looksElectron;
    if (di.handler7z) info.kind = L"7z archive (extractable)";
    else if (di.zipArchive) info.kind = L"ZIP/MSIX archive (extractable)";
    else if (di.nsisWrapper) info.kind = L"electron-builder NSIS installer";
    else info.kind = L"unknown archive";
    if (log) {
        log(L"Archive: " + info.kind + L", handler " + info.handler +
            L", items " + std::to_wstring(info.items) +
            (info.isElectron ? L", contains Electron payload" : L""));
    }
    return true;
}

static bool DirectoryIsEmpty(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(FixLongPath(JoinPath(dir, L"*")).c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return true;
    bool empty = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        empty = false;
        break;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return empty;
}

// A tar archive starts with a 512-byte header carrying "ustar" at offset 257
// and an octal header checksum at offset 148..155 (computed with spaces there).
static bool LooksLikeTarFile(const std::wstring& path) {
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    unsigned char header[512] = {};
    DWORD read = 0;
    bool ok = ReadFile(h, header, sizeof(header), &read, nullptr) && read == sizeof(header);
    CloseHandle(h);
    if (!ok) return false;
    if (memcmp(header + 257, "ustar", 5) != 0) return false;
    unsigned long stored = 0;
    bool hasDigit = false;
    for (int i = 148; i < 156; ++i) {
        unsigned char c = header[i];
        if (c == ' ' || c == '\0') {
            if (hasDigit) break;
            continue;
        }
        if (c < '0' || c > '7') return false;
        stored = stored * 8 + (unsigned long)(c - '0');
        hasDigit = true;
    }
    if (!hasDigit) return false;
    unsigned long sum = 0;
    for (int i = 0; i < 512; ++i)
        sum += (i >= 148 && i < 156) ? (unsigned long)' ' : (unsigned long)header[i];
    return sum == stored;
}

// OpenCode Desktop 2.6+ ships a Rune self-extracting installer: a PE with an
// embedded zstd-compressed tar payload followed by installer metadata. 7-Zip
// can still extract the zstd stream as a single tar file (it reports a trailing
// data error after the payload is complete), then extract that tar normally.
static bool TryExtractRuneInstaller(const std::wstring& input, const std::wstring& outDir,
                                    Cli7zaEngine* zcli,
                                    const std::function<void(const std::wstring&)>& log,
                                    const std::function<void(int)>& progress,
                                    bool& recognized, std::wstring& error) {
    recognized = false;
    Cli7zaEngine local;
    Cli7zaEngine* engine = zcli ? zcli : &local;
    if (!engine->Load(error)) {
        error = L"Rune 解包需要 7za.exe: " + error;
        return false;
    }
    const std::wstring exe = engine->ExePath();
    if (!engine->IsLoaded()) {
        error = L"Rune 解包缺少 7za.exe";
        return false;
    }

    wchar_t name[96];
    _snwprintf_s(name, _countof(name), _TRUNCATE, L"rune-%lu-%llu",
                 GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    const std::wstring tempDir = JoinPath(SessionEngineDir(), name);
    if (!MakeDirs(tempDir)) {
        error = L"Cannot create output directory: " + tempDir;
        return false;
    }
    struct TempCleanup {
        const std::wstring& dir;
        ~TempCleanup() { DeleteTreeBestEffort(dir); }
    } cleanup{tempDir};

    DWORD code = 0;
    std::wstring runError;
    std::wstring args = L"x -y -o\"" + tempDir + L"\" \"" + input + L"\"";
    if (!RunProcess(exe, args, code, runError)) {
        if (log) log(L"Rune 安装包外层解包未启动: " + runError);
        return false;
    }
    if (code != 0 && code != 1 && code != 2) {
        if (log) log(L"Rune 安装包外层解包失败，退出码 " + std::to_wstring(code));
        return false;
    }

    std::wstring tarPath;
    int files = 0;
    bool multiEntry = false;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(FixLongPath(JoinPath(tempDir, L"*")).c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                multiEntry = true;
                break;
            }
            ++files;
            tarPath = JoinPath(tempDir, fd.cFileName);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (multiEntry || files != 1) {
        if (log) log(L"外层解包未产生单一 tar 载荷，继续按普通安装包处理");
        return false;
    }
    if (!LooksLikeTarFile(tarPath)) {
        if (log) log(L"外层载荷不是 tar 归档，继续按普通安装包处理");
        return false;
    }

    recognized = true;
    if (log) log(L"识别到 Rune 安装包：内嵌 zstd 压缩的 tar 载荷");
    if (progress) progress(50);
    args = L"x -y -o\"" + outDir + L"\" \"" + tarPath + L"\"";
    code = 0;
    runError.clear();
    if (!RunProcess(exe, args, code, runError)) {
        error = runError;
        return false;
    }
    if (code != 0 && code != 1) {
        error = L"Rune 安装包 tar 载荷解包失败，退出码 " + std::to_wstring(code);
        return false;
    }
    if (DirectoryIsEmpty(outDir)) {
        error = L"Rune 安装包 tar 载荷解包结果为空";
        return false;
    }
    if (progress) progress(100);
    return true;
}

bool ExtractPackage(const std::wstring& input, const std::wstring& outDir, int engineChoice,
                    SevenZipEngine* z7, Cli7zaEngine* zcli,
                    const std::function<void(const std::wstring&)>& log,
                    const std::function<void(int)>& progress, std::wstring& error,
                    const std::wstring& installDirHint) {
    if (!FileExists(input)) { error = L"File not found: " + input; return false; }
    if (!MakeDirs(outDir)) { error = L"Cannot create output directory: " + outDir; return false; }

    auto report = [&](uint64_t done, uint64_t total) {
        if (progress && total) progress((int)((done * 100) / total));
    };

    if (InnoEngine::Sniff(input)) {
        if (!z7 || !z7->IsLoaded()) { error = L"7z.dll engine is not loaded"; return false; }
        if (engineChoice == 1 && log)
            log(L"7za.exe does not support Inno Setup; using the built-in Inno Setup engine.");
        InnoEngine inno;
        if (!inno.Open(input, z7, log, error)) {
            if (error.empty()) error = L"无法识别 Inno Setup 安装包头部";
            return false;
        }
        if (!inno.GetInfo().supported) {
            error = inno.GetInfo().note.empty() ? L"该 Inno Setup 安装包不受支持" : inno.GetInfo().note;
            return false;
        }
        if (log) log(L"Using in-process Inno Setup engine...");
        if (!inno.Extract(outDir, log, progress, error, installDirHint)) return false;
        if (progress) progress(100);
        return true;
    }

    if (engineChoice == 1 && zcli) {
        if (log) log(L"Using external 7za.exe engine (large-file mode)...");
        if (zcli->Extract(input, outDir, log, error)) {
            if (progress) progress(100);
            return true;
        }
        if (log) log(L"7za.exe failed, falling back to 7z.dll: " + error);
    }

    bool z7Attempted = false;
    if (z7 && z7->IsLoaded()) {
        if (log) log(L"Using in-process 7z.dll engine...");
        z7Attempted = true;
        if (z7->ExtractAppPayload(input, outDir, report, error)) {
            if (progress) progress(100);
            return true;
        }
    }

    // Rune self-extracting installers are not 7z/NSIS archives (OpenCode 2.6+).
    // Only try when z7.dll left the output directory untouched.
    bool runeRecognized = false;
    std::wstring runeError;
    if (DirectoryIsEmpty(outDir) &&
        TryExtractRuneInstaller(input, outDir, zcli, log, progress, runeRecognized, runeError)) {
        if (progress) progress(100);
        return true;
    }
    if (runeRecognized) {
        if (log) log(L"Rune 安装包解包失败: " + runeError);
        error = runeError;
    } else if (!z7Attempted) {
        error = L"7z.dll engine is not loaded";
    }
    return false;
}

// ---------------------------------------------------------------------------
// apply
// ---------------------------------------------------------------------------

// portable-shim-backup keeps at most this many timestamped backups; older ones
// are pruned before a new backup is created.
static const size_t kPortableBackupKeep = 3;

// ---------------------------------------------------------------------------
// versioned layouts (WorkBuddy 5.12.3 and later)
// ---------------------------------------------------------------------------
//
// Such an application keeps every release in `versions\<version>\`, guarded by
// `.versioned-layout-complete.json` (an inventory of paths + SHA-256 digests),
// and a small launcher in the install root decides which version to start.  The
// launcher only starts a version that is *activated*, i.e. that has an entry in
// `activation.record` (written by the official installer / updater):
//
//     WB-ACTIVATION-1
//     <revision>
//     healthy
//     <active version>
//     -
//     0
//
// The launcher validates the record strictly (verified against WorkBuddy 5.13.1):
// six newline-terminated lines (LF only), line index 3 is the active version,
// line index 4 must be exactly "-" (the pending candidate version; there is none
// while healthy) and line index 5 must be "0" (failed start attempts).  Writing
// the previous version into index 4 makes the launcher refuse to start with "The
// application cannot start safely. Please repair or reinstall it."  A plain file
// copy never creates that record at all, so that is the only step a file-copy
// upgrade misses.

static std::string ReadFileBytesLimited(const std::wstring& path, size_t limit) {
    std::string bytes;
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return bytes;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && (uint64_t)size.QuadPart <= limit) {
        bytes.resize((size_t)size.QuadPart);
        DWORD read = 0;
        if (!ReadFile(h, &bytes[0], (DWORD)bytes.size(), &read, nullptr)) bytes.clear();
        else bytes.resize(read);
    }
    CloseHandle(h);
    return bytes;
}

static std::wstring ReadTextFileLimited(const std::wstring& path, size_t limit) {
    return U82W(ReadFileBytesLimited(path, limit));
}

// Reads the "version" string of a JSON document (the only field needed here).
static std::wstring JsonVersionValue(const std::wstring& json) {
    const std::wstring key = L"\"version\"";
    size_t pos = json.find(key);
    if (pos == std::wstring::npos) return std::wstring();
    pos = json.find(L':', pos + key.size());
    if (pos == std::wstring::npos) return std::wstring();
    pos = json.find(L'"', pos);
    if (pos == std::wstring::npos) return std::wstring();
    size_t end = json.find(L'"', pos + 1);
    if (end == std::wstring::npos) return std::wstring();
    return json.substr(pos + 1, end - pos - 1);
}

struct ActivationRecord {
    bool valid = false;       // canonical healthy record (exact 6 LF-terminated lines)
    uint32_t revision = 0;    // parsed revision; 0 when missing or malformed
    std::wstring version;     // active version (line index 3), only when valid
};

// Revision is a decimal positive integer; reject signs, leading zeros, overflow.
static bool ParseActivationRevision(const std::string& text, uint32_t& value) {
    if (text.empty() || text.size() > 10) return false;
    if (text.size() > 1 && text[0] == '0') return false;
    uint64_t parsed = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        parsed = parsed * 10 + (uint64_t)(c - '0');
    }
    if (parsed < 1 || parsed > 0xFFFFFFFEull) return false;
    value = (uint32_t)parsed;
    return true;
}

// Version text accepted by the launcher's validator (3 or 4 numeric components).
static bool IsActivationVersionText(const std::string& text) {
    if (text.empty() || text.size() > 64) return false;
    int parts = 0;
    size_t pos = 0;
    while (true) {
        size_t dot = text.find('.', pos);
        size_t end = dot == std::string::npos ? text.size() : dot;
        if (end == pos || end - pos > 10) return false;
        for (size_t i = pos; i < end; ++i)
            if (text[i] < '0' || text[i] > '9') return false;
        ++parts;
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    return parts == 3 || parts == 4;
}

static ActivationRecord ReadActivationRecord(const std::wstring& path) {
    ActivationRecord record;
    const std::string raw = ReadFileBytesLimited(path, 4096);
    if (raw.empty()) return record;
    std::vector<std::string> lines;
    size_t start = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '\0' || c == '\r') return record;
        if (c == '\n') {
            lines.push_back(raw.substr(start, i - start));
            start = i + 1;
        }
    }
    // Anything but exactly six LF-terminated lines is not canonical.
    if (start != raw.size() || lines.size() != 6) return record;
    // Parse the revision independently so a record damaged in another field but
    // still carrying a valid counter keeps moving instead of restarting at 1.
    ParseActivationRevision(lines[1], record.revision);
    if (lines[0] != "WB-ACTIVATION-1" || record.revision == 0) return record;
    if (lines[2] != "healthy") return record;
    if (!IsActivationVersionText(lines[3])) return record;
    if (lines[4] != "-" || lines[5] != "0") return record;
    record.valid = true;
    record.version = U82W(lines[3]);
    return record;
}

// Finds the newest activated candidate under `<dir>\versions\*` (the versioned
// layout).  Returns an empty string when the directory has no such layout.
static std::wstring FindVersionedLayoutVersion(const std::wstring& dir) {
    const std::wstring versionsDir = JoinPath(dir, L"versions");
    if (!DirExists(versionsDir)) return std::wstring();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(JoinPath(versionsDir, L"*")).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    std::wstring best;
    FILETIME bestTime{};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        const std::wstring marker =
            JoinPath(JoinPath(versionsDir, fd.cFileName), L".versioned-layout-complete.json");
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExW(FixLongPath(marker).c_str(), GetFileExInfoStandard, &fa)) continue;
        if (!best.empty() && CompareFileTime(&fa.ftLastWriteTime, &bestTime) <= 0) continue;
        std::wstring version = JsonVersionValue(ReadTextFileLimited(marker, 4u << 20));
        if (version.empty()) version = fd.cFileName;
        best = version;
        bestTime = fa.ftLastWriteTime;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

// Rewrites activation.record atomically (temp file + MoveFileEx replace).  Returns
// false and fills `error` when the record cannot be written, so a non-startable
// install is reported as a failed upgrade instead of a false success.
static bool WriteActivationRecord(const std::wstring& targetDir, const std::wstring& version,
                                  const LogFn& log, std::wstring& error) {
    const std::wstring recordPath = JoinPath(targetDir, L"activation.record");
    const ActivationRecord previous = ReadActivationRecord(recordPath);
    if (previous.valid && previous.version == version) {
        if (log) log(L"版本激活记录已指向当前版本: " + version);
        return true;
    }
    // Keep the counter moving when a previous revision can be parsed; stop before
    // overflow and restart at 1 instead of wrapping around to 0.
    uint32_t revision = 1;
    if (previous.revision > 0 && previous.revision < 0xFFFFFFFEu) revision = previous.revision + 1;
    std::wstring text = L"WB-ACTIVATION-1\n";
    text += std::to_wstring(revision) + L"\n";
    text += L"healthy\n";
    text += version + L"\n";
    // Fifth line (index 4) is the pending candidate version: always "-" for a
    // healthy record.  The previous version is NOT recorded here (a second upgrade
    // writing the old version here made WorkBuddy's launcher reject the record and
    // refuse to start).
    text += L"-\n";
    text += L"0\n";
    const std::string utf8 = W2U8(text);
    const std::wstring tempPath = JoinPath(targetDir, L"activation.record.ebc-tmp");
    HANDLE h = CreateFileW(FixLongPath(tempPath).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        error = L"无法写入版本激活记录 activation.record（" + recordPath + L"）：" + DescribeWin32Error(err);
        return false;
    }
    DWORD written = 0;
    const BOOL wrote = WriteFile(h, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    const DWORD writeErr = wrote ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    if (!wrote || written != (DWORD)utf8.size()) {
        DeleteFileW(FixLongPath(tempPath).c_str());
        error = L"无法写入版本激活记录 activation.record（" + recordPath + L"）：" +
                (writeErr ? DescribeWin32Error(writeErr) : L"写入字节数不完整");
        return false;
    }
    if (!MoveFileExW(FixLongPath(tempPath).c_str(), FixLongPath(recordPath).c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(FixLongPath(tempPath).c_str());
        error = L"无法替换版本激活记录 activation.record（" + recordPath + L"）：" + DescribeWin32Error(err);
        return false;
    }
    if (log) {
        log(std::wstring(L"已写入版本激活记录 activation.record（版本 ") + version +
            L"，revision " + std::to_wstring(revision) + L"）");
    }
    return true;
}

// Records the versioned layout as activated after the files were copied.  This is
// a no-op for the ordinary (flat, electron-builder) application layout.  The
// version comes from the payload just extracted first (authoritative for this
// upgrade) and falls back to the target directory's newest candidate.
static bool ActivateVersionedLayout(const std::wstring& extractedDir, const std::wstring& targetDir,
                                    const LogFn& log, std::wstring& error) {
    std::wstring version = FindVersionedLayoutVersion(extractedDir);
    if (version.empty()) version = FindVersionedLayoutVersion(targetDir);
    if (version.empty()) return true;
    return WriteActivationRecord(targetDir, version, log, error);
}

bool ApplyExtracted(const std::wstring& extractedDir, const std::wstring& targetDir,
                    bool allowNoShim, bool backup,
                    const std::function<void(const std::wstring&)>& log,
                    const std::function<void(int)>& progress,
                    std::wstring& error, const ApplyPhaseFn& phase) {
    if (!DirExists(extractedDir)) { error = L"Extract directory not found: " + extractedDir; return false; }
    if (!DirExists(targetDir)) { error = L"Portable target not found: " + targetDir; return false; }

    bool shim = FileExists(JoinPath(targetDir, L"version.dll"));
    if (!shim && !allowNoShim) {
        error = L"Target directory has no version.dll (not a portable install). Use --force to override.";
        return false;
    }

    std::vector<std::wstring> running;
    if (IsProcessRunningFromDirectory(targetDir, &running)) {
        error = L"The application is running from the target directory. Close it first:";
        for (auto& n : running) error += L" " + n;
        return false;
    }

    const std::vector<std::wstring> preserve = { L"data", L"version.dll", L"portable.ini",
                                                 L"portable-shim-backup", L"portable-launch.exe" };

    if (backup) {
        if (phase) phase(true);
        // Prune old backups first so the folder keeps at most the recent
        // kPortableBackupKeep timestamped copies.  Names sort chronologically.
        const std::wstring backupRoot = JoinPath(targetDir, L"portable-shim-backup");
        std::vector<std::wstring> previous;
        WIN32_FIND_DATAW prune;
        HANDLE ph = FindFirstFileW(FixLongPath(JoinPath(backupRoot, L"update-*")).c_str(), &prune);
        if (ph != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(prune.cFileName, L".") == 0 || wcscmp(prune.cFileName, L"..") == 0) continue;
                if (!(prune.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                previous.push_back(prune.cFileName);
            } while (FindNextFileW(ph, &prune));
            FindClose(ph);
        }
        std::sort(previous.begin(), previous.end(),
                  [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) > 0; });
        for (size_t i = kPortableBackupKeep - 1; i < previous.size(); ++i) {
            std::wstring stale = JoinPath(backupRoot, previous[i]);
            if (log) log(L"Pruning old backup: " + stale);
            DeleteTreeBestEffort(stale);
        }

        wchar_t stamp[40];
        SYSTEMTIME st;
        GetLocalTime(&st);
        _snwprintf_s(stamp, _countof(stamp), _TRUNCATE, L"update-%04u%02u%02u-%02u%02u%02u",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::wstring backupDir = JoinPath(targetDir, std::wstring(L"portable-shim-backup\\") + stamp);
        if (!MakeDirs(backupDir)) { error = L"Cannot create backup directory: " + backupDir; return false; }
        if (log) log(L"Backing up current app files to: " + backupDir);
        uint64_t total = 0;
        std::wstring pattern = FixLongPath(JoinPath(targetDir, L"*"));
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                bool skip = false;
                for (auto& s : preserve) if (_wcsicmp(fd.cFileName, s.c_str()) == 0) skip = true;
                if (skip) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) total += DirSize(JoinPath(targetDir, fd.cFileName));
                else total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        uint64_t copied = 0;
        std::wstring copyErr;
        if (!CopyDirectoryMerge(targetDir, backupDir, preserve, total, copied, nullptr, progress, copyErr)) {
            error = L"Backup failed: " + copyErr;
            return false;
        }
    }

    uint64_t totalBytes = DirSize(extractedDir);
    uint64_t copied = 0;
    if (phase) phase(false);
    if (log) log(L"Applying to: " + targetDir);
    if (!CopyDirectoryMerge(extractedDir, targetDir, preserve, totalBytes, copied, log, progress, error))
        return false;

    // A versioned layout (WorkBuddy 5.12.3+) needs its activation record; without
    // it the launcher reports "cannot start safely" after a file-copy upgrade.  A
    // record that cannot be written fails the apply instead of reporting success.
    if (!ActivateVersionedLayout(extractedDir, targetDir, log, error)) return false;

    if (log) {
        log(L"Applied, copied " + FormatSize(copied) + L".");
        if (!shim) log(L"Warning: target has no version.dll; official updates are not disabled.");
    }
    return true;
}
