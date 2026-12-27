#include "drivers/input/ps2.cpp"

#include <cassert>

void ok::display::lend_rescue_input(bool)
{
    assert(false);
}

int main()
{
    Ring queue;
    for (u16 key = 0; key < 70; ++key)
    {
        queue.push({OK_INPUT_TYPE_KEY, key, 1});
    }
    display::InputRecord records[65]{};
    assert(queue.pop(records) == 65);
    assert(records[0].type == OK_INPUT_TYPE_SYN && records[0].code == 3 && records[0].value == 6);
    assert(records[1].code == 6 && records[64].code == 69);
    assert(!queue.pop(records));
}
