// Host-side tests for command_parse.h. Build and run with firmware/tests/run_tests.sh.
#include <cmath>
#include <cstdio>
#include "../gateway/command_parse.h"

static int failures = 0;
#define CHECK(cond)                                                      \
  do {                                                                   \
    if (!(cond)) {                                                       \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond);                \
      failures++;                                                        \
    }                                                                    \
  } while (0)

int main() {
  MsCommand c;

  // The two documented shapes. The timestamps do not fit in 32 bits.
  CHECK(ms_parse_command("{\"action\": \"capture\", \"timestamp\": 1796632891775}", &c) == MS_CMD_PARSE_OK);
  CHECK(c.action == MS_CMD_CAPTURE && c.timestamp == 1796632891775ULL);

  CHECK(ms_parse_command("{\"action\": \"move\", \"percent\": 45.5, \"timestamp\": 1796632895123}", &c) ==
        MS_CMD_PARSE_OK);
  CHECK(c.action == MS_CMD_MOVE && c.percent > 45.49f && c.percent < 45.51f && c.timestamp == 1796632895123ULL);

  // Firebase returns keys alphabetically and without spaces.
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":0,\"timestamp\":1796632895123}", &c) == MS_CMD_PARSE_OK);
  CHECK(c.percent == 0.0f);
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":100,\"timestamp\":5}", &c) == MS_CMD_PARSE_OK);
  CHECK(c.percent == 100.0f);
  CHECK(ms_parse_command("{\"timestamp\":42,\"action\":\"capture\"}", &c) == MS_CMD_PARSE_OK);  // any key order
  CHECK(c.timestamp == 42);
  CHECK(ms_parse_command("  \n{\"action\":\"capture\",\"timestamp\":7}\n", &c) == MS_CMD_PARSE_OK);

  // No command stored.
  CHECK(ms_parse_command("null", &c) == MS_CMD_PARSE_EMPTY);
  CHECK(ms_parse_command("null\n", &c) == MS_CMD_PARSE_EMPTY);
  CHECK(ms_parse_command("", &c) == MS_CMD_PARSE_EMPTY);
  CHECK(ms_parse_command("   ", &c) == MS_CMD_PARSE_EMPTY);

  // Rejected: no timestamp, zero timestamp, negative, non-numeric, unknown action, bad percent.
  CHECK(ms_parse_command("{\"action\":\"capture\"}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"capture\",\"timestamp\":0}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"capture\",\"timestamp\":-5}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"capture\",\"timestamp\":\"123\"}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"reboot\",\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"capturex\",\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"move\",\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);          // no percent
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":101,\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":-1,\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":\"x\",\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"action\":\"move\",\"percent\":nan,\"timestamp\":9}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("<html>error</html>", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{\"error\":\"Permission denied\"}", &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command(NULL, &c) == MS_CMD_PARSE_BAD);
  CHECK(ms_parse_command("{}", NULL) == MS_CMD_PARSE_BAD);

  // Percent -> steps (300 mm rail, 80 steps/mm = 24000 steps full width).
  CHECK(ms_percent_to_steps(0.0f, 300.0f, 80.0f) == 0);
  CHECK(ms_percent_to_steps(100.0f, 300.0f, 80.0f) == 24000);
  CHECK(ms_percent_to_steps(50.0f, 300.0f, 80.0f) == 12000);
  CHECK(ms_percent_to_steps(45.5f, 300.0f, 80.0f) == 10920);
  CHECK(ms_percent_to_steps(150.0f, 300.0f, 80.0f) == 24000);   // clamped
  CHECK(ms_percent_to_steps(-10.0f, 300.0f, 80.0f) == 0);       // clamped
  CHECK(ms_percent_to_steps(NAN, 300.0f, 80.0f) == 0);

  // Full-step drive: 200 steps/rev over 40 mm/rev = 5 steps/mm, 1500 steps for 300 mm.
  CHECK(ms_percent_to_steps(100.0f, 300.0f, 5.0f) == 1500);
  CHECK(ms_percent_to_steps(50.0f, 300.0f, 5.0f) == 750);
  CHECK(ms_percent_to_steps(45.5f, 300.0f, 5.0f) == 683);   // 682.5 rounds up
  CHECK(ms_percent_to_steps(0.0f, 300.0f, 5.0f) == 0);

  if (failures == 0) std::printf("All command tests passed\n");
  else std::printf("%d command check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
}
