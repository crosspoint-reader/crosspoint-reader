#include "Image.h"

#include <math.h>

#include "Bilevel.h"
#include "Jpeg.h"

namespace pdf {
namespace {

using cpm::Vec;

constexpr int MAX_SIDE = 1 << 15;

// Averages source rows into a smaller image.
class Reducer {
 public:
  Reducer(int sourceWidth, int sourceHeight, int width, int height)
      : sourceWidth(sourceWidth), sourceHeight(sourceHeight), width(width), height(height) {
    out = static_cast<uint8_t*>(calloc(height, width));
    sums = static_cast<uint32_t*>(calloc(width, sizeof(uint32_t)));
    columnEnds = static_cast<int*>(malloc((width + 1) * sizeof(int)));
    for (int i = 0; i <= width; i++) columnEnds[i] = static_cast<int>(int64_t{i} * sourceWidth / width);
    for (int i = 0; i < 256; i++) bitCounts[i] = __builtin_popcount(i);
  }
  // The caller owns the result. Missing rows are white.
  uint8_t* finish() {
    if (rows) flush();
    if (row < height) memset(out + static_cast<size_t>(row) * width, 255, static_cast<size_t>(height - row) * width);
    free(sums);
    free(columnEnds);
    return out;
  }
  void addRow(const uint8_t* grays) {
    if (row >= height) return;
    if (width == sourceWidth && height == sourceHeight) {
      memcpy(out + static_cast<size_t>(row++) * width, grays, width);
      return;
    }
    int x = 0;
    for (int i = 0; i < width; i++) {
      const int end = columnEnds[i + 1];
      uint32_t sum = 0;
      for (; x < end; x++) sum += grays[x];
      sums[i] += sum;
    }
    nextRow();
  }
  // Bits, 1 is black.
  void addBits(const uint8_t* bits) {
    if (row >= height) return;
    for (int i = 0; i < width; i++) {
      const int start = columnEnds[i], end = columnEnds[i + 1];
      if (start == end) continue;
      const int last = (end - 1) >> 3;
      int byte = start >> 3;
      int value = bits[byte] & 0xFF >> (start & 7);
      int black = 0;
      while (byte < last) {
        black += bitCounts[value];
        value = bits[++byte];
      }
      black += bitCounts[value & 0xFF << (7 - ((end - 1) & 7)) & 0xFF];
      sums[i] += (end - start - black) * 255;
    }
    nextRow();
  }

 private:
  void nextRow() {
    ++rows;
    ++sourceRow;
    if (sourceRow >= static_cast<int64_t>(row + 1) * sourceHeight / height) flush();
  }
  void flush() {
    uint8_t* target = out + static_cast<size_t>(row) * width;
    for (int i = 0; i < width; i++) {
      const int pixels = (columnEnds[i + 1] - columnEnds[i]) * rows;
      target[i] = pixels ? (sums[i] + pixels / 2) / pixels : 0;
      sums[i] = 0;
    }
    rows = 0;
    ++row;
  }

  int sourceWidth, sourceHeight, width, height;
  int row = 0;
  int64_t sourceRow = 0;
  int rows = 0;
  uint8_t* out;
  uint32_t* sums;
  int* columnEnds;  // of the column before, so there is one more
  uint8_t bitCounts[256];
};

// Samples to gray.
class Converter {
 public:
  explicit Converter(const ImageInfo& info) : info(info), components(info.space->components) {
    if (!components || components > 8) components = 1;
    for (int c = 0; c < components && c < 4; c++) {
      info.space->defaultDecode(c, info.bits, low[c], high[c]);
      if (info.hasDecode) {
        low[c] = info.decode[c * 2];
        high[c] = info.decode[c * 2 + 1];
      }
    }
    const int levels = info.bits >= 8 ? 256 : 1 << info.bits;
    if (components == 1) {
      for (int i = 0; i < levels; i++) {
        const float value = low[0] + (high[0] - low[0]) * i / (levels - 1);
        table[i] = static_cast<uint8_t>(info.space->gray(&value) * 255 + 0.5f);
      }
    }
    direct = info.space->kind == ColorSpace::Kind::Rgb && !info.hasDecode && info.bits == 8;
  }
  size_t rowBytes() const { return (static_cast<size_t>(info.width) * components * info.bits + 7) / 8; }

