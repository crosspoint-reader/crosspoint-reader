// Pure flashing logic for the DCNA web flasher: no DOM, no Web Serial.
// app.js supplies the device I/O; core.test.mjs runs this under node --test.

export const CHIP = "ESP32-S31";
const PARTITION_TABLE_BYTES = 3072;

export function assertChip(chipName) {
  if (chipName !== CHIP) {
    throw new Error(`Thiết bị không phải ${CHIP} (đọc được: ${chipName || "không rõ"}). Không ghi gì.`);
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
    throw new Error("File tải về bị hỏng (SHA-256 không khớp). Tải lại trang và thử lại.");
  }
}

export function checkRestoreFile(size, flashSize) {
  if (size !== flashSize) {
    throw new Error(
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
      throw new Error(`Xóa bộ nhớ thất bại: ${err.message}. Kiểm tra cáp rồi bấm Cài đầy đủ lại.`);
    }
  }
  for (const p of payloads) {
    try {
      await io.write(p.bytes, p.offset, (f) => onStep(`Ghi ${p.file}`, f));
    } catch (err) {
      throw new Error(`Ghi thất bại ở ${p.file} (${hex(p.offset)}): ${err.message}. Kiểm tra cáp rồi bấm Cài đầy đủ lại.`);
    }
  }
  return "done";
}
