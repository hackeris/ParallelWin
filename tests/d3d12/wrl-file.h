// The MinGW SDK supplies ComPtr but lacks WRL's scoped file handle.
// Only this small part of WRL is needed to load the compiled shaders.
#pragma once
#include <windows.h>
#include <wrl.h>

namespace Microsoft::WRL::Wrappers {
class FileHandle final {
    HANDLE file;

public:
    explicit FileHandle(HANDLE handle) : file(handle) {}
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    ~FileHandle() {
        if (file && file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    HANDLE Get() const { return file; }
};
} // namespace Microsoft::WRL::Wrappers
