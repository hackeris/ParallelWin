#pragma once

#include <string>

std::string windows_root(const std::string& home);
bool activate_windows_root(const std::string& home, const std::string& staged);
