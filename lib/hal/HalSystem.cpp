#include "HalSystem.h"

#include <BoardConfig.h>

#include <string>

#if FREEINK_DEVICE_EEGO_A4
#include <esp_mac.h>
#endif

#include "Arduino.h"
#include "HalStorage.h"
#include "Logging.h"
#include "esp_debug_helpers.h"
#include "esp_memory_utils.h"
#include "esp_private/esp_cpu_internal.h"
#include "esp_private/esp_system_attr.h"
#include "esp_private/panic_internal.h"
#if !__riscv
#include <esp_cpu_utils.h>   // esp_cpu_process_stack_pc
#include <xtensa_context.h>  // XtExcFrame for the stack capture below
#endif

#define MAX_PANIC_STACK_DEPTH 32
#define MAX_PANIC_BACKTRACE 24
#define PANIC_CAPTURE_MAGIC 0x50414E49u

RTC_NOINIT_ATTR char panicMessage[256];
RTC_NOINIT_ATTR HalSystem::StackFrame panicStack[MAX_PANIC_STACK_DEPTH];
// Faulting PC, exception cause and address from the exception frame. A hardware exception never
// reaches panic_abort, so without these the report has no reason at all.
RTC_NOINIT_ATTR uint32_t panicPc;
RTC_NOINIT_ATTR uint32_t panicCause;
RTC_NOINIT_ATTR uint32_t panicAddr;
// Call chain in the "Backtrace: pc:sp" form addr2line accepts. Xtensa only; RISC-V builds have
// no frame pointers, so the stack dump is all they get.
RTC_NOINIT_ATTR uint32_t panicBacktrace[MAX_PANIC_BACKTRACE * 2];
RTC_NOINIT_ATTR uint32_t panicBacktraceCount;
// RTC_NOINIT is uninitialized on cold boot, so only this exact marker proves a
// panic diagnostic was captured before the reset.
RTC_NOINIT_ATTR volatile uint32_t panicCaptureMarker;

extern "C" {

void __real_panic_abort(const char* message);
void __real_panic_print_backtrace(const void* frame, int core);

static DRAM_ATTR const char PANIC_REASON_UNKNOWN[] = "(unknown panic reason)";
void IRAM_ATTR __wrap_panic_abort(const char* message) {
  if (!message) message = PANIC_REASON_UNKNOWN;
  // IRAM-safe bounded copy (strncpy is not IRAM-safe in panic context)
  int i = 0;
  for (; i < (int)sizeof(panicMessage) - 1 && message[i]; i++) {
    panicMessage[i] = message[i];
  }
  panicMessage[i] = '\0';
  panicCaptureMarker = PANIC_CAPTURE_MAGIC;

  __real_panic_abort(message);
}

void IRAM_ATTR __wrap_panic_print_backtrace(const void* frame, int core) {
  if (!frame) {
    __real_panic_print_backtrace(frame, core);
    return;
  }

  for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
    panicStack[i].sp = 0;
  }

#if __riscv
  const auto* rv = static_cast<const RvExcFrame*>(frame);
  panicPc = rv->mepc;
  panicCause = rv->mcause;
  panicAddr = rv->mtval;
  panicBacktraceCount = 0;
#else
  const auto* xt = static_cast<const XtExcFrame*>(frame);
  panicPc = xt->pc;
  panicCause = xt->exccause;
  panicAddr = xt->excvaddr;
  esp_backtrace_frame_t bt = {};
  bt.pc = xt->pc;
  bt.sp = xt->a1;
  bt.next_pc = xt->a0;
  bt.exc_frame = frame;
  uint32_t n = 0;
  panicBacktrace[n * 2] = esp_cpu_process_stack_pc(bt.pc);
  panicBacktrace[n * 2 + 1] = bt.sp;
  n++;
  while (n < MAX_PANIC_BACKTRACE && bt.next_pc != 0 && esp_backtrace_get_next_frame(&bt)) {
    panicBacktrace[n * 2] = esp_cpu_process_stack_pc(bt.pc);
    panicBacktrace[n * 2 + 1] = bt.sp;
    n++;
  }
  panicBacktraceCount = n;
#endif
  panicCaptureMarker = PANIC_CAPTURE_MAGIC;

  // Stack window dump, mirroring components/esp_system/port/arch/*/panic_arch.c.
  // Hardware exceptions never reach __wrap_panic_abort, so on both
  // architectures this dump is the only diagnostic a crash leaves on-device.
#if __riscv
  const uint32_t sp = (uint32_t)((RvExcFrame*)frame)->sp;
#else
  const uint32_t sp = (uint32_t)((XtExcFrame*)frame)->a1;
#endif
  constexpr uint32_t captureBytes = 1024;
  if (!esp_stack_ptr_is_sane(sp) || sp > UINT32_MAX - captureBytes ||
      !esp_ptr_in_dram(reinterpret_cast<const void*>(sp + captureBytes - 1))) {
    __real_panic_print_backtrace(frame, core);
    return;
  }
  const int per_line = 8;
  int depth = 0;
  for (int x = 0; x < captureBytes; x += per_line * sizeof(uint32_t)) {
    uint32_t* spp = (uint32_t*)(sp + x);
    panicStack[depth].sp = sp + x;
    for (int y = 0; y < per_line; y++) {
      panicStack[depth].spp[y] = spp[y];
    }

    depth++;
    if (depth >= MAX_PANIC_STACK_DEPTH) {
      break;
    }
  }
  panicCaptureMarker = PANIC_CAPTURE_MAGIC;

  __real_panic_print_backtrace(frame, core);
}
}

