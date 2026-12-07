// Temperature and humidity sensors: settings, alert rules, Thai alert messages and the simulator.
// Everything you may want to change is in the "settings" block at the top.

// ---------- settings ----------
// true  = readings are made up by the simulator below (no real sensor needed).
// false = readings come from fetchReadings() at the bottom of this file. Wire that up first, or both
//         sensors show as offline.
export const USE_SIMULATED_SENSORS = false;

export type SensorId = "temp" | "humidity" | "smoke";
export type SensorInfo = { id: SensorId; name: string };

// The shelf has one temperature sensor and one humidity sensor. Each is judged (and can go offline) on its own.
export const SENSORS: SensorInfo[] = [
  { id: "temp", name: "อุณหภูมิ" },
  { id: "humidity", name: "ความชื้น" },
  { id: "smoke", name: "ควัน" },
];

export const LIMITS = {
  tempSafe: [20, 28], // °C: outside this is a warning
  tempDanger: [16, 32], // °C: outside this is danger
  humiditySafe: [40, 60], // %RH
  humidityDanger: [30, 70], // %RH
  // Smoke sensor, raw 12-bit ADC value (0-4095, higher = more smoke). These are starting values: look at the
  // N column of the sheet in clean air and set smokeWarn a good margin above it.
  smokeWarn: 1500,
  smokeDanger: 2500,
  smokeScaleMax: 4095,
  offlineAfterMs: 5 * 60 * 1000, // no reading for this long = offline
  scale: { min: 10, max: 45 }, // thermometer range in °C
  historySize: 10, // alert events kept
} as const;

// ---------- types ----------
// value is in °C for the temperature sensor and in % for the humidity sensor; at is the time in ms.
export type Reading = { sensorId: SensorId; value: number; at: number };
export type Level = "ok" | "warn" | "danger" | "offline";
export type Problem = "hot" | "cold" | "humid" | "dry" | "smoke" | "offline";
export type SensorStatus = { level: Level; problems: Problem[] };
export type AlertEvent = { id: string; at: number; sensorId: SensorId; level: Level; text: string };

export const LEVELS: Level[] = ["ok", "warn", "danger", "offline"];
export const LEVEL_LABEL: Record<Level, string> = { ok: "ปกติ", warn: "เตือน", danger: "อันตราย", offline: "ออฟไลน์" };
// How serious each level is. A pop-up is shown only when a sensor gets worse or hits a different problem,
// not while it is recovering (danger -> warning).
export const LEVEL_RANK: Record<Level, number> = { ok: 0, warn: 1, danger: 2, offline: 2 };

// ---------- alert rules ----------
export function evaluate(sensorId: SensorId, reading: Reading | undefined, now: number): SensorStatus {
  if (!reading || now - reading.at > LIMITS.offlineAfterMs) return { level: "offline", problems: ["offline"] };

  if (sensorId === "smoke") {
    if (reading.value >= LIMITS.smokeDanger) return { level: "danger", problems: ["smoke"] };
    if (reading.value >= LIMITS.smokeWarn) return { level: "warn", problems: ["smoke"] };
    return { level: "ok", problems: [] };
  }

  const isTemp = sensorId === "temp";
  const safe = isTemp ? LIMITS.tempSafe : LIMITS.humiditySafe;
  const danger = isTemp ? LIMITS.tempDanger : LIMITS.humidityDanger;
  const v = reading.value;
  if (v > safe[1]) return { level: v > danger[1] ? "danger" : "warn", problems: [isTemp ? "hot" : "humid"] };
  if (v < safe[0]) return { level: v < danger[0] ? "danger" : "warn", problems: [isTemp ? "cold" : "dry"] };
  return { level: "ok", problems: [] };
}

// Two statuses with the same signature are "the same alert", so a new alert is raised only when it changes.
export const statusSignature = (s: SensorStatus) => `${s.level}:${s.problems.join(",")}`;

// The colour of a card that holds several sensors: the most urgent level wins.
export function worstLevel(levels: Level[]): Level {
  if (levels.includes("danger")) return "danger";
  if (levels.includes("offline")) return "offline";
  if (levels.includes("warn")) return "warn";
  return "ok";
}

// ---------- messages (Thai, with one suggested action) ----------
const ADVICE: Record<Problem, (r: Reading | undefined) => string> = {
  hot: (r) => `ร้อนเกินไป${r ? ` (${r.value.toFixed(1)} °C)` : ""} เปิดพัดลมหรือย้ายชั้นให้พ้นแดด`,
  cold: (r) => `เย็นเกินไป${r ? ` (${r.value.toFixed(1)} °C)` : ""} ปรับแอร์ให้อุ่นขึ้น`,
  humid: (r) => `ชื้นเกินไป${r ? ` (${r.value}%)` : ""} ใส่สารดูดความชื้นหรือเปิดพัดลม`,
  dry: (r) => `แห้งเกินไป${r ? ` (${r.value}%)` : ""} วางภาชนะใส่น้ำไว้ใกล้ชั้นเพื่อเพิ่มความชื้น`,
  smoke: (r) => `พบควันหรือก๊าซ${r ? ` (ค่า ${r.value})` : ""} ตรวจหาแหล่งไฟหรือควันและระบายอากาศทันที`,
  offline: () => "ไม่ได้รับข้อมูล ตรวจไฟเลี้ยงและ Wi-Fi ของเซนเซอร์",
};

