#pragma once

using TaskHandle_t = void*;

// The task the code under test runs as; tests change it.
inline TaskHandle_t testCurrentTask = reinterpret_cast<TaskHandle_t>(1);
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return testCurrentTask; }
