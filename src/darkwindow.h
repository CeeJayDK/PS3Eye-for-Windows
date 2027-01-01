// The window that asks which modes to capture dark frames for, with what is saved already.
#pragma once
#include <windows.h>
#include <string>
#include "tasks.h"

namespace ps3eye {
DarkModes chooseDark(HWND parent, const std::wstring &camera, const std::wstring &name, int width, int fps);  // in the order to capture them; empty: none. width, fps: the mode shown now
}
