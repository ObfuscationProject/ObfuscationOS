// Exercise the driver's real rings through a hosted MMIO model. The HID
// module is linked separately, so give the host descriptor its own name.
#include <ok/display/seat.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#define ok_native_module_descriptor xhci_descriptor
#include "drivers/usb/xhci.cpp"
#undef ok_native_module_descriptor

extern "C" ok::NativeModuleDescriptor ok_native_module_descriptor;

namespace
{
usize checks{};

void check(bool passed, int line)
{
    ++checks;
    if (!passed)
    {
        std::fprintf(stderr, "USB_HOTPLUG_FAIL line=%d check=%zu\n", line, checks);
        std::abort();
    }
}

#define CHECK(condition) check(bool(condition), __LINE__)

u64 ticks = 1;
usb::ClassDriver* driver{};
display::InputDevice* inputs[3]{};
display::Seat seat;

enum Peripheral : u8
{
    empty,
    keyboard,
    mouse,
    tablet,
    other
};

constexpr u8 pointer_descriptor[]{5, 1, 9, 0x30, 9, 0x31, 0x15, 0, 0x25, 100, 0x75, 8, 0x95, 2, 0x81, 2};

struct Consumer
{
    Trb* next{};
    u32 cycle{1};

    Trb* take(u32 type = 0)
    {
        CHECK((little(next->control) & 1) == cycle);
        if (((little(next->control) >> 10) & 63) == trb_link)
        {
            CHECK(little(next->control) & 2);
            next = reinterpret_cast<Trb*>(little(next->parameter));
            cycle ^= 1;
        }
        CHECK((little(next->control) & 1) == cycle);
        CHECK(!type || ((little(next->control) >> 10) & 63) == type);
        return next++;
    }
};

struct Slot
{
    bool active{};
    u8 port{};
    Consumer control{}, interrupt{};
};

struct Controller
{
    static constexpr uptr base = 0x1000, op = base + 0x40, first_port = op + 0x400, bells = 0x3000;
    static constexpr u32 power = 1u << 9;
    static inline u32 state[6]{}, running{}, event_index{}, cycle{1};
    static inline Peripheral kind[6]{};
    static inline Consumer commands{memory_.command.trbs};
    static inline Slot slots[5]{};
    static inline u32 allocated{}, disabled{}, cancelled{}, posted{}, fail{}, delay{};
    static inline Trb deferred{};
    static inline bool unplug_control{}, change_during_reset{}, bad_length{}, bad_packet{};

    static void event(u64 parameter, u32 status, u32 control)
    {
        memory_.events[event_index++] = {little(parameter), little(status), little(control | cycle)};
        if (event_index == event_ring_size)
        {
            event_index = 0;
            cycle ^= 1;
        }
    }

    static void change(u8 port, Peripheral device, bool notify = true)
    {
        kind[port] = device;
        state[port] = power | connection_change | (device ? connected | (1u << 10) : 0);
        if (notify)
        {
            event(u64{port} << 24, 1u << 24, trb_port_change << 10);
        }
    }

    static u8 read8(uptr address)
    {
        CHECK(address == base);
        return op - base;
    }

    static u32 read32(uptr address)
    {
        switch (address)
        {
            case base + 4:
                return (5u << 24) | 4;
            case base + 0x14:
                return bells - base;
            case base + 0x18:
                return 0x1000;
            case op:
                return running;
            case op + 4:
                return running ^ 1;
            default:
                return address >= first_port ? state[1 + (address - first_port) / 16] : 0;
        }
    }

