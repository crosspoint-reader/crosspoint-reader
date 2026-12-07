#include "TailnetStorage.h"

#ifdef CROSSPOINT_TAILNET
#include <Preferences.h>
#include <tailtiny.h>

namespace tailnet {
namespace {
// Keep the namespace used by existing installations.
constexpr char identityNamespace[] = "picco_tailnet";
constexpr char enrolledKey[] = "enrolled";
constexpr char forgetPendingKey[] = "forget_pending";

}  // namespace

bool isEnrolled() {
  Preferences preferences;
  return preferences.begin(identityNamespace, true) && !preferences.getBool(forgetPendingKey) &&
         preferences.getBool(enrolledKey) && tailtiny_has_saved_identity();
}

bool saveEnrollment() {
  if (!tailtiny_has_saved_identity()) return false;
  Preferences preferences;
  return preferences.begin(identityNamespace) && !preferences.getBool(forgetPendingKey) &&
         preferences.putBool(enrolledKey, true) == 1;
}

bool completeForget() {
  Preferences preferences;
  if (!preferences.begin(identityNamespace)) return false;
  if (!preferences.getBool(forgetPendingKey)) return true;
  if (preferences.putBool(enrolledKey, false) != 1 || tailtiny_forget_identity() != ESP_OK) {
    return false;
  }
  return preferences.putBool(forgetPendingKey, false) == 1;
}

bool forgetStoredIdentity() {
  Preferences preferences;
  if (!preferences.begin(identityNamespace) || preferences.putBool(forgetPendingKey, true) != 1) return false;
  return completeForget();
}
}  // namespace tailnet
#endif
