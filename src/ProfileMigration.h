#pragma once

// Called only while profiles.json records a pending upgrade.
bool migrateFirstProfile(void (*service)());
