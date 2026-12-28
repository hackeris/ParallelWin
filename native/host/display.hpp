#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace display {
inline constexpr size_t kClipboardPayloadLimit = 64 * 1024;
void begin(std::string socket, const std::string& home);
void end();
void surface(const std::string& id);
void resize(int width, int height);
int poll_session();
void present_frame();
bool send_line(const std::string& line);
const std::string& text_focus();
uint32_t clipboard_revision();
std::string request_clipboard(const std::string* text, std::optional<uint32_t> revision = std::nullopt);
std::string take_clipboard_reply();
void pointer(int x, int y, int buttons);
}
