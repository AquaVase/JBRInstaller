#pragma once
#include "installer.hpp"
#include <windows.h>

namespace jbr {
// Apply registry changes relative to a supplied hive so tests can use an isolated key.
void apply(HKEY hive, const Settings& settings, const std::filesystem::path& home,
    const std::wstring& major);
}
