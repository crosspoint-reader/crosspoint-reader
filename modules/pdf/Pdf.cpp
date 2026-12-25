// PDF pages to gray pixels.

#include <math.h>
#include <stdio.h>

#include "Font.h"
#include "Image.h"
#include "Interpreter.h"

using namespace pdf;

namespace {

constexpr int MAX_OUTLINE_LEVEL = 8;
constexpr uint32_t MAX_OUTLINE_ITEMS = 2000;
constexpr int MAX_TREE_DEPTH = 16;
constexpr float PREVIEW_WIDTH = 200;  // pixels, for finding the margins
constexpr uint8_t VISIBLE_GRAY = 200;
constexpr float DEFAULT_PAGE[4] = {0, 0, 612, 792};

struct PageBox {
  float left, bottom, width, height;  // points, before rotation
  int rotation;                       // clockwise, in quarter turns

  float shownWidth() const { return rotation & 1 ? height : width; }
  float shownHeight() const { return rotation & 1 ? width : height; }
  // Page points to pixels, y down.
  Matrix matrix(float scale) const {
    const Matrix toOrigin{1, 0, 0, 1, -left, -bottom};
    Matrix turned;
    switch (rotation) {
      case 1:
        turned = {0, 1, 1, 0, 0, 0};
        break;
      case 2:
        turned = {-1, 0, 0, 1, width, 0};
        break;
      case 3:
        turned = {0, -1, -1, 0, height, width};
        break;
      default:
        turned = {1, 0, 0, -1, 0, height};
        break;
    }
    return toOrigin.then(turned).then({scale, 0, 0, scale, 0, 0});
  }
};

bool readBox(Value value, float (&box)[4]) {
  float raw[4];
  if (value.numbers(raw, 4) != 4) return false;
  box[0] = fminf(raw[0], raw[2]);
  box[1] = fminf(raw[1], raw[3]);
  box[2] = fmaxf(raw[0], raw[2]);
  box[3] = fmaxf(raw[1], raw[3]);
  return box[2] - box[0] >= 1 && box[3] - box[1] >= 1;
}

PageBox pageBox(Value page) {
  float media[4], crop[4];
  if (!readBox(inherited(page, "MediaBox"), media)) memcpy(media, DEFAULT_PAGE, sizeof(media));
  if (readBox(inherited(page, "CropBox"), crop)) {
    const float left = fmaxf(crop[0], media[0]), bottom = fmaxf(crop[1], media[1]);
    const float right = fminf(crop[2], media[2]), top = fminf(crop[3], media[3]);
    if (right - left >= 1 && top - bottom >= 1) {
      media[0] = left;
      media[1] = bottom;
      media[2] = right;
      media[3] = top;
    }
  }
  const int quarter = inherited(page, "Rotate").integer() / 90;
  return {media[0], media[1], media[2] - media[0], media[3] - media[1], (quarter % 4 + 4) % 4};
}

Value checkedPage(uint32_t index) {
  if (index >= pdfioFileGetNumPages(file)) cpm::fail(CPM_NOT_FOUND, "no such page");
  const Value result = page(index);
  if (!result) cpm::fail(CPM_DAMAGED, "the page cannot be read");
  return result;
}

void draw(Value page, const Matrix& matrix, uint8_t* gray, int width, int height) {
  canvas::start();
  memset(gray, 255, static_cast<size_t>(width) * height);
  canvas::target = {gray, width, height};
  drawPage(page, matrix);
  canvas::target = {};
  trimFonts();
  releasePage();
}

CpmStatus open() {
  openFile();
  return CPM_OK;
}

// Finds a named destination in a name tree.
Value findName(Value node, const char* name, size_t length, int depth = 0) {
  if (!node || depth > MAX_TREE_DEPTH) return {};
  const auto compare = [&](Value key) {
    const char* text;
    size_t bytes;
    if (!key.string(text, bytes)) return 1;
    const int order = memcmp(name, text, length < bytes ? length : bytes);
    return order ? order : static_cast<int>(length) - static_cast<int>(bytes);
  };
  const Value names = node["Names"];
  for (size_t i = 0; i + 1 < names.size(); i += 2) {
    if (!compare(names.at(i))) return names.at(i + 1);
  }
  const Value kids = node["Kids"];
  for (size_t i = 0; i < kids.size(); i++) {
    const Value limits = kids.at(i)["Limits"];
    if (limits.size() == 2 && (compare(limits.at(0)) < 0 || compare(limits.at(1)) > 0)) continue;
    if (const Value found = findName(kids.at(i), name, length, depth + 1)) return found;
  }
  return {};
}

int destinationPage(Value item) {
  Value target = item["Dest"];
  if (!target) target = item["A"]["D"];
  const Value root(file->root_obj);
  const char* text;
  size_t bytes;
  if (target.string(text, bytes)) {
    target = findName(root["Names"]["Dests"], text, bytes);
  } else if (*target.name()) {
    target = root["Dests"][target.name()];
  }
  if (target.isDict()) target = target["D"];
  return pageNumber(target.at(0));
}

void describeOutline(const CpmBookSink& sink, Value item, uint8_t level, uint32_t& count) {
  for (; item && count < MAX_OUTLINE_ITEMS; item = item["Next"]) {
    ++count;
    const int target = destinationPage(item);
    cpm::Text title;
    decodeText(item["Title"], title);
    if (target >= 0 && title.size) {
      char href[12];
      snprintf(href, sizeof(href), "%d", target);
      sink.toc(sink.ctx, title.str(), href, "", level);
    }
    title.release();
    if (level < MAX_OUTLINE_LEVEL) describeOutline(sink, item["First"], level + 1, count);
  }
}

CpmStatus describe(const CpmBookSink& sink) {
  const Value info(file->info_obj);
  constexpr struct {
    const char* name;
    CpmMetadata key;
  } FIELDS[] = {{"Title", CPM_TITLE}, {"Author", CPM_AUTHOR}};
  for (const auto& field : FIELDS) {
    cpm::Text text;
    decodeText(info[field.name], text);
    if (text.size) sink.metadata(sink.ctx, field.key, text.str());
    text.release();
  }
  uint32_t count = 0;
  describeOutline(sink, Value(file->root_obj)["Outlines"]["First"], 1, count);
  return CPM_OK;
}

CpmStatus pageCount(uint32_t& count) {
  count = pdfioFileGetNumPages(file);
  return CPM_OK;
}

CpmStatus pageInfo(uint32_t index, CpmPageInfo& info) {
  const Value page = checkedPage(index);
  const PageBox box = pageBox(page);
  info.width = box.shownWidth();
  info.height = box.shownHeight();
  info.contentX = info.contentY = 0;
  info.contentWidth = info.width;
  info.contentHeight = info.height;

  const float scale = PREVIEW_WIDTH / fmaxf(info.width, info.height / 2);
  const int width = static_cast<int>(ceilf(info.width * scale));
  const int height = static_cast<int>(ceilf(info.height * scale));
  auto* gray = static_cast<uint8_t*>(malloc(static_cast<size_t>(width) * height));
  draw(page, box.matrix(scale), gray, width, height);
  int left = width, right = -1, top = height, bottom = -1;
  for (int y = 0; y < height; y++) {
    const uint8_t* row = gray + static_cast<size_t>(y) * width;
    for (int x = 0; x < width; x++) {
      if (row[x] >= VISIBLE_GRAY) continue;
      if (x < left) left = x;
      if (x > right) right = x;
      if (y < top) top = y;
      bottom = y;
    }
  }
  free(gray);
  if (right < 0) return CPM_OK;  // an empty page
  // One pixel of the preview around the marks, for what is too light or too thin to count.
  info.contentX = fmaxf((left - 1) / scale, 0);
  info.contentY = fmaxf((top - 1) / scale, 0);
  info.contentWidth = fminf((right + 2) / scale, info.width) - info.contentX;
  info.contentHeight = fminf((bottom + 2) / scale, info.height) - info.contentY;
  return CPM_OK;
}

CpmStatus renderPage(const CpmPageRequest& request) {
  if (!(request.scale > 0) || !request.width || !request.height || request.width > 8192 || request.height > 8192) {
    return CPM_UNSUPPORTED;
  }
  const Value page = checkedPage(request.page);
  Matrix matrix = pageBox(page).matrix(request.scale);
  matrix.e -= request.x;
  matrix.f -= request.y;
  draw(page, matrix, request.gray, request.width, request.height);
  return CPM_OK;
}

}  // namespace

const CpmFormat cpmFormat = {open, describe, nullptr, pageCount, pageInfo, renderPage};
