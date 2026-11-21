#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

// Line breaks inside Thai, Lao, Myanmar and Khmer text, which writes words
// without spaces between them. Without a dictionary the breaks fall between
// syllables, found from the shape of each cluster (indic::syllableBreakAllowed
// keeps clusters whole):
//
//   * Thai, Lao and Khmer: a cluster with a vowel (or a leading vowel) opens
//     a syllable; a bare consonant after it closes that syllable, and a bare
//     consonant after such a final opens the next syllable only when a vowel
//     follows. A break falls before a cluster that opens a syllable after a
//     complete one. ภาษาไทย -> ภา|ษา|ไทย, ประเทศ -> ประ|เทศ.
//   * Myanmar: a break falls before every letter that does not close the
//     syllable before it (with asat or stacking). မြန်မာ -> မြန်|မာ.
//
// A phrase stays one word and is split only where a line ends: fonts shape
// across syllables (Myanmar spacing before medial Ra, Thai kerning), so
// syllables shaped apart would draw differently from the whole phrase.
//
// In Thai, Lao and Khmer a bare consonant can close one syllable or open the
// next, and the rules sometimes guess wrong, so now and then a break falls
// inside a syllable. Breaks never fall inside a cluster, between scripts, or
// before digits and punctuation that end a phrase.
namespace SoutheastAsianBreaks {

// True when `text` holds Thai, Lao, Myanmar or Khmer. A byte scan.
bool contains(std::string_view text);

// Byte offsets inside `text` where a line may break between two syllables.
// Empty when there are none (the common case: no Thai, Lao, Myanmar or
// Khmer text, found by a byte scan).
std::vector<size_t> breakByteOffsets(std::string_view text);

// The last offset breakByteOffsets() would return, 0 when there is none.
// Allocates nothing.
size_t lastBreakByteOffset(std::string_view text);

// Every cluster boundary of these scripts inside `text`: where a word that
// does not fit on a line may be split when no better break exists. Empty
// when there are none.
std::vector<size_t> clusterByteOffsets(std::string_view text);

}  // namespace SoutheastAsianBreaks
