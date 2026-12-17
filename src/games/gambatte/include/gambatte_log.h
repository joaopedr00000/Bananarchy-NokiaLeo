#ifndef GAMBATTE_LOG_H
#define GAMBATTE_LOG_H

enum retro_log_level {
  RETRO_LOG_DEBUG = 0,
  RETRO_LOG_INFO,
  RETRO_LOG_WARN,
  RETRO_LOG_ERROR
};

static inline void gambatte_log(enum retro_log_level level, const char *format, ...) {
  (void)level;
  (void)format;
}

#endif
