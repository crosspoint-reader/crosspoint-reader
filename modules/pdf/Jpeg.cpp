// Decodes JPEG files a few rows at a time with the block functions of stb_image, which itself
// can only decode into a buffer for the whole image.

#include "Jpeg.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include <stb_image.h>
#pragma GCC diagnostic pop

namespace pdf {
namespace {

constexpr int64_t MAX_WHOLE_BYTES = 3500 * 1000;
constexpr int BLOCK = 8;

struct Decoder {
  stbi__context context;
  stbi__jpeg jpeg;

  bool start(const cpm::Vec<uint8_t>& data, int scan) {
    stbi__start_mem(&context, data.data, data.size);
    jpeg.s = &context;
    stbi__setup_jpeg(&jpeg);
    return stbi__decode_jpeg_header(&jpeg, scan);
  }
};

struct Output {
  JpegRow row;
  void* context;
  int partsWanted;
  int width;
  int rowsLeft;
  uint8_t* lines[4] = {};  // for parts stored with fewer columns

  // `rows` lines, of which part i holds rows * v[i] / vMax with h[i] / hMax of the columns.
  void write(const uint8_t* const* planes, const int* strides, const int* h, const int* v, int hMax, int vMax,
             int rows) {
    cpm::poll();
    for (int y = 0; y < rows && rowsLeft > 0; y++, rowsLeft--) {
      const uint8_t* parts[4] = {};
      for (int i = 0; i < partsWanted; i++) {
        const uint8_t* from = planes[i] + static_cast<size_t>(y * v[i] / vMax) * strides[i];
        if (h[i] == hMax) {
          parts[i] = from;
          continue;
        }
        if (!lines[i]) lines[i] = static_cast<uint8_t*>(malloc(width));
        for (int x = 0; x < width; x++) lines[i][x] = from[x * h[i] / hMax];
        parts[i] = lines[i];
      }
      row(context, parts);
    }
  }
  void finish() {
    for (uint8_t* line : lines) free(line);
  }
};

bool decodeWhole(Decoder& decoder, const cpm::Vec<uint8_t>& data, Output& output) {
  stbi__jpeg& jpeg = decoder.jpeg;
  stbi__start_mem(&decoder.context, data.data, data.size);
  jpeg.s = &decoder.context;
  stbi__setup_jpeg(&jpeg);
  const bool good = stbi__decode_jpeg_image(&jpeg);
  if (good) {
    const uint8_t* planes[4];
    int strides[4], h[4], v[4];
    for (int i = 0; i < decoder.context.img_n; i++) {
      const auto& part = jpeg.img_comp[i];
      planes[i] = part.data;
      strides[i] = part.w2;
      h[i] = part.h;
      v[i] = part.v;
    }
    output.write(planes, strides, h, v, jpeg.img_h_max, jpeg.img_v_max, output.rowsLeft);
  }
  stbi__cleanup_jpeg(&jpeg);
  return good;
}

// Decodes the first scan if it holds the wanted parts. `side` is the size a block is reduced to, 8 or 1.
bool decodeScan(Decoder& decoder, int side, Output& output) {
  stbi__jpeg& jpeg = decoder.jpeg;
  const stbi__context& image = decoder.context;
  int marker = stbi__get_marker(&jpeg);
  while (!stbi__SOS(marker)) {
    if (stbi__EOI(marker) || !stbi__process_marker(&jpeg, marker)) return false;
    marker = stbi__get_marker(&jpeg);
  }
  if (!stbi__process_scan_header(&jpeg)) return false;
  if (jpeg.progressive && (jpeg.spec_start || jpeg.succ_high)) return false;

  int hMax = 1, vMax = 1;
  for (int i = 0; i < image.img_n; i++) {
    if (jpeg.img_comp[i].h > hMax) hMax = jpeg.img_comp[i].h;
    if (jpeg.img_comp[i].v > vMax) vMax = jpeg.img_comp[i].v;
  }
  const bool single = jpeg.scan_n == 1;
  if (single) {
    // Blocks of one part follow each other without the grouping of its sampling factors.
    const auto& part = jpeg.img_comp[0];
    if (jpeg.order[0] || output.partsWanted > 1 || part.h != hMax || part.v != vMax) return false;
    hMax = vMax = 1;
  } else if (jpeg.scan_n != image.img_n) {
    return false;
  }
  const int columns = (image.img_x + hMax * BLOCK - 1) / (hMax * BLOCK);
  const int rows = (image.img_y + vMax * BLOCK - 1) / (vMax * BLOCK);
  uint8_t* planes[4] = {};
  int strides[4] = {}, h[4] = {}, v[4] = {};
  for (int k = 0; k < jpeg.scan_n; k++) {
    const int i = jpeg.order[k];
    h[i] = single ? 1 : jpeg.img_comp[i].h;
    v[i] = single ? 1 : jpeg.img_comp[i].v;
    strides[i] = columns * h[i] * side;
    if (i < output.partsWanted) planes[i] = static_cast<uint8_t*>(calloc(strides[i], v[i] * side));
  }

  short data[64];
  bool good = true;
  stbi__jpeg_reset(&jpeg);
  for (int row = 0; row < rows && good; row++) {
    for (int column = 0; column < columns && good; column++) {
      for (int k = 0; k < jpeg.scan_n && good; k++) {
        const int i = jpeg.order[k];
        auto& part = jpeg.img_comp[i];
        for (int block = 0; block < h[i] * v[i] && good; block++) {
          if (jpeg.progressive) {
            good = stbi__jpeg_decode_block_prog_dc(&jpeg, data, jpeg.huff_dc + part.hd, i);
            data[0] = static_cast<short>(data[0] * jpeg.dequant[part.tq][0]);
          } else {
            good = stbi__jpeg_decode_block(&jpeg, data, jpeg.huff_dc + part.hd, jpeg.huff_ac + part.ha,
                                           jpeg.fast_ac[part.ha], i, jpeg.dequant[part.tq]);
          }
          if (!planes[i] || !good) continue;
          uint8_t* out =
              planes[i] + static_cast<size_t>(block / h[i] * side) * strides[i] + (column * h[i] + block % h[i]) * side;
          if (side == 1) {
            *out = stbi__clamp((data[0] + 4) / 8 + 128);
          } else {
            jpeg.idct_block_kernel(out, strides[i], data);
          }
        }
      }
      if (--jpeg.todo <= 0) {
        if (jpeg.code_bits < 24) stbi__grow_buffer_unsafe(&jpeg);
        if (STBI__RESTART(jpeg.marker)) stbi__jpeg_reset(&jpeg);
      }
    }
    output.write(planes, strides, h, v, hMax, vMax, vMax * side);
  }
  for (uint8_t* plane : planes) free(plane);
  return good;
}

}  // namespace

bool readJpegInfo(const cpm::Vec<uint8_t>& data, JpegInfo& info) {
  auto* decoder = static_cast<Decoder*>(calloc(1, sizeof(Decoder)));
  const bool good = decoder->start(data, STBI__SCAN_header);
  if (good) {
    info.width = decoder->context.img_x;
    info.height = decoder->context.img_y;
    info.parts = decoder->context.img_n;
    info.progressive = decoder->jpeg.progressive;
    info.adobeTransform = decoder->jpeg.app14_color_transform;
    if (decoder->jpeg.rgb == 3) info.adobeTransform = 0;
  }
  free(decoder);
  return good;
}

bool mustReduceJpeg(const JpegInfo& info) {
  // Progressive files keep every coefficient until the last scan.
  return info.progressive && int64_t{info.width} * info.height * info.parts * 3 > MAX_WHOLE_BYTES;
}

bool decodeJpeg(const cpm::Vec<uint8_t>& data, int partsWanted, bool eighth, JpegRow row, void* context) {
  auto* decoder = static_cast<Decoder*>(calloc(1, sizeof(Decoder)));
  bool good = decoder->start(data, STBI__SCAN_header);
  if (good) {
    const int width = decoder->context.img_x, height = decoder->context.img_y;
    Output output{row, context, partsWanted < decoder->context.img_n ? partsWanted : decoder->context.img_n,
                  eighth ? (width + 7) / 8 : width, eighth ? (height + 7) / 8 : height};
    const int64_t bytes = int64_t{width} * height * decoder->context.img_n;
    good = (!decoder->jpeg.progressive || eighth) && decodeScan(*decoder, eighth ? 1 : BLOCK, output);
    if (!good && !eighth && output.rowsLeft == height && bytes <= MAX_WHOLE_BYTES) {
      memset(static_cast<void*>(decoder), 0, sizeof(Decoder));
      good = decodeWhole(*decoder, data, output);
    }
    output.finish();
  }
  if (!good) cpm::logf("JPEG: %s", stbi__g_failure_reason ? stbi__g_failure_reason : "unsupported layout");
  free(decoder);
  return good;
}

}  // namespace pdf
