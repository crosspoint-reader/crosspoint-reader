#include "Font.h"

#include <Encodings.h>
#include <math.h>
#include <stdio.h>

extern "C" {
#include FT_CID_H
#include FT_MODULE_H
#include <freetype/internal/ftobjs.h>
#include <freetype/internal/services/svpscmap.h>
}

#include "Color.h"
#include "Lexer.h"
#include "MacRoman.h"
#include "StandardFonts.h"

// The replacement fonts, linked in by build.py.
extern "C" {
extern const uint8_t embedded_sans[], embedded_sans_end[];
extern const uint8_t embedded_serif[], embedded_serif_end[];
extern const uint8_t embedded_mono[], embedded_mono_end[];
}

namespace pdf {

using cpm::Vec;

namespace {

constexpr size_t FONT_MEMORY = 1536 * 1024;
constexpr size_t GLYPH_CACHE_BYTES = 768 * 1024;
constexpr int GLYPH_SLOTS = 2048;      // a power of two
constexpr float MAX_CACHED_SIZE = 64;  // pixels an em

struct CodeRange {
  uint32_t first;
  uint32_t last;
  uint32_t value;
  uint8_t bytes;
};

struct WidthRange {
  uint32_t first;
  uint32_t last;
  float width;
};

}  // namespace

struct Font {
  pdfio_dict_t* dictionary = nullptr;
  uint32_t id = 0;  // in the glyph cache
  uint32_t lastPage = 0;
  size_t memory = 0;

  FT_Face face = nullptr;
  Vec<uint8_t> data;
  bool replaced = false;  // drawn with a replacement font
  bool slanted = false;
  bool bold = false;

  bool type3 = false;
  Matrix matrix;

