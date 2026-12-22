// The files packed into winzee_setup.exe itself (package\pack_setup.py
// appends them after the exe's end; its docstring has the layout). A setup
// that carries them installs from them; one that carries none installs from
// the files beside it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wz {
namespace setup {

struct PackedFile
{
    std::wstring  name;
    std::uint32_t method = 0;   // 0 stored, else COMPRESS_ALGORITHM_* (4 XPRESS_HUFF, 5 LZMS)
    std::uint64_t offset = 0;   // in the exe
    std::uint64_t packed = 0;   // bytes in the exe
    std::uint64_t size   = 0;   // bytes unpacked
    std::uint32_t crc    = 0;   // CRC-32 of the unpacked bytes
};

struct Pack
{
    bool                    present  = false;   // the exe ends with a pack's trailer
    std::wstring            error;              // present but unreadable: why
    std::uint64_t           exe_size = 0;       // the exe's own bytes, before the pack
    std::vector<PackedFile> files;

    const PackedFile* find(const wchar_t* name) const;
};

// What `exe` carries. Reads only its trailer and index.
Pack read_pack(const std::wstring& exe);

// One packed file out of `exe`, unpacked and checked (size, CRC-32), written
// to `target`, which must not exist. False with `error` set, nothing left at
// `target`, when it could not be.
bool extract(const std::wstring& exe, const PackedFile& file, const std::wstring& target, std::wstring& error);

// The first `bytes` of `source` written to `target` (the setup exe without
// its pack), which must not exist.
bool copy_prefix(const std::wstring& source, std::uint64_t bytes, const std::wstring& target, std::wstring& error);

} // namespace setup
} // namespace wz
