#include "ProfileSource.h"

#include <Logging.h>

#include "CrossPointSettings.h"
#include "OpdsServerStore.h"
#include "OpdsTokenStore.h"
#include "ReaderProfile.h"
#include "WifiCredentialStore.h"

namespace {
// An absent list starts empty. A malformed list must leave the active stores intact.
template <class Store>
bool loadList(Store& target, const char* path, const char* key) {
  if (!PersistableStoreBase::hasSavedFile(path)) return PersistableStoreBase::confirmMissing(path);
  JsonDocument doc;
  return PersistableStoreBase::readDocFromFile(path, doc) && doc[key].is<JsonArray>() &&
         target.fromJson(doc.as<JsonVariantConst>());
}

bool saveChoice(bool& current, bool useDevice) {
  const bool previous = current;
  current = useDevice;
  if (SETTINGS.saveToFile()) return true;
  current = previous;
  return false;
}
}  // namespace

bool ProfileSource::setWifi(bool useDevice) {
  if (useDevice == SETTINGS.useDeviceWifi) return true;
  const auto paths = ReaderProfile::networkPaths(useDevice, SETTINGS.useDeviceOpds);
  bool migrate;
  {
    WifiCredentialStore next;
    if (!loadList(next, paths.wifi, "credentials") || !saveChoice(SETTINGS.useDeviceWifi, useDevice)) return false;

    migrate = next.resaveRequested;
    std::scoped_lock lock(WIFI_STORE.storeMutex, WIFI_STORE.credentialMutex);
    WIFI_STORE.credentials.swap(next.credentials);
    WIFI_STORE.lastConnectedSsid.swap(next.lastConnectedSsid);
    ReaderProfile::bindNetwork(paths);
  }
  if (migrate && !WIFI_STORE.saveToFile()) LOG_ERR("PROFILE", "Could not migrate Wi-Fi credentials");
  return true;
}

bool ProfileSource::setOpds(bool useDevice) {
  if (useDevice == SETTINGS.useDeviceOpds) return true;
  const auto paths = ReaderProfile::networkPaths(SETTINGS.useDeviceWifi, useDevice);
  bool migrate;
  {
    OpdsServerStore servers;
    OpdsTokenStore tokens;
    if (!loadList(servers, paths.opds, "servers") || !loadList(tokens, paths.tokens, "tokens") ||
        !saveChoice(SETTINGS.useDeviceOpds, useDevice))
      return false;

    migrate = servers.resaveRequested;
    std::scoped_lock lock(OPDS_STORE.storeMutex, OPDS_TOKENS.storeMutex);
    OPDS_STORE.servers.swap(servers.servers);
    OPDS_TOKENS.entries.swap(tokens.entries);
    ReaderProfile::bindNetwork(paths);
  }
  if (migrate && !OPDS_STORE.saveToFile()) LOG_ERR("PROFILE", "Could not migrate OPDS credentials");
  return true;
}