  bool composite = false;
  // Simple fonts, by code
  uint16_t glyphs[256] = {};
  float widths[256] = {};
  const char* names[256] = {};
  // Composite fonts
  Vec<CodeRange> codespaces;
  Vec<CodeRange> toCid;
  Vec<CodeRange> toUnicode;
  bool identity = true;
  bool codesAreUnicode = false;
  Vec<uint16_t> cidToGlyph;
  bool cidIsGlyph = true;
  Vec<WidthRange> cidWidths;
  float defaultWidth = 1;
};

namespace {

Vec<Font*> fonts;
uint32_t currentPage = 0;
uint32_t nextFontId = 1;

struct CachedGlyph {
  uint32_t font;
  uint32_t glyph;
  float a, d;
  int shift;
  int16_t left, top;
  uint16_t width, height;
  uint8_t coverage[];
};
CachedGlyph* cache[GLYPH_SLOTS];
size_t cacheBytes = 0;
int cacheCount = 0;

void clearGlyphCache() {
  for (CachedGlyph*& entry : cache) {
    free(entry);
    entry = nullptr;
  }
  cacheBytes = 0;
  cacheCount = 0;
}

FT_Service_PsCMaps glyphNames() {
  static FT_Service_PsCMaps service = nullptr;
  if (!service) {
    FT_Module module = FT_Get_Module(canvas::library, "psnames");
    service = static_cast<FT_Service_PsCMaps>(
        const_cast<void*>(ft_module_get_service(module, FT_SERVICE_ID_POSTSCRIPT_CMAPS, 0)));
  }
  return service;
}

uint32_t nameToUnicode(const char* name) {
  const FT_Service_PsCMaps service = glyphNames();
  return service && *name ? service->unicode_value(name) & 0x7FFFFFFF : 0;
}

FT_CharMap findCharMap(FT_Face face, int platform, int encoding) {
  for (int i = 0; i < face->num_charmaps; i++) {
    if (face->charmaps[i]->platform_id == platform && face->charmaps[i]->encoding_id == encoding) {
      return face->charmaps[i];
    }
  }
  return nullptr;
}

uint32_t lookUp(FT_Face face, FT_CharMap map, uint32_t code) {
  if (!map || FT_Set_Charmap(face, map)) return 0;
  return FT_Get_Char_Index(face, code);
}

uint32_t unicodeGlyph(FT_Face face, uint32_t unicode) {
  if (!unicode || FT_Select_Charmap(face, FT_ENCODING_UNICODE)) return 0;
  uint32_t glyph = FT_Get_Char_Index(face, unicode);
  if (!glyph && unicode == 0xA0) glyph = FT_Get_Char_Index(face, ' ');
  if (!glyph && unicode == 0xAD) glyph = FT_Get_Char_Index(face, '-');
  if (!glyph && unicode == 0x3BC) glyph = FT_Get_Char_Index(face, 0xB5);
  if (!glyph && unicode == 0x2126) glyph = FT_Get_Char_Index(face, 0x3A9);
  return glyph;
}

// Letters and the most used signs of the Symbol font, by code.
uint32_t symbolToUnicode(uint32_t code) {
  static constexpr uint16_t LETTERS[] = {0x391, 0x392, 0x3A7, 0x394, 0x395, 0x3A6, 0x393, 0x397, 0x399,
                                         0x3D1, 0x39A, 0x39B, 0x39C, 0x39D, 0x39F, 0x3A0, 0x398, 0x3A1,
                                         0x3A3, 0x3A4, 0x3A5, 0x3C2, 0x3A9, 0x39E, 0x3A8, 0x396};
  static constexpr uint16_t SMALL[] = {0x3B1, 0x3B2, 0x3C7, 0x3B4, 0x3B5, 0x3C6, 0x3B3, 0x3B7, 0x3B9,
                                       0x3D5, 0x3BA, 0x3BB, 0x3BC, 0x3BD, 0x3BF, 0x3C0, 0x3B8, 0x3C1,
                                       0x3C3, 0x3C4, 0x3C5, 0x3D6, 0x3C9, 0x3BE, 0x3C8, 0x3B6};
  static constexpr struct {
    uint8_t code;
    uint16_t unicode;
  } SIGNS[] = {{0x2D, 0x2212}, {0xA3, 0x2264}, {0xA5, 0x221E}, {0xAB, 0x2194}, {0xAC, 0x2190}, {0xAD, 0x2191},
               {0xAE, 0x2192}, {0xAF, 0x2193}, {0xB0, 0xB0},   {0xB1, 0xB1},   {0xB3, 0x2265}, {0xB4, 0xD7},
               {0xB6, 0x2202}, {0xB7, 0x2022}, {0xB8, 0xF7},   {0xB9, 0x2260}, {0xBB, 0x2248}, {0xBC, 0x2026},
               {0xD5, 0x220F}, {0xD6, 0x221A}, {0xE5, 0x2211}, {0xF2, 0x222B}};
  if (code >= 'A' && code <= 'Z') return LETTERS[code - 'A'];
  if (code >= 'a' && code <= 'z') return SMALL[code - 'a'];
  for (const auto& sign : SIGNS) {
    if (sign.code == code) return sign.unicode;
  }
  return code < 0x7F ? code : 0;
}

// Reads the ranges of a CMap: codespaces and either CIDs or Unicode values.
void loadCMap(Value stream, Vec<CodeRange>* codespaces, Vec<CodeRange>& map) {
  Vec<uint8_t> data;
  loadStream(stream, data);
  Lexer lexer(data.data, data.size);
  Token token;
  uint32_t values[3] = {};
  uint8_t firstBytes = 0;
  int count = 0;
  enum { NONE, CODESPACE, CHARACTERS, RANGES } section = NONE;
  uint32_t arrayAt = 0;
  bool inArray = false;
  while (lexer.next(token)) {
    if (token.kind == Token::Operator) {
      const auto is = [&](const char* word) { return token.is(word); };
      if (is("begincodespacerange")) section = CODESPACE;
      if (is("begincidchar") || is("beginbfchar")) section = CHARACTERS;
      if (is("begincidrange") || is("beginbfrange")) section = RANGES;
      if (is("endcodespacerange") || is("endcidchar") || is("endbfchar") || is("endcidrange") || is("endbfrange")) {
        section = NONE;
      }
      count = 0;
      continue;
    }
    if (section == NONE) continue;
    if (token.kind == Token::ArrayBegin && count == 2) {
      inArray = true;
      arrayAt = 0;
      continue;
    }
    if (token.kind == Token::ArrayEnd) {
      inArray = false;
      count = 0;
      continue;
    }
    uint32_t value = 0;
    if (token.kind == Token::Number) {
      value = static_cast<uint32_t>(token.number);
    } else if (token.kind == Token::String) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(token.text);
      // Only the first character of a Unicode value is needed to find a replacement glyph.
      const bool target = codespaces == nullptr && (section == RANGES ? count == 2 : count == 1);
      const uint32_t used = target && token.length > 2 ? 2 : token.length > 4 ? 4 : token.length;
      for (uint32_t i = 0; i < used; i++) value = value << 8 | bytes[i];
      if (!count) firstBytes = token.length;
    } else {
      continue;
    }
    if (inArray) {
      map.push({values[0] + arrayAt, values[0] + arrayAt, value, firstBytes});
      ++arrayAt;
      continue;
    }
    values[count++] = value;
    if (section == CODESPACE && count == 2) {
      if (codespaces) codespaces->push({values[0], values[1], 0, firstBytes});
      count = 0;
    } else if (section == CHARACTERS && count == 2) {
      map.push({values[0], values[0], values[1], firstBytes});
      count = 0;
    } else if (section == RANGES && count == 3) {
      map.push({values[0], values[1], values[2], firstBytes});
      count = 0;
    }
  }
  data.release();
}

const CodeRange* findRange(const Vec<CodeRange>& ranges, uint32_t code) {
  for (const CodeRange& range : ranges) {
    if (code >= range.first && code <= range.last) return &range;
  }
  return nullptr;
}

bool nameHas(const char* name, std::initializer_list<const char*> words) {
  for (const char* word : words) {
    if (strcasestr(name, word)) return true;
  }
  return false;
}

void useReplacement(Font& font, const char* name, int flags) {
  const uint8_t* data = embedded_sans;
  const uint8_t* end = embedded_sans_end;
  if ((flags & 1) || nameHas(name, {"Courier", "Mono", "Consol", "Typewriter"})) {
    data = embedded_mono;
    end = embedded_mono_end;
  } else if (!nameHas(name, {"Sans", "Arial", "Helvetica"}) &&
             ((flags & 2) || nameHas(name, {"Times", "Serif", "Georgia", "Garamond", "Roman", "Palat", "Minion", "Book",
                                            "Century", "Cambria", "David", "Frank"}))) {
    data = embedded_serif;
    end = embedded_serif_end;
  }
  font.replaced = true;
  font.bold = (flags & 1 << 18) || nameHas(name, {"Bold", "Black", "Heavy"});
  font.slanted = (flags & 1 << 6) || nameHas(name, {"Italic", "Oblique"});
  if (FT_New_Memory_Face(canvas::library, data, end - data, 0, &font.face)) font.face = nullptr;
}

// Width of a bold or italic standard font, whose files carry no widths. 0 when unknown.
float standardWidth(const Font& font, const char* name, uint32_t unicode) {
  int face;
  if (nameHas(name, {"Helvetica", "Arial"}) && font.bold) {
    face = SANS_BOLD;
  } else if (nameHas(name, {"Times"}) && (font.bold || font.slanted)) {
    face = font.bold ? (font.slanted ? SERIF_BOLD_ITALIC : SERIF_BOLD) : SERIF_ITALIC;
  } else {
    return 0;
  }
  for (const StandardWidth& entry : STANDARD_WIDTHS) {
    if (entry.unicode == unicode) return entry.widths[face] / 1000.0f;
  }
  return 0;
}

bool loadFace(Font& font, Value descriptor) {
  for (const char* key : {"FontFile2", "FontFile3", "FontFile"}) {
    const Value file = descriptor[key];
    if (!file) continue;
    loadStream(file, font.data);
    if (font.data.size && !FT_New_Memory_Face(canvas::library, font.data.data, font.data.size, 0, &font.face)) {
      font.memory = font.data.size;
      return true;
    }
    cpm::logf("PDF font %s cannot be read", descriptor["FontName"].name());
    font.data.release();
  }
  return false;
}

void loadSimple(Font& font, Value dictionary) {
  const Value descriptor = dictionary["FontDescriptor"];
  const char* baseName = dictionary["BaseFont"].name();
  const int flags = descriptor["Flags"].integer();
  if (!loadFace(font, descriptor)) useReplacement(font, baseName, flags);
  const bool symbolFont = font.replaced && nameHas(baseName, {"Symbol"});
  const bool dingbats = font.replaced && nameHas(baseName, {"Dingbats"});

  const Value encoding = dictionary["Encoding"];
  const char* baseEncoding = encoding.isDict() ? encoding["BaseEncoding"].name() : encoding.name();
  const bool hasBase = *baseEncoding != 0;
  const cpm::Encoding* ansi = cpm::findEncoding("windows-1252");
  const bool standard = font.replaced && !hasBase && !strstr(dictionary["Subtype"].name(), "TrueType");
  uint32_t unicodes[256];
  for (uint32_t code = 0; code < 256; code++) {
    if (!strcmp(baseEncoding, "MacRomanEncoding")) {
      unicodes[code] = code < 0x80 ? code : MAC_ROMAN[code - 0x80];
    } else if (symbolFont) {
      unicodes[code] = symbolToUnicode(code);
    } else if (dingbats) {
      unicodes[code] = code > ' ' ? 0x25CF : ' ';
    } else if (standard) {
      unicodes[code] = STANDARD_ENCODING[code];
    } else if (hasBase || font.replaced) {
      unicodes[code] = code < 0x80 ? code : ansi->upper[code - 0x80];
    } else {
      unicodes[code] = 0;
    }
  }
  const Value differences = encoding["Differences"];
  uint32_t code = 0;
  for (size_t i = 0; i < differences.size(); i++) {
    const Value item = differences.at(i);
    if (item.isNumber()) {
      code = item.integer();
    } else if (code < 256) {
      font.names[code] = item.name();
      if (const uint32_t unicode = nameToUnicode(item.name())) unicodes[code] = unicode;
      ++code;
    }
  }

  const Value widths = dictionary["Widths"];
  const int first = dictionary["FirstChar"].integer();
  const float missing = descriptor["MissingWidth"].number() / 1000;
  const FT_Face face = font.face;
  const bool trueType = face && FT_IS_SFNT(face) && !FT_HAS_MULTIPLE_MASTERS(face);
  const FT_CharMap symbols = face ? findCharMap(face, 3, 0) : nullptr;
  const FT_CharMap mac = face ? findCharMap(face, 1, 0) : nullptr;
  FT_CharMap builtIn = nullptr;
  for (int i = 0; face && i < face->num_charmaps; i++) {
    const FT_Encoding kind = face->charmaps[i]->encoding;
    if (kind == FT_ENCODING_ADOBE_CUSTOM || (kind == FT_ENCODING_ADOBE_STANDARD && !builtIn)) {
      builtIn = face->charmaps[i];
    }
  }
  for (uint32_t c = 0; c < 256 && face; c++) {
    uint32_t glyph = 0;
    if (font.names[c] && FT_HAS_GLYPH_NAMES(face)) {
      glyph = FT_Get_Name_Index(face, font.names[c]);
    }
    const bool symbolic = trueType && symbols && !font.names[c];
    if (!glyph && !symbolic) glyph = unicodeGlyph(face, unicodes[c]);
    if (!glyph && !font.replaced) {
      if (trueType) {
        if (symbols) glyph = lookUp(face, symbols, 0xF000 + c);
        if (!glyph && symbols) glyph = lookUp(face, symbols, c);
        if (!glyph) glyph = lookUp(face, mac, c);
        if (!glyph && !face->num_charmaps) glyph = c;
      } else if (!font.names[c] && (!hasBase || !unicodes[c])) {
        glyph = lookUp(face, builtIn ? builtIn : face->num_charmaps ? face->charmaps[0] : nullptr, c);
      }
    }
    font.glyphs[c] = glyph;
    const Value width = widths.at(c - first);
    if (c >= static_cast<uint32_t>(first) && width) {
      font.widths[c] = width.number() / 1000;
    } else if (widths || !font.replaced) {
      font.widths[c] = missing;
    } else if (const float known = standardWidth(font, baseName, unicodes[c])) {
      font.widths[c] = known;
    } else if (!FT_Load_Glyph(face, glyph, FT_LOAD_NO_SCALE)) {
      font.widths[c] = static_cast<float>(face->glyph->metrics.horiAdvance) / face->units_per_EM;
    }
  }
}

void loadComposite(Font& font, Value dictionary) {
  font.composite = true;
  const Value descendant = dictionary["DescendantFonts"].at(0);
  const Value descriptor = descendant["FontDescriptor"];
  const Value encoding = dictionary["Encoding"];
  const char* encodingName = encoding.name();
  if (encoding.isStream()) {
    font.identity = false;
    loadCMap(encoding, &font.codespaces, font.toCid);
  } else if (strncmp(encodingName, "Identity", 8)) {
    font.codesAreUnicode = strstr(encodingName, "UCS2") || strstr(encodingName, "UTF16");
    if (!font.codesAreUnicode) cpm::logf("PDF encoding %s is not supported", encodingName);
  }
  if (!font.codespaces.size) font.codespaces.push({0, 0xFFFF, 0, 2});

  if (loadFace(font, descriptor)) {
    const Value map = descendant["CIDToGIDMap"];
    if (map.isStream()) {
      Vec<uint8_t> data;
      loadStream(map, data);
      font.cidIsGlyph = false;
      font.cidToGlyph.reserve(data.size / 2 + 1);
      for (size_t i = 0; i + 1 < data.size; i += 2) font.cidToGlyph.push(data[i] << 8 | data[i + 1]);
      data.release();
    } else if (FT_IS_CID_KEYED(font.face)) {
      font.cidIsGlyph = false;
      const uint32_t count = font.face->num_glyphs;
      for (uint32_t glyph = 0; glyph < count; glyph++) {
        FT_UInt cid = 0;
        if (FT_Get_CID_From_Glyph_Index(font.face, glyph, &cid) || cid > 0xFFFF) continue;
        while (font.cidToGlyph.size <= cid) font.cidToGlyph.push(0);
        font.cidToGlyph[cid] = glyph;
      }
    }
    font.memory += font.cidToGlyph.capacity * 2;
  } else {
    useReplacement(font, dictionary["BaseFont"].name(), descriptor["Flags"].integer());
    if (dictionary["ToUnicode"].isStream()) loadCMap(dictionary["ToUnicode"], nullptr, font.toUnicode);
  }

  font.defaultWidth = descendant["DW"].number(1000) / 1000;
  const Value widths = descendant["W"];
  for (size_t i = 0; i + 1 < widths.size();) {
    const uint32_t first = widths.at(i).integer();
    const Value next = widths.at(i + 1);
    if (next.isArray()) {
      for (size_t j = 0; j < next.size(); j++) {
        const float width = next.at(j).number() / 1000;
        WidthRange* last = j ? &font.cidWidths.back() : nullptr;
        if (last && last->width == width) {
          ++last->last;
        } else {
          font.cidWidths.push({first + static_cast<uint32_t>(j), first + static_cast<uint32_t>(j), width});
        }
      }
      i += 2;
    } else {
      font.cidWidths.push({first, static_cast<uint32_t>(next.integer()), widths.at(i + 2).number() / 1000});
      i += 3;
    }
  }
}

void loadType3(Font& font, Value dictionary) {
  font.type3 = true;
  float m[6] = {0.001f, 0, 0, 0.001f, 0, 0};
  dictionary["FontMatrix"].numbers(m, 6);
  font.matrix = {m[0], m[1], m[2], m[3], m[4], m[5]};
  const Value differences = dictionary["Encoding"]["Differences"];
  uint32_t code = 0;
  for (size_t i = 0; i < differences.size(); i++) {
    const Value item = differences.at(i);
    if (item.isNumber()) {
      code = item.integer();
    } else if (code < 256) {
      font.names[code++] = item.name();
    }
  }
  const Value widths = dictionary["Widths"];
  const uint32_t first = dictionary["FirstChar"].integer();
  for (size_t i = 0; i < widths.size() && first + i < 256; i++) font.widths[first + i] = widths.at(i).number() * m[0];
}

void releaseFont(Font* font) {
  if (font->face) FT_Done_Face(font->face);
  font->data.release();
  font->codespaces.release();
  font->toCid.release();
  font->toUnicode.release();
  font->cidToGlyph.release();
  font->cidWidths.release();
  free(font);
}

bool loadOutline(Font& font, int glyph) {
  return font.face && glyph >= 0 && !FT_Load_Glyph(font.face, glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) &&
         font.face->glyph->format == FT_GLYPH_FORMAT_OUTLINE;
}

// Font units to 26.6 device coordinates, relative to the glyph's origin.
void placeOutline(const Font& font, const Matrix& m, float stretch, float x, float y, FT_Outline& outline) {
  const float unit = 64.0f / (font.face->units_per_EM ? font.face->units_per_EM : 1000);
  const float slant = font.slanted ? 0.21f : 0;
  if (font.bold) FT_Outline_Embolden(&outline, font.face->units_per_EM / 28);
  for (int i = 0; i < outline.n_points; i++) {
    const float ux = (outline.points[i].x * stretch + outline.points[i].y * slant) * unit;
    const float uy = outline.points[i].y * unit;
    outline.points[i].x = lroundf(ux * m.a + uy * m.c + x * 64);
    outline.points[i].y = lroundf(ux * m.b + uy * m.d + y * 64);
  }
}

}  // namespace

