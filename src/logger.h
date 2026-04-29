#pragma once
#include <Arduino.h>

// Match BlackWire logger.h macros exactly so patterns are consistent
#define ENABLE_LOG

#ifdef ENABLE_LOG
  #define LOG_INIT()        Serial.begin(115200)
  #define LOG_PRINT(x)      Serial.print(x)
  #define LOG_PRINTLN(x)    Serial.println(x)
  #define LOG_LOGF(...)     Serial.printf(__VA_ARGS__)
#else
  #define LOG_INIT()
  #define LOG_PRINT(x)
  #define LOG_PRINTLN(x)
  #define LOG_LOGF(...)
#endif
