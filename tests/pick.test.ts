// Run: node --test tests/pick.test.ts   (Node 22.6+ strips the types itself)
import test from "node:test";
import assert from "node:assert/strict";
import { formatPickMessage } from "../lib/discord.ts";

const BS = String.fromCharCode(92); // backslash

test("the pick notification uses the requested wording", () => {
  assert.equal(formatPickMessage("Harry Potter"), "ทำการเลือกหนังสือ Harry Potter ออกจากชั้น");
  assert.equal(formatPickMessage("ชื่อ ไทย"), "ทำการเลือกหนังสือ ชื่อ ไทย ออกจากชั้น");
  assert.equal(formatPickMessage("   "), "ทำการเลือกหนังสือ (ไม่มีชื่อ) ออกจากชั้น");
});

test("the title cannot ping or add formatting", () => {
  const msg = formatPickMessage("@everyone **bold** [x](http://e.com)");
  assert.ok(!msg.includes("@everyone"));
  assert.ok(msg.includes(BS + "*" + BS + "*bold" + BS + "*" + BS + "*")); // each * is escaped
  assert.ok(msg.includes(BS + "[x" + BS + "]" + BS + "(")); // links are broken up
});

test("a very long title is cut", () => {
  assert.ok(formatPickMessage("ก".repeat(500)).length < 260);
});
