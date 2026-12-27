#pragma once

#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

// The chips with assembly kernels in src/arch, written for their vector unit (PIE).
// Other chips have no kernels here, even if they have a PIE.
#if (defined(CONFIG_IDF_TARGET_ESP32S3) && CONFIG_IDF_TARGET_ESP32S3) || \
    (defined(CONFIG_IDF_TARGET_ESP32S31) && CONFIG_IDF_TARGET_ESP32S31)
#define IMAGE_OPS_HAS_SIMD_KERNELS 1
#else
#define IMAGE_OPS_HAS_SIMD_KERNELS 0
#endif

// Optimized image paths are on by default on those chips. A global 0/1 override
// applies on all targets; elsewhere the enabled paths use the portable kernels.
#ifndef CROSSPOINT_ACCELERATED_IMAGES
#define CROSSPOINT_ACCELERATED_IMAGES IMAGE_OPS_HAS_SIMD_KERNELS
#endif

#if CROSSPOINT_ACCELERATED_IMAGES != 0 && CROSSPOINT_ACCELERATED_IMAGES != 1
#error "CROSSPOINT_ACCELERATED_IMAGES must be 0 or 1"
#endif

// Use the assembly kernels. Every chip's folder in src/arch defines the same functions.
#define IMAGE_OPS_USE_SIMD (CROSSPOINT_ACCELERATED_IMAGES && IMAGE_OPS_HAS_SIMD_KERNELS)