Font* loadFont(Value dictionary) {
  for (Font* font : fonts) {
    if (font->dictionary == dictionary.dict()) {
      font->lastPage = currentPage;
      return font;
    }
  }
  Font* font = cpm::create<Font>();
  font->dictionary = dictionary.dict();
  font->id = nextFontId++;
  font->lastPage = currentPage;
  const Value subtype = dictionary["Subtype"];
  if (subtype.isName("Type3")) {
    loadType3(*font, dictionary);
  } else if (subtype.isName("Type0")) {
    loadComposite(*font, dictionary);
  } else {
    loadSimple(*font, dictionary);
  }
  fonts.push(font);
  return font;
}

void trimFonts() {
  size_t total = 0;
  for (const Font* font : fonts) total += font->memory;
  if (total > FONT_MEMORY) {
    size_t kept = 0;
    for (Font* font : fonts) {
      if (font->lastPage == currentPage) {
        fonts[kept++] = font;
      } else {
        releaseFont(font);
      }
    }
    fonts.size = kept;
  }
  ++currentPage;
}

bool isType3(const Font& font) { return font.type3; }
Value type3Glyph(const Font& font, uint32_t code) {
  if (code > 255 || !font.names[code] || !font.dictionary) return {};
  return Value(_pdfioDictGetValue(font.dictionary, "CharProcs"))[font.names[code]];
}
Value type3Resources(const Font& font) { return _pdfioDictGetValue(font.dictionary, "Resources"); }
Matrix type3Matrix(const Font& font) { return font.matrix; }

