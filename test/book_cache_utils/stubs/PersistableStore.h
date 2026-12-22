#pragma once
#include <ArduinoJson.h>

template <typename T>
struct PersistableStore {
  int saves = 0;
  static T& getInstance() {
    static T store;
    return store;
  }
  bool saveToFile() {
    ++saves;
    return true;
  }
};