  void convert(const uint8_t* samples, uint8_t* grays) const {
    if (components == 1) {
      if (info.bits == 8) {
        for (int x = 0; x < info.width; x++) grays[x] = table[samples[x]];
      } else if (info.bits == 16) {
        for (int x = 0; x < info.width; x++) grays[x] = table[samples[x * 2]];
      } else {
        const int mask = (1 << info.bits) - 1;
        for (int x = 0, bit = 0; x < info.width; x++, bit += info.bits) {
          grays[x] = table[samples[bit >> 3] >> (8 - info.bits - (bit & 7)) & mask];
        }
      }
      return;
    }
    if (direct) {
      for (int x = 0; x < info.width; x++, samples += 3) {
        grays[x] = (samples[0] * 77 + samples[1] * 150 + samples[2] * 29) >> 8;
      }
      return;
    }
    const int levels = info.bits >= 8 ? 255 : (1 << info.bits) - 1;
    for (int x = 0; x < info.width; x++) {
      float color[8] = {};
      for (int c = 0; c < components; c++) {
        const size_t bit = (static_cast<size_t>(x) * components + c) * info.bits;
        const int sample =
            info.bits >= 8 ? samples[bit >> 3] : samples[bit >> 3] >> (8 - info.bits - (bit & 7)) & levels;
        color[c] = c < 4 ? low[c] + (high[c] - low[c]) * sample / levels : sample / static_cast<float>(levels);
      }
      grays[x] = static_cast<uint8_t>(info.space->gray(color) * 255 + 0.5f);
    }
  }
  uint8_t mapGray(uint8_t value) const { return components == 1 && info.bits == 8 ? table[value] : value; }

