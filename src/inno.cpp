#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "inno.h"
#include "sevenzip.h"
#include "util.h"

#include <wincrypt.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <utility>
#include <map>
#include <set>

namespace {

typedef InnoEngine::File InnoFile;
typedef InnoEngine::Location Location;

const unsigned char kChunkId[4] = { 'z', 'l', 'b', 0x1A };
const unsigned char kSliceId[8] = { 'i', 'd', 's', 'k', 'a', '3', '2', 0x1A };
const uint32_t kSetupTableResource = 11111;   // RT_RCDATA id holding the loader offset table
const size_t kHeaderBlockLimit = 512u << 20;   // sanity bound for a decompressed header block
const uint32_t kMaxEntries = 5000000;

uint16_t LoadU16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t LoadU32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t LoadU64(const unsigned char* p) { return (uint64_t)LoadU32(p) | ((uint64_t)LoadU32(p + 4) << 32); }

const uint32_t* Crc32Table() {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    return table;
}

// `crc` is the result of an earlier call (0 to start); returns the standard CRC-32.
uint32_t Crc32(const unsigned char* data, size_t size, uint32_t crc = 0) {
    const uint32_t* table = Crc32Table();
    crc = ~crc;
    for (size_t i = 0; i < size; i++) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// `adler` is the result of an earlier call (1 to start).
uint32_t Adler32(const unsigned char* data, size_t size, uint32_t adler = 1) {
    uint32_t a = adler & 0xFFFF, b = adler >> 16;
    for (size_t i = 0; i < size; i++) {
        a = (a + data[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

bool ReadAt(HANDLE h, uint64_t offset, void* buf, size_t size) {
    unsigned char* p = (unsigned char*)buf;
    while (size) {
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)offset;
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
        DWORD want = (DWORD)std::min<size_t>(size, 1u << 30), got = 0;
        if (!ReadFile(h, p, want, &got, nullptr) || got != want) return false;
        p += got;
        offset += got;
        size -= got;
    }
    return true;
}

// Bounds-checked little-endian reader over a decompressed header block.
class Reader {
public:
    Reader(const unsigned char* data, size_t size) : _d(data), _n(size) {}
    bool ok() const { return _ok; }
    bool atEnd() const { return _ok && _p == _n; }

    uint8_t U8() { return _need(1) ? _d[_p++] : 0; }
    uint16_t U16() {
        if (!_need(2)) return 0;
        uint16_t v = LoadU16(_d + _p);
        _p += 2;
        return v;
    }
    uint32_t U32() {
        if (!_need(4)) return 0;
        uint32_t v = LoadU32(_d + _p);
        _p += 4;
        return v;
    }
    int32_t I32() { return (int32_t)U32(); }
    uint64_t U64() {
        if (!_need(8)) return 0;
        uint64_t v = LoadU64(_d + _p);
        _p += 8;
        return v;
    }
    void Skip(size_t n) { if (_need(n)) _p += n; }
    const unsigned char* Bytes(size_t n) {
        if (!_need(n)) return nullptr;
        const unsigned char* p = _d + _p;
        _p += n;
        return p;
    }
    // [length][bytes]. Unicode installers store UTF-16LE, ANSI installers use `codepage`.
    bool Text(std::wstring& out, bool unicode, uint32_t codepage) {
        uint32_t len = U32();
        const unsigned char* p = Bytes(len);
        if (!p) return false;
        out.clear();
        if (unicode) {
            if (len & 1) { _ok = false; return false; }
            out.resize(len / 2);
            if (len) memcpy(&out[0], p, len);
        } else if (len) {
            int w = MultiByteToWideChar((UINT)codepage, 0, (const char*)p, (int)len, nullptr, 0);
            if (w <= 0) { _ok = false; return false; }
            out.resize((size_t)w);
            MultiByteToWideChar((UINT)codepage, 0, (const char*)p, (int)len, &out[0], w);
        }
        if (out.find(L'\0') != std::wstring::npos) { _ok = false; return false; }
        return true;
    }
    void SkipText() { uint32_t len = U32(); Skip(len); }

private:
    bool _need(size_t n) {
        if (!_ok || n > _n - _p) { _ok = false; return false; }
        return true;
    }
    const unsigned char* _d;
    size_t _n, _p = 0;
    bool _ok = true;
};

// A Delphi set stored in a record: one byte per 8 elements, with 3-byte sets
// padded to 4 bytes (32-bit builds).
uint64_t ReadSet(Reader& r, unsigned elements) {
    unsigned bytes = elements ? (elements + 7) / 8 : 1;
    if (bytes == 3) bytes = 4;
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; i++) {
        uint8_t b = r.U8();
        if (i < 8) value |= (uint64_t)b << (8 * i);
    }
    return value;
}

// Running checksum of one of the kinds stored in file location entries.
class Hasher {
public:
    // Must match the checksumKind values of InnoEngine::Location.
    enum Kind { None = 0, Adler = 1, Crc = 2, Md5 = 3, Sha1 = 4, Sha256 = 5 };

    Hasher() {}
    ~Hasher() { Release(); }
    Hasher(const Hasher&) = delete;
    Hasher& operator=(const Hasher&) = delete;

    bool Begin(Kind kind) {
        Release();
        _kind = kind;
        _sum = (kind == Adler) ? 1 : 0;
        if (kind == None) return false;
        if (kind < Md5) return true;
        ALG_ID alg = kind == Md5 ? CALG_MD5 : kind == Sha1 ? CALG_SHA1 : CALG_SHA_256;
        return CryptAcquireContextW(&_prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
               CryptCreateHash(_prov, alg, 0, 0, &_hash) != FALSE;
    }
    void Add(const unsigned char* data, size_t size) {
        if (_kind == Adler) _sum = Adler32(data, size, _sum);
        else if (_kind == Crc) _sum = Crc32(data, size, _sum);
        else if (_kind >= Md5) {
            while (size) {
                DWORD n = (DWORD)std::min<size_t>(size, 1u << 28);
                CryptHashData(_hash, data, n, 0);
                data += n;
                size -= n;
            }
        }
    }
    // Writes the digest (little-endian for the 32-bit sums) and returns false on failure.
    bool End(unsigned char digest[32], uint32_t& digestSize) {
        digestSize = 0;
        if (_kind == Adler || _kind == Crc) {
            memcpy(digest, &_sum, 4);
            digestSize = 4;
            return true;
        }
        DWORD size = sizeof(_raw);
        if (!CryptGetHashParam(_hash, HP_HASHVAL, _raw, &size, 0)) return false;
        memcpy(digest, _raw, size);
        digestSize = size;
        return true;
    }

private:
    void Release() {
        if (_hash) { CryptDestroyHash(_hash); _hash = 0; }
        if (_prov) { CryptReleaseContext(_prov, 0); _prov = 0; }
    }
    Kind _kind = None;
    uint32_t _sum = 0;
    HCRYPTPROV _prov = 0;
    HCRYPTHASH _hash = 0;
    unsigned char _raw[32] = {};
};

const size_t kCallBlockSize = 0x10000;   // block size the Inno Setup compiler transforms

// Inverse of Inno Setup's TransformCallInstructions (5.2.0 and later): the
// compiler rebased the relative operands of x86 CALL/JMP instructions to the
// start of each 64 KiB block of the file. One block at a time, in file order.
void UndoCallTransform(unsigned char* p, size_t size, uint32_t blockOffset, bool flipHighByte) {
    if (size < 5) return;
    size_t limit = size - 4;
    for (size_t i = 0; i < limit;) {
        if (p[i] == 0xE8 || p[i] == 0xE9) {
            i++;
            if (p[i + 3] == 0x00 || p[i + 3] == 0xFF) {
                uint32_t addr = (blockOffset + (uint32_t)i + 4) & 0xFFFFFF;
                uint32_t rel = (uint32_t)p[i] | ((uint32_t)p[i + 1] << 8) | ((uint32_t)p[i + 2] << 16);
                rel -= addr;
                if (flipHighByte && (rel & 0x800000)) p[i + 3] = (unsigned char)~p[i + 3];
                p[i] = (unsigned char)rel;
                p[i + 1] = (unsigned char)(rel >> 8);
                p[i + 2] = (unsigned char)(rel >> 16);
            }
            i += 4;
        } else {
            i++;
        }
    }
}

// Same idea for Inno Setup 4.1.8 - 5.1.x: a byte-stream transform without block
// alignment; every E8/E9 byte is treated as an opcode.
class CallTransform4108 {
public:
    void Process(unsigned char* p, size_t n) {
        for (size_t i = 0; i < n; i++, _offset++) {
            unsigned char b = p[i];
            if (_bytesLeft == 0) {
                if (b == 0xE8 || b == 0xE9) { _addr = (uint32_t)(0 - (uint32_t)_offset); _bytesLeft = 4; }
            } else {
                _addr += b;
                b = (unsigned char)_addr;
                _addr >>= 8;
                _bytesLeft--;
            }
            p[i] = b;
        }
    }
private:
    uint64_t _offset = 5;
    uint32_t _addr = 0;
    int _bytesLeft = 0;
};

// ---------------------------------------------------------------------------
// data versions
// ---------------------------------------------------------------------------

// Packed Inno Setup data version: (major << 24) | (minor << 16) | (patch << 8) | build.
uint32_t Ver(uint32_t a, uint32_t b, uint32_t c, uint32_t d = 0) {
    return (a << 24) | (b << 16) | (c << 8) | d;
}

const uint32_t kMinVersion = Ver(4, 0, 0);     // installers of Inno Setup 4.0.0 ...
const uint32_t kMaxVersion = Ver(6, 7, 0);     // ... up to 6.7.0 (6.5/6.6 changed the records too)

struct KnownVersion {
    const char* id;    // 64-byte identifier; null for undocumented variants
    uint32_t value;
    bool unicode;
};

// Identifiers of the data versions the parser understands. Inno Setup did not
// always bump the identifier when records changed, hence the variants below.
const KnownVersion kVersions[] = {
    { "Inno Setup Setup Data (4.0.0a)", Ver(4, 0, 0), false },
    { "Inno Setup Setup Data (4.0.1)", Ver(4, 0, 1), false },
    { "Inno Setup Setup Data (4.0.3)", Ver(4, 0, 3), false },
    { "Inno Setup Setup Data (4.0.5)", Ver(4, 0, 5), false },
    { "Inno Setup Setup Data (4.0.9)", Ver(4, 0, 9), false },
    { "Inno Setup Setup Data (4.0.10)", Ver(4, 0, 10), false },
    { "Inno Setup Setup Data (4.0.11)", Ver(4, 0, 11), false },
    { "Inno Setup Setup Data (4.1.0)", Ver(4, 1, 0), false },
    { "Inno Setup Setup Data (4.1.2)", Ver(4, 1, 2), false },
    { "Inno Setup Setup Data (4.1.3)", Ver(4, 1, 3), false },
    { "Inno Setup Setup Data (4.1.4)", Ver(4, 1, 4), false },
    { "Inno Setup Setup Data (4.1.5)", Ver(4, 1, 5), false },
    { "Inno Setup Setup Data (4.1.6)", Ver(4, 1, 6), false },
    { "Inno Setup Setup Data (4.1.8)", Ver(4, 1, 8), false },
    { "Inno Setup Setup Data (4.2.0)", Ver(4, 2, 0), false },
    { "Inno Setup Setup Data (4.2.1)", Ver(4, 2, 1), false },
    { "Inno Setup Setup Data (4.2.2)", Ver(4, 2, 2), false },
    { "Inno Setup Setup Data (4.2.3)", Ver(4, 2, 3), false },
    { "Inno Setup Setup Data (4.2.4)", Ver(4, 2, 4), false },
    { "Inno Setup Setup Data (4.2.5)", Ver(4, 2, 5), false },
    { "Inno Setup Setup Data (4.2.6)", Ver(4, 2, 6), false },
    { "Inno Setup Setup Data (5.0.0)", Ver(5, 0, 0), false },
    { "Inno Setup Setup Data (5.0.1)", Ver(5, 0, 1), false },
    { "Inno Setup Setup Data (5.0.3)", Ver(5, 0, 3), false },
    { "Inno Setup Setup Data (5.0.4)", Ver(5, 0, 4), false },
    { "Inno Setup Setup Data (5.1.0)", Ver(5, 1, 0), false },
    { "Inno Setup Setup Data (5.1.2)", Ver(5, 1, 2), false },
    { "Inno Setup Setup Data (5.1.7)", Ver(5, 1, 7), false },
    { "Inno Setup Setup Data (5.1.10)", Ver(5, 1, 10), false },
    { "Inno Setup Setup Data (5.1.13)", Ver(5, 1, 13), false },
    { "Inno Setup Setup Data (5.2.0)", Ver(5, 2, 0), false },
    { "Inno Setup Setup Data (5.2.1)", Ver(5, 2, 1), false },
    { "Inno Setup Setup Data (5.2.3)", Ver(5, 2, 3), false },
    { "Inno Setup Setup Data (5.2.5)", Ver(5, 2, 5), false },
    { "Inno Setup Setup Data (5.2.5) (u)", Ver(5, 2, 5), true },
    { "Inno Setup Setup Data (5.3.0)", Ver(5, 3, 0), false },
    { "Inno Setup Setup Data (5.3.0) (u)", Ver(5, 3, 0), true },
    { "Inno Setup Setup Data (5.3.3)", Ver(5, 3, 3), false },
    { "Inno Setup Setup Data (5.3.3) (u)", Ver(5, 3, 3), true },
    { "Inno Setup Setup Data (5.3.5)", Ver(5, 3, 5), false },
    { "Inno Setup Setup Data (5.3.5) (u)", Ver(5, 3, 5), true },
    { "Inno Setup Setup Data (5.3.6)", Ver(5, 3, 6), false },
    { "Inno Setup Setup Data (5.3.6) (u)", Ver(5, 3, 6), true },
    { "Inno Setup Setup Data (5.3.7)", Ver(5, 3, 7), false },
    { "Inno Setup Setup Data (5.3.7) (u)", Ver(5, 3, 7), true },
    { "Inno Setup Setup Data (5.3.8)", Ver(5, 3, 8), false },
    { "Inno Setup Setup Data (5.3.8) (u)", Ver(5, 3, 8), true },
    { "Inno Setup Setup Data (5.3.9)", Ver(5, 3, 9), false },
    { "Inno Setup Setup Data (5.3.9) (u)", Ver(5, 3, 9), true },
    { "Inno Setup Setup Data (5.3.10)", Ver(5, 3, 10), false },
    { "Inno Setup Setup Data (5.3.10) (u)", Ver(5, 3, 10), true },
    { nullptr, Ver(5, 3, 10, 1), false },
    { nullptr, Ver(5, 3, 10, 1), true },
    { "Inno Setup Setup Data (5.4.2)", Ver(5, 4, 2), false },
    { "Inno Setup Setup Data (5.4.2) (u)", Ver(5, 4, 2), true },
    { nullptr, Ver(5, 4, 2, 1), false },
    { nullptr, Ver(5, 4, 2, 1), true },
    { "Inno Setup Setup Data (5.5.0)", Ver(5, 5, 0), false },
    { "Inno Setup Setup Data (5.5.0) (u)", Ver(5, 5, 0), true },
    { nullptr, Ver(5, 5, 0, 1), false },
    { nullptr, Ver(5, 5, 0, 1), true },
    { "Inno Setup Setup Data (5.5.6)", Ver(5, 5, 6), false },
    { "Inno Setup Setup Data (5.5.6) (u)", Ver(5, 5, 6), true },
    { "Inno Setup Setup Data (5.5.7)", Ver(5, 5, 7), false },
    { "Inno Setup Setup Data (5.5.7) (u)", Ver(5, 5, 7), true },
    { "Inno Setup Setup Data (5.5.7) (U)", Ver(5, 5, 7), true },
    { "Inno Setup Setup Data (5.5.8) (u)", Ver(5, 5, 7), true },  // unofficial: same records as 5.5.7
    { nullptr, Ver(5, 5, 7, 1), false },
    { nullptr, Ver(5, 5, 7, 1), true },
    { "Inno Setup Setup Data (5.6.0)", Ver(5, 6, 0), false },
    { "Inno Setup Setup Data (5.6.0) (u)", Ver(5, 6, 0), true },
    { "Inno Setup Setup Data (5.6.2)", Ver(5, 6, 2), false },
    { "Inno Setup Setup Data (5.6.2) (u)", Ver(5, 6, 2), true },
    { "Inno Setup Setup Data (6.0.0) (u)", Ver(6, 0, 0), true },
    { "Inno Setup Setup Data (6.1.0) (u)", Ver(6, 1, 0), true },
    { "Inno Setup Setup Data (6.3.0)", Ver(6, 3, 0), true },
    { "Inno Setup Setup Data (6.4.0)", Ver(6, 4, 0), true },
    { "Inno Setup Setup Data (6.4.0.1)", Ver(6, 4, 0, 1), true },
    { "Inno Setup Setup Data (6.4.2)", Ver(6, 4, 2), true },
    { "Inno Setup Setup Data (6.4.3)", Ver(6, 4, 3), true },
    { "Inno Setup Setup Data (6.7.0)", Ver(6, 7, 0), true },
};

// Versions whose identifier was reused by later releases with different records.
bool IsAmbiguous(uint32_t v) {
    return v == Ver(4, 2, 3) || v == Ver(5, 3, 10) || v == Ver(5, 3, 10, 1) || v == Ver(5, 4, 2) ||
           v == Ver(5, 4, 2, 1) || v == Ver(5, 5, 0) || v == Ver(5, 5, 0, 1) || v == Ver(5, 5, 7) ||
           v == Ver(5, 5, 7, 1);
}

const KnownVersion* FindKnown(const unsigned char* id) {
    for (const KnownVersion& k : kVersions)
        if (k.id && memcmp(k.id, id, strlen(k.id)) == 0 && id[strlen(k.id)] == 0) return &k;
    return nullptr;
}

const KnownVersion* NextKnown(uint32_t value, bool unicode) {
    const KnownVersion* best = nullptr;
    for (const KnownVersion& k : kVersions) {
        if (k.unicode != unicode || k.value <= value) continue;
        if (!best || k.value < best->value) best = &k;
    }
    return best;
}

// Version number inside an identifier such as "Inno Setup Setup Data (6.4.0.1)".
bool ParseVersionNumber(const unsigned char* id, uint32_t& value) {
    value = 0;
    for (size_t bracket = 0; bracket < 64; bracket++) {
        if (id[bracket] != '(' || bracket + 1 >= 64 || id[bracket + 1] < '0' || id[bracket + 1] > '9') continue;
        uint32_t part[4] = { 0, 0, 0, 0 };
        int n = 0;
        size_t p = bracket + 1;
        for (;;) {
            uint32_t digits = 0;
            bool any = false;
            while (p < 64 && id[p] >= '0' && id[p] <= '9') { digits = digits * 10 + (id[p] - '0'); p++; any = true; }
            if (!any || digits > 255 || n >= 4) { n = 0; break; }
            part[n++] = digits;
            if (p < 64 && id[p] == '.') { p++; continue; }
            break;
        }
        if (n == 3 || n == 4) value = std::max(value, Ver(part[0], part[1], part[2], part[3]));
    }
    return value != 0;
}

std::wstring VersionText(uint32_t v) {
    wchar_t buf[32];
    if ((v & 0xFF) != 0)
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%u.%u.%u.%u", v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    else
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%u.%u.%u", v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF);
    return buf;
}

// ---------------------------------------------------------------------------
// loader offset table
// ---------------------------------------------------------------------------

struct OffsetTable {
    uint32_t loaderVersion = 0;    // earliest Inno Setup version using the loader magic
    uint64_t headerOffset = 0;     // setup headers (setup-0.bin data)
    uint64_t dataOffset = 0;       // file data (setup-1.bin data); 0 when stored in external slices
    bool modern = false;           // 6.5+ table version 2: 64-bit offsets, 13-byte block headers
    uint64_t firstBlockOffset = 0; // first compressed block (6.5+ only)
};

const unsigned char kLoaderMagic[12] = { 'r', 'D', 'l', 'P', 't', 'S', 0xCD, 0xE6, 0xD7, 0x7B, 0x0B, 0x2A };
struct LoaderMagic { unsigned char bytes[8]; uint32_t version; };
// Magic used before 5.1.5: "rDlPtS0n" + 0x87 'e' 'V' 'x'.
const LoaderMagic kOldLoaderMagics[] = {
    { { 'r', 'D', 'l', 'P', 't', 'S', '0', '7' }, Ver(4, 1, 6) },
    { { 'r', 'D', 'l', 'P', 't', 'S', '0', '6' }, Ver(4, 0, 10) },
    { { 'r', 'D', 'l', 'P', 't', 'S', '0', '5' }, Ver(4, 0, 3) },
    { { 'r', 'D', 'l', 'P', 't', 'S', '0', '4' }, Ver(4, 0, 0) },
};
const unsigned char kOldLoaderSuffix[4] = { 0x87, 'e', 'V', 'x' };

// Reads the 44-byte loader offset table. Only the header and data offsets are
// of interest here; the setup.e32 fields in between are skipped.
bool ParseOffsetTable(HANDLE h, uint64_t at, uint64_t fileSize, OffsetTable& table) {
    unsigned char buf[44];
    if (at > fileSize || fileSize - at < sizeof(buf) || !ReadAt(h, at, buf, sizeof(buf))) return false;
    size_t p = 12;
    if (table.loaderVersion >= Ver(5, 1, 5)) p += 4;         // table revision
    p += 4;                                                 // setup.e32 compressed size / total size
    p += 4;                                                 // setup.e32 offset
    if (table.loaderVersion < Ver(4, 1, 6)) p += 4;          // setup.e32 compressed size
    p += 4 + 4;                                             // setup.e32 uncompressed size + checksum
    if (table.loaderVersion < Ver(4, 0, 0)) p += 4;          // messages offset
    if (p + 8 > sizeof(buf)) return false;
    table.headerOffset = LoadU32(buf + p);
    p += 4;
    table.dataOffset = LoadU32(buf + p);
    p += 4;
    if (table.loaderVersion >= Ver(4, 0, 10) && p + 4 <= sizeof(buf)) {
        if (Crc32(buf, p) != LoadU32(buf + p)) return false;   // table CRC
    }
    return true;
}

// 6.5 and later replace the 32-bit table with version 2: 64-bit file offsets
// and, in setup-0.bin, the encryption header between the identifier and the
// first compressed block.
//
//   ID[12] Version(u32) TotalSize(u64) OffsetEXE(u64) UncompressedSizeEXE(u32)
//   CRCEXE(u32) Offset0(u64) Offset1(u64) ReservedPadding(u32) TableCRC(u32)
//
bool ParseOffsetTableModern(HANDLE h, uint64_t at, uint64_t fileSize, OffsetTable& table) {
    unsigned char buf[64];
    if (at > fileSize || fileSize - at < sizeof(buf) || !ReadAt(h, at, buf, sizeof(buf))) return false;
    if (LoadU32(buf + 12) < 2) return false;                 // legacy table revision numbering
    if (Crc32(buf, 60) != LoadU32(buf + 60)) return false;
    table.modern = true;
    table.loaderVersion = Ver(6, 5, 0);
    table.headerOffset = LoadU64(buf + 40);
    table.dataOffset = LoadU64(buf + 48);
    if (table.headerOffset > fileSize || fileSize - table.headerOffset < 64 + 4 + 13) return false;

    // The 64-byte identifier is followed by the CRC of the setup encryption
    // header and the header itself, whose size is not stored anywhere.  Its
    // length is recovered from the CRC, and the compressed block that follows
    // has to carry a matching block header CRC as well.
    unsigned char probe[64 + 4 + 128];
    uint64_t span = std::min<uint64_t>(fileSize - table.headerOffset, sizeof(probe));
    if (!ReadAt(h, table.headerOffset, probe, span)) return false;
    const uint32_t encryptionCrc = LoadU32(probe + 64);
    const uint64_t encryptionAt = 68;
    for (uint64_t size = 0; size <= 128 && encryptionAt + size <= span; size++) {
        if (Crc32(probe + encryptionAt, (size_t)size) != encryptionCrc) continue;
        uint64_t block = table.headerOffset + encryptionAt + size;
        unsigned char head[13];
        if (block > fileSize || fileSize - block < sizeof(head) || !ReadAt(h, block, head, sizeof(head)))
            continue;
        if (Crc32(head + 4, 9) != LoadU32(head)) continue;
        table.firstBlockOffset = block;
        return true;
    }
    return false;
}

// File offset of the RT_RCDATA resource with id 11111 (the loader offset table).
bool FindLoaderResource(HANDLE h, uint64_t fileSize, uint64_t& offset) {
    unsigned char dos[0x40];
    if (!ReadAt(h, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return false;
    uint64_t pe = LoadU32(dos + 0x3C);
    unsigned char coff[24];
    if (pe > fileSize || !ReadAt(h, pe, coff, sizeof(coff)) || LoadU32(coff) != 0x00004550) return false;
    uint16_t sections = LoadU16(coff + 6), optionalSize = LoadU16(coff + 20);
    if (!sections || sections > 96 || !optionalSize) return false;
    uint64_t optional = pe + 24;
    unsigned char magic[2], dir[8];
    if (!ReadAt(h, optional, magic, 2)) return false;
    uint64_t directories = optional + (LoadU16(magic) == 0x20B ? 112 : 96);
    if (!ReadAt(h, directories + 2 * 8, dir, 8)) return false;   // data directory 2: resources
    uint32_t rsrcRva = LoadU32(dir);
    if (!rsrcRva) return false;
    std::vector<unsigned char> table((size_t)sections * 40);
    if (!ReadAt(h, optional + optionalSize, table.data(), table.size())) return false;
    // Resource directories are addressed by RVA; translate them to file offsets.
    auto toOffset = [&](uint32_t rva, uint64_t& off) -> bool {
        for (uint16_t i = 0; i < sections; i++) {
            const unsigned char* s = table.data() + (size_t)i * 40;
            uint32_t address = LoadU32(s + 12);
            uint64_t span = std::max<uint64_t>(LoadU32(s + 8), LoadU32(s + 16));
            if (rva >= address && (uint64_t)rva - address < span) {
                off = (uint64_t)LoadU32(s + 20) + (rva - address);
                return off < fileSize;
            }
        }
        return false;
    };
    auto findId = [&](uint64_t dirOffset, uint32_t id, uint32_t& entry) -> bool {
        unsigned char head[16];
        if (!ReadAt(h, dirOffset, head, sizeof(head))) return false;
        uint32_t named = LoadU16(head + 12), numbered = LoadU16(head + 14);
        for (uint32_t i = 0; i < named + numbered; i++) {
            unsigned char e[8];
            if (!ReadAt(h, dirOffset + 16 + (uint64_t)i * 8, e, sizeof(e))) return false;
            if (i >= named && LoadU32(e) == id) { entry = LoadU32(e + 4); return true; }
        }
        return false;
    };
    auto firstEntry = [&](uint64_t dirOffset, uint32_t& entry) -> bool {
        unsigned char head[16], e[8];
        if (!ReadAt(h, dirOffset, head, sizeof(head))) return false;
        if (!(LoadU16(head + 12) + LoadU16(head + 14))) return false;
        if (!ReadAt(h, dirOffset + 16, e, sizeof(e))) return false;
        entry = LoadU32(e + 4);
        return true;
    };
    uint64_t root;
    uint32_t type = 0, name = 0, lang = 0;
    if (!toOffset(rsrcRva, root)) return false;
    if (!findId(root, 10 /* RT_RCDATA */, type) || !(type & 0x80000000)) return false;
    if (!findId(root + (type & 0x7FFFFFFF), kSetupTableResource, name) || !(name & 0x80000000)) return false;
    if (!firstEntry(root + (name & 0x7FFFFFFF), lang)) return false;   // any language
    if (lang & 0x80000000) return false;
    unsigned char data[8];
    if (!ReadAt(h, root + lang, data, sizeof(data)) || LoadU32(data + 4) < 40) return false;
    return toOffset(LoadU32(data), offset);
}

enum LoaderResult { NotInnoSetup, InnoSetup, InnoSetupUnknownLoader };

LoaderResult LoadOffsets(HANDLE h, uint64_t fileSize, OffsetTable& table) {
    // Before 5.1.5 a pointer to the offset table sits at a fixed file position.
    unsigned char pointer[12];
    if (ReadAt(h, 0x30, pointer, sizeof(pointer)) && LoadU32(pointer) == 0x6E6F6E49 /* "Inno" */ &&
        LoadU32(pointer + 4) == ~LoadU32(pointer + 8)) {
        uint64_t at = LoadU32(pointer + 4);
        unsigned char magic[12];
        if (at + sizeof(magic) <= fileSize && ReadAt(h, at, magic, sizeof(magic))) {
            for (const LoaderMagic& m : kOldLoaderMagics) {
                if (memcmp(magic, m.bytes, 8) == 0 && memcmp(magic + 8, kOldLoaderSuffix, 4) == 0) {
                    table.loaderVersion = m.version;
                    return ParseOffsetTable(h, at, fileSize, table) ? InnoSetup : NotInnoSetup;
                }
            }
        }
    }
    // 5.1.5 and later keep the table in a PE resource.
    uint64_t at = 0;
    if (!FindLoaderResource(h, fileSize, at)) return NotInnoSetup;
    unsigned char magic[12];
    if (!ReadAt(h, at, magic, sizeof(magic))) return NotInnoSetup;
    if (memcmp(magic, kLoaderMagic, sizeof(magic)) != 0) return NotInnoSetup;
    OffsetTable modern;
    if (ParseOffsetTableModern(h, at, fileSize, modern)) {
        table = modern;
        return InnoSetup;
    }
    table.loaderVersion = Ver(5, 1, 5);
    return ParseOffsetTable(h, at, fileSize, table) ? InnoSetup : InnoSetupUnknownLoader;
}

// The loader stub keeps a copy of the identifier in its data section, so the
// data version is known even when the table layout is not understood.
bool ScanSetupId(HANDLE h, uint64_t fileSize, unsigned char id[64]) {
    static const char prefix[] = "Inno Setup Setup Data (";
    size_t size = (size_t)std::min<uint64_t>(fileSize, 32u << 20);
    std::vector<unsigned char> buf(size);
    if (!ReadAt(h, 0, buf.data(), size)) return false;
    for (size_t i = 0; i + 64 <= size; i++) {
        if (memcmp(buf.data() + i, prefix, sizeof(prefix) - 1) != 0) continue;
        // The identifier is NUL-padded: printable characters up to the first NUL.
        const unsigned char* p = buf.data() + i + sizeof(prefix) - 1;
        size_t n = 0;
        while (n < 64 - (sizeof(prefix) - 1) && p[n] >= ' ' && p[n] <= '}') n++;
        if (n == 0 || p[n] != 0) continue;
        memcpy(id, buf.data() + i, 64);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// destination paths
// ---------------------------------------------------------------------------

bool IsUnsafePathChar(wchar_t c) {
    return c < 32 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'|' || c == L'?' || c == L'*';
}

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

// Windows opens these basenames as devices even with an extension. Prefixing
// them keeps extraction on a regular file and avoids writes to NUL/CON/etc.
bool IsReservedDeviceName(const std::wstring& part) {
    size_t dot = part.find(L'.');
    std::wstring stem = part.substr(0, dot);
    while (!stem.empty() && (stem.back() == L' ' || stem.back() == L'.')) stem.pop_back();
    for (wchar_t& c : stem) c = (wchar_t)towupper(c);
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
        stem == L"CLOCK$" || stem == L"CONIN$" || stem == L"CONOUT$") return true;
    if (stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0) &&
        stem[3] >= L'1' && stem[3] <= L'9') return true;
    return false;
}

// Maps a DestName such as "{app}\sub\file.dll" to a path below the app root.
// Returns false for files installed outside the application directory.
// `scripted` is set when the directory comes from a {code:} constant, which is
// treated as the app directory as well.
bool MapDestName(const std::wstring& dest, std::wstring& rel, bool& scripted) {
    rel.clear();
    scripted = false;
    std::wstring rest = dest;
    if (dest.size() >= 2 && dest[0] == L'{' && dest[1] != L'{') {
        size_t close = dest.find(L'}');
        if (close == std::wstring::npos) return false;
        std::wstring name = Lower(dest.substr(1, close - 1));
        if (name != L"app") {
            if (name.compare(0, 5, L"code:") != 0) return false;
            scripted = true;
        }
        rest = dest.substr(close + 1);
    } else if (dest.size() >= 2 && iswalpha(dest[0]) && dest[1] == L':') {
        return false;   // absolute path outside the app directory
    }

    std::vector<std::wstring> parts;
    size_t start = 0;
    for (size_t i = 0; i <= rest.size(); i++) {
        if (i == rest.size() || rest[i] == L'\\' || rest[i] == L'/') {
            if (i > start) parts.push_back(rest.substr(start, i - start));
            start = i + 1;
        }
    }
    std::vector<std::wstring> stack;
    for (const std::wstring& part : parts) {
        if (part == L".") continue;
        if (part == L"..") {
            if (stack.empty()) return false;
            stack.pop_back();
            continue;
        }
        std::wstring out;
        for (size_t i = 0; i < part.size(); i++) {
            wchar_t c = part[i];
            if ((c == L'{' || c == L'}') && i + 1 < part.size() && part[i + 1] == c) { out += c; i++; }   // "{{" / "}}"
            else if (IsUnsafePathChar(c)) out += L'$';
            else out += c;
        }
        while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
        if (!out.empty() && IsReservedDeviceName(out)) out.insert(out.begin(), L'_');
        if (!out.empty()) stack.push_back(out);
    }
    if (stack.empty()) return false;
    for (size_t i = 0; i < stack.size(); i++) {
        if (i) rel += L"\\";
        rel += stack[i];
    }
    return true;
}

// ---------------------------------------------------------------------------
// setup headers
// ---------------------------------------------------------------------------

struct ParsedSetup {
    std::wstring appName, appVerName, appVersion, appPublisher, defaultDirName, baseFilename;
    bool encryptionUsed = false;
    int compression = -1;       // 0 stored, 1 zip, 2 bzip2, 3 lzma, 4 lzma2
    uint32_t slicesPerDisk = 1;
    uint32_t codepage = 1252;   // ANSI codepage; fixed once the language entries are read
    uint32_t fileDeleteAfterInstall = 0;   // option bits of [Files] entries
    uint32_t fileDontCopy = 0;
    std::vector<InnoFile> files;
    std::vector<Location> locations;
};

const unsigned kAbsent = 0xFFFFFFFFu;

// Declares the elements of a stored set in stream order; the value handed out
// for an element is its ordinal position, or kAbsent when it does not exist.
struct SetBuilder {
    unsigned elements = 0;
    unsigned operator()(bool exists = true) { return exists ? elements++ : kAbsent; }
};

// ANSI codepage of a language id (installers before 4.2.2 do not store one).
uint32_t CodepageForLanguage(uint32_t language) {
    struct Entry { uint32_t language, codepage; };
    static const Entry table[] = {
        { 0x0401, 1256 }, { 0x0402, 1251 }, { 0x0404, 950 },  { 0x0405, 1250 }, { 0x0408, 1253 },
        { 0x040D, 1255 }, { 0x040E, 1250 }, { 0x0411, 932 },  { 0x0412, 949 }, { 0x0415, 1250 },
        { 0x0418, 1250 }, { 0x0419, 1251 }, { 0x041A, 1250 }, { 0x041B, 1250 }, { 0x041C, 1250 },
        { 0x041E, 874 },  { 0x041F, 1254 }, { 0x0420, 1256 }, { 0x0422, 1251 }, { 0x0423, 1251 },
        { 0x0424, 1250 }, { 0x0425, 1257 }, { 0x0426, 1257 }, { 0x0427, 1257 }, { 0x0429, 1256 },
        { 0x042A, 1258 }, { 0x042C, 1254 }, { 0x042F, 1251 }, { 0x043F, 1251 }, { 0x0440, 1251 },
        { 0x0443, 1254 }, { 0x0444, 1251 }, { 0x0450, 1251 }, { 0x0492, 28604 },
        { 0x0801, 1256 }, { 0x0804, 936 },  { 0x081A, 1250 }, { 0x082C, 1251 }, { 0x0843, 1251 },
        { 0x0C01, 1256 }, { 0x0C04, 950 },  { 0x0C1A, 1251 }, { 0x1001, 1256 }, { 0x1004, 936 },
        { 0x1401, 1256 }, { 0x1404, 950 },  { 0x1801, 1256 }, { 0x1C01, 1256 }, { 0x2001, 1256 },
        { 0x2401, 1256 }, { 0x2801, 1256 }, { 0x2C01, 1256 }, { 0x3001, 1256 }, { 0x3401, 1256 },
        { 0x3801, 1256 }, { 0x3C01, 1256 }, { 0x4001, 1256 },
    };
    for (const Entry& e : table)
        if (e.language == language) return e.codepage;
    return 1252;
}

// Parses both header blocks of an installer for the given data version. The
// records are read in stream order and every field is consumed, whether or not
// its value is used, so a correct parse ends exactly at the end of both blocks.
// `out.codepage` is the codepage used for strings; ANSI installers name theirs
// in the language entries, so callers repeat the parse with the returned value.
bool ParseSetup(const std::vector<unsigned char>& headerBlock,
                const std::vector<unsigned char>& locationBlock, uint32_t v, bool unicode,
                ParsedSetup& out) {
    const uint32_t codepage = out.codepage;
    // Undocumented variants that kept the 5.3.10 / 5.4.2 / 5.5.0 / 5.5.7 identifiers.
    const bool variant1 = v == Ver(5, 3, 10, 1) || v == Ver(5, 4, 2, 1) || v == Ver(5, 5, 0, 1);
    const bool variant2 = v == Ver(5, 5, 7, 1);
    auto ge = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d = 0) { return v >= Ver(a, b, c, d); };

    Reader r(headerBlock.data(), headerBlock.size());
    std::wstring unused;
    auto keep = [&](std::wstring& dst) { return r.Text(dst, unicode, codepage); };
    auto skip = [&]() { r.SkipText(); };
    auto winver = [&]() { r.Skip(20); };   // MinVersion + OnlyBelowVersion
    auto conditions = [&]() {              // Components, Tasks, Languages, Check, AfterInstall, BeforeInstall
        skip();
        skip();
        if (ge(4, 0, 1)) skip();
        skip();
        if (ge(4, 1, 0)) { skip(); skip(); }
    };

    // ---- setup header: strings, then ANSI strings ------------------------------
    if (!keep(out.appName) || !keep(out.appVerName)) return false;   // AppName, AppVerName
    skip();                                                          // AppId
    skip();                                                          // AppCopyright
    if (!keep(out.appPublisher)) return false;
    skip();                                                          // AppPublisherURL
    if (ge(5, 1, 13)) skip();                                        // AppSupportPhone
    skip(); skip();                                                  // AppSupportURL, AppUpdatesURL
    if (!keep(out.appVersion)) return false;
    if (!keep(out.defaultDirName)) return false;
    skip();                                                          // DefaultGroupName
    if (!keep(out.baseFilename)) return false;
    if (!ge(5, 2, 5)) { skip(); skip(); skip(); }                    // LicenseText, InfoBeforeText, InfoAfterText
    skip(); skip(); skip();                                          // UninstallFilesDir, UninstallDisplayName, UninstallDisplayIcon
    skip();                                                          // AppMutex
    skip(); skip(); skip();                                          // DefaultUserInfoName, Org, Serial
    if (!ge(5, 2, 5)) skip();                                        // CompiledCode
    if (ge(4, 2, 4)) { skip(); skip(); skip(); skip(); }             // AppReadmeFile, AppContact, AppComments, AppModifyPath
    if (ge(5, 3, 8)) skip();                                         // CreateUninstallRegKey
    if (ge(5, 3, 10)) skip();                                        // Uninstallable
    if (ge(5, 5, 0)) skip();                                         // CloseApplicationsFilter
    if (ge(5, 5, 6)) skip();                                         // SetupMutex
    if (ge(5, 6, 1)) { skip(); skip(); }                             // ChangesEnvironment, ChangesAssociations
    if (ge(6, 3, 0)) { skip(); skip(); }                             // ArchitecturesAllowed, ArchitecturesInstallIn64BitMode
    if (ge(6, 4, 2)) skip();                                         // CloseApplicationsFilterExcludes
    if (ge(5, 2, 5)) { skip(); skip(); skip(); }                     // LicenseText, InfoBeforeText, InfoAfterText
    if (ge(5, 2, 1) && !ge(5, 3, 10)) skip();                        // UninstallerSignature
    if (ge(5, 2, 5)) skip();                                         // CompiledCodeText

    // ---- setup header: fixed part -----------------------------------------------
    if (!r.ok()) return false;
    if (!unicode) r.Skip(32);                       // lead-byte set
    uint32_t counts[16];
    counts[0] = r.U32();                            // languages
    counts[1] = ge(4, 2, 1) ? r.U32() : 0;          // custom messages
    counts[2] = ge(4, 1, 0) ? r.U32() : 0;          // permissions
    for (size_t i = 3; i < 16; i++) counts[i] = r.U32();   // types ... uninstall run entries
    for (uint32_t n : counts)
        if (n > kMaxEntries) return false;
    winver();
    if (!ge(6, 4, 0, 1)) { r.U32(); r.U32(); }      // BackColor, BackColor2
    if (!ge(5, 5, 7)) r.U32();                      // WizardImageBackColor
    if (!ge(5, 0, 4)) r.U32();                      // WizardSmallImageBackColor
    if (ge(6, 0, 0)) { r.U8(); r.U32(); r.U32(); }  // WizardStyle, WizardSizePercentX/Y
    if (ge(5, 5, 7)) r.U8();                        // WizardImageAlphaFormat
    if (ge(6, 4, 0)) r.Skip(4);                     // PasswordTest
    else if (ge(5, 3, 9)) r.Skip(20);               // SHA-1 password check
    else if (ge(4, 2, 0)) r.Skip(16);               // MD5 password check
    else r.Skip(4);                                 // CRC32 password check
    if (ge(6, 4, 0)) r.Skip(44);                    // KDF salt + iterations + nonce
    else if (ge(4, 2, 2)) r.Skip(8);                // password salt
    r.Skip(8);                                      // ExtraDiskSpaceRequired
    out.slicesPerDisk = r.U32();
    if (!out.slicesPerDisk) out.slicesPerDisk = 1;
    r.U8();                                         // UninstallLogMode
    if (!ge(5, 0, 0)) r.U8();                       // InstallMode
    r.U8();                                         // DirExistsWarning
    if (!ge(5, 0, 0)) r.U8();                       // UninstallStyle
    r.U8();                                         // PrivilegesRequired
    if (ge(6, 0, 0)) ReadSet(r, 2);                 // PrivilegesRequiredOverridesAllowed
    r.U8();                                         // ShowLanguageDialog
    r.U8();                                         // LanguageDetectionMethod
    {
        uint32_t m = r.U8();                        // CompressMethod
        static const int map539[] = { 0, 1, 2, 3, 4 };           // 5.3.9+: stored, zip, bzip2, lzma, lzma2
        static const int map426[] = { -1, 0, 1, 2, 3 };      // 4.2.6+: stored, zip, bzip2, lzma
        static const int map425[] = { -1, 0, 2, 3 };         // 4.2.5:  stored, bzip2, lzma
        static const int map415[] = { -1, 1, 2, 3 };         // 4.1.5+: zip, bzip2, lzma
        if (ge(5, 3, 9)) out.compression = m < 5 ? map539[m] : -1;
        else if (ge(4, 2, 6)) out.compression = m < 5 ? map426[m] : -1;
        else if (ge(4, 2, 5)) out.compression = m < 4 ? map425[m] : -1;
        else if (ge(4, 1, 5)) out.compression = m < 4 ? map415[m] : -1;
    }
    if (!ge(6, 3, 0) && ge(5, 1, 0)) {              // ArchitecturesAllowed, ArchitecturesInstallIn64BitMode
        ReadSet(r, ge(5, 6, 0) ? 6 : 4);
        ReadSet(r, ge(5, 6, 0) ? 6 : 4);
    }
    if (ge(5, 2, 1) && !ge(5, 3, 10)) r.Skip(8);    // signed uninstaller: size + header checksum
    if (ge(5, 3, 3)) { r.U8(); r.U8(); }            // DisableDirPage, DisableProgramGroupPage
    if (ge(5, 5, 0)) r.Skip(8);                     // UninstallDisplaySize
    else if (ge(5, 3, 6)) r.Skip(4);
    if (variant1) r.Skip(1);

    SetBuilder a;
    a();                                            // DisableStartupPrompt
    a(!ge(5, 3, 10));                               // Uninstallable
    a();                                            // CreateAppDir
    a(!ge(5, 3, 3));                                // DisableDirPage
    a();                                            // AllowNoIcons
    a();                                            // AlwaysRestart
    a();                                            // AlwaysUsePersonalGroup
    if (!ge(6, 4, 0, 1)) { a(); a(); a(); a(); }    // WindowVisible, WindowShowCaption, WindowResizable, WindowStartMaximized
    a();                                            // EnableDirDoesntExistWarning
    a(!ge(4, 1, 2));                                // DisableAppendDir
    a();                                            // Password
    a();                                            // AllowRootDirectory
    a();                                            // DisableFinishedPage
    a(!ge(5, 6, 1));                                // ChangesAssociations
    a(!ge(5, 3, 8));                                // CreateUninstallRegKey
    a();                                            // UsePreviousAppDir
    a(!ge(6, 4, 0, 1));                             // BackColorHorizontal
    a();                                            // UsePreviousGroup
    a();                                            // UpdateUninstallLogAppName
    a();                                            // UsePreviousSetupType
    a(); a(); a(); a(); a(); a();                   // DisableReadyMemo, AlwaysShowComponentsList, FlatComponentsList, ShowComponentSizes, UsePreviousTasks, DisableReadyPage
    a(); a();                                       // AlwaysShowDirOnReadyPage, AlwaysShowGroupOnReadyPage
    unsigned bzipUsed = a(!ge(4, 1, 5));            // BzipUsed
    a();                                            // AllowUNCPath
    a(); a();                                       // UserInfoPage, UsePreviousUserInfo
    a(); a();                                       // UninstallRestartComputer, RestartIfNeededByRun
    a();                                            // ShowTasksTreeLines
    a(ge(4, 0, 0) && !ge(4, 0, 10));                // ShowLanguageDialog
    a(ge(4, 0, 1) && !ge(4, 0, 10));                // DetectLanguageUsingLocale
    a(ge(4, 0, 9));                                 // AllowCancelDuringInstall
    a(ge(4, 1, 3));                                 // WizardImageStretch
    a(ge(4, 1, 8)); a(ge(4, 1, 8));                 // AppendDefaultDirName, AppendDefaultGroupName
    unsigned encryptionUsed = a(ge(4, 2, 2));
    a(ge(5, 0, 4) && !ge(5, 6, 1));                 // ChangesEnvironment
    a(ge(5, 1, 7) && !unicode);                     // ShowUndisplayableLanguages
    a(ge(5, 1, 13));                                // SetupLogging
    a(ge(5, 2, 1));                                 // SignedUninstaller
    a(ge(5, 3, 8));                                 // UsePreviousLanguage
    a(ge(5, 3, 9));                                 // DisableWelcomePage
    if (ge(5, 5, 0)) { a(); a(); a(); }             // CloseApplications, RestartApplications, AllowNetworkDrive
    a(ge(5, 5, 7));                                 // ForceCloseApplications
    if (ge(6, 0, 0)) { a(); a(); a(); }             // AppNameHasConsts, UsePreviousPrivileges, WizardResizable
    a(ge(6, 3, 0));                                 // UninstallLogging
    uint64_t options = ReadSet(r, a.elements);
    if (!r.ok()) return false;
    out.encryptionUsed = encryptionUsed != kAbsent && ((options >> encryptionUsed) & 1);
    if (!ge(4, 1, 5)) out.compression = (bzipUsed != kAbsent && ((options >> bzipUsed) & 1)) ? 2 : 1;

    // ---- languages (they name the codepage of ANSI installers) ------------------
    for (uint32_t i = 0; i < counts[0]; i++) {
        uint32_t cp;
        skip();                                     // Name
        skip();                                     // LanguageName
        if (variant2) skip();
        skip(); skip(); skip(); skip();             // dialog, title, welcome, copyright font
        skip();                                     // messages
        if (ge(4, 0, 1)) { skip(); skip(); skip(); } // license, info before, info after
        uint32_t language = r.U32();
        if (!ge(4, 2, 2)) cp = CodepageForLanguage(language);
        else if (!unicode) { cp = r.U32(); if (!cp) cp = 1252; }
        else { if (!ge(5, 3, 0)) r.Skip(4); cp = 1200; }
        r.U32();                                    // DialogFontSize
        if (!ge(4, 1, 0)) r.U32();                  // DialogFontStandardHeight
        r.U32(); r.U32(); r.U32();                  // title, welcome, copyright font size
        if (variant2) r.U32();
        if (ge(5, 2, 3)) r.U8();                    // RightToLeft
        if (!r.ok()) return false;
        if (i == 0 || cp == 1252) out.codepage = cp;
    }

    // ---- custom messages, permissions, types, components, tasks -----------------
    for (uint32_t i = 0; i < counts[1]; i++) {
        skip(); skip();
        int32_t language = r.I32();                 // message of a language that does not exist: wrong layout
        if (language >= 0 && counts[0] && (uint32_t)language >= counts[0]) return false;
    }
    for (uint32_t i = 0; i < counts[2]; i++) skip();
    for (uint32_t i = 0; i < counts[3]; i++) {      // types
        skip(); skip();
        if (ge(4, 0, 1)) skip();
        skip();
        winver();
        ReadSet(r, 1);                              // TSetupTypeOptions
        if (ge(4, 0, 3)) r.U8();                    // Typ
        r.Skip(8);                                  // Size
    }
    for (uint32_t i = 0; i < counts[4]; i++) {      // components
        skip(); skip(); skip();
        if (ge(4, 0, 1)) skip();
        skip();
        r.Skip(8);                                  // ExtraDiskSpaceRequired
        r.U32();                                    // Level
        r.U8();                                     // Used
        winver();
        ReadSet(r, ge(4, 2, 3) ? 5 : 4);
        r.Skip(8);                                  // Size
    }
    for (uint32_t i = 0; i < counts[5]; i++) {      // tasks
        skip(); skip(); skip(); skip();
        if (ge(4, 0, 1)) skip();
        skip();
        r.U32();                                    // Level
        r.U8();                                     // Used
        winver();
        ReadSet(r, ge(4, 2, 3) ? 5 : 4);
    }

    // ---- directories, files --------------------------------------------------------
    for (uint32_t i = 0; i < counts[6]; i++) {
        skip();                                     // DirName
        conditions();
        if (ge(4, 0, 11) && !ge(4, 1, 0)) skip();   // Permissions
        r.U32();                                    // Attribs
        winver();
        if (ge(4, 1, 0)) r.U16();                   // PermissionsEntry
        ReadSet(r, ge(5, 2, 0) ? 5 : 3);
    }
    SetBuilder f;
    f(); f(); f();
    out.fileDeleteAfterInstall = 1u << f();         // DeleteAfterInstall
    f(); f(); f();                                  // RegisterServer, RegisterTypeLib, SharedFile
    f(); f();                                       // CompareTimeStamp, FontIsntTrueType
    f(); f(); f(); f();                             // SkipIfSourceDoesntExist, OverwriteReadOnly, OverwriteSameVersion, CustomDestName
    f(); f(); f();                                  // OnlyIfDestFileExists, NoRegError, UninsRestartDelete
    f(); f(); f();                                  // OnlyIfDoesntExist, IgnoreVersion, PromptIfOlder
    out.fileDontCopy = 1u << f();                   // DontCopy
    f(ge(4, 0, 5)); f(ge(4, 1, 8)); f(ge(4, 2, 1)); f(ge(4, 2, 5)); f(ge(5, 0, 3)); f(ge(5, 1, 0));
    f(ge(5, 1, 2)); f(ge(5, 1, 2));                 // 32Bit, 64Bit
    f(ge(5, 2, 0)); f(ge(5, 2, 0)); f(ge(5, 2, 0)); // ExternalSizePreset, SetNTFSCompression, UnsetNTFSCompression
    f(ge(5, 2, 5));                                 // GacInstall
    out.files.resize(counts[7]);
    for (InnoFile& file : out.files) {
        if (!r.Text(file.source, unicode, codepage) || !r.Text(file.dest, unicode, codepage)) return false;
        skip();                                     // InstallFontName
        if (ge(5, 2, 5)) skip();                    // StrongAssemblyName
        conditions();
        winver();
        file.location = r.I32();
        r.U32();                                    // Attribs
        r.U64();                                    // ExternalSize
        if (ge(4, 1, 0)) r.U16();                   // PermissionsEntry
        file.options = (uint32_t)ReadSet(r, f.elements);
        file.type = r.U8();                         // 0 user file, 1 uninstaller executable
        if (!r.ok()) return false;
    }

    // ---- icons, INI, registry, delete, run --------------------------------------
    SetBuilder ic;
    ic();                                           // NeverUninstall
    ic();                                           // CreateOnlyIfFileExists
    ic();                                           // UseAppPaths
    ic(ge(5, 0, 3) && !ge(6, 3, 0));                // FolderShortcut
    ic(ge(5, 4, 2));                                // ExcludeFromShowInNewInstall
    ic(ge(5, 5, 0));                                // PreventPinning
    ic(ge(6, 1, 0));                                // HasAppUserModelToastActivatorCLSID
    for (uint32_t i = 0; i < counts[9]; i++) {
        skip(); skip(); skip(); skip(); skip(); skip();   // IconName, Filename, Parameters, WorkingDir, IconFilename, Comment
        conditions();
        if (ge(5, 3, 5)) skip();                    // AppUserModelID
        if (ge(6, 1, 0)) r.Skip(16);                // AppUserModelToastActivatorCLSID
        winver();
        r.U32();                                    // IconIndex
        r.U32();                                    // ShowCmd
        r.U8();                                     // CloseOnExit
        r.U16();                                    // HotKey
        ReadSet(r, ic.elements);
    }
    for (uint32_t i = 0; i < counts[10]; i++) {     // INI entries
        skip(); skip(); skip(); skip();
        conditions();
        winver();
        ReadSet(r, 5);
    }
    for (uint32_t i = 0; i < counts[11]; i++) {     // registry entries
        skip(); skip(); skip();                     // Subkey, ValueName, ValueData
        conditions();
        if (ge(4, 0, 11) && !ge(4, 1, 0)) skip();   // Permissions
        winver();
        r.U32();                                    // RootKey
        if (ge(4, 1, 0)) r.U16();                   // PermissionsEntry
        r.U8();                                     // Typ
        ReadSet(r, ge(5, 1, 0) ? 12 : 10);
    }
    for (uint32_t i = 0; i < counts[12] + counts[13]; i++) {   // install + uninstall delete entries
        skip();
        conditions();
        winver();
        r.U8();                                     // DeleteType
    }
    SetBuilder rn;
    rn();                                           // ShellExec
    rn();                                           // SkipIfDoesntExist
    rn(); rn(); rn(); rn();                         // PostInstall, Unchecked, SkipIfSilent, SkipIfNotSilent
    rn();                                           // HideWizard
    rn(ge(5, 1, 0)); rn(ge(5, 1, 0));               // 32Bit, 64Bit
    rn(ge(5, 2, 0));                                // RunAsOriginalUser
    rn(ge(6, 1, 0));                                // DontLogParameters
    rn(ge(6, 3, 0));                                // LogOutput
    for (uint32_t i = 0; i < counts[14] + counts[15]; i++) {   // run + uninstall run entries
        skip(); skip(); skip(); skip(); skip();     // Name, Parameters, WorkingDir, RunOnceId, StatusMsg
        if (ge(5, 1, 13)) skip();                   // Verb
        skip();                                     // Description
        conditions();
        winver();
        r.U32();                                    // ShowCmd
        r.U8();                                     // Wait
        ReadSet(r, rn.elements);
    }

    // ---- wizard images and helper DLLs, then the end of the first block ----------
    for (int pass = 0; pass < 2; pass++) {
        uint32_t images = ge(5, 6, 0) ? r.U32() : 1;
        if (images > 1000) return false;
        for (uint32_t i = 0; i < images; i++) skip();
    }
    if (out.compression == 2 || out.compression == 1 && ge(4, 2, 6)) skip();   // decompressor DLL
    if (out.encryptionUsed && !ge(6, 4, 0)) skip();                           // decrypt DLL
    if (!r.atEnd()) return false;

    // ---- file locations (second block) -------------------------------------------
    Reader r2(locationBlock.data(), locationBlock.size());
    SetBuilder l;
    unsigned timestampUtc, callOptimized, chunkEncrypted, chunkCompressed;
    if (ge(6, 4, 3)) {
        // 6.4.3 reduced the location flags to these five and also dropped Sign.
        l();                                         // VersionInfoValid
        timestampUtc = l(true);                      // TimeStampInUTC
        callOptimized = l(true);                     // CallInstructionOptimized
        chunkEncrypted = l(true);                    // ChunkEncrypted
        chunkCompressed = l(true);                   // ChunkCompressed
    } else {
        l(); l();                                    // VersionInfoValid, VersionInfoNotValid
        l(ge(2, 0, 17) && !ge(4, 0, 1));             // BZipped
        timestampUtc = l(ge(4, 0, 10));
        l(ge(4, 1, 0));                              // IsUninstallerExe
        callOptimized = l(ge(4, 1, 8));
        l(ge(4, 2, 0));                              // Touch
        chunkEncrypted = l(ge(4, 2, 2));
        chunkCompressed = l(ge(4, 2, 5));
        l(ge(5, 1, 13));                             // SolidBreak
        l(ge(5, 5, 7) && !ge(6, 3, 0));              // Sign
        l(ge(5, 5, 7) && !ge(6, 3, 0));              // SignOnce
    }
    out.locations.resize(counts[8]);
    for (Location& loc : out.locations) {
        loc.firstSlice = r2.U32();
        loc.lastSlice = r2.U32();
        loc.chunkOffset = r2.U32();                 // StartOffset
        loc.chunkSuboffset = ge(4, 0, 1) ? r2.U64() : 0;
        if (ge(4, 0, 0)) {
            loc.originalSize = r2.U64();
            loc.chunkCompressedSize = r2.U64();
        } else {
            loc.originalSize = r2.U32();
            loc.chunkCompressedSize = r2.U32();
        }
        const unsigned char* sum = nullptr;
        if (ge(6, 4, 0)) { sum = r2.Bytes(32); loc.checksumKind = Hasher::Sha256; }
        else if (ge(5, 3, 9)) { sum = r2.Bytes(20); loc.checksumKind = Hasher::Sha1; }
        else if (ge(4, 2, 0)) { sum = r2.Bytes(16); loc.checksumKind = Hasher::Md5; }
        else { uint32_t s = r2.U32(); memcpy(loc.checksum, &s, 4); loc.checksumKind = (uint8_t)(ge(4, 0, 1) ? Hasher::Crc : Hasher::Adler); }
        if (sum) memcpy(loc.checksum, sum, ge(6, 4, 0) ? 32 : ge(5, 3, 9) ? 20 : 16);
        loc.fileTime = r2.U64();                    // SourceTimeStamp
        r2.U32(); r2.U32();                         // FileVersionMS, FileVersionLS
        uint64_t flags = ReadSet(r2, l.elements);
        if (ge(6, 3, 0) && !ge(6, 4, 3)) r2.U8();   // Sign (removed in 6.4.3)
        if (!r2.ok()) return false;
        loc.timestampUtc = timestampUtc != kAbsent && ((flags >> timestampUtc) & 1);
        loc.callOptimized = callOptimized != kAbsent && ((flags >> callOptimized) & 1);
        loc.encrypted = chunkEncrypted != kAbsent && ((flags >> chunkEncrypted) & 1);
        loc.compressed = chunkCompressed == kAbsent || ((flags >> chunkCompressed) & 1);
        // Files were never split over several slices before 4.0.0.
        if (!ge(4, 0, 0)) { loc.firstSlice = loc.firstSlice ? loc.firstSlice - 1 : 0; loc.lastSlice = loc.lastSlice ? loc.lastSlice - 1 : 0; }
    }
    return r2.atEnd();
}

// Parses the setup headers of the 6.5+ record layout, as written by Inno Setup
// 6.7.0 (identifier "Inno Setup Setup Data (6.7.0)").  The records are packed
// and every string is stored as [length][chars] in front of the fixed part:
//
//   TSetupHeader          39 String, 4 AnsiString, 94 bytes
//   TSetupLanguageEntry    4 String, 4 AnsiString, 19 bytes
//   TSetupCustomMessage    2 String, 4 bytes
//   TSetupPermissionEntry  0 String, 1 AnsiString
//   TSetupTypeEntry        4 String, 30 bytes
//   TSetupComponentEntry   5 String, 39 bytes
//   TSetupTaskEntry        6 String, 23 bytes
//   TSetupDirEntry         7 String, 27 bytes
//   TSetupISSigKeyEntry    3 String
//   TSetupFileEntry       15 String, 1 AnsiString, 80 bytes
//   TSetupIconEntry       13 String, 48 bytes
//   TSetupIniEntry        10 String, 21 bytes
//   TSetupRegistryEntry    9 String, 29 bytes
//   TSetupDeleteEntry      7 String, 21 bytes
//   TSetupRunEntry        13 String, 27 bytes
//
// The wizard images are stored as six blobs (classic, small, back and their
// dynamic-dark variants) followed by the optional decompressor/7-Zip DLLs.
bool ParseSetupModern(const std::vector<unsigned char>& headerBlock,
                      const std::vector<unsigned char>& locationBlock, bool encrypted,
                      ParsedSetup& out) {
    Reader r(headerBlock.data(), headerBlock.size());
    auto skip = [&]() { r.SkipText(); };                  // String and AnsiString share the frame
    auto keep = [&](std::wstring& dst) { return r.Text(dst, true, 1200); };

    // ---- setup header: strings, ANSI strings, fixed part ------------------------
    std::wstring sevenZipLibraryName;
    for (int i = 0; i < 39; i++) {
        std::wstring* dst = nullptr;
        switch (i) {
        case 0: dst = &out.appName; break;
        case 1: dst = &out.appVerName; break;
        case 4: dst = &out.appPublisher; break;
        case 9: dst = &out.appVersion; break;
        case 10: dst = &out.defaultDirName; break;
        case 12: dst = &out.baseFilename; break;
        case 33: dst = &sevenZipLibraryName; break;
        default: break;
        }
        if (dst) { if (!keep(*dst)) return false; }
        else skip();
    }
    for (int i = 0; i < 4; i++) skip();     // LicenseText, InfoBeforeText, InfoAfterText, CompiledCodeText
    if (!r.ok()) return false;

    uint32_t counts[17];
    for (uint32_t& n : counts) n = r.U32();
    for (uint32_t n : counts)
        if (n > kMaxEntries) return false;
    r.Skip(20);                             // MinVersion, OnlyBelowVersion (TSetupVersionData)
    r.Skip(8);                              // WizardSizePercentX, WizardSizePercentY
    r.Skip(2);                              // WizardDarkStyle, WizardImageAlphaFormat
    r.Skip(12);                             // WizardImageBackColor, WizardSmallImageBackColor, WizardBackColor
    r.Skip(12);                             // ... and their dynamic-dark variants
    r.Skip(2);                              // WizardImageOpacity, WizardBackImageOpacity
    r.Skip(1);                              // WizardLightControlStyling
    r.Skip(8);                              // ExtraDiskSpaceRequired
    out.slicesPerDisk = r.U32();
    if (!out.slicesPerDisk) out.slicesPerDisk = 1;
    r.Skip(3);                              // UninstallLogMode, DirExistsWarning, PrivilegesRequired
    r.Skip(1);                              // PrivilegesRequiredOverridesAllowed (set of 2)
    r.Skip(2);                              // ShowLanguageDialog, LanguageDetectionMethod
    {
        uint32_t m = r.U8();                // CompressMethod: stored, zip, bzip2, lzma, lzma2
        out.compression = m <= 4 ? (int)m : -1;
    }
    r.Skip(2);                              // DisableDirPage, DisableProgramGroupPage
    r.Skip(8);                              // UninstallDisplaySize
    r.Skip(8);                              // TSetupHeaderOptions (set of 57)
    if (!r.ok()) return false;
    out.codepage = 1200;
    out.encryptionUsed = encrypted;
    out.fileDeleteAfterInstall = 1u << 3;   // foDeleteAfterInstall
    out.fileDontCopy = 1u << 19;            // foDontCopy

    // ---- languages ---------------------------------------------------------------
    for (uint32_t i = 0; i < counts[0]; i++) {
        for (int s = 0; s < 4; s++) skip();     // Name, LanguageName, DialogFontName, WelcomeFontName
        for (int s = 0; s < 4; s++) skip();     // Data, LicenseText, InfoBeforeText, InfoAfterText
        r.Skip(19);                             // LanguageID, 4 font sizes, RightToLeft
    }
    // ---- custom messages, permissions, types, components, tasks, dirs, keys -------
    for (uint32_t i = 0; i < counts[1]; i++) {
        skip(); skip();
        r.Skip(4);                              // LangIndex
    }
    for (uint32_t i = 0; i < counts[2]; i++) skip();   // Permissions (AnsiString)
    for (uint32_t i = 0; i < counts[3]; i++) {         // types
        for (int s = 0; s < 4; s++) skip();
        r.Skip(30);                             // versions, options, typ, size
    }
    for (uint32_t i = 0; i < counts[4]; i++) {         // components
        for (int s = 0; s < 5; s++) skip();
        r.Skip(39);
    }
    for (uint32_t i = 0; i < counts[5]; i++) {         // tasks
        for (int s = 0; s < 6; s++) skip();
        r.Skip(23);
    }
    for (uint32_t i = 0; i < counts[6]; i++) {         // directories
        for (int s = 0; s < 7; s++) skip();
        r.Skip(27);
    }
    for (uint32_t i = 0; i < counts[7]; i++)           // [ISSigKeys] public keys
        for (int s = 0; s < 3; s++) skip();

    // ---- files -------------------------------------------------------------------
    out.files.resize(counts[8]);
    for (InnoFile& file : out.files) {
        if (!r.Text(file.source, true, 1200) || !r.Text(file.dest, true, 1200)) return false;
        for (int s = 0; s < 13; s++) skip();    // InstallFontName ... ExtractArchivePassword
        skip();                                 // Verification.ISSigAllowedKeys (AnsiString)
        r.Skip(32);                             // Verification.Hash (SHA-256)
        r.Skip(1);                              // Verification.Typ
        r.Skip(20);                             // MinVersion, OnlyBelowVersion
        file.location = r.I32();                // LocationEntry
        r.Skip(4);                              // Attribs
        r.Skip(8);                              // ExternalSize
        r.Skip(2);                              // PermissionsEntry
        file.options = (uint32_t)ReadSet(r, 57);
        file.type = r.U8();                     // 0 user file, 1 uninstaller executable
        if (!r.ok()) return false;
    }

    // ---- icons, INI, registry, delete, run --------------------------------------
    for (uint32_t i = 0; i < counts[10]; i++) {
        for (int s = 0; s < 13; s++) skip();
        r.Skip(48);                             // GUID, versions, icon index, show cmd, flags, hotkey, options
    }
    for (uint32_t i = 0; i < counts[11]; i++) {
        for (int s = 0; s < 10; s++) skip();
        r.Skip(21);
    }
    for (uint32_t i = 0; i < counts[12]; i++) {
        for (int s = 0; s < 9; s++) skip();
        r.Skip(29);
    }
    for (uint32_t i = 0; i < counts[13] + counts[14]; i++) {
        for (int s = 0; s < 7; s++) skip();
        r.Skip(21);
    }
    for (uint32_t i = 0; i < counts[15] + counts[16]; i++) {
        for (int s = 0; s < 13; s++) skip();
        r.Skip(27);
    }
    if (!r.ok()) return false;

    // ---- wizard images (six lists) and optional helper DLLs ----------------------
    for (int list = 0; list < 6; list++) {
        int32_t images = r.I32();
        if (images < 0) continue;               // same images as the classic list
        if (images > 1000) return false;
        for (int32_t i = 0; i < images; i++) {
            int32_t size = r.I32();
            if (size < 0) return false;
            r.Skip((size_t)size);
        }
    }
    if (out.compression == 1 || out.compression == 2) {   // DecompressorDLL (zip / bzip2)
        int32_t size = r.I32();
        if (size < 0) return false;
        r.Skip((size_t)size);
    }
    if (!sevenZipLibraryName.empty()) {                   // SevenZipDLL
        int32_t size = r.I32();
        if (size < 0) return false;
        r.Skip((size_t)size);
    }
    if (!r.atEnd()) return false;

    // ---- file locations (second block) -------------------------------------------
    Reader r2(locationBlock.data(), locationBlock.size());
    out.locations.resize(counts[9]);
    for (Location& loc : out.locations) {
        loc.firstSlice = r2.U32();
        loc.lastSlice = r2.U32();
        loc.chunkOffset = r2.U64();                 // StartOffset
        loc.chunkSuboffset = r2.U64();
        loc.originalSize = r2.U64();
        loc.chunkCompressedSize = r2.U64();
        const unsigned char* sum = r2.Bytes(32);    // SHA256Sum
        if (!sum) return false;
        memcpy(loc.checksum, sum, 32);
        loc.checksumKind = Hasher::Sha256;
        loc.fileTime = r2.U64();                    // TimeStamp
        r2.Skip(8);                                 // FileVersionMS, FileVersionLS
        uint64_t flags = ReadSet(r2, 5);            // VersionInfoValid ... ChunkCompressed
        loc.timestampUtc = (flags & 0x2) != 0;
        loc.callOptimized = (flags & 0x4) != 0;
        loc.encrypted = (flags & 0x8) != 0;
        loc.compressed = (flags & 0x10) != 0;
        if (!r2.ok()) return false;
    }
    return r2.atEnd();
}

// ---------------------------------------------------------------------------
// extraction
// ---------------------------------------------------------------------------

// Collects a decoded header block in memory.
class VectorSink : public DecodeSink {
public:
    explicit VectorSink(std::vector<unsigned char>& out) : _out(out) {}
    bool Write(const unsigned char* data, uint32_t size) override {
        if (size > kHeaderBlockLimit - _out.size()) return false;
        _out.insert(_out.end(), data, data + size);
        return true;
    }
private:
    std::vector<unsigned char>& _out;
};

// The bytes that hold the file chunks: a region of the installer, or external
// setup-*.bin slices when the installer spans several files.
class SetupData {
public:
    SetupData() {}
    void SetEmbedded(HANDLE h, uint64_t base, uint64_t limit) { _h = h; _fileBase = base; _fileLimit = limit; }
    void SetSlices(const std::wstring& dir, const std::wstring& base, uint32_t perDisk) {
        _external = true;
        _dir = dir;
        _baseName = base;
        _perDisk = perDisk ? perDisk : 1;
    }
    ~SetupData() {
        for (Slice& s : _slices)
            if (s.h != INVALID_HANDLE_VALUE) CloseHandle(s.h);
    }
    SetupData(const SetupData&) = delete;
    SetupData& operator=(const SetupData&) = delete;

    bool Read(uint32_t slice, uint64_t offset, void* buf, uint32_t size, std::wstring& error) {
        unsigned char* p = (unsigned char*)buf;
        if (!_external) {
            if (slice || offset > _fileLimit || size > _fileLimit - offset ||
                !ReadAt(_h, _fileBase + offset, p, size)) {
                error = L"文件数据超出安装包范围（安装包可能不完整）";
                return false;
            }
            return true;
        }
        size_t current = slice;
        uint64_t pos = offset;
        while (size) {
            if (!OpenSlice(current, error)) return false;
            Slice& s = _slices[current];
            if (pos >= s.dataSize) { current++; pos = 0; continue; }   // the chunk continues in the next slice
            uint64_t left = s.dataSize - pos;
            uint32_t n = (uint64_t)size < left ? size : (uint32_t)left;
            if (!ReadAt(s.h, 12 + pos, p, n)) { error = L"读取分卷数据失败: " + s.path; return false; }
            p += n;
            size -= n;
            pos += n;
        }
        return true;
    }

    // Copies a stream that may span slices into one file.
    bool Copy(uint32_t slice, uint64_t offset, uint64_t size, const std::wstring& dest, std::wstring& error) {
        HANDLE out = CreateFileW(FixLongPath(dest).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE) { error = L"无法创建临时文件: " + dest; return false; }
        std::vector<unsigned char> buf(1u << 20);
        uint64_t pos = offset;
        while (size) {
            uint32_t n = (uint32_t)std::min<uint64_t>(size, buf.size());
            if (!Read(slice, pos, buf.data(), n, error)) { CloseHandle(out); return false; }
            DWORD written = 0;
            if (!WriteFile(out, buf.data(), n, &written, nullptr) || written != n) {
                CloseHandle(out);
                error = L"写入临时文件失败: " + dest;
                return false;
            }
            pos += n;
            size -= n;
        }
        CloseHandle(out);
        return true;
    }

private:
    struct Slice { HANDLE h = INVALID_HANDLE_VALUE; std::wstring path; uint64_t dataSize = 0; };

    std::wstring SliceName(const std::wstring& base, size_t index) const {
        wchar_t suffix[32];
        if (_perDisk == 1)
            _snwprintf_s(suffix, _countof(suffix), _TRUNCATE, L"-%u.bin", (unsigned)(index + 1));
        else
            _snwprintf_s(suffix, _countof(suffix), _TRUNCATE, L"-%u%c.bin", (unsigned)(index / _perDisk + 1),
                         (wchar_t)(L'a' + index % _perDisk));
        return base + suffix;
    }
    bool OpenSlice(size_t index, std::wstring& error) {
        while (_slices.size() <= index) _slices.push_back(Slice());
        Slice& s = _slices[index];
        if (s.h != INVALID_HANDLE_VALUE) return true;
        s.path = JoinPath(_dir, SliceName(_baseName, index));
        HANDLE h = CreateFileW(FixLongPath(s.path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            error = L"找不到分卷数据文件: " + s.path + L"（分卷安装包需要 setup-*.bin 与安装程序放在同一目录）";
            return false;
        }
        unsigned char header[12];
        LARGE_INTEGER size{};
        GetFileSizeEx(h, &size);
        if (!ReadAt(h, 0, header, sizeof(header))) {
            CloseHandle(h);
            error = L"分卷数据文件无效: " + s.path;
            return false;
        }
        uint64_t total = LoadU32(header + 8);
        if (memcmp(header, kSliceId, 8) != 0 || total < sizeof(header) || total > (uint64_t)size.QuadPart) {
            CloseHandle(h);
            error = L"分卷数据文件无效: " + s.path;
            return false;
        }
        s.h = h;
        s.dataSize = total - 12;
        return true;
    }

    HANDLE _h = INVALID_HANDLE_VALUE;
    uint64_t _fileBase = 0, _fileLimit = 0;
    bool _external = false;
    std::wstring _dir, _baseName;
    uint32_t _perDisk = 1;
    std::vector<Slice> _slices;
};

} // namespace

InnoEngine::InnoEngine() {}
InnoEngine::~InnoEngine() {
    if (_h != INVALID_HANDLE_VALUE) CloseHandle(_h);
}

bool InnoEngine::Sniff(const std::wstring& path) {
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    OffsetTable table;
    LoaderResult result = LoadOffsets(h, (uint64_t)size.QuadPart, table);
    CloseHandle(h);
    return result != NotInnoSetup;
}

bool InnoEngine::ReadBlock(uint64_t pos, std::vector<unsigned char>& out, uint64_t& next,
                           std::wstring& error) {
    out.clear();
    next = pos;
    unsigned char header[13];
    const bool modern = _version >= Ver(6, 5, 0);
    size_t fixed = modern ? 13 : (_version >= Ver(4, 0, 9) ? 9 : 12);
    if (pos > _fileSize || fixed > _fileSize - pos || !ReadAt(_h, pos, header, fixed)) {
        error = L"Inno Setup 头部块不完整";
        return false;
    }
    uint64_t stored = 0;
    uint32_t baseSize = 0;
    bool compressed = false;
    if (modern) {
        // TCompressedBlockHeader: CRC32, Int64 stored size, compressed flag.
        stored = LoadU64(header + 4);
        compressed = header[12] != 0;
        if (Crc32(header + 4, 9) != LoadU32(header)) {
            error = L"Inno Setup 头部块校验失败";
            return false;
        }
    } else if (_version >= Ver(4, 0, 9)) {
        stored = LoadU32(header + 4);
        compressed = header[8] != 0;
        if (Crc32(header + 4, 5) != LoadU32(header)) {
            error = L"Inno Setup 头部块校验失败";
            return false;
        }
    } else {
        uint32_t compressedSize = LoadU32(header + 4);
        uint32_t uncompressedSize = LoadU32(header + 8);
        compressed = compressedSize != 0xFFFFFFFFu;
        baseSize = compressed ? compressedSize : uncompressedSize;
        if (Crc32(header + 4, 8) != LoadU32(header)) {
            error = L"Inno Setup 头部块校验失败";
            return false;
        }
        // The per-4096-byte CRCs are part of the stored block size.
        if (baseSize > 0xF0000000u) {
            error = L"Inno Setup 头部块大小异常";
            return false;
        }
        stored = (uint64_t)baseSize + ((uint64_t)baseSize + 4095) / 4096 * 4;
    }
    if (stored > (512ull << 20) || stored > _fileSize - (pos + fixed)) {
        error = L"Inno Setup 头部块大小异常";
        return false;
    }
    std::vector<unsigned char> packed;
    packed.reserve((size_t)stored);
    uint64_t at = pos + fixed;
    uint64_t left = stored;
    unsigned char chunk[4096];
    while (left) {
        unsigned char crc[4];
        if (left < 5 || !ReadAt(_h, at, crc, 4)) {
            error = L"Inno Setup 头部块数据损坏";
            return false;
        }
        at += 4;
        left -= 4;
        uint32_t n = (uint32_t)std::min<uint64_t>(4096, left);
        if (!ReadAt(_h, at, chunk, n) || Crc32(chunk, n) != LoadU32(crc)) {
            error = L"Inno Setup 头部块数据校验失败";
            return false;
        }
        packed.insert(packed.end(), chunk, chunk + n);
        at += n;
        left -= n;
    }
    next = at;

    RawCodec codec = RawCodec::Stored;
    const unsigned char* props = nullptr;
    uint32_t propsSize = 0, skip = 0;
    if (compressed) {
        if (_version >= Ver(4, 1, 6)) {
            codec = RawCodec::LZMA1;
            if (packed.size() < 5) { error = L"Inno Setup LZMA 头部不完整"; return false; }
            props = packed.data();
            propsSize = skip = 5;
        } else {
            codec = RawCodec::Deflate;   // raw deflate after the two-byte zlib header
            skip = 2;
        }
    }
    VectorSink sink(out);
    uint64_t produced = 0;
    if (!_codecs || !_codecs->DecodeBuffer(packed.data(), (uint32_t)packed.size(), codec, props, propsSize,
                                           skip, 0, &sink, produced, error)) {
        if (error.empty()) error = L"Inno Setup 头部解压失败";
        return false;
    }
    return true;
}

bool InnoEngine::Open(const std::wstring& path, SevenZipEngine* codecs, const LogFn& log,
                      std::wstring& error) {
    if (_h != INVALID_HANDLE_VALUE) { CloseHandle(_h); _h = INVALID_HANDLE_VALUE; }
    _info = Info();
    _files.clear();
    _locations.clear();
    _baseFilename.clear();
    _path = path;
    _codecs = codecs;
    error.clear();

    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = L"无法打开文件: " + path; return false; }
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    _fileSize = (uint64_t)size.QuadPart;
    OffsetTable offsets;
    LoaderResult loaded = LoadOffsets(h, _fileSize, offsets);
    if (loaded == NotInnoSetup) { CloseHandle(h); return false; }
    _h = h;
    _dataOffset = offsets.dataOffset;

    auto unsupported = [&](const std::wstring& note) {
        _info.supported = false;
        _info.note = note;
        if (log) log(L"Inno Setup installer detected: " + _info.version + L" (" + note + L")");
        return true;
    };
    if (loaded == InnoSetupUnknownLoader) {
        _info.version = L"unknown loader layout";
        return unsupported(L"无法识别安装程序加载器布局");
    }

    unsigned char id[64] = {};
    if (offsets.headerOffset > _fileSize || _fileSize - offsets.headerOffset < sizeof(id) ||
        !ReadAt(_h, offsets.headerOffset, id, sizeof(id)) ||
        memcmp(id, "Inno Setup Setup Data (", 23) != 0) {
        // The loader stub usually has another copy of the identifier.
        if (!ScanSetupId(_h, _fileSize, id)) {
            _info.version = L"unknown";
            return unsupported(L"安装包头部无效或已损坏");
        }
    }
    char idText[65] = {};
    memcpy(idText, id, 64);
    const KnownVersion* known = FindKnown(id);
    uint32_t parsed = 0;
    ParseVersionNumber(id, parsed);
    _info.version = parsed ? VersionText(parsed) : U82W(idText);
    if (!known) {
        return unsupported(L"不支持的数据版本，当前支持 Inno Setup 4.0.0 - 6.4.3 与 6.7.0");
    }
    if (known->value < kMinVersion || known->value > kMaxVersion) {
        return unsupported(L"数据版本过旧，当前支持 Inno Setup 4.0.0 - 6.4.3 与 6.7.0");
    }

    // 6.5 and later moved the first compressed block behind the setup encryption
    // header and store its size as 64-bit values in a 13-byte block header.
    const bool modern = known->value >= Ver(6, 5, 0);
    bool prologueEncrypted = false;
    if (modern) {
        unsigned char encryptionUse = 0;
        if (offsets.headerOffset > _fileSize || _fileSize - offsets.headerOffset < 69 ||
            !ReadAt(_h, offsets.headerOffset + 68, &encryptionUse, 1)) {
            return unsupported(L"安装包头部无效或已损坏");
        }
        prologueEncrypted = encryptionUse != 0;   // euNone = 0
        if (offsets.firstBlockOffset == 0) return unsupported(L"无法识别安装程序加载器布局");
    }

    // Ambiguous identifiers are tried with each possible record layout. A
    // correct layout must consume both decompressed blocks exactly.
    std::vector<uint32_t> candidates;
    candidates.push_back(known->value);
    if (IsAmbiguous(known->value)) {
        for (uint32_t v = known->value;;) {
            const KnownVersion* n = NextKnown(v, known->unicode);
            if (!n || n->value > kMaxVersion) break;
            candidates.push_back(n->value);
            v = n->value;
        }
    }
    ParsedSetup parsedSetup;
    bool parsedOk = false;
    std::wstring parseError;
    for (uint32_t candidate : candidates) {
        _version = candidate;
        _unicode = known->unicode;
        std::vector<unsigned char> first, second;
        uint64_t next = 0;
        uint64_t blockStart = modern ? offsets.firstBlockOffset : offsets.headerOffset + 64;
        if (!ReadBlock(blockStart, first, next, parseError)) continue;
        if (!ReadBlock(next, second, next, parseError)) continue;
        ParsedSetup attempt;
        bool ok = modern ? ParseSetupModern(first, second, prologueEncrypted, attempt)
                         : ParseSetup(first, second, candidate, known->unicode, attempt);
        if (!ok) continue;
        if (!known->unicode && attempt.codepage != 1252) {
            ParsedSetup recoded;
            recoded.codepage = attempt.codepage;
            if (!ParseSetup(first, second, candidate, known->unicode, recoded)) continue;
            attempt = std::move(recoded);
        }
        parsedSetup = std::move(attempt);
        parsedOk = true;
        break;
    }
    if (!parsedOk) {
        return unsupported(L"头部解析失败，安装包格式不受支持或已损坏");
    }

    _info.version = VersionText(_version);
    _info.appName = parsedSetup.appName;
    _info.appVerName = parsedSetup.appVerName;
    _info.appVersion = parsedSetup.appVersion;
    _info.appPublisher = parsedSetup.appPublisher;
    _info.defaultDirName = parsedSetup.defaultDirName;
    _info.encrypted = parsedSetup.encryptionUsed;
    _compression = parsedSetup.compression;
    _slicesPerDisk = parsedSetup.slicesPerDisk;
    _baseFilename = parsedSetup.baseFilename;
    static const wchar_t* const compressionNames[] = { L"stored", L"zip", L"bzip2", L"lzma", L"lzma2" };
    if (_compression >= 0 && _compression < 5) _info.compression = compressionNames[_compression];
    _files = std::move(parsedSetup.files);
    _locations = std::move(parsedSetup.locations);
    _info.fileCount = (uint32_t)_files.size();

    std::map<std::wstring, size_t> destinations;
    bool unsupportedEncryption = false;
    uint32_t scripted = 0, outside = 0, temporary = 0;
    for (InnoFile& file : _files) {
        bool script = false;
        std::wstring rel;
        if (file.type != 0 || file.location < 0 || (size_t)file.location >= _locations.size()) continue;
        if (file.options & (parsedSetup.fileDeleteAfterInstall | parsedSetup.fileDontCopy)) { temporary++; continue; }
        if (!MapDestName(file.dest, rel, script)) { outside++; continue; }
        file.relPath = rel;
        file.size = _locations[(size_t)file.location].originalSize;
        if (script) scripted++;
        if (_locations[(size_t)file.location].encrypted) unsupportedEncryption = true;
        // Several conditional entries may name the same file. Keep the first
        // (the identity-named variant an existing installation selects on
        // upgrade) and do not write the other variants; their bytes still
        // occupy the compressed stream and are skipped by ChunkSink::Write.
        std::wstring key = Lower(rel);
        if (destinations.find(key) != destinations.end()) { file.relPath.clear(); continue; }
        destinations[key] = destinations.size();
        _info.payloadCount++;
        _info.payloadSize += file.size;
    }
    _info.supported = !unsupportedEncryption;
    if (unsupportedEncryption) _info.note = L"安装包文件已加密，当前版本不支持解密";
    if (log) {
        log(L"Inno Setup " + _info.version + L": " + _info.appVerName +
            L", compression " + _info.compression + L", files " + std::to_wstring(_info.payloadCount) +
            L", payload " + FormatSize(_info.payloadSize));
        if (scripted) log(L"Mapped {code:...} destination directories to the application root: " + std::to_wstring(scripted));
        if (outside || temporary)
            log(L"Skipped installer-only entries: " + std::to_wstring(outside + temporary));
    }
    return true;
}

namespace {

struct ChunkKey {
    uint32_t slice = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    bool compressed = false;
    bool operator<(const ChunkKey& o) const {
        if (slice != o.slice) return slice < o.slice;
        if (offset != o.offset) return offset < o.offset;
        if (size != o.size) return size < o.size;
        return compressed < o.compressed;
    }
};

struct ExtractItem {
    size_t location = 0;
    std::vector<const InnoFile*> files;
};

// Writes the files of one decompressed chunk in stream order. Files sharing a
// location share the decoded bytes and checksum calculation.
class ChunkSink : public DecodeSink {
public:
    ChunkSink(const std::wstring& outDir, const std::vector<ExtractItem>& items,
              const std::vector<Location>& locations, uint32_t version,
              const ProgressFn& progress, uint64_t& done, uint64_t total)
        : _outDir(outDir), _items(items), _locations(locations), _version(version),
          _progress(progress), _done(done), _total(total) {}
    ~ChunkSink() { CloseOutputs(); }

    bool Write(const unsigned char* data, uint32_t size) override;
    bool Finish() {
        if (!StartReadyItems()) return false;
        if (_active || _next != _items.size()) {
            _error = L"压缩数据提前结束，部分文件不完整";
            return false;
        }
        return true;
    }
    const std::wstring& Error() const { return _error; }

private:
    bool StartReadyItems() {
        while (!_active && _next < _items.size()) {
            const Location& loc = _locations[_items[_next].location];
            if (loc.chunkSuboffset > _position) return true;
            if (loc.chunkSuboffset < _position) {
                _error = L"文件数据偏移无效或发生重叠";
                return false;
            }
            if (!OpenItem()) return false;
            if (loc.originalSize == 0 && !FinishItem()) return false;
        }
        return true;
    }
    bool OpenItem() {
        const ExtractItem& item = _items[_next];
        const Location& loc = _locations[item.location];
        _outputs.clear();
        _pending.clear();
        _itemWritten = 0;
        _oldCall = CallTransform4108();
        if (!_hasher.Begin((Hasher::Kind)loc.checksumKind)) {
            _error = L"无法初始化文件校验";
            return false;
        }
        for (const InnoFile* file : item.files) {
            std::wstring full = JoinPath(_outDir, file->relPath);
            if (!MakeDirs(ParentDir(full))) {
                _error = L"无法创建输出目录: " + ParentDir(full);
                CloseOutputs();
                return false;
            }
            SetFileAttributesW(FixLongPath(full).c_str(), FILE_ATTRIBUTE_NORMAL);
            HANDLE h = CreateFileW(FixLongPath(full).c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                _error = L"无法创建输出文件: " + full;
                CloseOutputs();
                return false;
            }
            _outputs.push_back(h);
        }
        _active = true;
        return true;
    }
    bool Emit(const unsigned char* data, size_t size) {
        _hasher.Add(data, size);
        for (HANDLE h : _outputs) {
            DWORD written = 0;
            if (!WriteFile(h, data, (DWORD)size, &written, nullptr) || written != size) {
                _error = L"写入输出文件失败（磁盘空间或权限不足）";
                return false;
            }
        }
        return true;
    }
    void CloseOutputs() {
        for (HANDLE h : _outputs)
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        _outputs.clear();
    }
    bool FinishItem();
    bool Process(const unsigned char* data, size_t size);

    std::wstring _outDir, _error;
    const std::vector<ExtractItem>& _items;
    const std::vector<Location>& _locations;
    uint32_t _version;
    const ProgressFn& _progress;
    uint64_t& _done;
    uint64_t _total;
    uint64_t _position = 0, _itemWritten = 0;
    size_t _next = 0;
    bool _active = false;
    std::vector<HANDLE> _outputs;
    std::vector<unsigned char> _pending;
    Hasher _hasher;
    CallTransform4108 _oldCall;
};

bool ChunkSink::FinishItem() {
    const ExtractItem& item = _items[_next];
    const Location& loc = _locations[item.location];
    unsigned char digest[32] = {};
    uint32_t digestSize = 0;
    uint32_t expectedSize = loc.checksumKind == Hasher::Md5 ? 16 :
                            loc.checksumKind == Hasher::Sha1 ? 20 :
                            loc.checksumKind == Hasher::Sha256 ? 32 :
                            loc.checksumKind == Hasher::None ? 0 : 4;
    bool valid = _hasher.End(digest, digestSize) && digestSize == expectedSize &&
                 (expectedSize == 0 || memcmp(digest, loc.checksum, expectedSize) == 0);
    for (HANDLE h : _outputs) {
        if (loc.fileTime) {
            FILETIME ft;
            memcpy(&ft, &loc.fileTime, sizeof(ft));
            if (!loc.timestampUtc) {
                FILETIME local = ft;
                LocalFileTimeToFileTime(&local, &ft);
            }
            SetFileTime(h, &ft, nullptr, &ft);
        }
    }
    CloseOutputs();
    _active = false;
    _next++;
    _done += loc.originalSize;
    if (_progress && _total) {
        uint64_t pct = _done * 100 / _total;
        _progress((int)std::min<uint64_t>(pct, 99));
    }
    if (!valid) {
        _error = L"文件校验失败: " + item.files.front()->relPath;
        return false;
    }
    return true;
}

bool ChunkSink::Process(const unsigned char* data, size_t size) {
    const Location& loc = _locations[_items[_next].location];
    if (!loc.callOptimized) return Emit(data, size);

    if (_version < Ver(5, 2, 0)) {
        _pending.assign(data, data + size);
        _oldCall.Process(_pending.data(), _pending.size());
        bool ok = Emit(_pending.data(), _pending.size());
        _pending.clear();
        return ok;
    }

    // 5.2.0+ transforms each 64 KiB block independently. Keep an incomplete
    // final block until more input arrives, rather than transforming fragments.
    _pending.insert(_pending.end(), data, data + size);
    size_t used = 0;
    size_t pendingBefore = _pending.size() - size;   // bytes retained from earlier calls
    while (_pending.size() - used >= kCallBlockSize) {
        uint32_t blockOffset = (uint32_t)(_itemWritten - pendingBefore + used);
        UndoCallTransform(_pending.data() + used, kCallBlockSize, blockOffset, _version >= Ver(5, 3, 9));
        if (!Emit(_pending.data() + used, kCallBlockSize)) return false;
        used += kCallBlockSize;
    }
    if (used) _pending.erase(_pending.begin(), _pending.begin() + used);
    if (_itemWritten + size == loc.originalSize && !_pending.empty()) {
        uint32_t blockOffset = (uint32_t)(loc.originalSize - _pending.size());
        UndoCallTransform(_pending.data(), _pending.size(), blockOffset, _version >= Ver(5, 3, 9));
        if (!Emit(_pending.data(), _pending.size())) return false;
        _pending.clear();
    }
    return true;
}

bool ChunkSink::Write(const unsigned char* data, uint32_t size) {
    while (size || (!_active && _next < _items.size())) {
        if (!StartReadyItems()) return false;
        if (!_active) {
            if (!size) break;
            if (_next >= _items.size()) {
                _position += size;   // unused bytes at the end of the chunk
                break;
            }
            // Another file follows, but the stream has a stretch of data
            // belonging to entries this extractor does not write (for example
            // conditional or delete-after-install entries). Consume it so the
            // next file starts at its recorded chunkSuboffset.
            uint64_t gap = _locations[_items[_next].location].chunkSuboffset - _position;
            uint32_t n = (uint32_t)std::min<uint64_t>(gap, size);
            _position += n;
            data += n;
            size -= n;
            continue;
        }
        const Location& loc = _locations[_items[_next].location];
        uint64_t left = loc.originalSize - _itemWritten;
        uint32_t n = (uint32_t)std::min<uint64_t>(left, size);
        if (!Process(data, n)) return false;
        _itemWritten += n;
        _position += n;
        data += n;
        size -= n;
        if (_itemWritten == loc.originalSize && !FinishItem()) return false;
    }
    return true;
}

} // namespace

namespace {

// A [Files] entry whose name is an unresolved {code:...} constant is written
// under the constant's literal text, because the script function that produces
// the name cannot be evaluated.  During an upgrade the target directory already
// holds the previous version of that file, so the slot is recovered from the
// installed file of the same kind (executable, library, XML, cmd/shell script)
// in the same directory.
enum class FileKind { Unknown, Executable, Library, Xml, Cmd, Shell };

FileKind ClassifyFileKind(const std::wstring& path) {
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return FileKind::Unknown;
    unsigned char head[4096];
    DWORD read = 0;
    ReadFile(h, head, sizeof(head), &read, nullptr);
    FileKind kind = FileKind::Unknown;
    if (read >= 0x40 && head[0] == 'M' && head[1] == 'Z') {
        uint32_t pe = LoadU32(head + 0x3C);
        unsigned char coff[24];
        if (pe && ReadAt(h, pe, coff, sizeof(coff)) && LoadU32(coff) == 0x00004550) {
            const uint16_t characteristics = LoadU16(coff + 4 + 18);
            kind = (characteristics & 0x2000) ? FileKind::Library : FileKind::Executable;
        } else {
            kind = FileKind::Executable;
        }
    } else if (read) {
        size_t at = (read >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) ? 3 : 0;
        auto startsWith = [&](const char* text, size_t n) {
            return read - at >= n && _strnicmp((const char*)head + at, text, n) == 0;
        };
        size_t markup = at;
        while (markup < read && (head[markup] == ' ' || head[markup] == '\t' || head[markup] == '\r' ||
                                 head[markup] == '\n'))
            markup++;
        const bool markupDocument =
            markup + 1 < read && head[markup] == '<' &&
            (isalpha((unsigned char)head[markup + 1]) || head[markup + 1] == '!' || head[markup + 1] == '?');
        if (startsWith("@echo", 5)) kind = FileKind::Cmd;
        else if (startsWith("#!", 2)) kind = FileKind::Shell;
        else if (markupDocument) kind = FileKind::Xml;
    }
    CloseHandle(h);
    return kind;
}

void CollectFilesRelative(const std::wstring& root, const std::wstring& rel,
                          std::vector<std::wstring>& out) {
    std::wstring pattern = JoinPath(root, rel.empty() ? L"*" : rel + L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(FixLongPath(pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring child = rel.empty() ? std::wstring(fd.cFileName) : rel + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) CollectFilesRelative(root, child, out);
        else out.push_back(child);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Renames extracted files whose name is a {code:...} constant to the name the
// installed copy uses.  Files without an unambiguous counterpart are left as-is.
uint32_t ResolveScriptedNames(const std::wstring& extractDir, const std::wstring& installDir,
                              const LogFn& log) {
    if (installDir.empty() || !DirExists(installDir)) return 0;
    std::vector<std::wstring> files;
    CollectFilesRelative(extractDir, L"", files);
    uint32_t renamed = 0, unresolved = 0;
    for (const std::wstring& rel : files) {
        if (rel.find(L"{code$") == std::wstring::npos) continue;
        const std::wstring parent = ParentDir(rel);
        const FileKind kind = ClassifyFileKind(JoinPath(extractDir, rel));
        std::vector<std::wstring> candidates;
        if (kind != FileKind::Unknown) {
            std::wstring pattern = JoinPath(installDir, parent.empty() ? L"*" : parent + L"\\*");
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(FixLongPath(pattern).c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::wstring name = fd.cFileName;
                    if (name.find(L"{code$") != std::wstring::npos) continue;
                    if (_wcsnicmp(name.c_str(), L"unins", 5) == 0) continue;   // uninstaller data
                    std::wstring candidateRel = parent.empty() ? name : parent + L"\\" + name;
                    if (FileExists(JoinPath(extractDir, candidateRel))) continue;
                    if (ClassifyFileKind(JoinPath(installDir, candidateRel)) != kind) continue;
                    candidates.push_back(name);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        if (candidates.size() != 1) { ++unresolved; continue; }
        std::wstring targetRel = parent.empty() ? candidates[0] : parent + L"\\" + candidates[0];
        std::wstring from = JoinPath(extractDir, rel);
        std::wstring to = JoinPath(extractDir, targetRel);
        if (!MoveFileExW(FixLongPath(from).c_str(), FixLongPath(to).c_str(), MOVEFILE_REPLACE_EXISTING)) {
            ++unresolved;
            continue;
        }
        ++renamed;
        if (log) log(L"Resolved scripted file name: " + rel + L" -> " + targetRel);
    }
    if (unresolved && log)
        log(L"Skipped " + std::to_wstring(unresolved) + L" scripted file name(s) without a matching installed file");
    return renamed;
}

} // namespace

bool InnoEngine::Extract(const std::wstring& outDir, const LogFn& log, const ProgressFn& progress,
                         std::wstring& error, const std::wstring& installDirHint) {
    error.clear();
    if (_h == INVALID_HANDLE_VALUE) { error = L"Inno Setup 安装包尚未打开"; return false; }
    if (!_info.supported) { error = _info.note.empty() ? L"该 Inno Setup 安装包不受支持" : _info.note; return false; }
    if (!MakeDirs(outDir)) { error = L"无法创建输出目录: " + outDir; return false; }

    std::map<size_t, std::vector<const InnoFile*>> byLocation;
    for (const InnoFile& file : _files)
        if (!file.relPath.empty()) byLocation[(size_t)file.location].push_back(&file);
    std::map<ChunkKey, std::vector<ExtractItem>> chunks;
    uint64_t total = 0;
    for (const auto& entry : byLocation) {
        size_t index = entry.first;
        if (index >= _locations.size()) { error = L"文件定位索引无效"; return false; }
        const Location& loc = _locations[index];
        if (loc.encrypted) { error = L"安装包包含加密文件，无法解包"; return false; }
        ChunkKey key;
        key.slice = loc.firstSlice;
        key.offset = loc.chunkOffset;
        key.size = loc.chunkCompressedSize;
        key.compressed = loc.compressed;
        ExtractItem item;
        item.location = index;
        item.files = entry.second;
        chunks[key].push_back(std::move(item));
        total += loc.originalSize;
    }

    SetupData data;
    if (_dataOffset) data.SetEmbedded(_h, _dataOffset, _fileSize - _dataOffset);
    else {
        // Slices retain OutputBaseFilename even if the setup exe was renamed.
        std::wstring sliceBase = _baseFilename.empty() ? BaseNameNoExt(_path) : _baseFilename;
        for (wchar_t& c : sliceBase)
            if (c == L'\\' || c == L'/' || c == L':') c = L'_';
        if (sliceBase.empty()) sliceBase = L"setup";
        data.SetSlices(ParentDir(_path), sliceBase, _slicesPerDisk);
    }
    uint64_t done = 0;
    uint32_t chunkNumber = 0;
    std::wstring tempFile = JoinPath(TempDir(), L"electron-builder-checked-inno-" +
                                     std::to_wstring(GetCurrentProcessId()) + L".tmp");
    for (auto& chunkEntry : chunks) {
        const ChunkKey& key = chunkEntry.first;
        std::vector<ExtractItem>& items = chunkEntry.second;
        std::sort(items.begin(), items.end(), [&](const ExtractItem& a, const ExtractItem& b) {
            const Location& la = _locations[a.location];
            const Location& lb = _locations[b.location];
            if (la.chunkSuboffset != lb.chunkSuboffset) return la.chunkSuboffset < lb.chunkSuboffset;
            return la.originalSize < lb.originalSize;
        });
        uint64_t outputSize = 0;
        for (const ExtractItem& item : items) {
            const Location& loc = _locations[item.location];
            if (loc.originalSize > UINT64_MAX - loc.chunkSuboffset) { error = L"文件大小异常"; return false; }
            outputSize = std::max(outputSize, loc.chunkSuboffset + loc.originalSize);
        }
        chunkNumber++;
        if (log && chunks.size() > 1)
            log(L"Extracting data chunk " + std::to_wstring(chunkNumber) + L"/" + std::to_wstring(chunks.size()));

        unsigned char head[12] = {};
        size_t headSize = 4;
        RawCodec codec = RawCodec::Stored;
        const unsigned char* props = nullptr;
        uint32_t propsSize = 0, skip = 0;
        if (key.compressed) {
            switch (_compression) {
            case 1: codec = RawCodec::Deflate; skip = 2; break;   // zlib wrapper
            case 2: codec = RawCodec::BZip2; break;
            case 3: codec = RawCodec::LZMA1; propsSize = 5; break;
            case 4: codec = RawCodec::LZMA2; propsSize = 1; break;
            default: codec = RawCodec::Stored; break;
            }
            headSize += propsSize;
            if (codec == RawCodec::Deflate) headSize += 2;
        }
        if (!data.Read(key.slice, key.offset, head, (uint32_t)headSize, error)) return false;
        if (memcmp(head, kChunkId, 4) != 0) { error = L"Inno Setup 文件数据块标识无效"; return false; }
        if (propsSize) { props = head + 4; skip = propsSize; }

        ChunkSink sink(outDir, items, _locations, _version, progress, done, total);
        bool ok = true;
        if (outputSize) {
            uint64_t produced = 0;
            if (!_dataOffset) {
                DeleteFileW(FixLongPath(tempFile).c_str());
                if (!data.Copy(key.slice, key.offset + 4, key.size, tempFile, error)) return false;
                ok = _codecs->DecodeFileRegion(tempFile, 0, key.size, codec, props, propsSize, skip,
                                               0, &sink, produced, error);
            } else {
                ok = _codecs->DecodeFileRegion(_path, _dataOffset + key.offset + 4, key.size, codec,
                                               props, propsSize, skip, 0, &sink, produced, error);
            }
        } else {
            ok = sink.Write(nullptr, 0);
        }
        if (!_dataOffset) DeleteFileW(FixLongPath(tempFile).c_str());
        if (!ok || !sink.Finish()) {
            if (!sink.Error().empty()) error = sink.Error();
            if (error.empty()) error = L"Inno Setup 文件数据解压失败";
            return false;
        }
    }
    if (progress) progress(100);
    const uint32_t resolved = ResolveScriptedNames(outDir, installDirHint, log);
    _summary = L"Extracted " + std::to_wstring(_info.payloadCount) + L" files, " +
               FormatSize(_info.payloadSize) + L"; checksums verified";
    if (resolved) _summary += L"; " + std::to_wstring(resolved) + L" scripted name(s) restored";
    if (log) log(_summary);
    return true;
}