    static void write32(uptr address, u32 value)
    {
        if (address == op)
        {
            running = value & 1;
        }
        else if (address >= first_port && address < first_port + 80)
        {
            const auto port = static_cast<u8>(1 + (address - first_port) / 16);
            CHECK((value & (power | enabled)) == power);
            state[port] &= ~(value & changes);
            if (value & reset)
            {
                CHECK(!(state[port] & (reset_change | connection_change)));
                if (change_during_reset)
                {
                    change_during_reset = false;
                    change(port, mouse);
                    return;
                }
                state[port] |= enabled | reset_change;
                event(u64{port} << 24, 1u << 24, trb_port_change << 10);
            }
        }
        else if (address == bells)
        {
            command();
        }
        else if (address > bells)
        {
            const auto slot = static_cast<u8>((address - bells) / 4);
            CHECK(slot && slot <= 4 && slots[slot].active);
            if (value == 1)
            {
                transfer(slot);
            }
            else
            {
                CHECK(value == 3 && slots[slot].interrupt.next);
                ++posted;
            }
        }
    }

    static Consumer endpoint(const u32* words)
    {
        return {reinterpret_cast<Trb*>((u64{little(words[3])} << 32) | (little(words[2]) & ~1u))};
    }

    static void command()
    {
        auto* trb = commands.take();
        const auto type = (little(trb->control) >> 10) & 63;
        u32 id = little(trb->control) >> 24;
        auto* words = reinterpret_cast<u32*>(little(trb->parameter));
        u32 result = code_success;
        if (type == fail)
        {
            result = 5;
            fail = 0;
        }
        else if (type == trb_enable_slot)
        {
            for (id = 1; id <= 4 && slots[id].active; ++id)
            {
            }
            CHECK(id <= 4 && !memory_.dcbaa[id]);
            slots[id] = {};
            slots[id].active = true;
            ++allocated;
        }
        else
        {
            CHECK(id && id <= 4 && slots[id].active);
            CHECK(memory_.dcbaa[id] || (type == trb_disable_slot && !slots[id].port));
            auto& slot = slots[id];
            if (type == trb_address_device)
            {
                slot.port = little(words[9]) >> 16;
                CHECK(slot.port && slot.port <= 5 && kind[slot.port]);
                slot.control = endpoint(words + 16);
            }
            else if (type == trb_configure_endpoint)
            {
                slot.interrupt = endpoint(words + 32);
            }
            else
            {
                CHECK(type == trb_disable_slot);
                if (slot.interrupt.next)
                {
                    // One outstanding TD completes while Disable Slot is in flight.
                    auto* entry = slot.interrupt.take(trb_normal);
                    event(dma(entry), 1u << 24, (id << 24) | (3u << 16) | (trb_transfer_event << 10));
                    ++cancelled;
                }
                slot.active = false;
                ++disabled;
            }
        }
        const u32 control = (id << 24) | (trb_command_completion << 10);
        if (type == delay)
        {
            deferred = {dma(trb), result << 24, control};
            delay = 0;
        }
        else
        {
            event(dma(trb), result << 24, control);
        }
    }

    static void resume()
    {
        CHECK(deferred.parameter);
        event(deferred.parameter, deferred.status, deferred.control);
        deferred = {};
    }

    static void transfer(u32 id)
    {
        auto& slot = slots[id];
        const auto device = kind[slot.port];
        const auto setup = little(slot.control.take(trb_setup)->parameter);
        const auto length = setup >> 48;
        if (length)
        {
            auto* bytes = reinterpret_cast<u8*>(little(slot.control.take(trb_data)->parameter));
            u8 config[]{9, 2, 34, 0,    1, 1, 0,    128, 50, 9, 4, 0,    0,
                        1, 3, 1,  1,    0, 9, 0x21, 0,   1,  0, 1, 0x22, sizeof(pointer_descriptor),
                        0, 7, 5,  0x81, 3, 8, 0,    1};
            config[14] = device == other ? 8 : 3;
            config[15] = device != tablet;
            config[16] = device;
            if (bad_length)
            {
                config[27] = 8;
            }
            if (bad_packet)
            {
                config[31] = 0;
            }
            switch ((setup >> 24) & 255)
            {
                case 1:
                    CHECK(length == 18);
                    std::memset(bytes, 0, 18);
                    bytes[10] = device;
                    break;
                case 2:
                    CHECK(length == 9 || length == sizeof(config));
                    std::memcpy(bytes, config, length);
                    break;
                default:
                    CHECK(device == tablet && length == sizeof(pointer_descriptor));
                    std::memcpy(bytes, pointer_descriptor, length);
            }
        }
        auto* status = slot.control.take(trb_status);
        if (unplug_control)
        {
            unplug_control = false;
            change(slot.port, empty);
            return;
        }
        event(dma(status), 1u << 24, (id << 24) | (1u << 16) | (trb_transfer_event << 10));
    }