 private:
  const ImageInfo& info;
  int components;
  bool direct = false;
  float low[4] = {};
  float high[4] = {1, 1, 1, 1};
  uint8_t table[256] = {};
};

// The last scans, so that measuring, drawing and scrolling a page decode them once.
struct CachedBitmap {
  pdfio_obj_t* object;
  Bitmap bitmap;
};
constexpr size_t MAX_CACHED = 4;
constexpr size_t MAX_CACHE_BYTES = 3 * 1024 * 1024;  // a single larger one is kept as well
CachedBitmap cached[MAX_CACHED];
size_t cachedCount = 0;
size_t cachedBytes = 0;

void makeRoom(int width, int height) {
  const size_t bytes = static_cast<size_t>((width + 7) / 8) * height;
  if (cachedCount == MAX_CACHED || cachedBytes + bytes > MAX_CACHE_BYTES) {
    while (cachedCount) releaseBitmap(cached[--cachedCount].bitmap);
    cachedBytes = 0;
  }
  cachedBytes += bytes;
}

struct JpegToGray {
  const ImageInfo* image;
  const Converter* table;  // for one part
  Reducer* reducer;
  uint8_t* grays;
  int width;
  int parts;
  bool converted;  // the first three parts are luma and color differences
};

void jpegRowToGray(void* user, const uint8_t* const* part) {
  const auto& state = *static_cast<const JpegToGray*>(user);
  uint8_t* grays = state.grays;
  if (state.parts == 1) {  // or only the luma of a color image
    for (int x = 0; x < state.width; x++) grays[x] = state.table ? state.table->mapGray(part[0][x]) : part[0][x];
  } else if (state.parts == 3) {
    for (int x = 0; x < state.width; x++) grays[x] = (part[0][x] * 77 + part[1][x] * 150 + part[2][x] * 29) >> 8;
  } else {
    // Four inks; Decode turns them around for all parts or none. The luma already is what the first three leave.
    const bool inverted = state.image->hasDecode && state.image->decode[0] > state.image->decode[1];
    for (int x = 0; x < state.width; x++) {
      int light = state.converted ? part[0][x] : 255 - ((part[0][x] * 77 + part[1][x] * 150 + part[2][x] * 29) >> 8);
      int black = part[3][x];
      if (inverted) {
        light = 255 - light;
        black = 255 - black;
      }
      grays[x] = light * (255 - black) / 255;
    }
  }
  state.reducer->addRow(grays);
}

uint8_t* jpegToGray(const ImageInfo& image, const JpegInfo& info, const Vec<uint8_t>& data, int width, int height) {
  const bool eighth = mustReduceJpeg(info) || (int64_t{width} * 8 <= info.width && int64_t{height} * 8 <= info.height);
  const int sourceWidth = eighth ? (info.width + 7) / 8 : info.width;
  const int sourceHeight = eighth ? (info.height + 7) / 8 : info.height;
  const int outWidth = width < sourceWidth ? width : sourceWidth;
  const int outHeight = height < sourceHeight ? height : sourceHeight;
  Reducer reducer(sourceWidth, sourceHeight, outWidth, outHeight);
  const Converter converter(image);
  JpegToGray state;
  state.image = &image;
  state.table = info.parts == 1 && image.space->components == 1 ? &converter : nullptr;
  state.reducer = &reducer;
  state.grays = static_cast<uint8_t*>(malloc(sourceWidth));
  state.width = sourceWidth;
  // Without Adobe's marker three parts are luma and color differences, four are plain inks.
  state.converted = info.adobeTransform >= 0 ? info.adobeTransform != 0 : info.parts == 3;
  state.parts = info.parts == 3 && state.converted ? 1 : info.parts;
  decodeJpeg(data, state.parts, eighth, jpegRowToGray, &state);
  free(state.grays);
  uint8_t* reduced = reducer.finish();
  if (outWidth == width && outHeight == height) return reduced;
  // The caller expects the size it asked for.
  auto* enlarged = static_cast<uint8_t*>(malloc(static_cast<size_t>(width) * height));
  for (int y = 0; y < height; y++) {
    const uint8_t* from = reduced + static_cast<size_t>(int64_t{y} * outHeight / height) * outWidth;
    for (int x = 0; x < width; x++) {
      enlarged[static_cast<size_t>(y) * width + x] = from[int64_t{x} * outWidth / width];
    }
  }
  free(reduced);
  return enlarged;
}

const Bitmap* decodeBilevel(const ImageInfo& info, const OpenedStream& data, Value object, bool& blackIs1) {
  blackIs1 = data.codec == Codec::Fax && (info.fax ? info.fax->blackIs1 : data.parameters["BlackIs1"].boolean());
  for (size_t i = 0; i < cachedCount; i++) {
    if (object.object() && cached[i].object == object.object()) return &cached[i].bitmap;
  }
  Bitmap bitmap;
  if (data.codec == Codec::Fax) {
    const FaxOptions options = info.fax ? *info.fax : faxOptions(data.parameters);
    makeRoom(options.columns, info.height);
    bitmap = createBitmap(options.columns, info.height);
    decodeFax(data.data, options, bitmap);
  } else {
    Vec<uint8_t> bytes;
    Vec<uint8_t> globals;
    readAll(data.data, bytes);
    data.data->close();
    if (const Value shared = data.parameters["JBIG2Globals"]) loadStream(shared, globals);
    makeRoom(info.width, info.height);
    bitmap = createBitmap(info.width, info.height);
    decodeJbig2(globals.data, globals.size, bytes.data, bytes.size, bitmap);
    bytes.release();
    globals.release();
  }
  cached[cachedCount] = {object.object(), bitmap};
  return &cached[cachedCount++].bitmap;
}

}  // namespace

void releaseRaster(Raster& raster) {
  free(raster.gray);
  free(raster.alpha);
  raster = {};
}

void applyAlpha(Raster& raster, Raster& mask) {
  // Both get the larger size, so that a small image under a fine mask keeps the mask's detail.
  const int width = raster.width > mask.width ? raster.width : mask.width;
  const int height = raster.height > mask.height ? raster.height : mask.height;
  const auto resize = [&](Raster& from) {
    if (from.width == width && from.height == height) return from.gray;
    auto* out = static_cast<uint8_t*>(malloc(static_cast<size_t>(width) * height));
    for (int y = 0; y < height; y++) {
      const uint8_t* row = from.gray + static_cast<size_t>(int64_t{y} * from.height / height) * from.width;
      for (int x = 0; x < width; x++) out[static_cast<size_t>(y) * width + x] = row[int64_t{x} * from.width / width];
    }
    free(from.gray);
    return out;
  };
  raster.gray = resize(raster);
  raster.alpha = resize(mask);
  raster.width = width;
  raster.height = height;
  mask = {};
}

bool decodeImage(const ImageInfo& given, const OpenedStream& data, Value object, int targetWidth, int targetHeight,
                 Raster& out) {
  ImageInfo info = given;
  if (!data.data) return false;
  if (data.codec == Codec::Unsupported) cpm::logf("PDF image with an unsupported codec");
  if (data.codec == Codec::Unsupported || info.width < 1 || info.height < 1 || info.width > MAX_SIDE ||
      info.height > MAX_SIDE) {
    data.data->close();
    return false;
  }
  if (info.stencil) info.bits = 1;
  Vec<uint8_t> jpeg;
  JpegInfo header;
  if (data.codec == Codec::Jpeg) {
    readAll(data.data, jpeg);
    data.data->close();
    if (!readJpegInfo(jpeg, header)) {
      jpeg.release();
      return false;
    }
    info.width = header.width;
    info.height = header.height;
    info.bits = 8;
  }
  out.width = targetWidth < 1 ? 1 : targetWidth < info.width ? targetWidth : info.width;
  out.height = targetHeight < 1 ? 1 : targetHeight < info.height ? targetHeight : info.height;

  if (data.codec == Codec::Fax || data.codec == Codec::Jbig2) {
    bool blackIs1;
    const Bitmap* bitmap = decodeBilevel(info, data, object, blackIs1);
    data.data->close();
    Reducer reducer(bitmap->width, bitmap->height, out.width, out.height);
    for (int y = 0; y < bitmap->height; y++) reducer.addBits(bitmap->row(y));
    out.gray = reducer.finish();
    // The samples may stand for other shades, or for the holes of a stencil.
    info.bits = 1;
    const float black = blackIs1 ? 1 : 0;
    float grays[2];
    for (int i = 0; i < 2; i++) {
      const float sample = i ? 1 - black : black;
      float value = sample;
      if (!info.stencil) info.space->defaultDecode(0, 1, value, grays[1]);
      if (!info.stencil) value += sample * (grays[1] - value);
      if (info.hasDecode) value = info.decode[0] + sample * (info.decode[1] - info.decode[0]);
      grays[i] = info.stencil ? 1 - value : info.space->gray(&value);
    }
    if (grays[0] != 0 || grays[1] != 1) {
      const size_t count = static_cast<size_t>(out.width) * out.height;
      for (size_t i = 0; i < count; i++) {
        out.gray[i] = static_cast<uint8_t>((grays[0] + (grays[1] - grays[0]) * out.gray[i] / 255) * 255 + 0.5f);
      }
    }
    return true;
  }

  if (data.codec == Codec::Jpeg) {
    out.gray = jpegToGray(info, header, jpeg, out.width, out.height);
    jpeg.release();
    return out.gray != nullptr;
  }

  if (info.bits != 1 && info.bits != 2 && info.bits != 4 && info.bits != 8 && info.bits != 16) {
    data.data->close();
    return false;
  }
  if (info.stencil) {
    info.space = deviceSpace(1);
    const bool inverted = info.hasDecode && info.decode[0] > info.decode[1];
    info.hasDecode = true;  // coverage: a 0 sample paints
    info.decode[0] = inverted ? 0 : 1;
    info.decode[1] = inverted ? 1 : 0;
  }
  const Converter converter(info);
  Reducer reducer(info.width, info.height, out.width, out.height);
  auto* samples = static_cast<uint8_t*>(malloc(converter.rowBytes()));
  auto* grays = static_cast<uint8_t*>(malloc(info.width));
  for (int y = 0; y < info.height; y++) {
    cpm::poll();
    const size_t got = data.data->read(samples, converter.rowBytes());
    if (!got) memset(grays, info.stencil ? 0 : 255, info.width);
    if (got) {
      memset(samples + got, 0, converter.rowBytes() - got);
      converter.convert(samples, grays);
    }
    reducer.addRow(grays);
  }
  data.data->close();
  free(samples);
  free(grays);
  out.gray = reducer.finish();
  return true;
}

void drawRaster(const Raster& raster, bool stencil, const Matrix& matrix, const Clip& clip, const Paint& paint) {
  constexpr int CHUNK = 256;
  uint8_t coverage[CHUNK];
  uint8_t grays[CHUNK];
  const bool upright = fabsf(matrix.b) < 0.01f && fabsf(matrix.c) < 0.01f;
  float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
  for (int corner = 0; corner < 4; corner++) {
    float x, y;
    matrix.apply(corner & 1, corner >> 1, x, y);
    left = fminf(left, x);
    right = fmaxf(right, x);
    top = fminf(top, y);
    bottom = fmaxf(bottom, y);
  }
  // Whole pixels, so that a page cut into strips has no gaps.
  const auto limit = [](float value) { return static_cast<int>(floorf(fminf(fmaxf(value, -30000), 30000) + 0.5f)); };
  const int x0 = limit(left), y0 = limit(top);
  int x1 = limit(right), y1 = limit(bottom);
  if (x1 == x0) ++x1;
  if (y1 == y0) ++y1;
  Matrix inverse;
  if (!upright && !matrix.invert(inverse)) return;

  for (int y = y0 < clip.top ? clip.top : y0; y < y1 && y < clip.bottom; y++) {
    int x = x0 < clip.left ? clip.left : x0;
    const int end = x1 > clip.right ? clip.right : x1;
    while (x < end) {
      const int count = end - x < CHUNK ? end - x : CHUNK;
      for (int i = 0; i < count; i++) {
        int column, row;
        bool inside = true;
        if (upright) {
          const int across = static_cast<int>(static_cast<int64_t>(x + i - x0) * raster.width / (x1 - x0));
          const int down = static_cast<int>(static_cast<int64_t>(y - y0) * raster.height / (y1 - y0));
          column = matrix.a >= 0 ? across : raster.width - 1 - across;
          row = matrix.d < 0 ? down : raster.height - 1 - down;  // the first row is at the top of the square
        } else {
          float u, v;
          inverse.apply(x + i + 0.5f, y + 0.5f, u, v);
          inside = u >= 0 && u < 1 && v >= 0 && v < 1;
          column = static_cast<int>(u * raster.width);
          row = static_cast<int>((1 - v) * raster.height);
          if (row >= raster.height) row = raster.height - 1;
        }
        if (!inside) {
          coverage[i] = 0;
          grays[i] = 0;
          continue;
        }
        const size_t at = static_cast<size_t>(row) * raster.width + column;
        coverage[i] = stencil ? raster.gray[at] : raster.alpha ? raster.alpha[at] : 255;
        grays[i] = raster.gray[at];
      }
      canvas::blendRow(x, y, count, coverage, stencil ? nullptr : grays, clip, paint);
      x += count;
    }
  }
}

}  // namespace pdf
