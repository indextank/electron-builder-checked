#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "sevenzip.h"

#include <propidl.h>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <cwchar>
#include <string>
#include <algorithm>

#include "Common/MyWindows.h"
#include "Common/MyInitGuid.h"
#include "7zip/Archive/IArchive.h"
#include "7zip/IStream.h"
#include "7zip/IProgress.h"
#include "7zip/IPassword.h"
#include "7zip/ICoder.h"
#include "7zip/PropID.h"

// Format CLSIDs (see 7-Zip Guid.txt: Zip = 0x01, 7z = 0x07, Nsis = 0x09).
#define DEFINE_GUID_ARC(name, id) Z7_DEFINE_GUID(name, \
    0x23170F69, 0x40C1, 0x278A, 0x10, 0x00, 0x00, 0x01, 0x10, id, 0x00, 0x00);
DEFINE_GUID_ARC(CLSID_CFormatZip, 0x01)
DEFINE_GUID_ARC(CLSID_CFormat7z, 0x07)
DEFINE_GUID_ARC(CLSID_CFormatNsis, 0x09)

typedef HRESULT(WINAPI* Func_CreateObject)(const GUID*, const GUID*, void**);

namespace {

void InitProp(PROPVARIANT* v) { std::memset(v, 0, sizeof(*v)); v->vt = VT_EMPTY; }

void ClearProp(PROPVARIANT* v) {
    if (v->vt == VT_BSTR && v->bstrVal) SysFreeString(v->bstrVal);
    else if (v->vt == VT_UNKNOWN && v->punkVal) v->punkVal->Release();
    else if (v->vt == VT_DISPATCH && v->pdispVal) v->pdispVal->Release();
    std::memset(v, 0, sizeof(*v));
    v->vt = VT_EMPTY;
}

std::wstring PropToW(const PROPVARIANT& v) {
    if (v.vt == VT_BSTR && v.bstrVal) return std::wstring(v.bstrVal);
    if (v.vt == VT_LPWSTR && v.pwszVal) return std::wstring(v.pwszVal);
    return std::wstring();
}

uint64_t PropToU64(const PROPVARIANT& v) {
    switch (v.vt) {
    case VT_UI8: return v.uhVal.QuadPart;
    case VT_UI4: return v.ulVal;
    case VT_I8: return (uint64_t)v.hVal.QuadPart;
    case VT_I4: return (uint64_t)v.lVal;
    default: return 0;
    }
}

uint32_t PropToU32(const PROPVARIANT& v) {
    if (v.vt == VT_UI4) return v.ulVal;
    if (v.vt == VT_I4) return (uint32_t)v.lVal;
    if (v.vt == VT_UI8) return (uint32_t)v.uhVal.QuadPart;
    return 0;
}

std::wstring FixLongPath(const std::wstring& path) {
    if (path.size() < 250) return path;
    if (path.compare(0, 4, L"\\\\?\\") == 0) return path;
    if (path.compare(0, 2, L"\\\\") == 0) return std::wstring(L"\\\\?\\UNC\\") + path.substr(2);
    return std::wstring(L"\\\\?\\") + path;
}

bool MakeDirs(const std::wstring& path) {
    if (path.empty()) return false;
    std::wstring p = path;
    for (auto& c : p) if (c == L'/') c = L'\\';
    for (size_t i = 1; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == L'\\') {
            if (i > 1 && p[i - 1] != L':') {
                CreateDirectoryW(FixLongPath(p.substr(0, i)).c_str(), nullptr);
            }
        }
    }
    DWORD a = GetFileAttributesW(FixLongPath(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t c = a.back();
    if (c == L'\\' || c == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring ParentDir(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? std::wstring() : p.substr(0, i);
}

std::wstring Lower(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) c = (wchar_t)towlower(c);
    return r;
}

bool EndsWithNoCase(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    return Lower(s.substr(s.size() - suffix.size())) == Lower(suffix);
}

std::wstring SanitizeRelPath(const std::wstring& input) {
    std::wstring p = input;
    for (auto& c : p) if (c == L'/') c = L'\\';
    while (!p.empty() && (p.front() == L'\\' || p.front() == L'/' || p.front() == L':' || p.front() == L'.')) {
        if (p.size() > 1 && p[0] == L'.' && p[1] == L'.') break;
        p.erase(p.begin());
    }
    // reject traversal components
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= p.size()) {
        size_t sep = p.find(L'\\', start);
        std::wstring part = (sep == std::wstring::npos) ? p.substr(start) : p.substr(start, sep - start);
        if (!part.empty() && part != L".") {
            if (part == L"..") return std::wstring();
            parts.push_back(part);
        }
        if (sep == std::wstring::npos) break;
        start = sep + 1;
    }
    std::wstring out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += L'\\';
        out += parts[i];
    }
    return out;
}

// -------------------- file streams --------------------

class CFileInStream : public IInStream {
public:
    CFileInStream(HANDLE h, uint64_t size) : _h(h), _size(size), _ref(1) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IInStream) ||
            IsEqualIID(iid, IID_ISequentialInStream))
            *ppv = static_cast<IInStream*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Read(void* data, UInt32 size, UInt32* processedSize) override {
        DWORD read = 0;
        if (!ReadFile(_h, data, size, &read, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        if (processedSize) *processedSize = read;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin, UInt64* newPosition) override {
        LARGE_INTEGER li; li.QuadPart = offset;
        if (!SetFilePointerEx(_h, li, nullptr, seekOrigin)) return HRESULT_FROM_WIN32(GetLastError());
        if (newPosition) {
            LARGE_INTEGER cur; cur.QuadPart = 0;
            SetFilePointerEx(_h, cur, &cur, FILE_CURRENT);
            *newPosition = (UInt64)cur.QuadPart;
        }
        return S_OK;
    }
    uint64_t Size() const { return _size; }
private:
    HANDLE _h;
    uint64_t _size;
    LONG _ref;
    ~CFileInStream() { if (_h && _h != INVALID_HANDLE_VALUE) CloseHandle(_h); }
};

class CFileOutStream : public ISequentialOutStream {
public:
    CFileOutStream(HANDLE h) : _h(h), _ref(1) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ISequentialOutStream))
            *ppv = static_cast<ISequentialOutStream*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Write(const void* data, UInt32 size, UInt32* processedSize) override {
        DWORD written = 0;
        if (!WriteFile(_h, data, size, &written, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        if (processedSize) *processedSize = written;
        return S_OK;
    }
private:
    HANDLE _h;
    LONG _ref;
    ~CFileOutStream() { if (_h && _h != INVALID_HANDLE_VALUE) CloseHandle(_h); }
};

// Seek position inside a [start, end) range; offsets are relative to start.
static HRESULT SeekInRange(uint64_t start, uint64_t end, uint64_t& pos, Int64 offset, UInt32 seekOrigin,
                           UInt64* newPosition) {
    if (seekOrigin > STREAM_SEEK_END) return E_INVALIDARG;
    int64_t base = (seekOrigin == STREAM_SEEK_SET) ? 0
                 : (seekOrigin == STREAM_SEEK_CUR) ? (int64_t)(pos - start) : (int64_t)(end - start);
    int64_t target = base + offset;
    if (target < 0) return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
    if ((uint64_t)target > UINT64_MAX - start) return E_INVALIDARG;
    pos = start + (uint64_t)target;
    if (newPosition) *newPosition = (UInt64)target;
    return S_OK;
}

// A file range [start, start + size): reads never cross the range end.
class CRegionInStream : public IInStream {
public:
    CRegionInStream(HANDLE h, uint64_t start, uint64_t size)
        : _h(h), _start(start), _pos(start), _end(start + size), _ref(1) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IInStream) ||
            IsEqualIID(iid, IID_ISequentialInStream))
            *ppv = static_cast<IInStream*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Read(void* data, UInt32 size, UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        uint64_t left = (_pos < _end) ? _end - _pos : 0;
        if ((uint64_t)size > left) size = (UInt32)left;
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)_pos;
        if (!SetFilePointerEx(_h, at, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
        DWORD read = 0;
        if (size && !ReadFile(_h, data, size, &read, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        _pos += read;
        if (processedSize) *processedSize = read;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin, UInt64* newPosition) override {
        return SeekInRange(_start, _end, _pos, offset, seekOrigin, newPosition);
    }
private:
    HANDLE _h;
    uint64_t _start, _pos, _end;
    LONG _ref;
    ~CRegionInStream() { if (_h && _h != INVALID_HANDLE_VALUE) CloseHandle(_h); }
};

// A read-only memory buffer exposed as IInStream.
class CMemInStream : public IInStream {
public:
    CMemInStream(const unsigned char* data, uint32_t size) : _d(data), _n(size), _p(0), _ref(1) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IInStream) ||
            IsEqualIID(iid, IID_ISequentialInStream))
            *ppv = static_cast<IInStream*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Read(void* data, UInt32 size, UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        uint64_t left64 = (_p < _n) ? _n - _p : 0;
        uint32_t left = (uint32_t)left64;
        if (size > left) size = left;
        if (size) memcpy(data, _d + _p, size);
        _p += size;
        if (processedSize) *processedSize = size;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Seek(Int64 offset, UInt32 seekOrigin, UInt64* newPosition) override {
        return SeekInRange(0, _n, _p, offset, seekOrigin, newPosition);
    }
private:
    const unsigned char* _d;
    uint32_t _n;
    uint64_t _p;
    LONG _ref;
};

// Forwards decoder output to a DecodeSink; a failing sink aborts the decoder with E_ABORT.
class CDecodeOutStream : public ISequentialOutStream {
public:
    CDecodeOutStream(DecodeSink* sink, uint64_t& produced) : _sink(sink), _produced(produced), _ref(1) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_ISequentialOutStream))
            *ppv = static_cast<ISequentialOutStream*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Write(const void* data, UInt32 size, UInt32* processedSize) override {
        if (processedSize) *processedSize = 0;
        if (!size) return S_OK;
        if (!_sink->Write((const unsigned char*)data, size)) { aborted = true; return E_ABORT; }
        _produced += size;
        if (processedSize) *processedSize = size;
        return S_OK;
    }
    bool aborted = false;
