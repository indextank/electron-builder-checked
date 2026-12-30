#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <cstdint>

struct ArchiveEntry {
    std::wstring path;
    uint64_t size = 0;
    uint32_t attrib = 0;
    bool isDir = false;
};

struct IInStream;

// Raw stream codecs provided by 7z.dll (used by the Inno Setup engine).
enum class RawCodec { Stored, LZMA1, LZMA2, Deflate, BZip2 };

// Receives decoded bytes in order; returning false stops decoding (the sink keeps its own error).
class DecodeSink {
public:
    virtual bool Write(const unsigned char* data, uint32_t size) = 0;
    virtual ~DecodeSink() {}
};

struct DetectInfo {
    bool opened = false;
    bool handler7z = false;          // opened directly by the 7z format handler
    bool zipArchive = false;         // opened by the ZIP handler (also used by MSIX packages)
    bool nsisWrapper = false;        // electron-builder NSIS installer with embedded app-*.7z
    bool looksElectron = false;      // listing contains Electron payload markers
    bool hasAppPayload = false;      // found app-64.7z / app-32.7z / app-arm64.7z
    uint32_t items = 0;
    std::wstring handlerName;
    std::wstring error;
};

// Thin wrapper around 7z.dll (behind the C++ GUI, everything stays in-process).
class SevenZipEngine {
public:
    ~SevenZipEngine() { Unload(); }  // release 7z.dll so the portable temp folder can be deleted
    bool Load(const std::wstring& dllPath, std::wstring& error);
    void Unload();
    bool IsLoaded() const { return _createObject != nullptr; }

    // Open archive with the 7z handler first, then the NSIS handler.
    bool Detect(const std::wstring& archivePath, DetectInfo& info);

    // Extract the application payload to outDir. Handles an NSIS wrapper by
    // extracting the nested app-*.7z to a temporary file first.
    bool ExtractAppPayload(const std::wstring& archivePath, const std::wstring& outDir,
                           const std::function<void(uint64_t, uint64_t)>& progress,
                           std::wstring& error);

    // Decode a compressed stream with one of 7z.dll's raw codecs.
    //   data/size      the compressed stream (in memory, or a region of `path` at `offset`)
    //   props/propsSize decoder properties (LZMA1: 5 bytes, LZMA2: 1 byte); `skip` leading
    //                  bytes of the stream hold those properties and are not decoded
    //   outLimit       0 = decode until the stream ends, else stop after that many bytes
    // `produced` receives the number of bytes written to the sink.
    bool DecodeBuffer(const unsigned char* data, uint32_t size, RawCodec codec,
                      const unsigned char* props, uint32_t propsSize, uint32_t skip,
                      uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error);
    bool DecodeFileRegion(const std::wstring& path, uint64_t offset, uint64_t size, RawCodec codec,
                          const unsigned char* props, uint32_t propsSize, uint32_t skip,
                          uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error);

private:
    HMODULE _dll = nullptr;
    void* _createObject = nullptr;
    void* _createDecoder = nullptr;
    void* _getNumberOfMethods = nullptr;
    void* _getMethodProperty = nullptr;
    int _codecIndex[5] = { -1, -1, -1, -1, -1 };

    int FindCodec(RawCodec codec);
    bool DecodeStream(IInStream* in, RawCodec codec, const unsigned char* props, uint32_t propsSize,
                      uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error);
};
