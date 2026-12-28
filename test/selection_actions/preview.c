#include <dessen.h>

static char payload[10240 + 1];

static const char* checkLaunch(void) {
  char probe = '!';
  int n = dsn_launch_context(&probe, 1);
  if (n == 0) return "No selection";
  if (n == DSN_ERR_UNAVAILABLE || n == DSN_ERR_INVALID) return "Launch context unavailable";
  if (n != DSN_ERR_TOO_BIG || probe != '!') return "Short read failed";
  n = dsn_launch_context(payload, sizeof(payload) - 1);
  if (n <= 0 || n >= (int)sizeof(payload)) return "Retry failed";
  payload[n] = 0;
  if (dsn_launch_context(payload, sizeof(payload) - 1) != 0) return "Selection reused";
  return "Selection received once";
}

int main(void) {
  const char* status = checkLaunch();
  dsn_clear();
  dsn_text(24, 36, status);
  char dir[160];
  if (dsn_fs_app_dir(dir, sizeof(dir)) >= 0) dsn_text(24, 80, dir);
  dsn_text_box(24, 140, dsn_screen_width() - 48, dsn_screen_height() - 180, payload, dsn__len(payload), DSN_FONT_BODY,
               DSN_ALIGN_LEFT, 12, 0);
  dsn_refresh();
  dsn_wait_event();
  return 0;
}
