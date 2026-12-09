// UI and Web Serial for the DCNA web flasher. Flashing logic lives in core.js.
import { ESPLoader, Transport, SparkMD5 } from "./vendor/esptool.js";
import {
  FlasherError, assertChip, buildPlan, runPlan, checkRestoreFile, updateBlockReason,
  verifyReadBack, friendlyError, failOnDisconnect, plainNotes,
} from "./core.js";

const BAUD = 921600;
const PARTITION_OFFSET = 0x8000;
const PARTITION_BYTES = 3072;

const md5hex = (bytes) => SparkMD5.ArrayBuffer.hash(bytes.slice().buffer);

const $ = (id) => document.getElementById(id);
const state = { releases: [], manifest: null, manifestBase: "", busy: false };

function log(line) {
  const el = $("log");
  el.textContent += `${line}\n`;
  el.scrollTop = el.scrollHeight;
}

function progress(label, fraction) {
  $("progress-label").textContent = label;
  $("progress-bar").value = Math.round((fraction ?? 0) * 100);
}

function showResult(ok, message) {
  const box = $("result");
  box.hidden = false;
  box.className = ok ? "result ok" : "result fail";
  box.textContent = message;
}

function setBusy(busy) {
  state.busy = busy;
  for (const b of document.querySelectorAll("button.action")) b.disabled = busy || !state.manifest;
  $("btn-backup").disabled = busy;
  $("btn-restore").disabled = busy;
}

async function loadReleases() {
  try {
    const res = await fetch("firmware/index.json", { cache: "no-store" });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    state.releases = (await res.json()).releases || [];
  } catch (err) {
    $("releases").innerHTML = `<p class="warn">Chưa tải được danh sách phiên bản (${err.message}).</p>`;
    return;
  }
  const list = $("releases");
  list.innerHTML = "";
  state.releases.forEach((r, i) => {
    const label = document.createElement("label");
    label.className = "release";
    label.innerHTML = `<input type="radio" name="release" value="${i}" ${i === 0 ? "checked" : ""}>
      <span><strong>${r.version}</strong>${i === 0 ? " · mới nhất" : ""} · ${new Date(r.builtAt).toLocaleString("vi-VN")}</span>`;
    const notes = document.createElement("pre");
    notes.className = "notes";
    notes.textContent = plainNotes(r.notes);
    label.appendChild(notes);
    list.appendChild(label);
  });
  list.addEventListener("change", () => selectRelease(Number(list.querySelector("input:checked").value)));
  if (state.releases.length) await selectRelease(0);
}

async function selectRelease(i) {
  const r = state.releases[i];
  state.manifest = null;
  setBusy(state.busy);
  const res = await fetch(r.manifest, { cache: "no-store" });
  state.manifest = await res.json();
  state.manifestBase = r.manifest.slice(0, r.manifest.lastIndexOf("/") + 1);
  setBusy(state.busy);
}

async function fetchFile(name) {
  const res = await fetch(state.manifestBase + name, { cache: "no-store" });
  if (!res.ok) throw new FlasherError(`Không tải được ${name} (HTTP ${res.status}). Tải lại trang rồi thử lại.`);
  return new Uint8Array(await res.arrayBuffer());
}

// Opens the port, syncs with the ROM bootloader, checks the chip, runs job, then resets the device.
async function withDevice(job) {
  if (state.busy) return;
  $("result").hidden = true;
  setBusy(true);
  let transport;
  try {
    const port = await navigator.serial.requestPort();
    transport = new Transport(port, false);
    const loader = new ESPLoader({
      transport,
      baudrate: BAUD,
      terminal: { clean() {}, writeLine: log, write: (s) => log(s) },
    });
    progress("Đang kết nối với máy…", 0);
    await loader.main();
    assertChip(loader.chip.CHIP_NAME);
    log(`Đã kết nối: ${loader.chip.CHIP_NAME}`);
    const onDisconnect = (cb) => {
      const handler = (e) => { if (e.target === port) cb(); };
      navigator.serial.addEventListener("disconnect", handler);
      return () => navigator.serial.removeEventListener("disconnect", handler);
    };
    const message = await failOnDisconnect(job(loader), onDisconnect);
    await loader.after("hard_reset");
    progress("Xong", 1);
    showResult(true, message);
  } catch (err) {
    if (err?.name === "NotFoundError") {
      progress("Chưa chọn cổng USB", 0);
    } else {
      log(`LỖI: ${err?.message ?? err}`);
      showResult(false, `Thất bại: ${friendlyError(err)}`);
    }
  } finally {
    try {
      await transport?.disconnect();
    } catch {}
    setBusy(false);
  }
}

