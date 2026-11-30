#pragma once
#include <Serialization.h>

#include "ReaderRenderSpec.h"

// The layout fields of a section file header, after the version byte and before the page count,
// in file order. Section::writeSectionFileHeader(), loadSectionFile() and hasFinalFile() all go
// through these, so the reader and Home can't disagree about what a header says.
namespace sectionheader {

template <typename Out>
void writeSpec(Out& out, const ReaderRenderSpec& spec) {
  serialization::writePod(out, spec.fontId);
  serialization::writePod(out, spec.lineCompression);
  serialization::writePod(out, spec.extraParagraphSpacing);
  serialization::writePod(out, spec.paragraphIndentSpaces);
  serialization::writePod(out, spec.paragraphAlignment);
  serialization::writePod(out, spec.viewportWidth);
  serialization::writePod(out, spec.viewportHeight);
  serialization::writePod(out, spec.hyphenationEnabled);
  serialization::writePod(out, spec.embeddedStyle);
  serialization::writePod(out, spec.imageRendering);
  serialization::writePod(out, spec.focusReadingEnabled);
  serialization::writePod(out, spec.characterSpacing);
  serialization::writePod(out, spec.wordSpacingPercent);
  serialization::writePod(out, spec.publisherFonts);
}

template <typename In>
void readSpec(In& in, ReaderRenderSpec& spec) {
  serialization::readPod(in, spec.fontId);
  serialization::readPod(in, spec.lineCompression);
  serialization::readPod(in, spec.extraParagraphSpacing);
  serialization::readPod(in, spec.paragraphIndentSpaces);
  serialization::readPod(in, spec.paragraphAlignment);
  serialization::readPod(in, spec.viewportWidth);
  serialization::readPod(in, spec.viewportHeight);
  serialization::readPod(in, spec.hyphenationEnabled);
  serialization::readPod(in, spec.embeddedStyle);
  serialization::readPod(in, spec.imageRendering);
  serialization::readPod(in, spec.focusReadingEnabled);
  serialization::readPod(in, spec.characterSpacing);
  serialization::readPod(in, spec.wordSpacingPercent);
  serialization::readPod(in, spec.publisherFonts);
}

// Whether a cached section still holds a book's last page for Home: a finished layout, of the
// saved page count, made with the current text settings. The reader would rebuild a file whose
// settings differ, and its page count with it. The viewport is not compared: it depends on the
// reader's orientation and status bar, which Home does not know.
inline bool finalLayoutFor(const bool finished, const ReaderRenderSpec& file, const uint16_t filePageCount,
                           const ReaderRenderSpec& settings, const uint16_t savedPageCount) {
  return finished && filePageCount == savedPageCount && sameTypography(file, settings);
}

}  // namespace sectionheader