bool nextGlyph(const Font& font, const uint8_t*& at, const uint8_t* end, Glyph& glyph) {
  if (at >= end) return false;
  glyph.stretch = 1;
  if (!font.composite) {
    glyph.code = *at++;
    glyph.index = font.glyphs[glyph.code];
    glyph.width = font.widths[glyph.code];
    glyph.space = glyph.code == ' ';
  } else {
    uint32_t code = 0;
    uint32_t bytes = 0;
    bool found = false;
    while (!found && bytes < 4 && at < end) {
      code = code << 8 | *at++;
      ++bytes;
      for (const CodeRange& range : font.codespaces) {
        found = found || (range.bytes == bytes && code >= range.first && code <= range.last);
      }
    }
    glyph.code = code;
    glyph.space = bytes == 1 && code == ' ';
    uint32_t cid = code;
    if (!font.identity) {
      const CodeRange* range = findRange(font.toCid, code);
      cid = range ? range->value + (code - range->first) : 0;
    }
    glyph.width = font.defaultWidth;
    for (const WidthRange& range : font.cidWidths) {
      if (cid >= range.first && cid <= range.last) {
        glyph.width = range.width;
        break;
      }
    }
    if (font.replaced || font.codesAreUnicode) {
      const CodeRange* range = findRange(font.toUnicode, code);
      const uint32_t unicode = range ? range->value + (code - range->first) : font.codesAreUnicode ? code : 0;
      const uint32_t index = font.face ? unicodeGlyph(font.face, unicode) : 0;
      glyph.index = index ? static_cast<int>(index) : -1;
    } else if (font.cidIsGlyph) {
      glyph.index = cid;
    } else {
      glyph.index = cid < font.cidToGlyph.size ? font.cidToGlyph[cid] : 0;
    }
  }
  if (font.replaced) {
    if (!glyph.index) glyph.index = -1;
    if (glyph.index > 0 && glyph.width > 0 && font.face &&
        !FT_Load_Glyph(font.face, glyph.index, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP)) {
      const float natural = static_cast<float>(font.face->glyph->metrics.horiAdvance) / font.face->units_per_EM;
      if (natural > 0) glyph.stretch = clamp01(glyph.width / natural / 2) * 2;
    }
  }
  return true;
}

