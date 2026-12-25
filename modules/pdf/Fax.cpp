// CCITT Group 3 and Group 4 (ITU-T T.4 and T.6).

#include "Bilevel.h"

namespace pdf {
namespace {

// Codes for runs 0-63, then 64-1728 in steps of 64.
constexpr char WHITE_CODES[] =
    "00110101 000111 0111 1000 1011 1100 1110 1111 10011 10100 00111 01000 001000 000011 110100 110101 101010 101011 "
    "0100111 0001100 0001000 0010111 0000011 0000100 0101000 0101011 0010011 0100100 0011000 00000010 00000011 "
    "00011010 00011011 00010010 00010011 00010100 00010101 00010110 00010111 00101000 00101001 00101010 00101011 "
    "00101100 00101101 00000100 00000101 00001010 00001011 01010010 01010011 01010100 01010101 00100100 00100101 "
    "01011000 01011001 01011010 01011011 01001010 01001011 00110010 00110011 00110100 "
    "11011 10010 010111 0110111 00110110 00110111 01100100 01100101 01101000 01100111 011001100 011001101 011010010 "
    "011010011 011010100 011010101 011010110 011010111 011011000 011011001 011011010 011011011 010011000 010011001 "
    "010011010 011000 010011011 ";
constexpr char BLACK_CODES[] =
    "0000110111 010 11 10 011 0011 0010 00011 000101 000100 0000100 0000101 0000111 00000100 00000111 000011000 "
    "0000010111 0000011000 0000001000 00001100111 00001101000 00001101100 00000110111 00000101000 00000010111 "
    "00000011000 000011001010 000011001011 000011001100 000011001101 000001101000 000001101001 000001101010 "
    "000001101011 000011010010 000011010011 000011010100 000011010101 000011010110 000011010111 000001101100 "
    "000001101101 000011011010 000011011011 000001010100 000001010101 000001010110 000001010111 000001100100 "
    "000001100101 000001010010 000001010011 000000100100 000000110111 000000111000 000000100111 000000101000 "
    "000001011000 000001011001 000000101011 000000101100 000001011010 000001100110 000001100111 "
    "0000001111 000011001000 000011001001 000001011011 000000110011 000000110100 000000110101 0000001101100 "
    "0000001101101 0000001001010 0000001001011 0000001001100 0000001001101 0000001110010 0000001110011 0000001110100 "
    "0000001110101 0000001110110 0000001110111 0000001010010 0000001010011 0000001010100 0000001010101 0000001011010 "
    "0000001011011 0000001100100 0000001100101 ";
// Runs 1792-2560 for both colors.
constexpr char LONG_CODES[] =
    "00000001000 00000001100 00000001101 000000010010 000000010011 000000010100 000000010101 000000010110 "
    "000000010111 000000011100 000000011101 000000011110 000000011111 ";

constexpr int CODE_BITS = 13;
struct Run {
  int16_t length;
  uint8_t bits;  // 0 for an invalid code
};
struct Tables {
  Run color[2][1 << CODE_BITS];
};

void addCodes(Run* table, const char* codes, int run, int step) {
  for (const char* at = codes; *at; ++at) {
    uint32_t code = 0;
    int bits = 0;
    for (; *at != ' '; ++at, ++bits) code = code << 1 | (*at - '0');
    const uint32_t first = code << (CODE_BITS - bits);
    for (uint32_t i = 0; i < 1u << (CODE_BITS - bits); i++) {
      table[first + i] = {static_cast<int16_t>(run), static_cast<uint8_t>(bits)};
    }
    if (run == 63 && step == 1) step = 64, run = 0;
    run += step;
  }
}

struct Reader {
  Stream* input;
  uint8_t buffer[1024];
  size_t at = 0;
  size_t filled = 0;
  uint32_t bits = 0;
  int count = 0;
  int past = 0;  // zero bits added after the end