function ioFor(loader) {
  return {
    fetchFile,
    erase: () => loader.eraseFlash(),
    write: (data, address, onProgress) =>
      loader.writeFlash({
        fileArray: [{ data, address }],
        flashMode: "keep",
        flashFreq: "keep",
        flashSize: "keep",
        eraseAll: false,
        compress: true,
        reportProgress: (_i, written, total) => onProgress(written / total),
        calculateMD5Hash: md5hex,
      }),
  };
}

async function flash(mode) {
  const m = state.manifest;
  if (mode === "full" &&
      !confirm("Cài đầy đủ sẽ XÓA toàn bộ bộ nhớ trong của máy (cài đặt, WiFi, firmware cũ).\n" +
               "Sách trên thẻ SD giữ nguyên.\n\nBạn đã Sao lưu toàn bộ chưa? Bấm OK để tiếp tục.")) {
    return;
  }
  await withDevice(async (loader) => {
    if (mode === "update") {
      progress("Kiểm tra firmware đang chạy…", 0);
      const boot = m.full.find((e) => e.file === "bootloader.bin");
      const reason = updateBlockReason({
        devicePartitions: await loader.readFlash(PARTITION_OFFSET, PARTITION_BYTES),
        releasePartitions: await fetchFile("partitions.bin"),
        deviceBootloader: await loader.readFlash(boot.offset, boot.size),
        releaseBootloader: await fetchFile("bootloader.bin"),
      });
      if (reason) throw new FlasherError(reason);
    }
    await runPlan(buildPlan(m, mode), ioFor(loader), progress);
    return mode === "full"
      ? `Đã cài đầy đủ bản ${m.version}. Máy sẽ tự khởi động lại; nếu màn hình không đổi, giữ nút nguồn để bật lại.`
      : `Đã cập nhật lên bản ${m.version}, cài đặt được giữ nguyên.`;
  });
}

async function backup() {
  await withDevice(async (loader) => {
    const size = 16 * 1024 * 1024;
    progress("Đang đọc toàn bộ 16 MB (khoảng 3–6 phút, đừng rút cáp)…", 0);
    const data = await loader.readFlash(0, size, (_p, done, total) => progress("Đang sao lưu…", done / total));
    progress("Đang kiểm tra bản sao lưu…", 1);
    verifyReadBack(data, await loader.flashMd5sum(0, size), md5hex);
    const stamp = new Date().toISOString().slice(0, 16).replace(/[-:T]/g, "").replace(/^(\d{8})/, "$1-");
    const a = document.createElement("a");
    a.href = URL.createObjectURL(new Blob([data], { type: "application/octet-stream" }));
    a.download = `backup-m4p-${stamp}.bin`;
    a.click();
    return `Đã sao lưu. Hãy cất file ${a.download} cẩn thận: đây là cách quay về firmware hiện tại.`;
  });
}

async function restore(file) {
  try {
    checkRestoreFile(file.size, 16 * 1024 * 1024);
  } catch (err) {
    showResult(false, err.message);
    return;
  }
  if (!confirm(`Khôi phục sẽ XÓA toàn bộ bộ nhớ trong rồi ghi lại từ ${file.name}. Tiếp tục?`)) return;
  const data = new Uint8Array(await file.arrayBuffer());
  await withDevice(async (loader) => {
    progress("Xóa bộ nhớ…", 0);
    await loader.eraseFlash();
    await ioFor(loader).write(data, 0, (f) => progress("Đang khôi phục…", f));
    return `Đã khôi phục từ ${file.name}. Máy sẽ khởi động lại với firmware trong file sao lưu.`;
  });
}

function init() {
  if (!("serial" in navigator)) {
    $("unsupported").hidden = false;
    $("app").hidden = true;
    return;
  }
  $("btn-full").addEventListener("click", () => flash("full"));
  $("btn-update").addEventListener("click", () => flash("update"));
  $("btn-backup").addEventListener("click", backup);
  $("btn-restore").addEventListener("click", () => $("restore-file").click());
  $("restore-file").addEventListener("change", (e) => {
    const file = e.target.files[0];
    e.target.value = "";
    if (file) restore(file);
  });
  setBusy(false);
  loadReleases();
}

init();
