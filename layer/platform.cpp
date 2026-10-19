#include "platform.h"
#include <android/log.h>
#include <sys/system_properties.h>
#include <cstdarg>

namespace ppt::platform {

std::string getProp(const char* name) {
    std::string key = std::string("debug.ppt.") + name;
    char value[PROP_VALUE_MAX] = {};
    int length = __system_property_get(key.c_str(), value);
    return length > 0 ? std::string(value, length) : std::string();
}

static void logLine(int priority, const char* format, va_list arguments) {
    __android_log_vprint(priority, "ppt", format, arguments);
}

void logInfo(const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    logLine(ANDROID_LOG_INFO, format, arguments);
    va_end(arguments);
}

void logError(const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    logLine(ANDROID_LOG_ERROR, format, arguments);
    va_end(arguments);
}

}
