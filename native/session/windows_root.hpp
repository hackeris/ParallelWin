#pragma once

#include <string>

enum class WindowsActivation { Failed, Installed, CleanupPending };

std::string windows_root(const std::string& home);
WindowsActivation activate_windows_root(const std::string& home, const std::string& staged, bool reinstall);
