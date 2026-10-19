// How the layer is controlled and where it logs.
// System properties (adb shell setprop):
//   debug.ppt.trigger  changing it to a value other than "" or "0"
//                      captures the next frame
#pragma once

#include <string>

namespace ppt::platform {

std::string getProp(const char* name);
void logInfo(const char* format, ...) __attribute__((format(printf, 1, 2)));
void logError(const char* format, ...) __attribute__((format(printf, 1, 2)));

}
