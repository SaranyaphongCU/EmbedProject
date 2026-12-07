// Reads the answer of the Apps Script action get_readings (the latest value of each sensor):
//   GET <apiBase>?action=get_readings
//   -> [ { "sensorId": "temp", "value": 26.4, "at": 1796637330000 },
//        { "sensorId": "humidity", "value": 52, "at": 1796637330000 },
//        { "sensorId": "smoke", "value": 310, "at": 1796637330000 } ]
// `at` is milliseconds since epoch. temp and humidity are already served by the current script; smoke needs
// the small change in appscript/smoke_patch.gs. No imports, so this also runs under `node --test`.

export type LatestReading = { sensorId: "temp" | "humidity" | "smoke"; value: number; at: number };

const IDS = ["temp", "humidity", "smoke"];

// Returns null when the answer is not a readings list at all (an old script, an error object, a login page).
export function readingsFromBackend(data: unknown): LatestReading[] | null {
  if (!Array.isArray(data)) return null;
  const newest = new Map<string, LatestReading>();
  for (const item of data) {
    if (!item || typeof item !== "object") continue;
    const o = item as Record<string, unknown>;
    const id = o.sensorId;
    const value = typeof o.value === "number" ? o.value : typeof o.value === "string" && o.value.trim() !== "" ? Number(o.value) : NaN;
    const at = typeof o.at === "number" ? o.at : NaN;
    if (typeof id !== "string" || !IDS.includes(id) || !Number.isFinite(value) || !Number.isFinite(at) || at < 1e11) continue;
    const prev = newest.get(id);
    if (!prev || at > prev.at) newest.set(id, { sensorId: id as LatestReading["sensorId"], value, at });
  }
  return [...newest.values()];
}