    static void report(u8 port, std::initializer_list<u8> bytes)
    {
        for (u32 id = 1; id <= 4; ++id)
        {
            auto& slot = slots[id];
            if (!slot.active || slot.port != port)
            {
                continue;
            }
            CHECK(slot.interrupt.next && bytes.size() <= 8);
            auto* entry = slot.interrupt.take(trb_normal);
            std::memcpy(reinterpret_cast<void*>(little(entry->parameter)), bytes.begin(), bytes.size());
            event(
                dma(entry),
                ((bytes.size() == 8 ? code_success : code_short_packet) << 24) | (8 - bytes.size()),
                (id << 24) | (3u << 16) | (trb_transfer_event << 10)
            );
            return;
        }
        CHECK(false);
    }
};

using Model = Controller;
Xhci<Model> controller;
display::InputRecord records[32]{};

usize poll(usize index = 0, usize limit = 32)
{
    return inputs[index]->poll({records, limit});
}

void expect(usize index, u16 type, u16 code, i32 value)
{
    const auto& record = records[index];
    CHECK(record.type == type && record.code == code && record.value == value);
}

void check_empty()
{
    CHECK(controller.device_count() == 0);
    CHECK(Model::allocated == Model::disabled);
    for (const auto address : memory_.dcbaa)
    {
        CHECK(!address);
    }
}

void reconnect()
{
    CHECK(!poll());
    Model::change(1, keyboard);
    CHECK(poll() == 0);
    CHECK(controller.device_count() == 1 && controller.device(0)->product == keyboard);
    const auto generation = controller.device(0)->generation;
    Model::report(1, {1, 0, 4, 5, 0, 0, 0, 0});
    CHECK(poll(0, 2) == 2);
    expect(0, 1, 29, 1);
    expect(1, 1, 30, 1);
    // Old HID queue, completed report and controller-owned transfers coexist.
    Model::report(1, {0, 0, 6, 0, 0, 0, 0, 0});
    CHECK(poll(1) == 0);
    Model::report(1, {0, 0, 7, 0, 0, 0, 0, 0});
    const auto before = Model::posted;
    Model::change(1, empty);
    Model::change(1, keyboard);
    Model::state[1] |= enabled;
    CHECK(poll() == 3);
    expect(0, 1, 29, 0);
    expect(1, 1, 30, 0);
    expect(2, 0, 0, 0);
    CHECK(Model::cancelled == 1 && Model::posted == before + 1);
    CHECK(controller.device(0)->generation != generation);
    CHECK(!poll());
    Model::report(1, {1, 0, 4, 0, 0, 0, 0, 0});
    CHECK(poll() == 3);
    expect(1, 1, 30, 1);
    Model::change(1, mouse);
    CHECK(poll(0, 1) == 1);
    expect(0, 1, 29, 0);
    CHECK(poll() == 2);
    expect(0, 1, 30, 0);
    Model::report(1, {1, 7, 0});
    CHECK(poll() == 0 && poll(1) == 3);
    expect(0, 1, OK_INPUT_BTN_LEFT, 1);
    expect(1, 2, 0, 7);
    Model::change(1, empty);
    Model::change(4, mouse);
    CHECK(poll(1) == 2);
    expect(0, 1, OK_INPUT_BTN_LEFT, 0);
    Model::report(4, {1, 0, 0});
    CHECK(poll(1) == 2);
    expect(0, 1, OK_INPUT_BTN_LEFT, 1);
    Model::change(4, mouse);
    CHECK(poll(1, 1) == 1);
    expect(0, 1, OK_INPUT_BTN_LEFT, 0);
    // The release has reached the seat but its SYN is still pending.
    Model::change(4, other);
    CHECK(poll(1) == 1 && controller.device_count() == 1);
    expect(0, 0, 0, 0);
    CHECK(controller.device(0)->interface_class == 8);
    Model::change(4, tablet);
    CHECK(!poll(2));
    for (int pass = 0; pass < 2; ++pass)
    {
        Model::report(4, {100, 0});
        CHECK(poll(2) == 3);
        expect(0, 3, 0, 32767);
        expect(1, 3, 1, 0);
        CHECK(inputs[2]->axis(0).value().maximum == 32767);
        Model::change(4, pass ? empty : tablet);
        CHECK(!poll(2));
    }
    check_empty();
}

void open_reader()
{
    for (usize i = 0; i < 3; ++i)
    {
        CHECK(seat.add_input(*inputs[i], usb::input_devices[i]).value() == i);
    }
    CHECK(seat.acquire(1, [](auto) { return false; }));
    Model::change(3, keyboard);
    CHECK(!seat.service(ticks));
    ok_input_event batch[8]{};
    Model::report(3, {5, 0, 4, 0, 0, 0, 0, 0});
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 4);
    Model::change(3, empty);
    CHECK(!seat.service(ticks) && seat.input_readable(1, 0));
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 4);
    CHECK(batch[0].code == 29 && !batch[0].value && batch[2].code == 56 && !batch[2].value);
    CHECK(seat.read_input(1, 0, ticks, batch).status().code() == StatusCode::would_block);
    Model::change(5, keyboard, false);
    ticks += 20'000'000;
    CHECK(!seat.service(ticks));
    Model::report(5, {0, 0, 42, 0, 0, 0, 0, 0});
    CHECK(!seat.service(ticks));
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 2);
    CHECK(batch[0].code == 14 && batch[0].value == 1);
    Model::change(5, empty);
    CHECK(seat.read_input(1, 0, ticks, batch).value() == 2);
    CHECK(seat.input_count() == 3 && seat.release(1));
    check_empty();
}

