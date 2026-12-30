#pragma once
// PluginEvents.cpp tells the favorites store when a failed overwrite leaves a
// book missing from its path. The drain-budget test does not cover favorites.
class FavoritesStore {
 public:
  static FavoritesStore& getInstance() {
    static FavoritesStore instance;
    return instance;
  }
  void forgetIfGone(const char*) {}
};
#define FAVORITES FavoritesStore::getInstance()
