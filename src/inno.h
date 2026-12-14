#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include "util.h"

class SevenZipEngine;

// Inno Setup installer engine (data versions 4.0.0 - 6.4.x and 6.7.x). It
// recognises installers built with Inno Setup and extracts the files they would
// copy into the application directory, so the result can be applied to a
// portable directory. Decompression uses the raw codecs of the embedded 7z.dll.
class InnoEngine {
public:
    // A [Files] entry. `relPath` is the destination below the app root; it is
    // empty for entries that extraction does not write (temporary or dontcopy
    // files, uninstaller data, files installed outside the application directory).
    struct File {
        std::wstring source;
        std::wstring dest;    // DestName as stored, with Inno constants
        std::wstring relPath;
        uint64_t size = 0;
        int32_t location = -1;
        uint32_t options = 0;
        uint8_t type = 0;
    };

    // Where the bytes of one or more [Files] entries live in the setup data.
    struct Location {
        uint32_t firstSlice = 0;
        uint32_t lastSlice = 0;
        uint64_t chunkOffset = 0;     // chunk start inside the first slice
        uint64_t chunkSuboffset = 0;  // file start inside the decompressed chunk
        uint64_t originalSize = 0;
        uint64_t chunkCompressedSize = 0;
        uint8_t checksumKind = 0;     // 0 none, 1 adler32, 2 crc32, 3 md5, 4 sha1, 5 sha256
        unsigned char checksum[32] = {};
        uint64_t fileTime = 0;        // source FILETIME, 0 when unset
        bool compressed = false;      // the chunk is compressed (otherwise stored)
        bool encrypted = false;       // the chunk is encrypted
        bool callOptimized = false;   // CALL/JMP operands were rewritten before compression
        bool timestampUtc = false;
    };

    struct Info {
        std::wstring version;        // data version of the installer, e.g. "6.4.0.1"
        std::wstring appName, appVerName, appVersion, appPublisher, defaultDirName;
        std::wstring compression;    // stored / zip / bzip2 / lzma / lzma2
        bool supported = false;      // false when the installer cannot be extracted
        bool encrypted = false;
        uint32_t fileCount = 0;      // [Files] entries in the installer
        uint32_t payloadCount = 0;   // entries that extraction writes
        uint64_t payloadSize = 0;    // uncompressed size of those entries
        std::wstring note;           // why supported is false
    };

    // Cheap check for an Inno Setup loader offset table (no decompression).
    static bool Sniff(const std::wstring& path);

    // Recognises `path` as an Inno Setup installer and parses its headers.
    // Returns true for any Inno Setup installer, even when GetInfo().supported
    // is false; returns false when the file is not an Inno Setup installer.
    bool Open(const std::wstring& path, SevenZipEngine* codecs, const LogFn& log, std::wstring& error);

    const Info& GetInfo() const { return _info; }
    const std::vector<File>& Files() const { return _files; }

    // Writes the payload entries below `outDir` and verifies every file against
    // the checksum stored in the installer.  `installDirHint` (an existing
    // installation of the same application) supplies the real names of files
    // whose name is a {code:...} script constant.
    bool Extract(const std::wstring& outDir, const LogFn& log, const ProgressFn& progress,
                 std::wstring& error, const std::wstring& installDirHint = std::wstring());

    InnoEngine();
    ~InnoEngine();

private:
    InnoEngine(const InnoEngine&) = delete;
    InnoEngine& operator=(const InnoEngine&) = delete;

    // Reads the compressed block at `pos` (CRC-checked chunks + LZMA/zlib) into `out`.
    bool ReadBlock(uint64_t pos, std::vector<unsigned char>& out, uint64_t& next, std::wstring& error);

    std::wstring _path;
    HANDLE _h = INVALID_HANDLE_VALUE;
    uint64_t _fileSize = 0;
    uint64_t _dataOffset = 0;
    SevenZipEngine* _codecs = nullptr;
    Info _info;
    std::vector<File> _files;
    std::vector<Location> _locations;
    uint32_t _version = 0;
    bool _unicode = true;
    int _compression = 0;
    uint32_t _slicesPerDisk = 1;
    std::wstring _baseFilename;   // OutputBaseFilename for external setup-*.bin slices
    uint32_t _renamedCollisions = 0;
    std::wstring _summary;   // extraction statistics for the log
};