export function alertText(sensor: SensorInfo, status: SensorStatus, reading: Reading | undefined): string {
  return `${sensor.name}: ${status.problems.map((p) => ADVICE[p](reading)).join(" / ")}`;
}

// "3 วินาทีที่แล้ว" style text for the time since the last reading.
export function timeAgo(now: number, at: number): string {
  const s = Math.max(0, Math.round((now - at) / 1000));
  if (s < 5) return "เมื่อสักครู่";
  if (s < 60) return `${s} วินาทีที่แล้ว`;
  if (s < 3600) return `${Math.floor(s / 60)} นาทีที่แล้ว`;
  return `${Math.floor(s / 3600)} ชั่วโมงที่แล้ว`;
}

export const clamp = (v: number, min: number, max: number) => Math.min(max, Math.max(min, v));
export const round1 = (n: number) => Math.round(n * 10) / 10;

// ---------- simulator ----------
export type SimState = {
  value: number;
  base: number; // where it settles when everything is normal
  target: number; // where it is heading now (the demo buttons change this)
  noise: number; // how much it jitters each step
  min: number;
  max: number;
  paused: boolean; // a paused sensor sends nothing, so it goes offline
};

const SIM: Record<SensorId, { base: number; noise: number; min: number; max: number }> = {
  temp: { base: 25.4, noise: 0.12, min: 5, max: 50 },
  humidity: { base: 52, noise: 0.6, min: 5, max: 98 },
  smoke: { base: 300, noise: 25, min: 0, max: 4095 },
};

export function initialSim(id: SensorId): SimState {
  const c = SIM[id];
  return { value: c.base, base: c.base, target: c.base, noise: c.noise, min: c.min, max: c.max, paused: false };
}

// One step of the simulation (called every few seconds). `rand` is Math.random, or a fixed function in tests.
export function stepSim(s: SimState, rand: () => number): SimState {
  const jitter = (rand() - 0.5) * 2 * s.noise;
  return { ...s, value: clamp(s.value + (s.target - s.value) * 0.5 + jitter, s.min, s.max) };
}

// Readings are rounded the way they are displayed, so the number you see is the number the rules judged.
export function toReading(id: SensorId, s: SimState, at: number): Reading {
  return { sensorId: id, value: id === "temp" ? round1(s.value) : Math.round(s.value), at };
}

// Where the demo buttons send a sensor to make it "too high".
export const DEMO_HIGH_TARGET: Record<SensorId, number> = { temp: 34, humidity: 75, smoke: 3000 };

// ---------- presence (HC-SR04) ----------
// The ultrasonic sensor measures the distance to whatever is in front of the shelf. Closer than this counts as
// "someone is there". Set it to a little less than the distance to the wall or the opposite side of the aisle.
export const PRESENCE_MAX_CM = 100;

export type DistanceSample = { cm: number | null; at: number }; // cm is null when no echo came back
export type PresenceState = {
  state: "present" | "absent" | "unknown";
  cm: number | null; // the latest distance
  at: number | null; // when it was measured
  lastPresentAt: number | null; // the newest sample that counted as "someone there"
};

export function evaluatePresence(samples: DistanceSample[], now: number): PresenceState {
  const sorted = [...samples].sort((a, b) => a.at - b.at);
  const newest = sorted[sorted.length - 1];
  let lastPresentAt: number | null = null;
  for (const s of sorted) if (s.cm !== null && s.cm < PRESENCE_MAX_CM) lastPresentAt = s.at;
  if (!newest || now - newest.at > LIMITS.offlineAfterMs) return { state: "unknown", cm: null, at: newest?.at ?? null, lastPresentAt };
  // A missing distance means the echo did not come back (out of range or a sensor fault); it is not claimed
  // to mean "nobody", so the card says "no distance data".
  if (newest.cm === null) return { state: "unknown", cm: null, at: newest.at, lastPresentAt };
  return { state: newest.cm < PRESENCE_MAX_CM ? "present" : "absent", cm: newest.cm, at: newest.at, lastPresentAt };
}

// ---------- real sensors ----------
// Used when USE_SIMULATED_SENSORS is false. Asks our own route /api/sensors, which reads the Google Sheet the gateway
// writes to (see app/api/sensors/route.ts and .env.example).
export type Latest = { readings: Reading[]; distances: DistanceSample[] };

export async function fetchLatest(): Promise<Latest> {
  const res = await fetch("/api/sensors", { cache: "no-store" });
  if (!res.ok) throw new Error(`sensors ${res.status}`);
  const data = await res.json();
  return { readings: Array.isArray(data.readings) ? data.readings.map((r: { sensorId: SensorId; value: number; at: number }) => ({ sensorId: r.sensorId, value: r.value, at: r.at })) : [], distances: Array.isArray(data.distances) ? data.distances : [] };
}
