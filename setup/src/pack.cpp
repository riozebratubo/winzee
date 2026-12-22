// The files packed into winzee_setup.exe (src/pack.h). The layout is
// package\pack_setup.py's: the files' data, an index, a 32-byte trailer.

#include "src/pack.h"

#include <windows.h>
#include <compressapi.h>

#include <cstring>

namespace wz {
namespace setup {

namespace {

constexpr char          kMagic[8]   = { 'W', 'Z', 'P', 'A', 'C', 'K', '1', '\0' };
constexpr std::uint32_t kFormat     = 1;
constexpr std::uint32_t kTrailer    = 32;
constexpr std::uint32_t kMaxIndex   = 1u << 20;   // far more than a few names: a bigger one is damage
constexpr std::uint32_t kMaxFiles   = 256;
constexpr std::uint64_t kMaxFileBytes = 1ull << 30;   // one unpacked file: Winzee's are a few MB each

std::wstring last_error_text(const wchar_t* what)
{
    const DWORD err = GetLastError();
    wchar_t*    msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   err, 0, reinterpret_cast<wchar_t*>(&msg), 0, nullptr);
    std::wstring s = msg ? msg : L"";
    LocalFree(msg);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    return std::wstring(what) + L": " + s + L" (" + std::to_wstring(err) + L")";
}

struct File
{
    HANDLE h = INVALID_HANDLE_VALUE;
    File(const std::wstring& path, bool write)
    {
        h = write ? CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)
                  : CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    ~File()
    {
        if (ok())
            CloseHandle(h);
    }
    File(const File&)            = delete;
    File& operator=(const File&) = delete;
    bool ok() const { return h != INVALID_HANDLE_VALUE; }

    bool size(std::uint64_t& out) const
    {
        LARGE_INTEGER s{};
        if (!GetFileSizeEx(h, &s))
            return false;
        out = (std::uint64_t)s.QuadPart;
        return true;
    }
    bool read_at(std::uint64_t at, void* buf, std::uint64_t n) const
    {
        LARGE_INTEGER pos{};
        pos.QuadPart = (LONGLONG)at;
        if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN))
            return false;
        auto* p = static_cast<BYTE*>(buf);
        while (n) {
            const DWORD chunk = (DWORD)(n < (1u << 30) ? n : (1u << 30));
            DWORD       got   = 0;
            if (!ReadFile(h, p, chunk, &got, nullptr))
                return false;
            if (got != chunk) {   // the file ends early
                SetLastError(ERROR_HANDLE_EOF);
                return false;
            }
            p += got;
            n -= got;
        }
        return true;
    }
    bool write(const void* buf, std::uint64_t n) const
    {
        auto* p = static_cast<const BYTE*>(buf);
        while (n) {
            const DWORD chunk = (DWORD)(n < (1u << 30) ? n : (1u << 30));
            DWORD       put   = 0;
            if (!WriteFile(h, p, chunk, &put, nullptr) || put != chunk)
                return false;
            p += put;
            n -= put;
        }
        return true;
    }
};

// zlib's CRC-32 (what pack_setup.py writes).
std::uint32_t crc32(const BYTE* p, std::uint64_t n)
{
    struct Table
    {
        std::uint32_t v[256];
        Table()
        {
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t c = i;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                v[i] = c;
            }
        }
    };
    static const Table t;   // made once, by whichever thread comes first
    const auto&        table = t.v;
    std::uint32_t      c     = 0xFFFFFFFFu;
    for (std::uint64_t i = 0; i < n; ++i)
        c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

template <class T>
T le(const BYTE* p)
{
    T v;
    std::memcpy(&v, p, sizeof v);   // x64 and ARM64 are little-endian, as the pack
    return v;
}

// The bytes written to `target`, removed again on a failure.
bool write_new(const std::wstring& target, const void* data, std::uint64_t n, std::wstring& error)
{
    bool ok;
    {
        File out(target, true);
        if (!out.ok()) {
            error = last_error_text(L"could not create it");
            return false;
        }
        ok = out.write(data, n);
        if (!ok)
            error = last_error_text(L"could not write it");
    }
    if (!ok)
        DeleteFileW(target.c_str());
    return ok;
}

} // namespace

const PackedFile* Pack::find(const wchar_t* name) const
{
    for (const auto& f : files)
        if (_wcsicmp(f.name.c_str(), name) == 0)
            return &f;
    return nullptr;
}

