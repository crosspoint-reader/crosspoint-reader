#pragma once
#include <ShapingTokens.h>
#include <Utf8.h>

#include <cstdint>
#include <string>

#include "noto/MarkRules.h"

// Mark placement for Thai, Lao, Hmong, Meetei Mayek and Thaana. These scripts need no reordering,
// so small tables replace a full layout font. Tables are generated from the Noto fonts.

namespace markLayout {
using namespace freeink::noto::marks;
constexpr unsigned firstToken = 8194;

template <class T, size_t N>
int findKey(const T (&keys)[N], unsigned value) {
  unsigned lo = 0, hi = N;
  while (lo < hi) {
    unsigned mid = (lo + hi) / 2;
    if (keys[mid] < value)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < N && keys[lo] == value ? int(lo) : -1;
}
// Whether shape() has work to do in this text.
inline bool contains(const char* text) {
  for (auto p = reinterpret_cast<const unsigned char*>(text); *p; p++) {
    if (*p == 0xf0 && p[1] == 0x9e && (p[2] == 0x84 || p[2] == 0x85)) return true;  // Nyiakeng Puachue Hmong
    if (*p == 0xea && p[1] == 0xaf) return true;                                    // Meetei Mayek
    if (*p == 0xde && p[1] >= 0x80 && p[1] <= 0xb1) return true;                    // Thaana
    if (*p == 0xe0 && p[1] >= 0xb8 && p[1] <= 0xbb) return true;                    // Thai and Lao
  }
  return false;
}
inline int scale(int u, int px) { return (u * ((px << 22) / 1000) + 32768) >> 16; }
inline int pixels(int v) { return v < 0 ? -((-v + 32) / 64) : (v + 32) / 64; }
inline unsigned select(unsigned axis, unsigned base) {
  if (!axis) return 0;
  auto c = cols[axis - 1];
  unsigned bits = c.selector >> 13;
  unsigned pos = base * bits;
  const auto* p = selectBase + (c.selector & 8191) + (pos >> 3);
  unsigned rank = ((p[0] + 256u * p[1]) >> (pos & 7)) & ((1u << bits) - 1);
  return values[c.offset + rank];
}
inline int coordinate(unsigned code, int px, bool shifted = false) {
  if (code >= 32768) code = kerned[2 * (code - 32768) + shifted];
  if (!code) return 0;
  unsigned data = code >= 2048 ? exceptions[code - 2048] : code;
  int units = int(data & 2047);
  int val = pixels(scale(units >= 1024 ? units - 2048 : units, px));
  if (px >= 17 && px <= 47) {
    for (data >>= 11; data; data >>= 7)
      if ((data & 63) == unsigned(px)) return val + ((data & 64) ? -1 : 1);
  }
  return val;
}
inline void emit(unsigned id, int adj, int dx, int dy, int px, std::string& out) {
  int advance = (scale(widths[id], px) + scale(adj, px) + 2) / 4;
  utf8AppendCodepoint(shaping::advanceToken(advance), out);
  if (dx || dy) utf8AppendCodepoint(shaping::offsetToken(dx, dy), out);
  utf8AppendCodepoint(shaping::glyphToken(firstToken + id), out);
}
namespace hmnp {
constexpr uint8_t ids[] = {0,  1,  2,   3,   4,  5,   6,   7,   8,  9,  10, 11, 12, 13, 14,  15,  16,  17,  18, 19,
                           20, 21, 22,  23,  24, 25,  26,  27,  28, 29, 30, 31, 32, 33, 34,  35,  36,  37,  38, 39,
                           40, 41, 42,  43,  44, 255, 255, 255, 45, 46, 47, 48, 49, 50, 51,  52,  53,  54,  55, 56,
                           57, 58, 255, 255, 59, 60,  61,  62,  63, 64, 65, 66, 67, 68, 255, 255, 255, 255, 69, 70};
constexpr int16_t anchors[] = {337, 340, 357, 336, 339, 367, 325,  515,  339,  295,  373,  311,  330,
                               308, 299, 296, 312, 304, 356, 301,  351,  314,  319,  299,  341,  333,
                               287, 339, 302, 349, 348, 316, 321,  295,  292,  238,  217,  250,  218,
                               267, 350, 276, 258, 238, 272, -241, -258, -263, -265, -260, -253, -259};
constexpr uint16_t keys[] = {
    3,    7,    10,   20,   35,   36,   37,   55,   56,   57,   58,   59,   60,   83,   90,   100,  103,  115,  122,
    123,  149,  152,  163,  170,  180,  183,  195,  202,  203,  229,  232,  243,  250,  260,  263,  275,  282,  283,
    309,  312,  340,  356,  359,  363,  380,  389,  420,  436,  439,  443,  460,  469,  483,  490,  500,  503,  515,
    522,  523,  549,  552,  565,  580,  596,  597,  620,  660,  676,  679,  683,  700,  709,  963,  970,  980,  983,
    995,  1002, 1003, 1029, 1032, 1055, 1072, 1078, 1080, 1082, 1104, 1118, 1123, 1130, 1140, 1143, 1155, 1162, 1163,
    1189, 1192, 1203, 1208, 1210, 1214, 1215, 1217, 1219, 1220, 1222, 1223, 1224, 1225, 1232, 1233, 1235, 1236, 1237,
    1238, 1240, 1241, 1242, 1243, 1255, 1256, 1257, 1258, 1259, 1260, 1264, 1271, 1278, 1305, 1441, 1442, 1444, 1446,
    1451, 1452, 1457, 1458, 1469, 1471, 1476, 1484, 1500, 1501, 1505, 1523, 1530, 1540, 1541, 1620, 1637, 1642, 1717,
    1763, 1770, 1780, 1783, 1795, 1802, 1803, 1829, 1832, 1860, 1875, 1876, 1883, 1900, 1940, 1955, 1962, 2083, 2090,
    2100, 2103, 2115, 2122, 2123, 2149, 2152, 2180, 2196, 2199, 2203, 2220, 2229, 2260, 2276, 2279, 2283, 2300, 2309,
    2323, 2327, 2330, 2340, 2355, 2356, 2357, 2375, 2376, 2377, 2378, 2379, 2380, 2407, 2409, 2436, 2437, 2442, 2443,
    2460, 2483, 2490, 2500, 2503, 2515, 2522, 2523, 2549, 2552, 2585, 2677, 2723, 2730, 2740, 2742, 2743, 2755, 2756,
    2757, 2762, 2763, 2776, 2780, 2801, 2803, 2804, 2805, 2810, 2811, 2818, 2820, 2822, 2823, 2825, 2831, 2835, 2836,
    2837, 2842, 2843, 2844, 2855, 2856, 2857, 2859, 2860, 2900, 2916, 2919, 2923, 2940, 2949, 2967, 2980, 3043, 3047,
    3049, 3050, 3060, 3063, 3067, 3079, 3082, 3083, 3095, 3096, 3097, 3098, 3099, 3123, 3130, 3140, 3142, 3155, 3156,
    3162, 3175, 3176, 3177, 3178, 3179, 3180, 3201, 3202, 3204, 3206, 3211, 3212, 3217, 3218, 3229, 3231, 3236, 3244,
    3260, 3261, 3265, 3300, 3306, 3308, 3363, 3367, 3370, 3380, 3382, 3383, 3395, 3396, 3397, 3402, 3403, 3415, 3416,
    3417, 3419, 3420, 3447, 3449, 3476, 3477, 3482, 3483, 3500, 3540, 3555, 4820, 4836, 4839, 4843, 4860, 4869, 4883,
    4890, 4916, 4917, 4922, 4923, 4935, 4936, 4937, 4938, 4939, 4940, 5123, 5130, 5140, 5143, 5155, 5162, 5163, 5189,
    5192, 5201, 5202, 5204, 5206, 5211, 5212, 5217, 5218, 5229, 5231, 5236, 5244, 5260, 5261, 5265, 5347, 5349, 5352,
    5429, 5430, 5535, 5552, 5558, 5560, 5584, 5587, 5589, 5592, 5598, 5620, 5636, 5639, 5643, 5660, 5669, 5747, 5749,
    5826, 5827, 5829, 5830, 5832, 5855, 5872, 5878, 5880, 5904, 5909, 5912, 5913, 5918, 6241, 6242, 6244, 6246, 6251,
    6252, 6257, 6258, 6269, 6271, 6276, 6284, 6300, 6301, 6305};
constexpr int8_t adjust[] = {
    -10, -5,  -10, -15, -20, -20, -10, -10, -10, -10, -10, -10, -20, -10, -10, -15, -10, -10, -15, -10, -10, -10, -10,
    -10, -15, -10, -10, -15, -10, -10, -10, -10, -10, -15, -10, -10, -15, -10, -10, -10, -10, -10, -5,  -10, -10, -15,
    -10, -10, -5,  -10, -10, -15, -10, -10, -15, -10, -10, -15, -10, -10, -10, -10, -10, -10, -10, -10, -10, -10, -5,
    -10, -10, -15, -10, -10, -15, -10, -10, -15, -10, -10, -10, -5,  -5,  -5,  -5,  10,  -5,  -5,  -10, -10, -15, -10,
    -10, -15, -10, -10, -10, -20, -10, -20, -5,  -15, -5,  -5,  -10, -20, -10, -10, -5,  -15, -5,  -30, -30, -20, -15,
    -15, -10, -15, -15, -20, -20, -20, -20, -20, -30, -15, -10, -15, -10, -5,  -5,  -5,  -5,  -5,  -5,  1,   -5,  -5,
    -5,  -10, -5,  -10, -5,  -5,  -10, -10, -10, 10,  -10, 10,  10,  10,  -10, -10, -15, -10, -10, -15, -10, -10, -10,
    -10, -10, -10, -10, -10, -12, -5,  -10, -10, -10, -15, -10, -10, -15, -10, -10, -10, -10, -10, -5,  -10, -10, -15,
    -10, -10, -5,  -10, -10, -15, -10, -5,  -10, -15, -20, -20, -10, -10, -10, -10, -10, -10, -20, -10, -10, -10, -5,
    -10, -10, -10, -10, -10, -15, -10, -10, -15, -10, -10, -10, -10, 10,  -10, -10, -20, -10, -10, -10, -20, -10, -20,
    -10, -10, -20, -10, -10, -10, -10, -10, -10, -10, -10, -10, -10, -10, -10, -40, -10, -10, -30, -20, -10, -10, -10,
    -10, -10, -10, -10, -10, -5,  -10, -10, -15, -10, -10, -5,  -10, -10, -5,  -15, -10, -10, -10, -10, -10, 10,  10,
    10,  10,  10,  -5,  -5,  -10, -10, -10, -25, -5,  -10, -10, -10, -10, -10, -25, -5,  -5,  -5,  -5,  -5,  -5,  1,
    -5,  -5,  -5,  -10, -5,  -10, -5,  -5,  -5,  10,  10,  -20, 10,  -20, -10, -10, -10, -30, -30, -10, -40, -20, -20,
    -20, -20, -20, -30, -10, -10, -10, -5,  -10, -10, -10, -10, -10, -10, -10, -5,  -10, -10, -15, -30, -30, -70, -20,
    -50, -20, -50, -50, -50, -50, -50, -70, -10, -10, -15, -10, -10, -15, -10, -10, -10, -5,  -5,  -5,  -5,  -5,  -5,
    1,   -5,  -5,  -5,  -10, -5,  -10, -5,  -5,  -25, -50, -20, 20,  10,  -10, -10, -10, -10, -10, 20,  30,  10,  -10,
    -10, -10, -5,  -10, -10, -15, -15, -10, 10,  10,  10,  10,  5,   -10, -10, -10, -10, -10, 20,  -10, -10, -10, -5,
    -5,  -5,  -5,  -5,  -5,  1,   -5,  -5,  -5,  -10, -5,  -10, -5,  -5};
inline bool write(unsigned c, const unsigned char*& p, int px, std::string& out) {
  if (c >= 80 || ids[c] == 255) return false;
  constexpr unsigned first = 290;
  auto next = p;
  unsigned right = *next ? utf8NextCodepoint(&next) - 0x1e100u : 80;
  const bool marked = c < 45 && right >= 48 && right < 55;
  unsigned mark = right;
  if (marked) {
    p = next;
    right = *next ? utf8NextCodepoint(&next) - 0x1e100u : 80;
  }
  const int index = right < 80 ? findKey(keys, c * 80 + right) : -1;
  const int kern = index < 0 ? 0 : adjust[index];
  emit(first + ids[c], kern, 0, 0, px, out);
  if (marked) {
    // The attachment point stays fixed when kerning moves the next pen.
    const int dx =
        ((anchors[c] - anchors[mark - 3]) * px * 64 + 500) / 1000 - scale(widths[first + ids[c]], px) - scale(kern, px);
    emit(first + ids[mark], 0, pixels(dx), 0, px, out);
  }
  return true;
}
}  // namespace hmnp

namespace mtei {
constexpr uint8_t classes[] = {5, 5, 0, 0, 10, 0, 0, 0, 0, 5, 0, 5, 0, 0, 0, 0, 0, 0,
                               0, 0, 0, 0, 0,  0, 0, 0, 0, 5, 0, 0, 5, 0, 0, 0, 0};
constexpr uint8_t forms[] = {45, 58, 61, 56, 59, 62, 57, 60, 63};
constexpr int16_t dx[] = {-46, -51, -56, -65, 3,   -61, -7,  -16, -7,  -4,  -17,  -26,  3,    -22,  -7,  -16, -24, 9,
                          -34, -43, -3,  -53, -13, -22, -10, -13, -20, -29, -116, -17,  -126, -135, 27,  -17, 17,  8,
                          -27, -33, -37, -46, 8,   10,  -2,  -11, 29,  30,  19,   10,   -7,   -24,  -17, -26, 21,  -61,
                          11,  2,   4,   -32, -6,  -15, -19, -32, -29, -38, -6,   3,    -16,  -25,  9,   -12, -1,  -10,
                          -11, 4,   -21, -30, 24,  -61, 14,  5,   -38, -89, -48,  -57,  46,   34,   36,  27,  67,  15,
                          57,  48,  8,   7,   -2,  -11, -11, -37, -21, -30, -13,  -165, -23,  -32,  -43, -55, -53, -62,
                          -30, -45, -40, -49, -11, -21, -21, -30, 11,  -24, 1,    -8,   -19,  14,   -29, -38, -8,  -22,
                          -18, -27, 20,  0,   10,  1,   -34, -44, -44, -53, 4,    4,    -6,   -15};
constexpr int8_t dy[] = {-10, 0, 29, 29};
inline bool write(unsigned c, const unsigned char*& p, int px, std::string& out) {
  if (c >= 58 || c == 46 || c == 47) return false;
  constexpr unsigned first = 361;
  emit(first + (c >= 48 ? c - 2 : c), 0, 0, 0, px, out);
  if (c >= 35 || !*p) return true;
  auto next = p;
  unsigned mark = utf8NextCodepoint(&next) - 0xabc0u;
  if (mark == 45 && *next) {
    auto look = next;
    unsigned right = utf8NextCodepoint(&look) - 0xabc0u;
    if (right < 35) {
      unsigned form = (classes[c] & 3) + 3 * (classes[right] >> 2);
      emit(first + forms[form], 0, forms[form] == 45 ? 0 : -px, 0, px, out);
      p = next;
    }
  } else if (mark == 37 || (mark >= 40 && mark <= 42)) {
    unsigned column = mark == 37 ? 0 : mark - 39;
    int width = widths[first + c];
    int x = scale(width + dx[4 * c + column], px) - scale(width, px);
    emit(first + mark, 0, pixels(x), -pixels(scale(dy[column], px)), px, out);
    p = next;
  }
  return true;
}

}  // namespace mtei

namespace thaa {
constexpr int16_t bases[] = {
    342, 517,  366, 517,  429, 517, 317, 517,  405, 517,  332, 517, 351, 517, 264, 517,  259, 517,  264, 517,
    264, 517,  312, 517,  293, 517, 215, 517,  273, 517,  332, 517, 547, 517, 176, 517,  264, 517,  366, 517,
    405, 517,  244, 517,  283, 517, 264, 517,  220, 650,  342, 517, 303, 551, 342, 655,  293, 551,  537, 605,
    547, 517,  405, 517,  293, 517, 268, 551,  244, 517,  264, 551, 244, 551, 215, 551,  264, 517,  224, -59,
    224, -59,  224, -59,  224, -59, 273, -59,  244, -59,  224, -59, 195, -59, 166, -59,  205, -59,  215, -59,
    244, -59,  205, -59,  224, -59, 224, -59,  273, -166, 224, -59, 205, -59, 244, -166, 244, -166, 215, -59,
    117, -166, 244, -166, 273, -59, 273, -59,  224, -59,  224, -59, 293, -59, 293, -59,  224, -59,  224, -59,
    224, -59,  195, -107, 195, -59, 205, -117, 166, -59,  224, -59, 166, -59, 273, -166};
constexpr int16_t marks[] = {166, 439, 215, 439, 107, -49, 146, -49, 127, 439, 293,
                             439, 156, 439, 293, 439, 224, 439, 176, 439, 137, 439};
inline bool write(unsigned c, const unsigned char*& p, int px, std::string& out) {
  if (c >= 50) return false;
  constexpr unsigned first = 425;
  if (c < 38 || c == 49) {
    while (*p) {
      auto next = p;
      const unsigned m = utf8NextCodepoint(&next) - 0x7a6u;
      if (m >= 11) break;
      const unsigned row = (m == 2 || m == 3) ? 39 : 0;
      const auto* base = bases + 2 * (row + (c == 49 ? 38 : c));
      const auto* mark = marks + 2 * m;
      // The bidi pass keeps marks after their base. Paint from the same pen origin.
      int x = pixels(scale(base[0] - mark[0], px));
      int y = pixels(scale(base[1] - mark[1], px));
      emit(first + 38 + m, 0, x, -y, px, out);
      p = next;
    }
  }
  emit(first + c, 0, 0, 0, px, out);
  return true;
}

}  // namespace thaa
inline void rewrite(int px, const char* text, std::string& out) {
  out.clear();
  auto p = reinterpret_cast<const unsigned char*>(text);
  unsigned previous = 0;
  while (*p) {
    const auto start = p;
    unsigned cp = utf8NextCodepoint(&p), idx = cp - 0xe00;
    bool prefix = previous >= 0xec0 && previous <= 0xec4;
    previous = cp;
    if (hmnp::write(cp - 0x1e100u, p, px, out)) continue;
    if (mtei::write(cp - 0xabc0u, p, px, out)) continue;
    if (thaa::write(cp - 0x780u, p, px, out)) continue;
    if (idx >= 256 || !nominal[idx]) {
      out.append(reinterpret_cast<const char*>(start), p - start);
      continue;
    }
    unsigned id = nominal[idx] - 1;
    unsigned base = group[idx];
    if (base == 255) {
      if ((idx & 127) == 0x33) {
        emit(nominal[idx + 26] - 1, 0, 0, 0, px, out);
        id = nominal[idx - 1] - 1;
      }
      emit(id, 0, 0, 0, px, out);
      continue;
    }
    // Longest known mark sequence, up to three code points.
    int rule = -1, adj = 0;
    unsigned key = 1 + (idx >> 7);
    unsigned normalized = 2;
    bool nikhahit = false, spacing = false;
    auto q = p;
    for (int n = 0; n < 3 && *q; n++) {
      unsigned next = utf8NextCodepoint(&q);
      if ((next >> 7) != (cp >> 7)) break;
      unsigned j = next - 0xe00;
      if (group[j] != 255) {
        if (!n) {
          int pair = findKey(pairKeys, idx * 128 + (j & 127));
          if (pair >= 0) {
            unsigned code = pairValues[pair];
            if (code < 256) {
              adj = int(code) - 128;
              // Thai lo chula loses its kern when an above mark selects its alternate.
              if (next == 0xe2c && *q) {
                auto t = q;
                unsigned mark = utf8NextCodepoint(&t);
                if (mark >= 0xe38 && mark <= 0xe3a && *t) mark = utf8NextCodepoint(&t);
                if (mark == 0xe31 || (mark >= 0xe33 && mark <= 0xe37) || (mark >= 0xe47 && mark <= 0xe4e)) adj = 0;
              }
            } else {
              id = code - 256;
              p = q;
            }
          }
        }
        break;
      }
      if (next == 0xecd)
        nikhahit = true;
      else
        normalized = 128 * normalized + (j & 127);
      if (next == 0xeba) spacing = true;
      key = 128 * key + (j & 127);
      int r = findKey(suffix, key);
      if (r >= 0) {
        int alt = prefix ? findKey(suffix, key + (1u << 26)) : -1;
        rule = alt >= 0 ? alt : r;
        p = q;
      }
    }
    if (rule < 0) {
      emit(id, adj, 0, 0, px, out);
      continue;
    }
    previous = 0;
    bool attachment = false;
    if (*p && (suffix[rule] & 127) != 0x33) {
      auto look = p;
      unsigned next = utf8NextCodepoint(&look);
      if (next >= 0xec2 && next <= 0xec4) {
        int alt = findKey(suffix, suffix[rule] + (1u << 25));
        if (alt >= 0) rule = alt;
      }
      // Lao nikhahit followed by aa has the same decomposition as am.
      if (next == 0xeb2 && nikhahit) {
        int combined = findKey(suffix, 128 * normalized + 0x33);
        if (combined >= 0) {
          rule = combined;
          p = look;
        }
      } else if (next == 0xeb2 && !spacing && idx >= 128) {
        int pair = findKey(pairKeys, idx * 128 + 0x32);
        if (pair >= 0) {
          attachment = true;
          adj = int(pairValues[pair]) - 128;
        }
      } else if (!spacing && (next >> 7) == (cp >> 7)) {
        int pair = findKey(pairKeys, idx * 128 + (next & 127));
        if (pair >= 0 && pairValues[pair] < 256) adj = int(pairValues[pair]) - 128;
      }
    }
    for (int slot = 0; slot < 5; slot++) {
      const auto* fields = axes + 3 * recipe[5 * rule + slot];
      unsigned glyph = select(fields[0], base);
      if (!glyph) {
        if (!slot) emit(id, adj, 0, 0, px, out);
        continue;
      }
      int dx = coordinate(select(fields[1], base), px, slot && attachment);
      int dy = -coordinate(select(fields[2], base), px);
      emit((glyph & 255) - 1, glyph > 255 ? -30 : (slot ? 0 : adj), dx, dy, px, out);
    }
  }
}
}  // namespace markLayout
