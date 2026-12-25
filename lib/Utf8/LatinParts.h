#pragma once
#include <Utf8.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>

namespace latin {
struct Parts {
  uint16_t composed, base, mark;
};
// Sorted accented letters with no outline of their own.
constexpr Parts parts[] = {
    {550, 65, 775},    {551, 97, 775},    {552, 69, 807},    {553, 101, 807},   {554, 214, 772},   {555, 246, 772},
    {556, 213, 772},   {557, 245, 772},   {558, 79, 775},    {559, 111, 775},   {562, 89, 772},    {563, 121, 772},
    {7680, 65, 805},   {7681, 97, 805},   {7682, 66, 775},   {7683, 98, 775},   {7684, 66, 803},   {7685, 98, 803},
    {7686, 66, 817},   {7687, 98, 817},   {7688, 199, 769},  {7689, 231, 769},  {7690, 68, 775},   {7691, 100, 775},
    {7694, 68, 817},   {7695, 100, 817},  {7700, 274, 768},  {7701, 275, 768},  {7702, 274, 769},  {7703, 275, 769},
    {7704, 69, 813},   {7705, 101, 813},  {7706, 69, 816},   {7707, 101, 816},  {7710, 70, 775},   {7711, 102, 775},
    {7712, 71, 772},   {7713, 103, 772},  {7714, 72, 775},   {7715, 104, 775},  {7718, 72, 776},   {7719, 104, 776},
    {7720, 72, 807},   {7721, 104, 807},  {7722, 72, 814},   {7723, 104, 814},  {7724, 73, 816},   {7725, 105, 816},
    {7726, 207, 769},  {7727, 239, 769},  {7728, 75, 769},   {7729, 107, 769},  {7730, 75, 803},   {7731, 107, 803},
    {7732, 75, 817},   {7733, 107, 817},  {7736, 7734, 772}, {7737, 7735, 772}, {7756, 213, 769},  {7757, 245, 769},
    {7758, 213, 776},  {7759, 245, 776},  {7760, 332, 768},  {7761, 333, 768},  {7762, 332, 769},  {7763, 333, 769},
    {7764, 80, 769},   {7765, 112, 769},  {7766, 80, 775},   {7767, 112, 775},  {7768, 82, 775},   {7769, 114, 775},
    {7772, 7770, 772}, {7773, 7771, 772}, {7774, 82, 817},   {7775, 114, 817},  {7776, 83, 775},   {7777, 115, 775},
    {7780, 346, 775},  {7781, 347, 775},  {7782, 352, 775},  {7783, 353, 775},  {7784, 7778, 775}, {7785, 7779, 775},
    {7786, 84, 775},   {7787, 116, 775},  {7794, 85, 804},   {7795, 117, 804},  {7796, 85, 816},   {7797, 117, 816},
    {7798, 85, 813},   {7799, 117, 813},  {7800, 360, 769},  {7801, 361, 769},  {7802, 362, 776},  {7803, 363, 776},
    {7806, 86, 803},   {7807, 118, 803},  {7814, 87, 775},   {7815, 119, 775},  {7816, 87, 803},   {7817, 119, 803},
    {7818, 88, 775},   {7819, 120, 775},  {7820, 88, 776},   {7821, 120, 776},  {7822, 89, 775},   {7823, 121, 775},
    {7828, 90, 817},   {7829, 122, 817},  {7830, 104, 817},  {7831, 116, 776},  {7832, 119, 778},  {7833, 121, 778},
    {7835, 383, 775}};

// Byte check for U+01C0-023F and U+1E00-1EFF.
inline bool mayNeedParts(const char* text) {
  for (const auto* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
    if (*p == 0xC7 || *p == 0xC8 || (*p == 0xE1 && p[1] >= 0xB8 && p[1] <= 0xBB)) return true;
  }
  return false;
}
inline const Parts* find(uint32_t cp) {
  const auto* it = std::lower_bound(std::begin(parts), std::end(parts), cp,
                                    [](const Parts& row, uint32_t value) { return row.composed < value; });
  return it != std::end(parts) && it->composed == cp ? it : nullptr;
}
// Returns text itself when nothing needs splitting.
inline const char* split(const char* text, std::string& buffer) {
  std::string out;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  const auto* copied = p;
  while (*p) {
    const auto* start = p;
    const Parts* row = find(utf8NextCodepoint(&p));
    if (!row) continue;
    out.append(reinterpret_cast<const char*>(copied), start - copied);
    utf8AppendCodepoint(row->base, out);
    utf8AppendCodepoint(row->mark, out);
    copied = p;
  }
  if (out.empty()) return text;
  out.append(reinterpret_cast<const char*>(copied), p - copied);
  buffer.swap(out);
  return buffer.c_str();
}
}  // namespace latin
