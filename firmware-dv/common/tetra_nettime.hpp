// The TETRA network time of a D-NWRK-BROADCAST (EN 300 392-2, 18.5.24): 24 bits, UTC in steps of 2 s from the start of
// the year; then sign (1: behind UTC) and 6 bits of local offset in quarters of an hour; 6 bits, the year from 2000;
// 11 reserved. On the M0, to set its clock
#pragma once
#include <cstdint>

namespace dv {

struct NetTime { uint16_t year; uint8_t month, day, hour, minute, second; };

inline uint32_t net_days(uint32_t y) { return y * 365U + (y + 3U) / 4U; }   // from 1-1-2000 to 1-1-(2000 + y), y < 100

// local time in seconds from 2000 (0: not valid). time: the first 24 bits; zone: the other 24
inline uint32_t net_time_seconds(uint32_t time, uint32_t zone)
{
  const uint32_t sign = (zone >> 23) & 1U, quarters = (zone >> 17) & 63U, year = (zone >> 11) & 63U;
  const uint32_t days = net_days(year + 1U) - net_days(year);
  if (year < 25U || year > 60U || quarters > 56U || time >= days * 43200U) return 0;
  const uint32_t s = net_days(year) * 86400U + time * 2U;
  return sign ? s - quarters * 900U : s + quarters * 900U;
}

inline uint32_t net_seconds(const NetTime& t)
{
  static const uint16_t M[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  const uint32_t y = t.year - 2000U;
  const uint32_t d = net_days(y) + M[(t.month - 1U) % 12U] + t.day - 1U + (t.month > 2U && !(y & 3U) ? 1U : 0U);
  return d * 86400U + t.hour * 3600U + t.minute * 60U + t.second;
}

inline NetTime net_date(uint32_t s)
{
  NetTime t{};
  uint32_t d = s / 86400U, y = d / 366U;
  s %= 86400U;
  while (net_days(y + 1U) <= d) y++;
  d -= net_days(y);
  static const uint8_t L[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  uint32_t m = 0;
  for (;; m++) { const uint32_t n = L[m] + (m == 1U && !(y & 3U) ? 1U : 0U); if (d < n) break; d -= n; }
  t.year = (uint16_t)(2000U + y); t.month = (uint8_t)(m + 1U); t.day = (uint8_t)(d + 1U);
  t.hour = (uint8_t)(s / 3600U); t.minute = (uint8_t)(s / 60U % 60U); t.second = (uint8_t)(s % 60U);
  return t;
}

}  // namespace dv
