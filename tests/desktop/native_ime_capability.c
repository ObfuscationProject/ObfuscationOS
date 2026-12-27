#include "textinput.h"
#include "textinput_protocol.h"

#include <assert.h>

int main(void)
{
    if (!TI_ENABLED)
    {
        assert(!gui_text_input_new(NULL, NULL, NULL));
        return 77;
    }
    return 0;
}
