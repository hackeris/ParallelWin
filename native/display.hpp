#pragma once
#include <string>

namespace display {
void begin(std::string socket);
void end();
void surface(const std::string& id);
void resize(int width, int height);
int poll_frame();
bool send_line(const std::string& line);
const std::string& text_focus();
void pointer(int x, int y, int buttons);
}
