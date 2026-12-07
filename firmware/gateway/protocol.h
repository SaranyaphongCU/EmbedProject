// MagicShelf node -> gateway wire protocol (ESP-NOW payload), plus two small
// security helpers shared by the gateway and camera.
//
// This file is deliberately free of Arduino headers so it compiles on a PC and
// is covered by firmware/tests/run_tests.sh. The copies in gateway/, node/ and
// camera/ must stay byte-identical; the test script checks that.
//
// Frame layout (little-endian, 42 bytes):
//   0   'M' 'S'          magic
//   2   version          1
//   3   seq (u16)        per-node counter; a retry re-sends the same seq
//   5   payload_len      34
//   6   MsTelemetry      34 bytes
//   40  crc16 (u16)      CRC-16/CCITT-FALSE over bytes 0..39
#ifndef MS_PROTOCOL_H
#define MS_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define MS_MAGIC0 'M'
#define MS_MAGIC1 'S'
#define MS_PROTO_VERSION 1
#define MS_NODE_ID_LEN 16

#define MS_FLAG_DHT_FAIL  0x01  // DHT22 gave NaN: temperature/humidity are not valid
#define MS_FLAG_DIST_FAIL 0x02  // ultrasonic echo timed out: distance is not valid

#pragma pack(push, 1)
typedef struct {
  char node_id[MS_NODE_ID_LEN];  // NUL-terminated
  int8_t node_rssi;
  float temperature;             // deg C   (NaN when MS_FLAG_DHT_FAIL)
  float humidity;                // %       (NaN when MS_FLAG_DHT_FAIL)
  float distance;                // cm      (-1 when MS_FLAG_DIST_FAIL)
  uint16_t smoke;                // smoke: raw ADC 0..4095; ldr: digital 0/1 (LM393 DO)
  uint16_t ldr;                  // smoke: raw ADC 0..4095; ldr: digital 0/1 (LM393 DO)
  uint8_t status_flags;
} MsTelemetry;

typedef struct {
  uint8_t magic[2];
  uint8_t version;
  uint16_t seq;
  uint8_t payload_len;
} MsHeader;
#pragma pack(pop)

#define MS_FRAME_SIZE (sizeof(MsHeader) + sizeof(MsTelemetry) + 2)

// Compile-time layout checks (work in C and C++ without static_assert).
typedef char ms_check_telemetry_size[(sizeof(MsTelemetry) == 34) ? 1 : -1];
typedef char ms_check_header_size[(sizeof(MsHeader) == 6) ? 1 : -1];

typedef enum {
  MS_DECODE_OK = 0,
  MS_DECODE_BAD_LEN,
  MS_DECODE_BAD_MAGIC,
  MS_DECODE_BAD_VERSION,
  MS_DECODE_BAD_PAYLOAD_LEN,
  MS_DECODE_BAD_CRC
} MsDecodeResult;

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final xor.
// Check value for "123456789" is 0x29B1.
static inline uint16_t ms_crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

// Writes one frame to out. Returns MS_FRAME_SIZE, or 0 when cap is too small.
static inline size_t ms_encode(const MsTelemetry *t, uint16_t seq, uint8_t *out, size_t cap) {
  if (cap < MS_FRAME_SIZE) return 0;
  MsHeader h;
  h.magic[0] = MS_MAGIC0;
  h.magic[1] = MS_MAGIC1;
  h.version = MS_PROTO_VERSION;
  h.seq = seq;
  h.payload_len = (uint8_t)sizeof(MsTelemetry);
  memcpy(out, &h, sizeof(h));
  memcpy(out + sizeof(h), t, sizeof(MsTelemetry));
  uint16_t crc = ms_crc16(out, sizeof(h) + sizeof(MsTelemetry));
  out[MS_FRAME_SIZE - 2] = (uint8_t)(crc & 0xFF);
  out[MS_FRAME_SIZE - 1] = (uint8_t)(crc >> 8);
  return MS_FRAME_SIZE;
}

