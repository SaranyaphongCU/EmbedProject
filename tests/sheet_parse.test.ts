// Run: node --test tests/sheet_parse.test.ts   (Node 22.6+ strips the types itself)
import test from "node:test";
import assert from "node:assert/strict";
import { buildLatest, cellNumber, cellTime, parseGviz, rowFromCells, rowsFromTable } from "../lib/sheetParse.ts";

const wrap = (table: unknown, status = "ok") =>
  `/*O_o*/\ngoogle.visualization.Query.setResponse(${JSON.stringify({ version: "0.6", status, table })});`;

const c = (v: unknown) => ({ v });

test("parseGviz unwraps the function call and rejects errors", () => {
  const t = parseGviz(wrap({ cols: [], rows: [] }));
  assert.ok(t && t.rows.length === 0);
  assert.equal(parseGviz(wrap({ cols: [], rows: [] }, "error")), null);
  assert.equal(parseGviz("<html>sign in</html>"), null);
  assert.equal(parseGviz(""), null);
});

test("cellTime accepts text, Date(...) and serial numbers (all UTC)", () => {
  const want = Date.UTC(2026, 11, 7, 10, 15, 30);
  assert.equal(cellTime(c("2026-12-07 10:15:30")), want);
  assert.equal(cellTime(c("Date(2026,11,7,10,15,30)")), want);
  assert.equal(cellTime(c("Date(2026,11,7)")), Date.UTC(2026, 11, 7));
  assert.equal(cellTime(c((want / 86400000) + 25569)) !== null, true);
  assert.ok(Math.abs((cellTime(c(want / 86400000 + 25569)) as number) - want) < 1000);
  assert.equal(cellTime(c("time")), null); // header cell
  assert.equal(cellTime(null), null);
  assert.equal(cellTime(c(5)), null);
});

test("cellNumber treats empty and non-numeric cells as missing", () => {
  assert.equal(cellNumber(c(12.5)), 12.5);
  assert.equal(cellNumber(c("7")), 7);
  assert.equal(cellNumber(c("")), null);
  assert.equal(cellNumber(c("null")), null);
  assert.equal(cellNumber(null), null);
  assert.equal(cellNumber(c(NaN)), null);
});

test("rowFromCells skips header rows", () => {
  assert.equal(rowFromCells([c("time"), c("temperature"), c("humidity"), c("distance"), c("smoke"), c("ldr"), c("flags")]), null);
  const r = rowFromCells([c("2026-12-07 10:00:00"), c(27.5), c(55), c(42.3), c(310), c(1), c(0)]);
  assert.ok(r);
  assert.deepEqual([r.temp, r.humidity, r.distance, r.smoke, r.light, r.flags], [27.5, 55, 42.3, 310, 1, 0]);
});

test("buildLatest takes the newest good value per sensor and keeps recent distances", () => {
  const table = {
    cols: [],
    rows: [
      { c: [c("time"), c("t"), c("h"), c("d"), c("s"), c("l"), c("f")] },
      { c: [c("2026-12-07 10:00:00"), c(26), c(50), c(200), c(300), c(0), c(0)] },
      { c: [c("2026-12-07 10:00:10"), c(27), c(51), c(40), c(320), c(0), c(0)] },
      // DHT and ultrasonic failed on the newest row: empty cells, flags 3
      { c: [c("2026-12-07 10:00:20"), null, null, null, c(2900), c(1), c(3)] },
    ],
  };
  const latest = buildLatest(rowsFromTable(table));
  const by = Object.fromEntries(latest.readings.map((r) => [r.sensorId, r]));
  assert.equal(by.temp.value, 27); // from the row before the failure
  assert.equal(by.temp.at, Date.UTC(2026, 11, 7, 10, 0, 10));
  assert.equal(by.smoke.value, 2900); // the newest row still has smoke
  assert.equal(latest.distances.length, 3);
  assert.deepEqual(latest.distances.map((d) => d.cm), [200, 40, null]);
});

test("rows are sorted by time even if the sheet order is not", () => {
  const rows = rowsFromTable({
    cols: [],
    rows: [
      { c: [c("2026-12-07 10:00:10"), c(2), null, null, null, null, null] },
      { c: [c("2026-12-07 10:00:00"), c(1), null, null, null, null, null] },
    ],
  });
  assert.equal(buildLatest(rows).readings[0].value, 2);
});

test("a negative distance (-1 from the firmware) is treated as no echo", () => {
  const rows = rowsFromTable({ cols: [], rows: [{ c: [c("2026-12-07 10:00:00"), null, null, c(-1), null, null, null] }] });
  assert.equal(buildLatest(rows).distances[0].cm, null);
});