void addGlyphPath(Font& font, const Glyph& glyph, const Matrix& matrix, Path& path) {
  if (!loadOutline(font, glyph.index)) return;
  FT_Outline& outline = font.face->glyph->outline;
  placeOutline(font, matrix, glyph.stretch, matrix.e, matrix.f, outline);
  FT_Outline_Funcs functions{};
  functions.move_to = [](const FT_Vector* to, void* user) {
    static_cast<Path*>(user)->close();
    static_cast<Path*>(user)->moveTo({to->x / 64.0f, to->y / 64.0f});
    return 0;
  };
  functions.line_to = [](const FT_Vector* to, void* user) {
    static_cast<Path*>(user)->lineTo({to->x / 64.0f, to->y / 64.0f});
    return 0;
  };
  functions.conic_to = [](const FT_Vector* c, const FT_Vector* to, void* user) {
    auto& out = *static_cast<Path*>(user);
    const Point from = out.points.back();
    const Point middle{c->x / 64.0f, c->y / 64.0f};
    const Point end{to->x / 64.0f, to->y / 64.0f};
    out.curveTo({from.x + (middle.x - from.x) * 2 / 3, from.y + (middle.y - from.y) * 2 / 3},
                {end.x + (middle.x - end.x) * 2 / 3, end.y + (middle.y - end.y) * 2 / 3}, end);
    return 0;
  };
  functions.cubic_to = [](const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* user) {
    static_cast<Path*>(user)->curveTo({c1->x / 64.0f, c1->y / 64.0f}, {c2->x / 64.0f, c2->y / 64.0f},
                                      {to->x / 64.0f, to->y / 64.0f});
    return 0;
  };
  FT_Outline_Decompose(&outline, &functions, &path);
  path.close();
}

