#include "platform.h"
#include <android/log.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <cstdarg>
#include <cstdio>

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

static std::string processName() {
    char buffer[256] = {};
    FILE* file = std::fopen("/proc/self/cmdline", "r");
    if (!file) {
        return {};
    }
    std::fread(buffer, 1, sizeof(buffer) - 1, file);
    std::fclose(file);
    std::string name(buffer);
    name = name.substr(0, name.find(':'));
    return name.substr(name.find_last_of('/') + 1);
}

static bool ensureDir(const std::string& path) {
    struct stat status;
    if (stat(path.c_str(), &status) == 0) {
        return S_ISDIR(status.st_mode);
    }
    return mkdir(path.c_str(), 0775) == 0;
}

std::string outputDir() {
    std::string dir = getProp("dir");
    if (!dir.empty() && ensureDir(dir)) {
        return dir;
    }
    std::string package = processName();
    if (package.empty()) {
        return {};
    }
    for (const std::string& files : {"/storage/emulated/0/Android/data/" + package + "/files",
                                     "/data/data/" + package + "/files"}) {
        if (ensureDir(files) && ensureDir(files + "/ppt")) {
            return files + "/ppt";
        }
    }
    return {};
}

}
