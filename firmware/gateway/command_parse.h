// Parser for the command document the web backend writes to Firebase Realtime Database
// (<db>/command.json). Two shapes exist:
//   {"action":"capture","timestamp":1796632891775}
//   {"action":"move","percent":45.5,"timestamp":1796632895123}
// and "null" when no command has been written. Pure C, no Arduino dependency, unit-tested
// on a PC (firmware/tests/command_test.cpp).
#ifndef MS_COMMAND_PARSE_H
#define MS_COMMAND_PARSE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum MsCmdAction { MS_CMD_CAPTURE = 1, MS_CMD_MOVE = 2 };

enum MsCmdParse {
  MS_CMD_PARSE_OK = 0,
  MS_CMD_PARSE_EMPTY = 1,   // "null", empty body: no command stored
  MS_CMD_PARSE_BAD = 2,     // not a command document, no/zero timestamp, unknown action, bad percent
};

struct MsCommand {
  int action;               // MsCmdAction
  float percent;            // only for MS_CMD_MOVE, 0..100
  uint64_t timestamp;       // milliseconds since epoch (> 0): larger than 32 bits
};

// Returns a pointer just after the ':' that follows "key", or NULL when the key is absent.
static inline const char *ms_cmd_find_value(const char *json, const char *key) {
  char pat[24];
  size_t n = strlen(key);
  if (n + 3 > sizeof(pat)) return NULL;
  pat[0] = '"';
  memcpy(pat + 1, key, n);
  pat[n + 1] = '"';
  pat[n + 2] = '\0';
  const char *p = strstr(json, pat);
  if (!p) return NULL;
  p += n + 2;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  if (*p != ':') return NULL;
  p++;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  return p;
}

static inline int ms_parse_command(const char *json, MsCommand *out) {
  if (!json || !out) return MS_CMD_PARSE_BAD;
  const char *s = json;
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  if (*s == '\0' || strncmp(s, "null", 4) == 0) return MS_CMD_PARSE_EMPTY;
  if (*s != '{') return MS_CMD_PARSE_BAD;

  const char *ts = ms_cmd_find_value(s, "timestamp");
  if (!ts || *ts < '0' || *ts > '9') return MS_CMD_PARSE_BAD;
  char *end = NULL;
  unsigned long long t = strtoull(ts, &end, 10);
  if (end == ts || t == 0) return MS_CMD_PARSE_BAD;

  const char *act = ms_cmd_find_value(s, "action");
  if (!act || *act != '"') return MS_CMD_PARSE_BAD;
  act++;
  MsCommand c;
  c.percent = 0.0f;
  c.timestamp = (uint64_t)t;
  if (strncmp(act, "capture\"", 8) == 0) {
    c.action = MS_CMD_CAPTURE;
  } else if (strncmp(act, "move\"", 5) == 0) {
    c.action = MS_CMD_MOVE;
    const char *pc = ms_cmd_find_value(s, "percent");
    if (!pc) return MS_CMD_PARSE_BAD;
    char *pend = NULL;
    double v = strtod(pc, &pend);
    if (pend == pc || !(v >= 0.0 && v <= 100.0)) return MS_CMD_PARSE_BAD;  // also rejects NaN
    c.percent = (float)v;
  } else {
    return MS_CMD_PARSE_BAD;
  }
  *out = c;
  return MS_CMD_PARSE_OK;
}

// Rail position for a move command: percent of the usable width -> motor steps (clamped to 0..100 %).
static inline long ms_percent_to_steps(float percent, float width_mm, float steps_per_mm) {
  if (!(percent > 0.0f)) percent = 0.0f;  // also catches NaN
  if (percent > 100.0f) percent = 100.0f;
  return lroundf((percent / 100.0f) * width_mm * steps_per_mm);
}

#endif  // MS_COMMAND_PARSE_H