void failures()
{
    Model::unplug_control = true;
    Model::change(1, keyboard);
    const auto start = ticks;
    CHECK(!poll() && ticks - start < timeout_ns);
    check_empty();
    Model::change_during_reset = true;
    Model::change(1, keyboard);
    CHECK(!poll());
    check_empty();
    CHECK(!poll(1) && controller.device(0)->product == mouse);
    Model::change(1, empty);
    CHECK(!poll());
    for (auto type : {trb_address_device, trb_configure_endpoint})
    {
        Model::fail = type;
        Model::change(1, keyboard);
        CHECK(!poll());
        check_empty();
        ticks += timeout_ns;
        CHECK(!poll() && controller.device_count() == 1);
        Model::change(1, empty);
        CHECK(!poll());
        check_empty();
    }
    Model::bad_length = true;
    Model::change(1, keyboard);
    CHECK(!poll() && !controller.device(0)->endpoint);
    Model::bad_length = false;
    Model::bad_packet = true;
    Model::change(1, keyboard);
    CHECK(!poll());
    check_empty();
    Model::bad_packet = false;
    Model::delay = trb_enable_slot;
    Model::change(1, keyboard);
    CHECK(!poll() && !controller.device_count());
    Model::resume();
    ticks += timeout_ns;
    CHECK(!poll() && controller.device_count() == 1);
    Model::delay = trb_disable_slot;
    Model::change(1, mouse);
    CHECK(!poll() && !controller.device_count() && memory_.dcbaa[1]);
    CHECK(!poll() && memory_.dcbaa[1]);
    Model::resume();
    CHECK(!poll() && controller.device(0)->product == mouse);
    Model::fail = trb_disable_slot;
    Model::change(1, empty);
    CHECK(!poll() && memory_.dcbaa[1]);
    ticks += timeout_ns;
    CHECK(!poll());
    check_empty();
}

