#include "wired_model.hpp"

int main()
{
    using Owner = Module<Family::igb, Nic<Family::igb>>;
    for (auto mode : {Mode::intx, Mode::msi, Mode::msix})
    {
        for (bool wide : {false, true})
        {
            m.init(0x10c9);
            m.config[1] = 1u << 20;
            m.config[13] = 0x40;
            m.config[16] = mode == Mode::msix ? 0x00010011 : 0x01000005 | (wide ? 1u << 23 : 0);
            if (mode == Mode::msix)
            {
                m.config[17] = 3;
            }
            m.reject_message = mode == Mode::intx;
            auto& mask = m.config[wide ? 20 : 19];
            mask = 0x55;
            assert(Owner::init(context) && m.device->start() && m.binding);
            assert(m.mmio[0x1514 / 4] == (mode == Mode::intx ? 0u : mode == Mode::msi ? 1u : 0xc0000001u));
            assert(mask == (mode == Mode::msi ? 0x54u : 0x55u));
            assert(m.mmio[0x1524 / 4] == 1u << 31);
            auto posts = m.posts;
            m.fire(0x80);
            assert(m.posts == posts + 1);
            assert(m.device->stop() && Owner::exit(context));
            assert(mask == 0x55 && !m.binding);
        }
    }

    m.init(0x1533);
    m.config[1] = 1u << 20;
    m.config[13] = 0xf0;
    m.config[60] = 0x01800005; // Mask and pending words would lie beyond configuration space.
    assert(!Owner::init(context) && !m.charged);
}
