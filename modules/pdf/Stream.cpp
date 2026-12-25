#include "Stream.h"

#include <ctype.h>
#include <zlib.h>

namespace pdf {
namespace {

constexpr size_t MAX_STREAM_BYTES = 6 * 1024 * 1024;
constexpr size_t BUFFER_BYTES = 4096;

struct MemoryStream final : Stream {
  const uint8_t* at = nullptr;
  size_t left = 0;
  size_t read(uint8_t* out, size_t bytes) override {
    if (bytes > left) bytes = left;
    memcpy(out, at, bytes);
    at += bytes;
    left -= bytes;
    return bytes;
  }
};

struct ObjectStream final : Stream {
  pdfio_stream_t* stream = nullptr;
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (stream && done < bytes) {
      const ssize_t got = pdfioStreamRead(stream, out + done, bytes - done);
      if (got <= 0) break;
      done += got;
    }
    return done;
  }
  void close() override {
    if (stream) pdfioStreamClose(stream);
    stream = nullptr;
  }
};

// A filter that reads its input through a buffer.
struct Filter : Stream {
  Stream* input = nullptr;
  uint8_t buffer[BUFFER_BYTES];
  size_t position = 0;
  size_t filled = 0;

  int next() {
    if (position == filled) {
      filled = input->read(buffer, sizeof(buffer));
      position = 0;
      if (!filled) return -1;
    }
    return buffer[position++];
  }
  void close() override { input->close(); }

 protected:
  ~Filter() = default;
};

struct FlateStream final : Filter {
  z_stream state{};
  bool started = false;
  bool finished = false;
  size_t read(uint8_t* out, size_t bytes) override {
    if (!started) {
      started = true;
      if (inflateInit(&state) != Z_OK) cpm::fail(CPM_NO_MEMORY, "inflate");
    }
    state.next_out = out;
    state.avail_out = bytes;
    while (!finished && state.avail_out) {
      if (!state.avail_in) {
        state.avail_in = input->read(buffer, sizeof(buffer));
        state.next_in = buffer;
        if (!state.avail_in) break;
      }
      const int status = inflate(&state, Z_NO_FLUSH);
      if (status != Z_OK && status != Z_BUF_ERROR) finished = true;  // the end, or damage: keep what there is
    }
    return bytes - state.avail_out;
  }
  void close() override {
    if (started) inflateEnd(&state);
    started = false;
    finished = true;
    Filter::close();
  }
};

struct LzwStream final : Filter {
  struct Entry {
    uint16_t previous;
    uint16_t length;
    uint8_t first;
    uint8_t last;
  };
  Entry table[4096];
  uint8_t word[4097];
  size_t wordBytes = 0;
  size_t wordAt = 0;
  uint32_t bits = 0;
  int bitCount = 0;
  int width = 9;
  int count = 258;
  int previous = -1;
  int early = 1;
  bool finished = false;

  int code() {
    while (bitCount < width) {
      const int byte = next();
      if (byte < 0) return 257;
      bits = bits << 8 | byte;
      bitCount += 8;
    }
    bitCount -= width;
    return bits >> bitCount & ((1 << width) - 1);
  }
  Entry entry(int value) const {
    if (value < 256) return {0, 1, static_cast<uint8_t>(value), static_cast<uint8_t>(value)};
    return table[value];
  }
  void expand(int value) {
    wordBytes = entry(value).length;
    wordAt = 0;
    for (size_t i = wordBytes; i-- > 0;) {
      const Entry e = entry(value);
      word[i] = e.last;
      value = e.previous;
    }
  }
  void step() {
    const int value = code();
    if (value == 257) {
      finished = true;
      return;
    }
    if (value == 256) {
      width = 9;
      count = 258;
      previous = -1;
      return;
    }
    if (value > count || (value == count && previous < 0) || (value >= 256 && value < 258)) {
      finished = true;
      return;
    }
    if (previous >= 0 && count < 4096) {
      const Entry before = entry(previous);
      const uint8_t added = value == count ? before.first : entry(value).first;
      table[count++] = {static_cast<uint16_t>(previous), static_cast<uint16_t>(before.length + 1), before.first, added};
    }
    if (value >= count) {
      finished = true;
      return;
    }
    expand(value);
    previous = value;
    if (count + early >= 1 << width && width < 12) ++width;
  }
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (done < bytes) {
      if (wordAt < wordBytes) {
        out[done++] = word[wordAt++];
      } else if (finished) {
        break;
      } else {
        step();
      }
    }
    return done;
  }
};