void reuse()
{
    Model::change(2, keyboard);
    Model::change(3, mouse);
    Model::change(4, keyboard);
    Model::change(5, other);
    CHECK(!poll() && controller.device_count() == 4);
    const auto mouse_id = controller.device(1)->generation;
    Model::change(1, tablet);
    CHECK(!poll() && controller.device(0)->port == 2);
    Model::change(2, empty);
    CHECK(!poll() && controller.device(0)->port == 1);
    CHECK(controller.device(1)->generation == mouse_id);
    Model::report(4, {0, 0, 4, 0, 0, 0, 0, 0});
    CHECK(poll() == 2);
    Model::change(1, empty);
    Model::change(4, empty);
    Model::change(5, empty);
    CHECK(poll() == 2 && !controller.device(0) && controller.device(1)->generation == mouse_id);
    for (usize i = 0; i < 1024; ++i)
    {
        Model::change(1, keyboard);
        CHECK(!poll() && controller.device_count() == 2);
        Model::report(1, {0, 0, 4, 0, 0, 0, 0, 0});
        CHECK(poll() == 2);
        expect(0, 1, 30, 1);
        Model::change(1, empty);
        CHECK(poll() == 2);
        expect(0, 1, 30, 0);
        CHECK(Model::allocated == Model::disabled + 1);
        Model::report(3, {0, 1, 0});
        CHECK(poll(1) == 2 && controller.device(1)->generation == mouse_id);
    }
    Model::change(3, empty);
    CHECK(!poll());
    check_empty();
}
} // namespace

namespace ok
{
Status arch::initialize_clock()
{
    return Status::success();
}

Result<u64> arch::monotonic_nanoseconds()
{
    ticks += 1'000'000;
    return ticks;
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass type,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    if (type == ModuleDeviceClass::generic)
    {
        CHECK(name == usb::hid_device && interface == usb::class_interface && !driver);
        driver = static_cast<usb::ClassDriver*>(object);
        return Status::success();
    }
    CHECK(type == ModuleDeviceClass::input && interface == display::input_interface);
    for (usize i = 0; i < 3; ++i)
    {
        if (name == usb::input_devices[i])
        {
            CHECK(!inputs[i]);
            inputs[i] = static_cast<display::InputDevice*>(object);
            return Status::success();
        }
    }
    return Status::not_found();
}
} // namespace ok

int main(int argc, char**)
{
    NativeModuleContext context{};
    CHECK(ok_native_module_descriptor.init(context));
    if (argc > 1)
    {
        Model::change(1, tablet);
        Model::change(2, mouse);
    }
    CHECK(controller.initialize(Model::base));
    CHECK(driver->bind(controller, argc > 1 ? 2 : 3));
    if (argc > 1)
    {
        CHECK(!inputs[0] && inputs[1] && inputs[2]);
        CHECK(inputs[2]->axis(0).value().maximum == 100);
        const auto posted = Model::posted;
        Model::change(2, keyboard);
        CHECK(!poll(1) && Model::posted == posted);
        Model::change(2, mouse);
        CHECK(!poll(1) && Model::posted == posted + 1);
        Model::change(1, empty);
        Model::change(2, empty);
        CHECK(!poll(1));
        check_empty();
    }
    else
    {
        CHECK(inputs[0] && inputs[1] && inputs[2]);
        reconnect();
        open_reader();
        failures();
        reuse();
    }
    std::printf("USB_HOTPLUG_PASS scope=hosted-model checks=%zu\n", checks);
}
