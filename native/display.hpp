#pragma once
#include <string>

namespace display {
void begin(std::string socket);
void end();
void surface(const std::string& id);
int poll_frame();
bool send_line(const std::string& line);
void pointer(int x, int y, bool pressed);
}
