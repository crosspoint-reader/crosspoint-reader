#pragma once

#include "Canvas.h"
#include "PdfFile.h"

namespace pdf {

// Draws a page and its annotations on canvas::target. `matrix` maps page points to pixels.
void drawPage(Value page, const Matrix& matrix);

}  // namespace pdf
