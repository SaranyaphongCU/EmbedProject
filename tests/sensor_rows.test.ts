// Run: node --test tests/sensor_rows.test.ts   (Node 22.6+ strips the types itself)
import test from "node:test";
import assert from "node:assert/strict";
import { readingsFromBackend } from "../lib/sensorRows.ts";

const AT = 1796637330000;

test("a normal answer from get_readings is read as it is", () => {
  const r = readingsFromBackend([
    { sensorId: "temp", value: 26.4, at: AT },
    { sensorId: "humidity", value: 52, at: AT },
    { sensorId: "smoke", value: 310, at: AT },
  ])!;
  assert.deepEqual(r.map((x) => [x.sensorId, x.value]).sort(), [["humidity", 52], ["smoke", 310], ["temp", 26.4]]);
});

test("an empty list is valid: the sheet has no rows yet", () => {
  assert.deepEqual(readingsFromBackend([]), []);
});

test("an answer that is not a readings list is recognised as such", () => {
  assert.equal(readingsFromBackend({ status: "ok", message: "MagicShelf Apps Script is running" }), null); // unknown action
  assert.equal(readingsFromBackend({ error: "x" }), null);
  assert.equal(readingsFromBackend(null), null);
  assert.equal(readingsFromBackend("<html>"), null);
});

test("junk entries are skipped and values may be numeric text", () => {
  const r = readingsFromBackend([
    null,
    "x",
    { sensorId: "temp", value: "27.5", at: AT },
    { sensorId: "pressure", value: 1, at: AT }, // not a sensor we show
    { sensorId: "humidity", value: null, at: AT },
    { sensorId: "smoke", value: "", at: AT },
    { sensorId: "smoke", value: 5, at: 12 }, // `at` is not a millisecond time
  ])!;
  assert.deepEqual(r, [{ sensorId: "temp", value: 27.5, at: AT }]);
});

test("if a sensor appears twice the newest reading wins", () => {
  const r = readingsFromBackend([
    { sensorId: "smoke", value: 100, at: AT },
    { sensorId: "smoke", value: 900, at: AT + 5000 },
    { sensorId: "smoke", value: 300, at: AT + 1000 },
  ])!;
  assert.deepEqual(r, [{ sensorId: "smoke", value: 900, at: AT + 5000 }]);
});
