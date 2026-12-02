// TeeLog.h - one output, two destinations.
//
// `out` is a Print object, exactly like `Serial`, so it has print/println/printf.
// Every character written to it goes to the USB serial port AND into a ring buffer
// that the web page reads. Like a T-junction in a pipe ("tee").
//
// The ring buffer keeps the most recent LOG_SIZE characters. `logTotal` counts every
// character ever written, so a reader can say "give me everything after position N".

#pragma once
#include <Arduino.h>
#include <freertos/semphr.h>

const size_t LOG_SIZE = 4096;

static char              logBuf[LOG_SIZE];
static uint32_t          logTotal = 0;        // characters written since boot
static SemaphoreHandle_t logLock  = nullptr;  // the BLE task and loop() both print

void logBegin() {
  logLock = xSemaphoreCreateMutex();
}

void logAppend(const uint8_t* data, size_t n) {
  if (!logLock) return;
  xSemaphoreTake(logLock, portMAX_DELAY);
  for (size_t i = 0; i < n; i++) logBuf[(logTotal + i) % LOG_SIZE] = (char)data[i];
  logTotal += n;
  xSemaphoreGive(logLock);
}

// Copy everything written after position `from` into dst (which must hold LOG_SIZE chars).
// Returns the number of chars copied. *next = position to ask for next time.
// *restarted = true if `from` is in the future, i.e. the ESP32 rebooted since the
// page last asked: the page should clear its screen.
size_t logRead(uint32_t from, char* dst, uint32_t* next, bool* restarted) {
  *restarted = false;
  if (!logLock) { *next = 0; return 0; }
  xSemaphoreTake(logLock, portMAX_DELAY);
  uint32_t total  = logTotal;
  uint32_t oldest = (total > LOG_SIZE) ? total - LOG_SIZE : 0;
  if (from > total) { *restarted = true; from = oldest; }
  if (from < oldest) from = oldest;            // the page fell behind: skip what was lost
  size_t n = total - from;
  for (size_t i = 0; i < n; i++) dst[i] = logBuf[(from + i) % LOG_SIZE];
  xSemaphoreGive(logLock);
  *next = total;
  return n;
}

class TeePrint : public Print {
public:
  size_t write(uint8_t c) override {
    Serial.write(c);
    logAppend(&c, 1);
    return 1;
  }
  size_t write(const uint8_t* buf, size_t n) override {
    Serial.write(buf, n);
    logAppend(buf, n);
    return n;
  }
};

static TeePrint out;
