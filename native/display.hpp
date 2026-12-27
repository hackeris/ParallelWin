#pragma once
#include <cstddef>
#include <string>

namespace display {
inline constexpr size_t kClipboardPayloadLimit = 64 * 1024;
void begin(std::string socket);
void end();
void surface(const std::string& id);
void resize(int width, int height);
int poll_frame();
bool send_line(const std::string& line);
const std::string& text_focus();
std::string request_clipboard(const std::string* text);
std::string take_clipboard_reply();
void pointer(int x, int y, int buttons);
}
