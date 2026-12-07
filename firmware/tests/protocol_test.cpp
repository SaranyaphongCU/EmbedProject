// Host-side tests for protocol.h and the pure part of ultrasonic_isr.h.
// Build and run with firmware/tests/run_tests.sh. No board needed.
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../gateway/protocol.h"
#include "../node/ultrasonic_isr.h"

static int failures = 0;
#define CHECK(cond)                                                      \
  do {                                                                   \
    if (!(cond)) {                                                       \
      std::printf("FAIL line %d: %s\n", __LINE__, #cond);                \
      failures++;                                                        \
    }                                                                    \
  } while (0)

static MsTelemetry sample() {
  MsTelemetry t;
  std::memset(&t, 0, sizeof(t));
  std::strcpy(t.node_id, "node-01");
  t.node_rssi = -61;
  t.temperature = 27.5f;
  t.humidity = 55.25f;
  t.distance = 12.5f;
  t.smoke = 1234;
  t.ldr = 3000;
  t.status_flags = 0;
  return t;
}

int main() {
  // CRC check value from the CRC-16/CCITT-FALSE catalogue.
  CHECK(ms_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
  CHECK(sizeof(MsTelemetry) == 34);
  CHECK(MS_FRAME_SIZE == 42);

  // Round trip.
  MsTelemetry in = sample(), out;
  uint8_t frame[64];
  uint16_t seq = 0;
  CHECK(ms_encode(&in, 513, frame, sizeof(frame)) == MS_FRAME_SIZE);
  CHECK(ms_decode(frame, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_OK);
  CHECK(seq == 513);
  CHECK(std::strcmp(out.node_id, "node-01") == 0);
  CHECK(out.node_rssi == -61);
  CHECK(out.temperature == 27.5f && out.humidity == 55.25f && out.distance == 12.5f);
  CHECK(out.smoke == 1234 && out.ldr == 3000 && out.status_flags == 0);

  // Buffer too small.
  CHECK(ms_encode(&in, 1, frame, MS_FRAME_SIZE - 1) == 0);

  // Flipping any single byte must be rejected (magic, version, length or CRC).
  for (size_t i = 0; i < MS_FRAME_SIZE; i++) {
    uint8_t bad[64];
    std::memcpy(bad, frame, MS_FRAME_SIZE);
    bad[i] ^= 0x01;
    CHECK(ms_decode(bad, MS_FRAME_SIZE, &out, &seq) != MS_DECODE_OK);
  }
  // Flipping any single bit of any byte of the payload must be caught by the CRC.
  for (size_t i = 0; i < MS_FRAME_SIZE; i++) {
    for (int b = 0; b < 8; b++) {
      uint8_t bad[64];
      std::memcpy(bad, frame, MS_FRAME_SIZE);
      bad[i] ^= (uint8_t)(1 << b);
      CHECK(ms_decode(bad, MS_FRAME_SIZE, &out, &seq) != MS_DECODE_OK);
    }
  }

  // Wrong length, including the old 33-byte unprotected record.
  CHECK(ms_decode(frame, MS_FRAME_SIZE - 1, &out, &seq) == MS_DECODE_BAD_LEN);
  CHECK(ms_decode(frame, 33, &out, &seq) == MS_DECODE_BAD_LEN);
  CHECK(ms_decode(frame, 0, &out, &seq) == MS_DECODE_BAD_LEN);
  CHECK(ms_decode(NULL, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_BAD_LEN);

  // Specific rejections.
  {
    uint8_t f[64];
    std::memcpy(f, frame, MS_FRAME_SIZE);
    f[0] = 'X';
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_BAD_MAGIC);
    std::memcpy(f, frame, MS_FRAME_SIZE);
    f[2] = 2;
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_BAD_VERSION);
    std::memcpy(f, frame, MS_FRAME_SIZE);
    f[5] = 33;
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_BAD_PAYLOAD_LEN);
    std::memcpy(f, frame, MS_FRAME_SIZE);
    f[MS_FRAME_SIZE - 1] ^= 0xFF;
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_BAD_CRC);
  }

  // A node_id without a terminator is forced to end at 15 characters, even when
  // the sender computed a valid CRC over it.
  {
    MsTelemetry t = sample();
    std::memset(t.node_id, 'A', MS_NODE_ID_LEN);
    uint8_t f[64];
    ms_encode(&t, 7, f, sizeof(f));
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_OK);
    CHECK(std::strlen(out.node_id) == MS_NODE_ID_LEN - 1);
  }

  // Failure flags and NaN survive the trip.
  {
    MsTelemetry t = sample();
    t.status_flags = MS_FLAG_DHT_FAIL | MS_FLAG_DIST_FAIL;
    t.temperature = NAN;
    t.humidity = NAN;
    t.distance = -1.0f;
    uint8_t f[64];
    ms_encode(&t, 9, f, sizeof(f));
    CHECK(ms_decode(f, MS_FRAME_SIZE, &out, &seq) == MS_DECODE_OK);
    CHECK(out.status_flags == 3);
    CHECK(std::isnan(out.temperature) && std::isnan(out.humidity));
    CHECK(out.distance == -1.0f);
  }

  // Sequence tracking: retry dropped, gaps counted, reboot not locked out.
  {
    MsSeqTracker s;
    ms_seq_init(&s);
    CHECK(ms_seq_check(&s, "node-01", 100) == MS_SEQ_NEW);
    CHECK(ms_seq_check(&s, "node-01", 100) == MS_SEQ_DUPLICATE);  // retry
    CHECK(ms_seq_check(&s, "node-01", 101) == MS_SEQ_NEW);
    CHECK(ms_seq_check(&s, "node-01", 104) == MS_SEQ_NEW);        // 102, 103 lost
    CHECK(s.nodes[0].lost == 2);
    CHECK(s.nodes[0].duplicates == 1);
    CHECK(ms_seq_check(&s, "node-01", 5) == MS_SEQ_NEW);          // node rebooted
    CHECK(ms_seq_check(&s, "node-01", 6) == MS_SEQ_NEW);
    // wrap-around 65535 -> 0 is one step, not a gap
    CHECK(ms_seq_check(&s, "node-02", 65535) == MS_SEQ_NEW);
    CHECK(ms_seq_check(&s, "node-02", 0) == MS_SEQ_NEW);
    CHECK(s.nodes[1].lost == 0);
    // nodes are independent
    CHECK(ms_seq_check(&s, "node-02", 0) == MS_SEQ_DUPLICATE);
    CHECK(ms_seq_check(&s, "node-01", 7) == MS_SEQ_NEW);
    // table limit
    MsSeqTracker full;
    ms_seq_init(&full);
    char id[16];
    for (int i = 0; i < MS_MAX_NODES; i++) {
      std::snprintf(id, sizeof(id), "n%d", i);
      CHECK(ms_seq_check(&full, id, 1) == MS_SEQ_NEW);
    }
    CHECK(ms_seq_check(&full, "extra", 1) == MS_SEQ_TABLE_FULL);
    CHECK(ms_seq_check(&full, "n3", 2) == MS_SEQ_NEW);  // known nodes still work
  }

  // Token comparison.
  CHECK(ms_token_ok("abc123", "abc123") == 1);
  CHECK(ms_token_ok("abc124", "abc123") == 0);
  CHECK(ms_token_ok("abc12", "abc123") == 0);
  CHECK(ms_token_ok("abc1234", "abc123") == 0);
  CHECK(ms_token_ok("", "abc123") == 0);
  CHECK(ms_token_ok(NULL, "abc123") == 0);
  CHECK(ms_token_ok("", "") == 0);          // unset secret never authenticates
  CHECK(ms_token_ok("anything", "") == 0);
  CHECK(ms_token_ok("abc123", NULL) == 0);

  // Ultrasonic conversion.
  CHECK(std::fabs(ms_echo_us_to_cm(583) - 10.0f) < 0.05f);   // 583 us ~ 10 cm
  CHECK(ms_echo_us_to_cm(0) == -1.0f);
  CHECK(ms_echo_us_to_cm(100) == -1.0f);                      // below minimum range
  CHECK(ms_echo_us_to_cm(MS_ECHO_TIMEOUT_US) == -1.0f);
  CHECK(ms_echo_us_to_cm(MS_ECHO_TIMEOUT_US + 1000) == -1.0f);
  CHECK(ms_echo_us_to_cm(116) > 1.9f);

  if (failures == 0) std::printf("All tests passed\n");
  else std::printf("%d check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
}
