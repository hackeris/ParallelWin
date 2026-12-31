#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};

bool round_trip(DWORD size)
{
    const auto name = L"\\\\.\\pipe\\PWMessage-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(size);
    Handle server{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                  1, size + 4096, size + 4096, 0, nullptr)};
    if (!server) return false;
    Handle client{CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (!client) return false;
    if (!ConnectNamedPipe(server.value, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return false;

    std::vector<std::uint8_t> message(size), received(size + 16);
    for (DWORD i = 0; i < size; ++i) message[i] = static_cast<std::uint8_t>(i % 251);
    constexpr std::array<std::uint8_t, 7> next = {97, 110, 111, 116, 104, 101, 114};
    DWORD transferred;
    if (!WriteFile(client.value, message.data(), size, &transferred, nullptr) || transferred != size ||
        !WriteFile(client.value, next.data(), static_cast<DWORD>(next.size()), &transferred, nullptr) ||
        transferred != next.size()) return false;

    DWORD queued = 0, left = 0;
    const BOOL peeked = PeekNamedPipe(server.value, received.data(), static_cast<DWORD>(received.size()),
                                     &transferred, &queued, &left);
    const bool peeked_record = peeked && transferred == size && queued == size + next.size() && !left &&
                               std::equal(message.begin(), message.end(), received.begin());
    std::printf("peeked_record=%d\n", peeked_record);

    const DWORD first = size / 2;
    const BOOL read = ReadFile(server.value, received.data(), first, &transferred, nullptr);
    const DWORD error = read ? 0 : GetLastError();
    DWORD remaining = 0;
    const BOOL peek = PeekNamedPipe(server.value, nullptr, 0, nullptr, &remaining, nullptr);
    std::printf("size=%lu first_read=%d error=%lu bytes=%lu pending=%lu\n",
                size, read, error, transferred, remaining);
    if (read || error != ERROR_MORE_DATA || transferred != first || !peek ||
        remaining != size - first + next.size()) return false;

    if (!ReadFile(server.value, received.data() + first, size - first + 16, &transferred, nullptr) ||
        transferred != size - first ||
        !std::equal(message.begin(), message.end(), received.begin())) return false;

    if (!ReadFile(server.value, received.data(), static_cast<DWORD>(received.size()), &transferred, nullptr) ||
        transferred != next.size() ||
        !std::equal(next.begin(), next.end(), received.begin())) return false;

    return DisconnectNamedPipe(server.value) && peeked_record;
}

}  // namespace

int main()
{
    bool passed = true;
    for (DWORD size : {6, 512, 16384}) passed = round_trip(size) && passed;
    return passed ? 0 : 1;
}
