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
    assert(queue.pop({records, 1}) == 1);
    assert(records[0].type == OK_INPUT_TYPE_SYN && records[0].code == 3 && records[0].value == 64);
    assert(queue.pop(records) == 10);
    unsigned modifiers = 3;
    for (unsigned i = 0; i < 4; i++)
    {
        assert(records[i].type == OK_INPUT_TYPE_KEY && records[i].value == 0);
        if (records[i].code == 29 || records[i].code == 97)
        {
            modifiers &= ~1u;
        }
        if (records[i].code == 56 || records[i].code == 100)
        {
            modifiers &= ~2u;
        }
    }
    assert(!modifiers && records[4].code == 64 && records[9].code == 69);
    assert(!queue.pop(records));
}
