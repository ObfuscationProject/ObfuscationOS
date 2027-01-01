#ifndef OK_GUI_ENCODING_H
#define OK_GUI_ENCODING_H

#include <stddef.h>

enum gui_encoding
{
    GUI_UTF8,
    GUI_UTF8_BOM,
    GUI_UTF16_LE,
    GUI_UTF16_BE,
    GUI_GB18030
};

/* On success replace the owned buffer with UTF-8. A reload supplies its
 * previous encoding so a partial write cannot silently switch to GB18030. */
int gui_decode_document(char** data, size_t* length, size_t limit, enum gui_encoding* encoding, int reload);
/* UTF-8 needs no copy. Otherwise the caller owns *encoded. */
int gui_encode_document(
    const char* text,
    size_t length,
    size_t limit,
    enum gui_encoding encoding,
    char** encoded,
    size_t* size
);
#endif
