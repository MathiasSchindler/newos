#ifndef NEWOS_TOOL_PDF_TEXT_H
#define NEWOS_TOOL_PDF_TEXT_H

#include "pdf.h"

#define PDF_TEXT_STREAM_ERROR (-4)
#define PDF_TEXT_EMPTY (-5)

/* Simple text in stream order. Supports basic two-byte ToUnicode maps, no layout or OCR.
 * Returns a negative parse/text error on failure; caller owns the initialized buffer. */
int tool_pdf_simple_text(const unsigned char *data, size_t size, PdfBuffer *out, size_t limit);

#endif