void drawGlyph(Font& font, const Glyph& glyph, const Matrix& matrix, const Clip& clip, const Paint& paint) {
  if (glyph.index < 0 || !font.face) return;
  const float size = matrix.scale();
  // Quick exit for text outside the visible area; an em is a generous size for a glyph.
  const float reach = 2 * size + 2;
  if (matrix.e < clip.left - reach || matrix.e > clip.right + reach || matrix.f < clip.top - reach ||
      matrix.f > clip.bottom + reach) {
    return;
  }
  if (size > MAX_CACHED_SIZE || matrix.b != 0 || matrix.c != 0) {
    if (!loadOutline(font, glyph.index)) return;
    placeOutline(font, matrix, glyph.stretch, matrix.e, matrix.f, font.face->glyph->outline);
    canvas::fillOutline(font.face->glyph->outline, clip, paint);
    return;
  }
  // Upright text: whole pixels down, quarter pixels across.
  const int quarters = static_cast<int>(floorf(matrix.e * 4 + 0.5f));
  const int x = quarters >> 2;
  const int shift = quarters & 3;
  const int y = static_cast<int>(floorf(matrix.f + 0.5f));
  const float a = matrix.a * glyph.stretch;
  uint32_t hash = glyph.index * 2654435761u ^ font.id * 40503u ^ shift * 7919u;
  hash ^=
      static_cast<uint32_t>(static_cast<int>(a * 64)) * 31u ^ static_cast<uint32_t>(static_cast<int>(matrix.d * 64));
  uint32_t slot = (hash ^ hash >> 15) % GLYPH_SLOTS;
  CachedGlyph* entry;
  while ((entry = cache[slot]) && !(entry->font == font.id && entry->glyph == static_cast<uint32_t>(glyph.index) &&
                                    entry->a == a && entry->d == matrix.d && entry->shift == shift)) {
    slot = (slot + 1) % GLYPH_SLOTS;
  }
  if (!entry) {
    if (!loadOutline(font, glyph.index)) return;
    FT_Outline& outline = font.face->glyph->outline;
    placeOutline(font, matrix, glyph.stretch, shift / 4.0f, 0, outline);
    FT_BBox box{};
    if (outline.n_points) FT_Outline_Get_CBox(&outline, &box);
    const int left = box.xMin >> 6;
    const int top = box.yMin >> 6;
    const int width = ((box.xMax + 63) >> 6) - left;
    const int height = ((box.yMax + 63) >> 6) - top;
    if (width < 0 || height < 0 || width > 1024 || height > 1024) return;
    if (cacheCount >= GLYPH_SLOTS * 3 / 4 || cacheBytes > GLYPH_CACHE_BYTES) {
      clearGlyphCache();
      slot = (hash ^ hash >> 15) % GLYPH_SLOTS;
    }
    const size_t bytes = sizeof(CachedGlyph) + static_cast<size_t>(width) * height;
    entry = static_cast<CachedGlyph*>(calloc(1, bytes));
    entry->font = font.id;
    entry->glyph = glyph.index;
    entry->a = a;
    entry->d = matrix.d;
    entry->shift = shift;
    entry->left = left;
    entry->top = top;
    entry->width = width;
    entry->height = height;
    if (width && height) {
      FT_Outline_Translate(&outline, -left * 64, -top * 64);
      FT_Bitmap bitmap{};
      bitmap.rows = height;
      bitmap.width = width;
      bitmap.pitch = -width;  // the first row in memory is the one at y = 0, as on the canvas
      bitmap.buffer = entry->coverage;
      bitmap.num_grays = 256;
      bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
      FT_Outline_Get_Bitmap(canvas::library, &outline, &bitmap);
    }
    cache[slot] = entry;
    cacheBytes += bytes;
    ++cacheCount;
  }
  for (int row = 0; row < entry->height; row++) {
    canvas::blendRow(x + entry->left, y + entry->top + row, entry->width, entry->coverage + row * entry->width, nullptr,
                     clip, paint);
  }
}

}  // namespace pdf