// Validates one received frame. On MS_DECODE_OK, *t and *seq are filled in.
static inline MsDecodeResult ms_decode(const uint8_t *in, size_t len, MsTelemetry *t, uint16_t *seq) {
  if (in == NULL || len != MS_FRAME_SIZE) return MS_DECODE_BAD_LEN;
  if (in[0] != MS_MAGIC0 || in[1] != MS_MAGIC1) return MS_DECODE_BAD_MAGIC;
  if (in[2] != MS_PROTO_VERSION) return MS_DECODE_BAD_VERSION;
  if (in[5] != sizeof(MsTelemetry)) return MS_DECODE_BAD_PAYLOAD_LEN;
  uint16_t want = (uint16_t)(in[MS_FRAME_SIZE - 2] | ((uint16_t)in[MS_FRAME_SIZE - 1] << 8));
  if (ms_crc16(in, MS_FRAME_SIZE - 2) != want) return MS_DECODE_BAD_CRC;
  MsHeader h;
  memcpy(&h, in, sizeof(h));
  memcpy(t, in + sizeof(h), sizeof(MsTelemetry));
  t->node_id[MS_NODE_ID_LEN - 1] = '\0';  // never trust a terminator from the air
  *seq = h.seq;
  return MS_DECODE_OK;
}

// ---- per-node sequence tracking (drops retries, counts gaps) ----------------
#define MS_MAX_NODES 8

typedef struct {
  char id[MS_NODE_ID_LEN];
  uint16_t last_seq;
  uint8_t used;
  uint32_t received;
  uint32_t duplicates;
  uint32_t lost;  // approximate: a node reboot restarts the counter and can add noise
} MsNodeSeq;

typedef struct {
  MsNodeSeq nodes[MS_MAX_NODES];
} MsSeqTracker;

typedef enum { MS_SEQ_NEW = 0, MS_SEQ_DUPLICATE, MS_SEQ_TABLE_FULL } MsSeqResult;

static inline void ms_seq_init(MsSeqTracker *s) { memset(s, 0, sizeof(*s)); }

// A frame with the same seq as the last accepted one is a retry (the node saw a
// failed send callback although the frame did arrive) and is dropped. Any other
// seq is accepted, so a rebooted node is never locked out.
static inline MsSeqResult ms_seq_check(MsSeqTracker *s, const char *id, uint16_t seq) {
  MsNodeSeq *slot = NULL;
  for (int i = 0; i < MS_MAX_NODES; i++) {
    if (s->nodes[i].used && strncmp(s->nodes[i].id, id, MS_NODE_ID_LEN) == 0) {
      slot = &s->nodes[i];
      break;
    }
  }
  if (slot == NULL) {
    for (int i = 0; i < MS_MAX_NODES; i++) {
      if (!s->nodes[i].used) {
        slot = &s->nodes[i];
        memset(slot, 0, sizeof(*slot));
        strncpy(slot->id, id, MS_NODE_ID_LEN - 1);
        slot->used = 1;
        slot->last_seq = seq;
        slot->received = 1;
        return MS_SEQ_NEW;
      }
    }
    return MS_SEQ_TABLE_FULL;
  }
  uint16_t diff = (uint16_t)(seq - slot->last_seq);
  if (diff == 0) {
    slot->duplicates++;
    return MS_SEQ_DUPLICATE;
  }
  if (diff < 0x8000) slot->lost += (uint32_t)(diff - 1);
  slot->last_seq = seq;
  slot->received++;
  return MS_SEQ_NEW;
}

// ---- shared-token check -----------------------------------------------------
// Compares a received token with the configured one in time that depends only
// on the configured token's length. An empty configured token never matches,
// so a forgotten secrets.h cannot leave an endpoint open.
static inline int ms_token_ok(const char *received, const char *expected) {
  if (received == NULL || expected == NULL) return 0;
  size_t le = strlen(expected);
  if (le == 0) return 0;
  size_t lr = strlen(received);
  unsigned char diff = (unsigned char)(lr != le);
  for (size_t i = 0; i < le; i++) {
    unsigned char r = (i < lr) ? (unsigned char)received[i] : 0;
    diff |= (unsigned char)(r ^ (unsigned char)expected[i]);
  }
  return diff == 0;
}

#endif  // MS_PROTOCOL_H
