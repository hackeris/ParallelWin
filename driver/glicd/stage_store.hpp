// Private disk backing for GL stage bytecode. Only exact, validated
// compiler inputs can hit. A missing, stale or busy file is a normal miss.
#pragma once
#include <array>
#include <bcrypt.h>
#include <shlobj.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace gl {
class StageStore {
    using Digest = std::array<BYTE, 32>;
    struct Header { DWORD size; Digest check, input; };
    static_assert(sizeof(Header) == 68);
    // One bucket per initial digest byte. No global index, file handles
    // or bytecode mappings survive a lookup. At most 16 MiB on disk.
    static constexpr DWORD limit = 64 * 1024;
    std::wstring path;
    Digest input{};
    bool damaged = false;

    static bool digest(const void* p, size_t n, Digest& to) {
        return n <= MAXDWORD && BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            static_cast<PUCHAR>(const_cast<void*>(p)), ULONG(n), to.data(), ULONG(to.size())));
    }
    static std::wstring directory() {
        // A process may override LOCALAPPDATA. Use the shell's per-user
        // path and decline redirected locations on shared volumes.
        WCHAR local[MAX_PATH]{}, windows[MAX_PATH]{};
        if (SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_DONT_VERIFY,
                             nullptr, SHGFP_TYPE_CURRENT, local) != S_OK) return {};
        const auto n = GetWindowsDirectoryW(windows, MAX_PATH);
        if (n < 3 || n >= MAX_PATH || local[0] != windows[0] ||
            local[1] != ':' || local[2] != '\\' || wcslen(local) > MAX_PATH - 32 ||
            (GetFileAttributesW(local) & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        std::wstring dir = std::wstring(local) + L"\\PntGLCache";
        if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
        if (GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return {};
        return dir;
    }

    HANDLE open(bool write, DWORD& size) const {
        const auto file = CreateFileW(path.c_str(), write ? GENERIC_WRITE | FILE_READ_ATTRIBUTES : GENERIC_READ,
            write ? 0 : FILE_SHARE_READ, nullptr, write ? OPEN_ALWAYS : OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return file;
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file, &info) || info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            info.nFileSizeHigh || info.nFileSizeLow > limit) {
            CloseHandle(file);
            return INVALID_HANDLE_VALUE;
        }
        size = info.nFileSizeLow;
        return file;
    }

    static void stamp(std::string& key, const IMAGE_DOS_HEADER* dos) {
        const auto image = reinterpret_cast<const BYTE*>(dos);
        const auto& pe = *reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);
        // Reproducible PE builds store an image tag in TimeDateStamp.
        const DWORD build[] = {pe.FileHeader.Machine, pe.FileHeader.TimeDateStamp,
                               pe.OptionalHeader.SizeOfImage, pe.OptionalHeader.CheckSum};
        key.append(reinterpret_cast<const char*>(build), sizeof build);
    }

public:
    StageStore(const std::string& source, const char* entry, const char* kind, UINT flags, UINT flags2) {
        if (source.size() > (1u << 20)) return;
        static const auto dir = directory();
        if (dir.empty()) return;
        static const auto compiler = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleW(L"d3dcompiler_47.dll"));
        if (!compiler) return;
        // Version the format and both binaries, then include every input to
        // D3DCompile. Hash source in place to bound temporary memory.
        const DWORD options[] = {1, flags, flags2};
        std::string key(reinterpret_cast<const char*>(options), sizeof options);
        stamp(key, &__ImageBase);
        stamp(key, compiler);
        key.append(kind).push_back(0);
        key.append(entry).push_back(0);
        Digest hlsl;
        if (!digest(source.data(), source.size(), hlsl)) return;
        key.append(reinterpret_cast<const char*>(hlsl.data()), hlsl.size());
        if (!digest(key.data(), key.size(), input)) return;
        path = dir + L"\\" + std::to_wstring(input[0]) + L".bin";
    }

    Com<ID3DBlob> load() {
        if (path.empty()) return {};
        DWORD size, read;
        HANDLE file = open(false, size);
        if (file == INVALID_HANDLE_VALUE) return {};
        std::vector<BYTE> bytes(size);
        const bool ok = !bytes.empty() && ReadFile(file, bytes.data(), size, &read, nullptr) && read == size;
        CloseHandle(file);
        if (!ok) return {};
        for (size_t off = 0; off < size;) {
            Header h;
            if (size - off < sizeof h) { damaged = true; return {}; }
            memcpy(&h, bytes.data() + off, sizeof h);
            off += sizeof h;
            if (h.size < 32 || h.size > size - off) { damaged = true; return {}; }
            if (h.input == input) {
                const BYTE* code = bytes.data() + off;
                Digest check;
                DWORD total;
                memcpy(&total, code + 24, sizeof total);
                if (memcmp(code, "DXBC", 4) || total != h.size ||
                    !digest(code - sizeof input, h.size + sizeof input, check) || check != h.check) {
                    damaged = true;
                    return {};
                }
                Com<ID3DBlob> blob;
                if (FAILED(D3DCreateBlob(h.size, blob.put())) || !blob) return {};
                memcpy(blob->GetBufferPointer(), code, h.size);
                return blob;
            }
            off += h.size;
        }
        return {};
    }

    void save(ID3DBlob* blob) const {
        if (path.empty() || !blob || blob->GetBufferSize() > limit - sizeof(Header)) return;
        Header h{DWORD(blob->GetBufferSize()), {}, input};
        std::vector<BYTE> bytes(sizeof h + h.size);
        BYTE* code = bytes.data() + sizeof h;
        memcpy(code, blob->GetBufferPointer(), h.size);
        memcpy(code - sizeof input, input.data(), sizeof input);
        if (!digest(code - sizeof input, h.size + sizeof input, h.check)) return;
        memcpy(bytes.data(), &h, sizeof h);
        // An exclusive writer either appends one record or starts a new
        // bucket. A short write is detected by the next reader.
        DWORD old, written;
        HANDLE file = open(true, old);
        if (file == INVALID_HANDLE_VALUE) return;
        const bool reset = damaged || old > limit - bytes.size();
        if (reset ? SetEndOfFile(file) : SetFilePointer(file, old, nullptr, FILE_BEGIN) == old)
            WriteFile(file, bytes.data(), DWORD(bytes.size()), &written, nullptr);
        CloseHandle(file);
    }
};
} // namespace gl