struct RunLengthStream final : Filter {
  int copy = 0;
  int repeat = 0;
  uint8_t value = 0;
  bool finished = false;
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (done < bytes && !finished) {
      if (repeat) {
        out[done++] = value;
        --repeat;
        continue;
      }
      const int byte = next();
      if (byte < 0) break;
      if (copy) {
        out[done++] = byte;
        --copy;
      } else if (byte < 128) {
        copy = byte + 1;
      } else if (byte == 128) {
        finished = true;
      } else {
        repeat = 257 - byte;
        value = next();
      }
    }
    return done;
  }
};

struct HexStream final : Filter {
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (done < bytes) {
      int digits = 0;
      int value = 0;
      int byte = 0;
      while (digits < 2 && (byte = next()) >= 0 && byte != '>') {
        if (!isxdigit(byte)) continue;
        value = value << 4 | (isdigit(byte) ? byte - '0' : (byte | 0x20) - 'a' + 10);
        ++digits;
      }
      if (!digits) break;
      out[done++] = digits == 1 ? value << 4 : value;
    }
    return done;
  }
};

struct Ascii85Stream final : Filter {
  uint8_t group[4];
  int groupBytes = 0;
  int groupAt = 0;
  bool finished = false;
  void fill() {
    uint32_t value = 0;
    int digits = 0;
    while (digits < 5) {
      const int byte = next();
      if (byte < 0 || byte == '~') {
        finished = true;
        break;
      }
      if (byte == 'z' && !digits) {
        digits = 5;
        break;
      }
      if (byte < '!' || byte > 'u') continue;
      value = value * 85 + (byte - '!');
      ++digits;
    }
    groupAt = 0;
    groupBytes = digits ? digits - 1 : 0;
    for (int i = digits; i && i < 5; i++) value = value * 85 + 84;
    for (int i = 0; i < 4; i++) group[i] = value >> (24 - 8 * i);
  }
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (done < bytes) {
      if (groupAt < groupBytes) {
        out[done++] = group[groupAt++];
      } else if (finished) {
        break;
      } else {
        fill();
      }
    }
    return done;
  }
};

struct PredictorStream final : Filter {
  bool png = false;
  int colors = 1;
  int bits = 8;
  size_t rowBytes = 0;
  size_t pixelBytes = 1;
  uint8_t* row = nullptr;
  uint8_t* above = nullptr;
  size_t rowAt = 0;

  bool fill() {
    uint8_t* swap = above;
    above = row;
    row = swap;
    const int type = png ? next() : 2;
    if (type < 0) return false;
    size_t got = 0;
    for (int byte; got < rowBytes && (byte = next()) >= 0; got++) row[got] = byte;
    if (!got) return false;
    if (got < rowBytes) memset(row + got, 0, rowBytes - got);
    rowAt = 0;
    if (!png) {
      tiffRow();
      return true;
    }
    for (size_t i = 0; i < rowBytes; i++) {
      const int left = i >= pixelBytes ? row[i - pixelBytes] : 0;
      const int up = above[i];
      const int corner = i >= pixelBytes ? above[i - pixelBytes] : 0;
      if (type == 1) row[i] += left;
      if (type == 2) row[i] += up;
      if (type == 3) row[i] += (left + up) / 2;
      if (type == 4) {
        const int guess = left + up - corner;
        const int toLeft = abs(guess - left);
        const int toUp = abs(guess - up);
        const int toCorner = abs(guess - corner);
        row[i] += toLeft <= toUp && toLeft <= toCorner ? left : toUp <= toCorner ? up : corner;
      }
    }
    return true;
  }
  void tiffRow() {
    if (bits == 8) {
      for (size_t i = colors; i < rowBytes; i++) row[i] += row[i - colors];
    } else if (bits == 1 && colors == 1) {
      int previous = 0;
      for (size_t i = 0; i < rowBytes * 8; i++) {
        previous ^= row[i / 8] >> (7 - i % 8) & 1;
        row[i / 8] = (row[i / 8] & ~(0x80 >> i % 8)) | previous << (7 - i % 8);
      }
    }
  }
  size_t read(uint8_t* out, size_t bytes) override {
    size_t done = 0;
    while (done < bytes) {
      if (rowAt == rowBytes && !fill()) break;
      const size_t part = rowBytes - rowAt < bytes - done ? rowBytes - rowAt : bytes - done;
      memcpy(out + done, row + rowAt, part);
      rowAt += part;
      done += part;
    }
    return done;
  }
};