Pack read_pack(const std::wstring& exe)
{
    Pack       p;
    const File in(exe, false);
    std::uint64_t total = 0;
    if (!in.ok() || !in.size(total) || total < kTrailer)
        return p;
    BYTE t[kTrailer];
    if (!in.read_at(total - kTrailer, t, kTrailer) || std::memcmp(t, kMagic, sizeof kMagic) != 0)
        return p;   // no pack

    p.present = true;
    const auto format = le<std::uint32_t>(t + 8);
    const auto count  = le<std::uint32_t>(t + 12);
    const auto start  = le<std::uint64_t>(t + 16);
    const auto index  = le<std::uint64_t>(t + 24);
    if (format != kFormat) {
        p.error = L"a pack of format " + std::to_wstring(format) + L", which this Setup does not know";
        return p;
    }
    if (start > index || index > total - kTrailer || total - kTrailer - index > kMaxIndex || count > kMaxFiles) {
        p.error = L"its index is damaged";
        return p;
    }
    std::vector<BYTE> idx((size_t)(total - kTrailer - index));
    if (!idx.empty() && !in.read_at(index, idx.data(), idx.size())) {
        p.error = last_error_text(L"could not read its index");
        return p;
    }
    size_t at = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (at + 2 > idx.size()) {
            p.error = L"its index is damaged";
            p.files.clear();
            return p;
        }
        const auto chars = le<std::uint16_t>(&idx[at]);
        at += 2;
        if (at + chars * 2u + 32 > idx.size()) {
            p.error = L"its index is damaged";
            p.files.clear();
            return p;
        }
        PackedFile f;
        f.name.resize(chars);
        std::memcpy(f.name.data(), &idx[at], chars * 2u);
        at += chars * 2u;
        f.method = le<std::uint32_t>(&idx[at]);
        f.offset = le<std::uint64_t>(&idx[at + 4]);
        f.packed = le<std::uint64_t>(&idx[at + 12]);
        f.size   = le<std::uint64_t>(&idx[at + 20]);
        f.crc    = le<std::uint32_t>(&idx[at + 28]);
        at += 32;
        // Inside the pack's data, and only a plain name: it is joined to the
        // install folder.
        const bool plain = !f.name.empty() && f.name.find_first_of(L"\\/:") == std::wstring::npos && f.name != L"." &&
                           f.name != L"..";
        // ...and of a size a file of Winzee's can have: the size is what
        // extract() allocates before the check sum is looked at, and a damaged
        // index naming a huge one ended Setup (out of memory) instead of
        // saying so.
        if (f.offset < start || f.offset > index || f.packed > index - f.offset || !plain ||
            (f.method == 0 && f.packed != f.size) || f.size > kMaxFileBytes) {
            p.error = L"its index is damaged";
            p.files.clear();
            return p;
        }
        p.files.push_back(std::move(f));
    }
    p.exe_size = start;
    return p;
}

bool extract(const std::wstring& exe, const PackedFile& file, const std::wstring& target, std::wstring& error)
{
    if (file.packed > (std::uint64_t)SIZE_MAX / 2 || file.size > (std::uint64_t)SIZE_MAX / 2) {
        error = L"it is too large";
        return false;
    }
    std::vector<BYTE> packed((size_t)file.packed);
    {
        const File in(exe, false);
        if (!in.ok() || (!packed.empty() && !in.read_at(file.offset, packed.data(), packed.size()))) {
            error = last_error_text(L"could not read it from Winzee Setup");
            return false;
        }
    }

    std::vector<BYTE> data;
    if (file.method == 0) {
        data = std::move(packed);
    } else {
        DECOMPRESSOR_HANDLE h = nullptr;
        if (!CreateDecompressor(file.method, nullptr, &h)) {
            error = last_error_text(L"could not unpack it");
            return false;
        }
        data.resize((size_t)file.size);
        SIZE_T     got = 0;
        const BOOL ok  = Decompress(h, packed.data(), packed.size(), data.data(), data.size(), &got);
        const std::wstring why = ok ? L"" : last_error_text(L"could not unpack it");
        CloseDecompressor(h);
        if (!ok) {
            error = why;
            return false;
        }
        data.resize(got);
    }
    if (data.size() != file.size || crc32(data.data(), data.size()) != file.crc) {
        error = L"it is damaged in Winzee Setup (its check does not match)";
        return false;
    }
    return write_new(target, data.data(), data.size(), error);
}

bool copy_prefix(const std::wstring& source, std::uint64_t bytes, const std::wstring& target, std::wstring& error)
{
    if (bytes > (std::uint64_t)SIZE_MAX / 2) {
        error = L"it is too large";
        return false;
    }
    std::vector<BYTE> data((size_t)bytes);
    {
        const File in(source, false);
        if (!in.ok() || (!data.empty() && !in.read_at(0, data.data(), data.size()))) {
            error = last_error_text(L"could not read it");
            return false;
        }
    }
    return write_new(target, data.data(), data.size(), error);
}

} // namespace setup
} // namespace wz
