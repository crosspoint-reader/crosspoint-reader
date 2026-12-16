#pragma once

// Samples input for the upload cancel check. A key found down gets a second
// sample past the debounce; a one-frame action (power-button Back, Home) is
// read before that sample clears it.
template <typename Sample, typename Requested, typename InputActive, typename Wait>
bool uploadCancelRequested(Sample sample, Requested requested, InputActive inputActive, Wait wait) {
  sample();
  if (requested()) return true;
  if (!inputActive()) return false;
  wait();
  sample();
  return requested();
}
