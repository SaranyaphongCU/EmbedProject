// Reads the RawSensors tab the gateway writes (see firmware/EMBEDDED_DEPTH.md) from the answer of the
// Google Visualization endpoint (docs.google.com/spreadsheets/d/<id>/gviz/tq). No imports, so it also runs
// under `node --test` (tests/sheet_parse.test.ts).
//
// Columns used (gateway order): A time (UTC), K temperature, L humidity, M distance (cm), N smoke (raw ADC),
// O light (0/1), P status flags. K-M are empty when that sensor failed.

export type Cell = { v?: unknown; f?: string } | null;
export type GvizTable = { cols: unknown[]; rows: { c: Cell[] }[] };

export type SheetRow = {
  at: number; // ms since epoch
  temp: number | null;
  humidity: number | null;
  distance: number | null;
  smoke: number | null;
  light: number | null;
  flags: number | null;
};

export type LatestReading = { sensorId: "temp" | "humidity" | "smoke"; value: number; at: number };
export type DistanceSample = { cm: number | null; at: number };
export type Latest = { readings: LatestReading[]; distances: DistanceSample[] };

// The endpoint wraps its JSON in a function call: /*O_o*/ google.visualization.Query.setResponse({...});
export function parseGviz(text: string): GvizTable | null {
  const m = /setResponse\(([\s\S]*)\)\s*;?\s*$/.exec(text.trim());
  if (!m) return null;
  try {
    const obj = JSON.parse(m[1]);
    if (!obj || obj.status === "error" || !obj.table || !Array.isArray(obj.table.rows)) return null;
    return obj.table as GvizTable;
  } catch {
    return null;
  }
}

export function cellNumber(c: Cell | undefined): number | null {
  if (!c) return null;
  const v = c.v;
  if (typeof v === "number") return Number.isFinite(v) ? v : null;
  if (typeof v === "string" && v.trim() !== "") {
    const n = Number(v);
    return Number.isFinite(n) ? n : null;
  }
  return null;
}

// The gateway writes UTC wall-clock text "2026-12-07 10:15:30". Sheets may keep it as text, turn it into a
// date (the endpoint then sends "Date(2026,11,7,10,15,30)", month 0-based) or a serial number of days.
export function cellTime(c: Cell | undefined): number | null {
  if (!c) return null;
  const v = c.v;
  if (typeof v === "number") {
    if (v > 25569 && v < 80000) return Math.round((v - 25569) * 86400000); // days since 1899-12-30
    return null;
  }
  if (typeof v !== "string") return null;
  let m = /^Date\((\d+),(\d+),(\d+)(?:,(\d+),(\d+),(\d+))?(?:,\d+)?\)$/.exec(v.trim());
  if (m) return Date.UTC(+m[1], +m[2], +m[3], +(m[4] ?? 0), +(m[5] ?? 0), +(m[6] ?? 0));
  m = /^(\d{4})-(\d{2})-(\d{2})[ T](\d{2}):(\d{2}):(\d{2})/.exec(v.trim());
  if (m) return Date.UTC(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], +m[6]);
  return null;
}

// `cells` follows the query "select A,K,L,M,N,O,P".
export function rowFromCells(cells: Cell[]): SheetRow | null {
  const at = cellTime(cells[0]);
  if (at === null) return null; // header row or junk
  return {
    at,
    temp: cellNumber(cells[1]),
    humidity: cellNumber(cells[2]),
    distance: cellNumber(cells[3]),
    smoke: cellNumber(cells[4]),
    light: cellNumber(cells[5]),
    flags: cellNumber(cells[6]),
  };
}

export function rowsFromTable(table: GvizTable): SheetRow[] {
  const rows: SheetRow[] = [];
  for (const r of table.rows) {
    const row = r && Array.isArray(r.c) ? rowFromCells(r.c) : null;
    if (row) rows.push(row);
  }
  return rows.sort((a, b) => a.at - b.at);
}

// The newest value of each sensor (a failed DHT leaves empty cells, so look back for the last good one),
// and the recent distance samples for the presence check.
export function buildLatest(rows: SheetRow[], keepDistances = 20): Latest {
  const readings: LatestReading[] = [];
  const newest = (pick: (r: SheetRow) => number | null) => {
    for (let i = rows.length - 1; i >= 0; i--) {
      const v = pick(rows[i]);
      if (v !== null) return { value: v, at: rows[i].at };
    }
    return null;
  };
  const t = newest((r) => r.temp);
  if (t) readings.push({ sensorId: "temp", ...t });
  const h = newest((r) => r.humidity);
  if (h) readings.push({ sensorId: "humidity", ...h });
  const s = newest((r) => r.smoke);
  if (s) readings.push({ sensorId: "smoke", ...s });
  const distances = rows.slice(-keepDistances).map((r) => ({ cm: r.distance !== null && r.distance >= 0 ? r.distance : null, at: r.at }));
  return { readings, distances };
}