Stream* addPredictor(Stream* input, Value parameters) {
  const int predictor = parameters["Predictor"].integer(1);
  if (predictor < 2) return input;
  const int colors = parameters["Colors"].integer(1);
  const int bits = parameters["BitsPerComponent"].integer(8);
  const int columns = parameters["Columns"].integer(1);
  if (colors < 1 || colors > 32 || bits < 1 || bits > 16 || columns < 1 || columns > 1 << 16) return input;
  auto* stream = pageNew<PredictorStream>();
  stream->input = input;
  stream->png = predictor >= 10;
  stream->colors = colors;
  stream->bits = bits;
  stream->rowBytes = (static_cast<size_t>(colors) * bits * columns + 7) / 8;
  stream->pixelBytes = (colors * bits + 7) / 8;
  stream->rowAt = stream->rowBytes;
  stream->row = static_cast<uint8_t*>(pageAlloc(stream->rowBytes));
  stream->above = static_cast<uint8_t*>(pageAlloc(stream->rowBytes));
  return stream;
}

template <typename T>
T* filter(Stream* input) {
  T* stream = pageNew<T>();
  stream->input = input;
  return stream;
}

bool isEither(const char* name, const char* full, const char* abbreviated) {
  return !strcmp(name, full) || !strcmp(name, abbreviated);
}

// Adds one filter. False when the rest is image data for the caller.
bool addFilter(OpenedStream& opened, const char* name, Value parameters) {
  if (isEither(name, "FlateDecode", "Fl")) {
    opened.data = addPredictor(filter<FlateStream>(opened.data), parameters);
  } else if (isEither(name, "LZWDecode", "LZW")) {
    auto* stream = filter<LzwStream>(opened.data);
    stream->early = parameters["EarlyChange"].integer(1);
    opened.data = addPredictor(stream, parameters);
  } else if (isEither(name, "RunLengthDecode", "RL")) {
    opened.data = filter<RunLengthStream>(opened.data);
  } else if (isEither(name, "ASCIIHexDecode", "AHx")) {
    opened.data = filter<HexStream>(opened.data);
  } else if (isEither(name, "ASCII85Decode", "A85")) {
    opened.data = filter<Ascii85Stream>(opened.data);
  } else if (strcmp(name, "Crypt")) {
    opened.codec = isEither(name, "DCTDecode", "DCT")        ? Codec::Jpeg
                   : isEither(name, "CCITTFaxDecode", "CCF") ? Codec::Fax
                   : !strcmp(name, "JBIG2Decode")            ? Codec::Jbig2
                                                             : Codec::Unsupported;
    opened.parameters = parameters;
    return false;
  }
  return true;
}

}  // namespace

OpenedStream openStream(Value stream) {
  OpenedStream opened;
  if (!stream.isStream()) return opened;
  // Looked up first: PDFio cannot load another object while a stream is open.
  const Value filters = stream["Filter"];
  const Value parameters = stream["DecodeParms"];
  auto* source = pageNew<ObjectStream>();
  source->stream = pdfioObjOpenStream(stream.object(), false);
  if (!source->stream) return opened;
  opened.data = source;
  if (!filters.isArray()) {
    if (*filters.name()) addFilter(opened, filters.name(), parameters.isArray() ? parameters.at(0) : parameters);
    return opened;
  }
  for (size_t i = 0; i < filters.size(); i++) {
    if (!addFilter(opened, filters.at(i).name(), parameters.isArray() ? parameters.at(i) : parameters)) break;
  }
  return opened;
}

OpenedStream openMemory(const uint8_t* data, size_t bytes, const char* const* filters, size_t filterCount) {
  auto* source = pageNew<MemoryStream>();
  source->at = data;
  source->left = bytes;
  OpenedStream opened;
  opened.data = source;
  for (size_t i = 0; i < filterCount; i++) {
    if (!addFilter(opened, filters[i], {})) break;
  }
  return opened;
}

void readAll(Stream* stream, cpm::Vec<uint8_t>& out) {
  while (true) {
    out.reserve(out.size + 1 > out.capacity ? out.capacity * 2 + BUFFER_BYTES : out.capacity);
    const size_t room = out.capacity - out.size;
    const size_t got = stream->read(out.data + out.size, room);
    out.size += got;
    if (got < room) return;
    if (out.size > MAX_STREAM_BYTES) cpm::fail(CPM_NO_MEMORY, "PDF stream is too large");
  }
}

void loadStream(Value stream, cpm::Vec<uint8_t>& out) {
  const OpenedStream opened = openStream(stream);
  if (!opened.data) return;
  if (opened.codec == Codec::None) readAll(opened.data, out);
  opened.data->close();
}

FaxOptions faxOptions(Value parameters) {
  FaxOptions options;
  options.k = parameters["K"].integer(0);
  options.columns = parameters["Columns"].integer(1728);
  options.rows = parameters["Rows"].integer(0);
  options.byteAligned = parameters["EncodedByteAlign"].boolean();
  options.blackIs1 = parameters["BlackIs1"].boolean();
  return options;
}

}  // namespace pdf
