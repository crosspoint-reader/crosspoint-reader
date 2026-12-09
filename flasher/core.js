// Pure flashing logic for the DCNA web flasher: no DOM, no Web Serial.
// app.js supplies the device I/O; core.test.mjs runs this under node --test.

export const CHIP = "ESP32-S31";
const PARTITION_TABLE_BYTES = 3072;

// Errors whose message is already written for the user (Vietnamese, with what to do next).
export class FlasherError extends Error {}

const RETRY = "Kiểm tra cáp USB, bật lại máy rồi bấm lại.";

export function friendlyError(err) {
  if (err instanceof FlasherError) return err.message;
  return `Mất kết nối hoặc lỗi giao tiếp với máy. ${RETRY} (${err?.message ?? err})`;
}

// Rejects as soon as subscribe() reports a disconnect; subscribe(cb) returns an unsubscribe function.
export async function failOnDisconnect(promise, subscribe) {
  let unsubscribe = () => {};
  const unplugged = new Promise((_, reject) => {
    unsubscribe = subscribe(() => reject(new FlasherError(`Máy đã bị rút cáp hoặc mất kết nối giữa chừng. ${RETRY}`)));
  });
  try {
    return await Promise.race([promise, unplugged]);
  } finally {
    unsubscribe();
  }
}

// Compares what was read over serial with the MD5 the device computes over the same flash range.
export function verifyReadBack(data, deviceMd5, md5) {
  if (md5(data) !== deviceMd5) {
    throw new FlasherError(`Dữ liệu đọc về bị lỗi (MD5 không khớp với máy). File sao lưu này không dùng được. ${RETRY}`);
  }
}

export function assertChip(chipName) {
  if (chipName !== CHIP) {
    throw new FlasherError(`Thiết bị không phải ${CHIP} (đọc được: ${chipName || "không rõ"}). Không ghi gì.`);
  }
}

export function buildPlan(manifest, mode) {
  if (mode !== "full" && mode !== "update") throw new Error(`Chế độ nạp không hợp lệ: ${mode}`);
  return { eraseAll: mode === "full", writes: manifest[mode].map((e) => ({ ...e })) };
}

function toHex(buffer) {
  return Array.from(new Uint8Array(buffer), (b) => b.toString(16).padStart(2, "0")).join("");
}

export async function verifyBytes(bytes, expectedSha256) {
  const actual = toHex(await globalThis.crypto.subtle.digest("SHA-256", bytes));
  if (actual !== expectedSha256) {
    throw new FlasherError("File tải về bị hỏng (SHA-256 không khớp). Tải lại trang và thử lại.");
  }
}

export function checkRestoreFile(size, flashSize) {
  if (size !== flashSize) {
    throw new FlasherError(
      `File sao lưu phải đúng 16 MB (${flashSize} byte), file này có ${size} byte. Hãy chọn file do nút "Sao lưu toàn bộ" tạo ra.`,
    );
  }
}

export function canUpdate(devicePartitionTable, releasePartitionTable) {
  if (devicePartitionTable.length < PARTITION_TABLE_BYTES || releasePartitionTable.length < PARTITION_TABLE_BYTES) {
    return false;
  }
  for (let i = 0; i < PARTITION_TABLE_BYTES; i++) {
    if (devicePartitionTable[i] !== releasePartitionTable[i]) return false;
  }
  return true;
}

const sameBytes = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);

// Update keeps the bootloader on the device, so it is only safe when the device already runs
// this layout and this bootloader (it must match the app's ESP-IDF). Returns null when allowed.
export function updateBlockReason({ devicePartitions, releasePartitions, deviceBootloader, releaseBootloader }) {
  if (!canUpdate(devicePartitions, releasePartitions)) {
    return "Máy đang chạy firmware khác (ví dụ CrossPink) nên không cập nhật được. Hãy dùng Cài đầy đủ.";
  }
  if (!sameBytes(deviceBootloader, releaseBootloader)) {
    return "Bản này cần bootloader mới, chế độ Cập nhật không thay bootloader. Hãy dùng Cài đầy đủ (nhớ Sao lưu trước).";
  }
  return null;
}

const hex = (n) => `0x${n.toString(16)}`;

// Downloads and verifies every file before touching the flash, then erases (full only) and writes.
// onStep(label, fraction) reports progress; fraction is 0..1 within the current step.
export async function runPlan(plan, io, onStep = () => {}) {
  const payloads = [];
  for (const w of plan.writes) {
    onStep(`Tải ${w.file}`, 0);
    const bytes = await io.fetchFile(w.file);
    await verifyBytes(bytes, w.sha256);
    payloads.push({ ...w, bytes });
  }
  if (plan.eraseAll) {
    onStep("Xóa bộ nhớ", 0);
    try {
      await io.erase();
    } catch (err) {
      throw new FlasherError(`Xóa bộ nhớ thất bại: ${err.message}. Kiểm tra cáp rồi bấm Cài đầy đủ lại.`);
    }
  }
  for (const p of payloads) {
    try {
      await io.write(p.bytes, p.offset, (f) => onStep(`Ghi ${p.file}`, f));
    } catch (err) {
      throw new FlasherError(`Ghi thất bại ở ${p.file} (${hex(p.offset)}): ${err.message}. Kiểm tra cáp rồi bấm Cài đầy đủ lại.`);
    }
  }
  return "done";
}

// Release notes come from CHANGELOG markdown; the page shows them as plain text.
export function plainNotes(text) {
  return String(text ?? "").replace(/\*\*(.+?)\*\*/g, "$1").replace(/`([^`]*)`/g, "$1");
}
