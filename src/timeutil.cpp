// =============================================================================
// timeutil.cpp  -  Hora do sistema: fonte unica e formatos
// =============================================================================
#include "timeutil.h"

#include <time.h>

#include "rtc.h"

// "Relogio valido" = depois de 14/11/2023.
static const time_t VALID_TIME_MIN = 1700000000;

uint32_t timeNowEpoch() {
  time_t now = time(nullptr);
  if (now > VALID_TIME_MIN) return (uint32_t)now;

  // Sem NTP ainda: tenta o RTC (so serve se ele guarda a hora, ex.: com
  // bateria). O RTC guarda horario de Brasilia; mktime() usa o fuso TZ=BRT3
  // definido no boot (main.cpp) para converter em epoch UTC.
  RtcDateTime r;
  if (rtcRead(r) && r.year >= 2024) {
    struct tm t = {};
    t.tm_year = r.year - 1900;
    t.tm_mon = r.month - 1;
    t.tm_mday = r.day;
    t.tm_hour = r.hour;
    t.tm_min = r.minute;
    t.tm_sec = r.second;
    t.tm_isdst = 0;
    time_t e = mktime(&t);
    if (e > VALID_TIME_MIN) return (uint32_t)e;
  }
  return 0;
}

String timeFormatLocal(uint32_t epoch) {
  time_t t = (time_t)epoch;
  struct tm tm;
  localtime_r(&t, &tm);  // ja convertido para o fuso TZ=BRT3
  char buf[24];
  snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
           tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return String(buf);
}

uint32_t timeParseLocal(const char *text) {
  if (text == nullptr) return 0;
  int y, mo, d, h, mi, s;
  if (sscanf(text, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
  if (y < 2024 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
  struct tm t = {};
  t.tm_year = y - 1900;
  t.tm_mon = mo - 1;
  t.tm_mday = d;
  t.tm_hour = h;
  t.tm_min = mi;
  t.tm_sec = s;
  t.tm_isdst = 0;
  time_t e = mktime(&t);
  return e > 0 ? (uint32_t)e : 0;
}
