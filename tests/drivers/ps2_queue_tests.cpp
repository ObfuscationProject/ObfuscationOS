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

u8 config = 0xb3;
bool write_config{}, deny_mouse{};
unsigned blocked{}, published{};

u8 inb(u16 port)
{
    if (port == 0x64)
    {
        if (blocked)
        {
            --blocked;
            return input_full;
        }
        return fifo.empty() ? 0 : 1 | (fifo.front().mouse ? 32 : 0);
    }
    assert(port == 0x60 && !fifo.empty() && (loaned || !lend_from_kernel));
    const auto value = fifo.front().value;
    fifo.pop_front();
    return value;
}

void outb(u16 port, u8 value)
{
    assert(!lend_from_kernel);
    if (port == 0x60)
    {
        assert(write_config);
        write_config = false;
        config = value;
        if (config != 0xb3 && deny_mouse)
        {
            blocked = 200000;
        }
    }
    else if (value == 0x20)
    {
        fifo.push_back({false, config});
    }
    else if (value == 0x60)
    {
        write_config = true;
    }
    else
    {
        assert(value == 0xa8);
    }
}

void fire(unsigned line)
{
    assert(saved[line] && handlers[line]);
    auto count = handlers[line](*saved[line]);
    keys += count.added;
    pointers += count.auxiliary;
}
} // namespace

display::Ps2Framing rescue{};
bool deny_bind = true, deny_remove{};

void ok::display::lend_rescue_input(bool lent, Ps2Framing& framing)
{
    assert(lent != loaned);
    loaned = lent;
    ++(lent ? loans : returns);
    if (lent)
    {
        rescue.packet_size = packet_size;
        framing = rescue;
    }
    else
    {
        rescue = framing;
    }
}

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    assert(published);
    --published;
    return {};
}

bool partial{};

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    if (partial && published)
    {
        return Status::busy();
    }
    ++published;
    return {};
}