namespace HalSystem {

bool getEegoUid(uint32_t& uid) {
#if FREEINK_DEVICE_EEGO_A4
  uint8_t mac[6] = {};
  if (esp_efuse_mac_get_default(mac) != ESP_OK) {
    LOG_ERR("SYS", "Failed to read EEGO factory UID");
    return false;
  }
  uid = static_cast<uint32_t>(mac[3]) << 16 | static_cast<uint32_t>(mac[4]) << 8 | mac[5];
  return true;
#else
  return false;
#endif
}

// A watchdog reset with no panic captured first: a task or interrupt stuck, not a crash with data.
static bool isBareWatchdogReset() {
  const auto resetReason = esp_reset_reason();
  const bool watchdogReset =
      resetReason == ESP_RST_INT_WDT || resetReason == ESP_RST_TASK_WDT || resetReason == ESP_RST_WDT;
  return watchdogReset && panicCaptureMarker != PANIC_CAPTURE_MAGIC;
}

static void clearPanicData() {
  panicCaptureMarker = 0;
  panicMessage[0] = '\0';
  panicPc = 0;
  panicCause = 0;
  panicAddr = 0;
  panicBacktraceCount = 0;
  for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
    panicStack[i].sp = 0;
  }
}

static void writeReport(const char* path, const std::string& text) {
  auto file = Storage.open(path, O_WRITE | O_CREAT | O_TRUNC);
  if (!file) {
    LOG_ERR("SYS", "Failed to open %s for writing", path);
    return;
  }
  const size_t written = file.write(text.c_str(), text.size());
  file.close();
  if (written != text.size()) {
    LOG_ERR("SYS", "Failed to write complete %s (%zu of %zu bytes)", path, written, text.size());
  }
}

void begin() {
  // A bare watchdog reset keeps the log lines for reset_report.txt but drops panic data from an
  // older crash, so it cannot be reported again.
  if (isBareWatchdogReset()) {
    clearPanicData();
    if (sanitizeLogHead()) {
      clearLastLogs();
    }
    return;
  }

  // On a panic reboot, preserve diagnostics until checkPanic() has tried to write them to the SD card.
  // Ordinary boots clear any stale retained diagnostics.
  if (!isRebootFromPanic()) {
    clearPanic();
  } else {
    // Panic reboot: preserve logs and panic info, but clamp logHead in case the
    // panic occurred before begin() ever ran (e.g. in a static constructor).
    // If logHead was out of range, logMessages is also garbage — clear it so
    // getLastLogs() does not dump corrupt data into the crash report.
    if (sanitizeLogHead()) {
      clearLastLogs();
    }
  }
}

static const char* resetReasonName(esp_reset_reason_t reason);

