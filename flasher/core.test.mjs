import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { assertChip, buildPlan, verifyBytes, checkRestoreFile, canUpdate, runPlan } from "./core.js";

const sha = (bytes) => createHash("sha256").update(bytes).digest("hex");
const files = {
  "bootloader.bin": new Uint8Array([1]),
  "partitions.bin": new Uint8Array([2]),
  "boot_app0.bin": new Uint8Array([3]),
  "firmware.bin": new Uint8Array([4, 4]),
};
const entry = (file, offset) => ({ file, offset, size: files[file].length, sha256: sha(files[file]) });
const manifest = {
  version: "0.1.0", chip: "ESP32-S31", chipId: 32, flashSize: 16777216,
  full: [entry("bootloader.bin", 0x2000), entry("partitions.bin", 0x8000), entry("boot_app0.bin", 0xe000), entry("firmware.bin", 0x10000)],
  update: [entry("boot_app0.bin", 0xe000), entry("firmware.bin", 0x10000)],
};

function fakeIo({ failWriteAt = -1, corrupt = null } = {}) {
  const calls = [];
  let writes = 0;
  return {
    calls,
    async fetchFile(name) { calls.push(["fetch", name]); return name === corrupt ? new Uint8Array([9, 9]) : files[name]; },
    async erase() { calls.push(["erase"]); },
    async write(bytes, offset, onProgress) {
      writes++;
      if (writes === failWriteAt) throw new Error("serial lost");
      calls.push(["write", offset]); onProgress?.(1);
    },
  };
}

test("assertChip accepts only ESP32-S31", () => {
  assert.throws(() => assertChip("ESP32-S3"), /không phải ESP32-S31/);
  assert.doesNotThrow(() => assertChip("ESP32-S31"));
});

test("buildPlan full erases and writes 4 parts at fixed offsets", () => {
  const plan = buildPlan(manifest, "full");
  assert.equal(plan.eraseAll, true);
  assert.deepEqual(plan.writes.map((w) => w.offset), [0x2000, 0x8000, 0xe000, 0x10000]);
});

test("buildPlan update keeps settings and writes otadata + app", () => {
  const plan = buildPlan(manifest, "update");
  assert.equal(plan.eraseAll, false);
  assert.deepEqual(plan.writes.map((w) => w.offset), [0xe000, 0x10000]);
});

test("verifyBytes checks sha256", async () => {
  await verifyBytes(new Uint8Array([1, 2, 3]), sha(new Uint8Array([1, 2, 3])));
  await assert.rejects(verifyBytes(new Uint8Array([1, 2, 3]), "00"), /SHA-256/);
});

test("checkRestoreFile requires a full 16 MB image", () => {
  assert.doesNotThrow(() => checkRestoreFile(16777216, 16777216));
  assert.throws(() => checkRestoreFile(1048576, 16777216), /16 MB/);
});

test("canUpdate compares the first 3072 bytes of the partition table", () => {
  const a = new Uint8Array(3072).fill(1);
  const b = new Uint8Array(3072).fill(1); b[100] = 2;
  assert.equal(canUpdate(a, new Uint8Array(a)), true);
  assert.equal(canUpdate(a, b), false);
  assert.equal(canUpdate(new Uint8Array(10), a), false);
});

test("runPlan writes in order and reports done", async () => {
  const io = fakeIo();
  assert.equal(await runPlan(buildPlan(manifest, "full"), io), "done");
  assert.deepEqual(io.calls.filter((c) => c[0] !== "fetch"),
    [["erase"], ["write", 0x2000], ["write", 0x8000], ["write", 0xe000], ["write", 0x10000]]);
});

test("runPlan update never erases", async () => {
  const io = fakeIo();
  await runPlan(buildPlan(manifest, "update"), io);
  assert.equal(io.calls.some((c) => c[0] === "erase"), false);
});

test("runPlan fails before erasing when a download is corrupt", async () => {
  const io = fakeIo({ corrupt: "firmware.bin" });
  await assert.rejects(runPlan(buildPlan(manifest, "full"), io), /SHA-256/);
  assert.equal(io.calls.some((c) => c[0] === "erase" || c[0] === "write"), false);
});

test("runPlan surfaces a write failure as a Vietnamese error", async () => {
  const io = fakeIo({ failWriteAt: 2 });
  await assert.rejects(runPlan(buildPlan(manifest, "full"), io), /Ghi thất bại.*0x8000/);
});
