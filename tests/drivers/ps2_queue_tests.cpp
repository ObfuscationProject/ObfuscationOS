#include "module_shutdown_model.hpp"
#define OS_PS2_HOSTED_PORTS
#include "drivers/input/ps2.cpp"

#include <deque>

namespace
{
struct Byte
{
    bool mouse;
    u8 value;
};

std::deque<Byte> fifo;
usize packet_size = 3, loans{}, returns{}, binds{}, removals{}, keys{}, pointers{};
bool loaned{}, irqs{};
interrupt::InputIrq* saved[2]{};
interrupt::InputIrq::Handler handlers[2]{};

u8 inb(u16 port)
{
    if (port == 0x64)
    {
        return fifo.empty() ? 0 : 1 | (fifo.front().mouse ? 32 : 0);
    }
    assert(port == 0x60 && !fifo.empty() && loaned);
    const auto value = fifo.front().value;
    fifo.pop_front();
    return value;
}

void outb(u16, u8)
{
    assert(false);
}

void fire(unsigned line)
{
    assert(saved[line] && handlers[line]);
    handlers[line](*saved[line]);
}
} // namespace

ok::usize ok::display::lend_rescue_input(bool lent)
{
    assert(lent != loaned);
    loaned = lent;
    ++(lent ? loans : returns);
    return packet_size;
}

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return {};
}

namespace ok::interrupt
{
bool platform_irqs_started()
{
    return irqs;
}

Status bind_input_irq(InputIrq& handle, IrqLine line, IrqTrigger)
{
    saved[line] = &handle;
    handlers[line] = handle.handler_;
    return {};
}

Status bind_ps2_irqs(Ps2Irqs& pair)
{
    ++binds;
    assert(bind_input_irq(pair.keyboard_, 0, IrqTrigger::edge));
    assert(bind_input_irq(pair.mouse_, 1, IrqTrigger::edge));
    fire(0);
    return {};
}

Status unbind_ps2_irqs(Ps2Irqs& pair)
{
    assert(saved[0] == &pair.keyboard_ && saved[1] == &pair.mouse_);
    ++removals;
    fire(1);
    saved[0] = saved[1] = nullptr;
    return {};
}

void post_input_records(const InputIrq& handle, usize added, usize auxiliary)
{
    assert(
        (&handle == saved[0] || &handle == saved[1]) && &handle.device() == &keyboard && handle.auxiliary_ == &mouse
    );
    keys += added;
    pointers += auxiliary;
}
} // namespace ok::interrupt

void leases()
{
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context));
    refuse_registration = false;
    assert(init(context) && registered_shutdown);
    using enum ModuleShutdownPhase;
    display::InputRecord out[70]{};
    assert(keyboard.activate() && !binds);
    fifo = {{false, 0x1e}};
    assert(keyboard.poll(out) == 2 && !keys);
    irqs = true;
    assert(mouse.activate() && binds == 1 && loans == 1);
    fifo = {{false, 0xfa}, {true, 0xfa}, {true, 8}, {true, 5}, {false, 0xe0}};
    fire(1);
    assert(!keys && !pointers);
    fifo = {{true, 3}, {false, 0x48}};
    fire(0);
    assert(keys == 2 && pointers == 3);
    assert(keyboard.poll(out) == 2 && out[0].code == 103);
    assert(mouse.poll(out) == 3 && out[0].value == 5 && out[1].value == -3);
    fifo = {{false, 0xe0}, {true, 8}};
    fire(0);
    assert(keyboard.deactivate() && loaned && mouse.deactivate() && returns == 1);
    fifo = {{false, 0x20}};
    fire(1);
    assert(fifo.size() == 1 && !loaned);
    fifo.clear();
    packet_size = 4;
    assert(mouse.activate() && keyboard.activate() && loans == 2 && binds == 1);
    fifo = {{true, 8}, {true, 7}, {true, 0}};
    fire(0);
    assert(pointers == 3 && !mouse.poll(out));
    fifo = {{true, 0x08}, {false, 0x1e}, {true, 8}, {true, 1}, {true, 0}, {true, 0}};
    fire(1);
    assert(pointers == 7 && keys == 4 && keyboard.poll(out) == 2 && out[0].code == 30);
    assert(mouse.poll(out) == 4 && out[0].value == 7 && out[2].value == 1);
    for (unsigned i = 0; i < 34; ++i)
    {
        fifo.push_back({false, 30});
    }
    fire(0);
    assert(keys == 8);
    assert(mouse.deactivate() && keyboard.deactivate() && returns == 2);
    assert(keyboard.activate() && keyboard.deactivate() && returns == 3);
    assert(mouse.activate() && registered_shutdown(capability) && registered_shutdown(preflight));
    fifo = {{false, 0x21}};
    assert(registered_shutdown(stop) && removals == 1 && returns == 4 && !loaned);
    assert(mouse.deactivate() && returns == 4 && !keyboard.activate() && !mouse.poll(out) && fifo.size() == 1);
}

int main()
{
    leases();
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