void checkPanic() {
  // Not the crash screen (no panic data to show), but the last log lines show where it stuck.
  if (isBareWatchdogReset()) {
    std::string info = "CrossPoint version: " CROSSPOINT_VERSION;
    info += "\n\nReset reason: " + std::string(resetReasonName(esp_reset_reason()));
    info += "\n\nLast logs:\n" + getLastLogs();
    writeReport("/reset_report.txt", info);
    LOG_INF("SYS", "Wrote watchdog reset report to SD card");
    return;
  }
  if (isRebootFromPanic()) {
    auto panicInfo = getPanicInfo(true);
    auto file = Storage.open("/crash_report.txt", O_WRITE | O_CREAT | O_TRUNC);
    if (file) {
      const size_t written = file.write(panicInfo.c_str(), panicInfo.size());
      file.close();
      if (written == panicInfo.size()) {
        // Keep the crash data for CrashActivity, but mark it consumed so a
        // later watchdog reset cannot be mistaken for this panic.
        panicCaptureMarker = 0;
        LOG_INF("SYS", "Dumped panic info to SD card");
      } else {
        LOG_ERR("SYS", "Failed to write complete crash report (%zu of %zu bytes)", written, panicInfo.size());
      }
    } else {
      LOG_ERR("SYS", "Failed to open crash_report.txt for writing");
    }
  }
}

void clearPanic() {
  clearPanicData();
  clearLastLogs();
}

static const char* resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_PANIC:
      return "PANIC (exception/abort)";
    case ESP_RST_CPU_LOCKUP:
      return "CPU_LOCKUP";
    case ESP_RST_INT_WDT:
      return "INT_WDT";
    case ESP_RST_TASK_WDT:
      return "TASK_WDT";
    case ESP_RST_WDT:
      return "WDT (other)";
    case ESP_RST_BROWNOUT:
      return "BROWNOUT";
    case ESP_RST_POWERON:
      return "POWERON";
    case ESP_RST_SW:
      return "SW";
    case ESP_RST_DEEPSLEEP:
      return "DEEPSLEEP";
    default:
      return "OTHER";
  }
}

std::string getPanicInfo(bool full) {
  if (!full) {
    return panicMessage;
  } else {
    std::string info;

    info += "CrossPoint version: " CROSSPOINT_VERSION;
    // A lockup or hardware watchdog resets without running any panic hook, so
    // the reason and stack come back empty; the reset cause is then the only
    // way to tell those apart from a true panic.
    info += "\n\nReset reason: " + std::string(resetReasonName(esp_reset_reason()));
    info += "\n\nPanic reason: " + std::string(panicMessage);
    if (panicPc != 0) {
      char line[96];
      snprintf(line, sizeof(line), "\n\nPC: 0x%08lX  Cause: %lu  Address: 0x%08lX", static_cast<unsigned long>(panicPc),
               static_cast<unsigned long>(panicCause), static_cast<unsigned long>(panicAddr));
      info += line;
    }
    if (panicBacktraceCount > 0 && panicBacktraceCount <= MAX_PANIC_BACKTRACE) {
      info += "\n\nBacktrace:";
      for (uint32_t i = 0; i < panicBacktraceCount; i++) {
        char entry[24];
        snprintf(entry, sizeof(entry), " 0x%08lX:0x%08lX", static_cast<unsigned long>(panicBacktrace[i * 2]),
                 static_cast<unsigned long>(panicBacktrace[i * 2 + 1]));
        info += entry;
      }
    }
    info += "\n\nLast logs:\n" + getLastLogs();
    info += "\n\nStack memory:\n";

    auto toHex = [](uint32_t value) {
      char buffer[9];
      snprintf(buffer, sizeof(buffer), "%08X", value);
      return std::string(buffer);
    };
    for (size_t i = 0; i < MAX_PANIC_STACK_DEPTH; i++) {
      if (panicStack[i].sp == 0) {
        break;
      }
      info += "0x" + toHex(panicStack[i].sp) + ": ";
      for (size_t j = 0; j < 8; j++) {
        info += "0x" + toHex(panicStack[i].spp[j]) + " ";
      }
      info += "\n";
    }

    return info;
  }
}

bool isRebootFromPanic() {
  const auto resetReason = esp_reset_reason();
  if (resetReason == ESP_RST_PANIC || resetReason == ESP_RST_CPU_LOCKUP) {
    return true;
  }

  const bool watchdogReset =
      resetReason == ESP_RST_INT_WDT || resetReason == ESP_RST_TASK_WDT || resetReason == ESP_RST_WDT;
  return watchdogReset && panicCaptureMarker == PANIC_CAPTURE_MAGIC;
}

}  // namespace HalSystem