  uint32_t peek(int wanted) {
    while (count < wanted) {
      if (at == filled) {
        filled = input->read(buffer, sizeof(buffer));
        at = 0;
      }
      if (at < filled) {
        bits = bits << 8 | buffer[at++];
      } else {
        bits <<= 8;
        past += 8;
      }
      count += 8;
    }
    return bits >> (count - wanted) & ((1u << wanted) - 1);
  }
  void skip(int used) { count -= used; }
  bool ended() const { return past > count + 32; }
};

int readRun(Reader& reader, const Run* table) {
  int total = 0;
  while (true) {
    const Run run = table[reader.peek(CODE_BITS)];
    if (!run.bits) return -1;
    reader.skip(run.bits);
    total += run.length;
    if (run.length < 64) return total;
  }
}

void fillBlack(uint8_t* row, int from, int to) {
  for (; from < to && (from & 7); from++) row[from >> 3] |= 0x80 >> (from & 7);
  for (; from + 8 <= to; from += 8) row[from >> 3] = 0xFF;
  for (; from < to; from++) row[from >> 3] |= 0x80 >> (from & 7);
}

}  // namespace

void decodeFax(Stream* data, const FaxOptions& options, Bitmap& out) {
  auto* tables = pageNew<Tables>();
  for (int color = 0; color < 2; color++) {
    addCodes(tables->color[color], color ? BLACK_CODES : WHITE_CODES, 0, 1);
    addCodes(tables->color[color], LONG_CODES, 1792, 64);
  }
  auto* reader = pageNew<Reader>();
  reader->input = data;
  const int columns = out.width;
  // Positions where the color changes, starting from white. Four spare entries stop the searches below.
  auto* line = static_cast<int*>(pageAlloc((columns + 6) * sizeof(int)));
  auto* above = static_cast<int*>(pageAlloc((columns + 6) * sizeof(int)));
  int aboveCount = 0;
  for (int i = 0; i < 4; i++) above[i] = columns;

  for (int y = 0; y < out.height && !reader->ended(); y++) {
    cpm::poll();
    if (options.byteAligned) reader->skip(reader->count & 7);
    bool twoDimensional = options.k < 0;
    if (options.k >= 0) {
      // End-of-line codes: zeros and a one. Group 3 may leave them out.
      while (reader->peek(12) == 0 && !reader->ended()) reader->skip(1);
      if (reader->peek(12) == 1) reader->skip(12);
      if (options.k > 0) {
        twoDimensional = reader->peek(1) == 0;
        reader->skip(1);
      }
    } else if (reader->peek(24) == 0x001001) {
      break;  // end of the block
    }
    int count = 0;
    int position = 0;
    bool black = false;
    bool good = true;
    int search = 0;
    const auto change = [&](int at) {
      if (at < position) at = position;
      if (at > columns) at = columns;
      if (count <= columns) line[count++] = at;
      position = at;
    };
    while (position < columns && good) {
      if (!twoDimensional) {
        const int run = readRun(*reader, tables->color[black]);
        good = run >= 0;
        if (good) change(position + run);
        black = !black;
        continue;
      }
      // b1: the first change above, right of the position, towards the opposite color.
      while (search > 0 && above[search - 1] > position) --search;
      while (search < aboveCount && (above[search] <= position && (position > 0 || count > 0))) ++search;
      if ((search & 1) != black) ++search;
      const int b1 = search < aboveCount ? above[search] : columns;
      const int b2 = search + 1 < aboveCount ? above[search + 1] : columns;
      const uint32_t code = reader->peek(7);
      const auto vertical = [&](int offset, int bits) {
        reader->skip(bits);
        change(b1 + offset);
        black = !black;
      };
      if (code & 0x40) {
        vertical(0, 1);
      } else if (code >> 4 == 3) {
        vertical(1, 3);
      } else if (code >> 4 == 2) {
        vertical(-1, 3);
      } else if (code >> 4 == 1) {
        reader->skip(3);
        const int first = readRun(*reader, tables->color[black]);
        const int second = first < 0 ? -1 : readRun(*reader, tables->color[!black]);
        good = second >= 0;
        if (good) {
          change(position + first);
          change(position + second);
        }
      } else if (code >> 3 == 1) {
        reader->skip(4);
        position = b2;
      } else if (code >> 1 == 3) {
        vertical(2, 6);
      } else if (code >> 1 == 2) {
        vertical(-2, 6);
      } else if (code == 3) {
        vertical(3, 7);
      } else if (code == 2) {
        vertical(-3, 7);
      } else {
        good = false;
      }
    }
    if (!good) {
      if (options.k < 0) break;
      // The rest of the line is white. Go on at the next end-of-line code.
      if (count & 1) line[count++] = position;
      while (reader->peek(12) != 1 && !reader->ended()) reader->skip(1);
    }
    for (int i = 0; i < 4; i++) line[count + i] = columns;
    for (int i = 0; i < count; i += 2) fillBlack(out.row(y), line[i], line[i + 1]);
    int* swap = above;
    above = line;
    line = swap;
    aboveCount = count;
  }
}

}  // namespace pdf