namespace ok::interrupt
{
bool platform_irqs_started()
{
    return irqs;
}

Status bind_ps2_irqs(Ps2Irqs& pair)
{
    if (deny_bind)
    {
        return Status::denied();
    }
    ++binds;
    saved[0] = &pair.keyboard_;
    saved[1] = &pair.mouse_;
    for (unsigned i = 0; i < 2; ++i)
    {
        assert(&saved[i]->device() == &keyboard && saved[i]->auxiliary_ == &mouse);
        handlers[i] = saved[i]->handler_;
    }
    fire(0);
    return {};
}

Status unbind_ps2_irqs(Ps2Irqs& pair)
{
    assert(saved[0] == &pair.keyboard_ && saved[1] == &pair.mouse_);
    if (deny_remove)
    {
        return Status::busy();
    }
    ++removals;
    fire(1);
    saved[0] = saved[1] = nullptr;
    return {};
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
    display::InputSample out[70]{};
    assert(keyboard.activate() && !binds);
    fifo = {{false, 0x1e}};
    assert(keyboard.poll(out) == 2 && !keys && out[0].origin == display::InputOrigin::poll);
    irqs = true;
    assert(mouse.activate() && !binds && loans == 1);
    deny_bind = false;
    assert(!keyboard.poll(out) && binds == 1);
    /* A zero poll ends the kernel's discard of input from before the lease, so
     * a whole batch of the mouse's bytes must not hide the key behind them. */
    fifo.assign(129, {true, 0});
    fifo.push_back({false, 0x1e});
    assert(keyboard.poll(out) == 2 && out[0].record.code == 30 && fifo.empty());
    fifo.clear();
    fifo = {{false, 0xfa}, {true, 0xfa}, {true, 8}, {true, 5}, {false, 0xe0}};
    fire(1);
    assert(!keys && !pointers);
    fifo = {{true, 3}, {false, 0x48}};
    fire(0);
    assert(keys == 2 && pointers == 3);
    assert(keyboard.poll(out) == 2 && out[0].record.code == 103 && out[1].origin == display::InputOrigin::interrupt);
    assert(mouse.poll(out) == 3 && out[0].record.value == 5 && out[1].record.value == -3);
    fifo = {{false, 0xe0}, {true, 8}};
    fire(0);
    assert(keyboard.deactivate() && loaned && mouse.deactivate() && returns == 1);
    fifo = {{false, 0x20}};
    fire(1);
    assert(fifo.size() == 1 && !loaned);
    fifo.clear();
    assert(rescue.mouse_tail == 2 && rescue.key_tail == 1);
    assert(rescue.discard_mouse() && rescue.discard_mouse() && !rescue.discard_mouse());
    assert(rescue.discard_key(0x1d) && !rescue.discard_key(0x1e));
    packet_size = 4;
    rescue.mouse_tail = 3;
    rescue.key_tail = 1;
    assert(mouse.activate() && keyboard.activate() && loans == 2 && binds == 1);
    fifo = {{true, 9}, {false, 0x1d}, {true, 0}, {true, 0}, {true, 8}, {true, 7}, {true, 0}};
    fire(0);
    assert(pointers == 3 && !mouse.poll(out));
    fifo = {{true, 0x08}, {false, 0x1e}, {true, 8}, {true, 1}, {true, 0}, {true, 0}};
    fire(1);
    assert(pointers == 7 && keys == 4 && keyboard.poll(out) == 2 && out[0].record.code == 30);
    assert(mouse.poll(out) == 4 && out[0].record.value == 7 && out[2].record.value == 1);
    for (unsigned i = 0; i < 34; ++i)
    {
        fifo.push_back({false, 30});
    }
    fire(0);
    assert(keys == 8);
    assert(mouse.deactivate() && keyboard.deactivate() && returns == 2);
    assert(keyboard.activate());
    fifo = {{false, 0xe1}, {true, 8}, {false, 0x1d}};
    fire(0);
    assert(keyboard.deactivate() && rescue.key_tail == 4 && rescue.mouse_tail == 3);
    assert(mouse.activate() && mouse.deactivate() && rescue.key_tail == 4 && rescue.mouse_tail == 3);
    assert(
        mouse.activate() && keyboard.activate() && registered_shutdown(capability) && registered_shutdown(preflight)
    );
    fifo = {
        {true, 9},
        {false, 0x45},
        {false, 0xe1},
        {true, 0},
        {false, 0x9d},
        {true, 0},
        {false, 0xc5},
        {false, 0x20},
        {true, 8},
        {true, 1},
        {true, 0},
        {true, 0},
        {false, 0xe0},
        {true, 8}
    };
    fire(1);
    assert(keyboard.poll(out) == 2 && out[0].record.code == 0x20);
    assert(mouse.poll(out) == 2 && out[0].record.value == 1);
    fifo = {{false, 0x21}};
    deny_remove = true;
    assert(!registered_shutdown(stop) && controller.bound_ && saved[0] && saved[1]);
    assert(!loaned && rescue.key_tail == 1 && rescue.mouse_tail == 3);
    deny_remove = false;
    assert(registered_shutdown(stop) && removals == 1 && returns == 5 && !loaned);
    assert(mouse.deactivate() && returns == 5 && !keyboard.activate() && !mouse.poll(out) && fifo.size() == 1);
}

int main()
{
#if defined(TEST_MALTA)
    NativeModuleContext context{};
    deny_mouse = true;
    assert(!init(context) && config == 0xb3 && !published);
    deny_mouse = false;
    registered_shutdown = nullptr;
    partial = true;
    assert(!init(context) && config == 0xb3 && !published);
    registered_shutdown = nullptr;
    partial = false;
    assert(init(context) && config == 0xc0 && published == 2);
    assert(exit(context) && config == 0xb3 && !published);
    assert(registered_shutdown(ModuleShutdownPhase::stop));
    return 0;
#endif
    leases();
    Ring queue;
    for (u16 key = 0; key < 70; ++key)
    {
        queue.push({OK_INPUT_TYPE_KEY, key, 1}, display::InputOrigin::interrupt);
    }
    display::InputSample records[65]{};
    assert(queue.pop({records, 1}) == 1);
    assert(records[0].record.type == OK_INPUT_TYPE_SYN && records[0].record.code == 3 && records[0].record.value == 64);
    assert(queue.pop(records) == 10);
    unsigned modifiers = 3;
    for (unsigned i = 0; i < 4; i++)
    {
        assert(
            records[i].origin == display::InputOrigin::interrupt && records[i].record.type == OK_INPUT_TYPE_KEY
            && records[i].record.value == 0
        );
        if (records[i].record.code == 29 || records[i].record.code == 97)
        {
            modifiers &= ~1u;
        }
        if (records[i].record.code == 56 || records[i].record.code == 100)
        {
            modifiers &= ~2u;
        }
    }
    assert(!modifiers && records[4].record.code == 64 && records[9].record.code == 69);
    assert(!queue.pop(records));
}
