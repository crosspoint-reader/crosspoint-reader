#pragma once

#include <cstdint>
#include <string>

class SyncRequest;

// Append-only history of measured reading sessions on the SD card
// (/.crosspoint/reading_sessions.jsonl, one JSON object per line):
//   doc    32-hex sync document id      start  Unix time of the first counted page
//   secs   active reading seconds       tz     UTC offset in minutes at the start
//   from/to  whole-book progress in basis points (0..10000)
//   path   SD path of the book when read   title  book title, at most 80 bytes
// path and title make the file readable on its own; they are never uploaded.
// The file is never trimmed, so the full history can be uploaded to a new account.
namespace readingSessionLog {

// Unix time for session timestamps: the RTC chip when present and set, else the
// system clock once it is set, else 0.
int64_t clockNow();

bool append(const std::string& document, const std::string& bookPath, const std::string& title, int64_t startTime,
            uint32_t seconds, uint16_t startProgressBp, uint16_t endProgressBp);

// Uploads sessions the configured account has not acknowledged, oldest first.
// Each request carries device_time, the clock that stamped its sessions as it
// would read without this boot's later time syncs, so the server can correct a
// clock that ran ahead.
// One call sends a bounded number; the rest follow on later syncs.
bool upload(SyncRequest& sync);

}  // namespace readingSessionLog
