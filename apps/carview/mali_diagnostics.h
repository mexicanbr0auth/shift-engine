#pragma once

#include <cstdio>
#include <cstdlib>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace carview {

inline bool mali_diagnostics_enabled() {
  const char* value = std::getenv("SHIFT_MALI_DIAGNOSTICS");
  return value && *value == '1';
}

template <typename... Args>
void mali_log(const char* format, Args... args) {
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "MaliCompat", format, args...);
#else
  char message[1024];
  std::snprintf(message, sizeof(message), format, args...);
  std::fprintf(stderr, "[MaliCompat] %s\n", message);
#endif
}

}  // namespace carview
