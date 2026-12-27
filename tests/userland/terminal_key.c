/* Feed the PTY the bytes produced by the desktop keyboard path. */
#include "vt.h"

#include <stdio.h>

int main(void)
{
    gui_key key;
    char bytes[16];
    gui_key_translate(14, GUI_MOD_ALT, 1, &key);
    size_t n = vt_key_bytes(&key, 0, bytes);
    return fwrite(bytes, 1, n, stdout) != n;
}