private:
    DecodeSink* _sink;
    uint64_t& _produced;
    LONG _ref;
};

class COpenCallback : public IArchiveOpenCallback {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IArchiveOpenCallback)) {
            *ppv = static_cast<IArchiveOpenCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE SetTotal(const UInt64*, const UInt64*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64*, const UInt64*) override { return S_OK; }
private:
    LONG _ref = 1;
};

class CExtractCallback : public IArchiveExtractCallback {
public:
    CExtractCallback(IInArchive* archive, std::wstring outDir,
                     std::function<void(uint64_t, uint64_t)> progress,
                     std::wstring singlePath, uint32_t singleIndex)
        : _archive(archive), _outDir(std::move(outDir)), _progress(std::move(progress)),
          _singlePath(std::move(singlePath)), _singleIndex(singleIndex) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(const IID& iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IArchiveExtractCallback) ||
            IsEqualIID(iid, IID_IProgress)) {
            *ppv = static_cast<IArchiveExtractCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE SetTotal(UInt64 total) override { _total = total; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetCompleted(const UInt64* completeValue) override {
        uint64_t done = completeValue ? *completeValue : 0;
        if (_progress) _progress(done, _total);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStream(UInt32 index, ISequentialOutStream** outStream, Int32 askExtractMode) override {
        *outStream = nullptr;
        if (askExtractMode != 0 /* kExtract */) return S_OK;

        PROPVARIANT p; InitProp(&p);
        HRESULT hr = _archive->GetProperty(index, kpidPath, &p);
        std::wstring path = (hr == S_OK) ? PropToW(p) : std::wstring();
        ClearProp(&p);

        PROPVARIANT attr; InitProp(&attr);
        _archive->GetProperty(index, kpidAttrib, &attr);
        uint32_t attrib = PropToU32(attr);
        ClearProp(&attr);

        PROPVARIANT isDir; InitProp(&isDir);
        _archive->GetProperty(index, kpidIsDir, &isDir);
        bool dir = (isDir.vt == VT_BOOL && isDir.boolVal != VARIANT_FALSE);
        ClearProp(&isDir);

        if (_singleIndex != 0xFFFFFFFFu) {
            if (index != _singleIndex) return S_OK;
            if (_singlePath.empty()) return E_FAIL;
            MakeDirs(ParentDir(_singlePath));
            HANDLE h = CreateFileW(FixLongPath(_singlePath).c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
            *outStream = new CFileOutStream(h);
            return S_OK;
        }

        std::wstring rel = SanitizeRelPath(path);
        if (rel.empty()) return S_OK;
        std::wstring dest = Join(_outDir, rel);
        if (dir || (attrib & FILE_ATTRIBUTE_DIRECTORY)) {
            MakeDirs(dest);
            return S_OK;
        }
        MakeDirs(ParentDir(dest));
        HANDLE h = CreateFileW(FixLongPath(dest).c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        *outStream = new CFileOutStream(h);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PrepareOperation(Int32) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetOperationResult(Int32) override { return S_OK; }

private:
    IInArchive* _archive;
    std::wstring _outDir;
    std::function<void(uint64_t, uint64_t)> _progress;
    std::wstring _singlePath;
    uint32_t _singleIndex;
    uint64_t _total = 0;
    LONG _ref = 1;
};

struct OpenedArchive {
    IInArchive* archive = nullptr;
    IInStream* stream = nullptr;
    bool is7z = false;
    ~OpenedArchive() {
        if (archive) {
            archive->Close();
            archive->Release();
        }
        if (stream) stream->Release();
    }
};

bool OpenWith(Func_CreateObject create, const GUID& clsid, const std::wstring& path, OpenedArchive& out) {
    IInArchive* ar = nullptr;
    HRESULT hr = create(&clsid, &IID_IInArchive, (void**)&ar);
    if (hr != S_OK || !ar) return false;
    HANDLE hf = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { ar->Release(); return false; }
    LARGE_INTEGER sz; GetFileSizeEx(hf, &sz);
    CFileInStream* stream = new CFileInStream(hf, (uint64_t)sz.QuadPart);
    COpenCallback cb;
    hr = ar->Open(stream, nullptr, &cb);
    if (hr != S_OK) {
        stream->Release();
        ar->Release();
        return false;
    }
    out.archive = ar;
    out.stream = stream;
    return true;
}

bool ListItems(IInArchive* ar, std::vector<ArchiveEntry>& items) {
    UInt32 n = 0;
    if (ar->GetNumberOfItems(&n) != S_OK) return false;
    items.clear();
    items.reserve(n);
    for (UInt32 i = 0; i < n; ++i) {
        ArchiveEntry e;
        PROPVARIANT p; InitProp(&p);
        if (ar->GetProperty(i, kpidPath, &p) == S_OK) e.path = PropToW(p);
        ClearProp(&p);
        PROPVARIANT s; InitProp(&s);
        if (ar->GetProperty(i, kpidSize, &s) == S_OK) e.size = PropToU64(s);
        ClearProp(&s);
        PROPVARIANT a; InitProp(&a);
        if (ar->GetProperty(i, kpidAttrib, &a) == S_OK) e.attrib = PropToU32(a);
        ClearProp(&a);
        PROPVARIANT d; InitProp(&d);
        if (ar->GetProperty(i, kpidIsDir, &d) == S_OK) e.isDir = (d.vt == VT_BOOL && d.boolVal != VARIANT_FALSE);
        ClearProp(&d);
        e.isDir = e.isDir || ((e.attrib & FILE_ATTRIBUTE_DIRECTORY) != 0);
        items.push_back(e);
    }
    return true;
}

bool IsElectronListing(const std::vector<ArchiveEntry>& items) {
    for (const auto& e : items) {
        std::wstring p = Lower(e.path);
        if (p == L"resources\\app.asar" || p == L"resources\\app.asar.unpacked" ||
            p.find(L"resources\\app.asar\\") == 0 || p.find(L"resources\\app.asar.unpacked\\") == 0)
            return true;
        if (p == L"resources\\app" || p.find(L"resources\\app\\") == 0)
            return true;
        if (p == L"license.electron.txt" || p == L"license.electron.txt")
            return true;
        if (p == L"resources\\app-update.yml" || p == L"resources\\app-update.yml.off")
            return true;
    }
    return false;
}

bool FindAppPayload(const std::vector<ArchiveEntry>& items, uint32_t& index, std::wstring& name) {
    for (uint32_t i = 0; i < items.size(); ++i) {
        const std::wstring& p = items[i].path;
        std::wstring lower = Lower(p);
        if (EndsWithNoCase(lower, L"app-64.7z") || EndsWithNoCase(lower, L"app-32.7z") ||
            EndsWithNoCase(lower, L"app-arm64.7z")) {
            index = i;
            name = p;
            return true;
        }
    }
    return false;
}

bool ExtractAllItems(IInArchive* ar, const std::wstring& outDir,
                     const std::function<void(uint64_t, uint64_t)>& progress) {
    MakeDirs(outDir);
    CExtractCallback* cb = new CExtractCallback(ar, outDir, progress, std::wstring(), 0xFFFFFFFFu);
    HRESULT hr = ar->Extract(nullptr, 0xFFFFFFFFu, 0, cb);
    cb->Release();
    return hr == S_OK;
}

bool ExtractOneItem(IInArchive* ar, uint32_t index, const std::wstring& dest,
                    const std::function<void(uint64_t, uint64_t)>& progress) {
    UInt32 indices[1] = { index };
    CExtractCallback* cb = new CExtractCallback(ar, std::wstring(), progress, dest, index);
    HRESULT hr = ar->Extract(indices, 1, 0, cb);
    cb->Release();
    return hr == S_OK;
}

std::wstring TempDir() {
    wchar_t buf[MAX_PATH]; DWORD n = GetTempPathW(MAX_PATH, buf);
    return std::wstring(buf, n);
}

} // namespace

// ---------------------------------------------------------------------------

bool SevenZipEngine::Load(const std::wstring& dllPath, std::wstring& error) {
    _dll = LoadLibraryW(dllPath.c_str());
    if (!_dll) {
        error = L"无法加载 7z.dll（错误码 " + std::to_wstring(GetLastError()) + L"）";
        return false;
    }
    _createObject = (void*)GetProcAddress(_dll, "CreateObject");
    if (!_createObject) {
        error = L"7z.dll 缺少 CreateObject 导出";
        Unload();
        return false;
    }
    // Optional exports used by the Inno Setup engine (raw codecs).
    _createDecoder = (void*)GetProcAddress(_dll, "CreateDecoder");
    _getNumberOfMethods = (void*)GetProcAddress(_dll, "GetNumberOfMethods");
    _getMethodProperty = (void*)GetProcAddress(_dll, "GetMethodProperty");
    return true;
}

void SevenZipEngine::Unload() {
    if (_dll) { FreeLibrary(_dll); _dll = nullptr; }
    _createObject = nullptr;
    _createDecoder = nullptr;
    _getNumberOfMethods = nullptr;
    _getMethodProperty = nullptr;
    for (int i = 0; i < 5; ++i) _codecIndex[i] = -1;
}

bool SevenZipEngine::Detect(const std::wstring& archivePath, DetectInfo& info) {
    info = DetectInfo();
    if (!_createObject) { info.error = L"7z.dll 未加载"; return false; }
    auto create = (Func_CreateObject)_createObject;

    {
        OpenedArchive a;
        if (OpenWith(create, CLSID_CFormat7z, archivePath, a)) {
            std::vector<ArchiveEntry> items;
            if (ListItems(a.archive, items)) {
                info.opened = true;
                info.handler7z = true;
                info.handlerName = L"7z";
                info.items = (uint32_t)items.size();
                info.looksElectron = IsElectronListing(items);
                return true;
            }
        }
    }
    {
        // Windows Store MSIX packages are ZIP containers (AppxManifest.xml +
        // app payload), so they are not opened by the 7z or NSIS handler.
        OpenedArchive a;
        if (OpenWith(create, CLSID_CFormatZip, archivePath, a)) {
            std::vector<ArchiveEntry> items;
            if (ListItems(a.archive, items)) {
                info.opened = true;
                info.zipArchive = true;
                info.handlerName = L"ZIP/MSIX";
                info.items = (uint32_t)items.size();
                info.looksElectron = IsElectronListing(items);
                return true;
            }
        }
    }
    {
        OpenedArchive a;
        if (OpenWith(create, CLSID_CFormatNsis, archivePath, a)) {
            std::vector<ArchiveEntry> items;
            if (ListItems(a.archive, items)) {
                info.opened = true;
                info.nsisWrapper = true;
                info.handlerName = L"NSIS";
                info.items = (uint32_t)items.size();
                uint32_t idx = 0;
                std::wstring name;
                if (FindAppPayload(items, idx, name)) {
                    info.hasAppPayload = true;
                    info.looksElectron = true; // app-*.7z payload is the Electron app package
                }
                return true;
            }
        }
    }
    info.error = L"无法作为 7z / NSIS 归档打开";
    return false;
}

bool SevenZipEngine::ExtractAppPayload(const std::wstring& archivePath, const std::wstring& outDir,
                                       const std::function<void(uint64_t, uint64_t)>& progress,
                                       std::wstring& error) {
    if (!_createObject) { error = L"7z.dll 未加载"; return false; }
    auto create = (Func_CreateObject)_createObject;

    DetectInfo info;
    Detect(archivePath, info);
    if (!info.opened) { error = info.error; return false; }

    if (info.handler7z || info.zipArchive) {
        OpenedArchive a;
        const GUID& handler = info.zipArchive ? CLSID_CFormatZip : CLSID_CFormat7z;
        if (!OpenWith(create, handler, archivePath, a)) { error = L"重新打开归档失败"; return false; }
        if (!ExtractAllItems(a.archive, outDir, progress)) { error = L"解压过程失败"; return false; }
        return true;
    }

    // NSIS installer: extract the nested app-*.7z first.
    OpenedArchive outer;
    if (!OpenWith(create, CLSID_CFormatNsis, archivePath, outer)) { error = L"打开 NSIS 安装包失败"; return false; }
    std::vector<ArchiveEntry> items;
    if (!ListItems(outer.archive, items)) { error = L"读取 NSIS 文件列表失败"; return false; }
    uint32_t idx = 0;
    std::wstring payloadName;
    if (!FindAppPayload(items, idx, payloadName)) { error = L"安装包内未找到 app-64.7z/app-32.7z/app-arm64.7z"; return false; }

    std::wstring tempFile = Join(TempDir(), L"electron-builder-checked-payload.7z");
    DeleteFileW(tempFile.c_str());

    bool extracted = false;
    {
        OpenedArchive outer2;
        if (OpenWith(create, CLSID_CFormatNsis, archivePath, outer2)) {
            extracted = ExtractOneItem(outer2.archive, idx, tempFile, {});
        }
    }
    if (!extracted) { error = L"提取内嵌应用包失败"; return false; }

    bool ok = false;
    {
        OpenedArchive inner;
        if (OpenWith(create, CLSID_CFormat7z, tempFile, inner)) {
            ok = ExtractAllItems(inner.archive, outDir, progress);
        }
    }
    DeleteFileW(tempFile.c_str());
    if (!ok) { error = L"解压内嵌应用包失败"; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// raw codecs: 7z.dll decoders used directly, without a container format
// ---------------------------------------------------------------------------

static std::wstring HrText(HRESULT hr) {
    wchar_t buf[16];
    _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"0x%08X", (unsigned)(uint32_t)hr);
    return buf;
}

int SevenZipEngine::FindCodec(RawCodec codec) {
    int slot = (int)codec;
    if (slot <= 0 || slot >= 5) return -1;
    if (_codecIndex[slot] >= 0) return _codecIndex[slot];
    if (!_getNumberOfMethods || !_getMethodProperty) return -1;
    auto getNum = (Func_GetNumberOfMethods)_getNumberOfMethods;
    auto getProp = (Func_GetMethodProperty)_getMethodProperty;
    static const wchar_t* const names[5] = { L"", L"LZMA", L"LZMA2", L"Deflate", L"BZip2" };
    UInt32 n = 0;
    if (getNum(&n) != S_OK) return -1;
    for (UInt32 i = 0; i < n; i++) {
        PROPVARIANT name;
        InitProp(&name);
        bool match = false;
        if (getProp(i, NMethodPropID::kName, &name) == S_OK && name.vt == VT_BSTR && name.bstrVal)
            match = (wcscmp(name.bstrVal, names[slot]) == 0);
        ClearProp(&name);
        if (match) { _codecIndex[slot] = (int)i; return (int)i; }
    }
    return -1;
}

bool SevenZipEngine::DecodeStream(IInStream* in, RawCodec codec, const unsigned char* props, uint32_t propsSize,
                                  uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error) {
    produced = 0;
    if (!sink) { error = L"内部错误：缺少解码输出缓冲"; return false; }

    if (codec == RawCodec::Stored) {
        unsigned char buf[65536];
        for (;;) {
            UInt32 want = sizeof(buf);
            if (outLimit) {
                uint64_t left = outLimit - produced;
                if (left < want) want = (UInt32)left;
                if (!want) break;
            }
            UInt32 got = 0;
            HRESULT hr = in->Read(buf, want, &got);
            if (hr != S_OK) { error = L"读取压缩数据失败（" + HrText(hr) + L"）"; return false; }
            if (!got) break;
            if (!sink->Write(buf, got)) return false; // the sink recorded the failure
            produced += got;
        }
        return true;
    }

    if (!_createDecoder) { error = L"7z.dll 缺少 CreateDecoder 导出"; return false; }
    int index = FindCodec(codec);
    if (index < 0) { error = L"7z.dll 缺少所需的解码器"; return false; }

    ICompressCoder* coder = nullptr;
    HRESULT hr = ((Func_CreateDecoder)_createDecoder)((UInt32)index, &IID_ICompressCoder, (void**)&coder);
    if (hr != S_OK || !coder) { error = L"创建解码器失败（" + HrText(hr) + L"）"; return false; }
    if (props && propsSize) {
        ICompressSetDecoderProperties2* setter = nullptr;
        hr = coder->QueryInterface(IID_ICompressSetDecoderProperties2, (void**)&setter);
        if (hr == S_OK && setter) {
            hr = setter->SetDecoderProperties2(props, propsSize);
            setter->Release();
        }
        if (hr != S_OK) {
            coder->Release();
            error = L"解码器属性无效（" + HrText(hr) + L"）";
            return false;
        }
    }

    CDecodeOutStream out(sink, produced);
    hr = coder->Code(in, &out, nullptr, outLimit ? &outLimit : nullptr, nullptr);
    coder->Release();
    if (out.aborted) return false; // the sink recorded the failure
    if (hr != S_OK) {
        error = L"数据流损坏或解码失败（" + HrText(hr) + L"，已解码 " +
                std::to_wstring(produced) + L" 字节）";
        return false;
    }
    return true;
}

bool SevenZipEngine::DecodeBuffer(const unsigned char* data, uint32_t size, RawCodec codec,
                                  const unsigned char* props, uint32_t propsSize, uint32_t skip,
                                  uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error) {
    if (!data || skip > size) { error = L"压缩数据不完整"; return false; }
    CMemInStream* in = new CMemInStream(data + skip, size - skip);
    bool ok = DecodeStream(in, codec, props, propsSize, outLimit, sink, produced, error);
    in->Release();
    return ok;
}

bool SevenZipEngine::DecodeFileRegion(const std::wstring& path, uint64_t offset, uint64_t size, RawCodec codec,
                                      const unsigned char* props, uint32_t propsSize, uint32_t skip,
                                      uint64_t outLimit, DecodeSink* sink, uint64_t& produced, std::wstring& error) {
    HANDLE h = CreateFileW(FixLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = L"无法打开文件: " + path; return false; }
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    if (skip > size || offset > (uint64_t)sz.QuadPart ||
        size > (uint64_t)sz.QuadPart - offset) {
        CloseHandle(h);
        error = L"压缩数据超出文件范围";
        return false;
    }
    CRegionInStream* in = new CRegionInStream(h, offset + skip, size - skip);
    bool ok = DecodeStream(in, codec, props, propsSize, outLimit, sink, produced, error);
    in->Release();
    return ok;
}
