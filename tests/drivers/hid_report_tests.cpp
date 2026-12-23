// Host tests of the HID report descriptor parser (drivers/usb/hid_report.hpp):
// scope=model, no device. The first descriptor is QEMU's usb-tablet.
#include "drivers/usb/hid_report.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace os::drivers::usb::hid;

namespace
{
unsigned checks = 0;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                       \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

const std::vector<u8> tablet{0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29,
                             0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05,
                             0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x35, 0x00,
                             0x46, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0x05, 0x01, 0x09, 0x38, 0x15, 0x81,
                             0x25, 0x7f, 0x35, 0x00, 0x45, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};

void qemu_tablet()
{
    PointerReport report{};
    CHECK(parse_pointer(tablet, report));
    CHECK(report.id == 0 && report.x.bit == 8 && report.x.bits == 16 && report.y.bit == 24 && report.wheel.bit == 40);
    CHECK(report.x.minimum == 0 && report.x.maximum == 32767 && report.y.maximum == 32767);
    CHECK(report.buttons[0].bit == 0 && report.buttons[2].bit == 2 && report.buttons[3].bits == 0);
    const u8 bytes[6]{0x05, 0x34, 0x12, 0xff, 0x7f, 0xff};
    i32 value = 0;
    CHECK(read_field(bytes, report.x, value) && value == 0x1234);
    CHECK(read_field(bytes, report.y, value) && value == 0x7fff);
    CHECK(read_field(bytes, report.wheel, value) && value == -1);
    CHECK(read_field(bytes, report.buttons[0], value) && value == 1);
    CHECK(read_field(bytes, report.buttons[1], value) && value == 0);
    CHECK(read_field(bytes, report.buttons[2], value) && value == 1);
    CHECK(!read_field(bytes, report.buttons[3], value));
    // Outside the logical range: no position. Too short: no field.
    const u8 outside[6]{0, 0x00, 0x80, 0, 0, 0};
    CHECK(!read_field(outside, report.x, value) && read_field(outside, report.y, value) && value == 0);
    CHECK(!read_field(std::span<const u8>{bytes, 4}, report.y, value));
}

void identified_reports()
{
    // A keyboard report (ID 1), a relative mouse (ID 2) and a 12-bit absolute
    // pointer with a signed Y (ID 3); push and pop around the axes.
    const std::vector<u8> descriptor{
        0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25,
        0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0xc0, // keyboard modifiers
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75,
        0x08, 0x95, 0x02, 0x81, 0x06, 0xc0, // relative X, Y
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x03, 0xa4, 0x15, 0x00, 0x26, 0xff, 0x0f, 0x75, 0x0c, 0x95,
        0x01, 0x09, 0x30, 0x81, 0x02, 0x16, 0x00, 0xf8, 0x26, 0xff, 0x07, 0x09, 0x31, 0x81, 0x02, 0xb4, 0x05,
        0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05, 0x81, 0x02, 0xc0
    };
    PointerReport report{};
    CHECK(parse_pointer(descriptor, report) && report.id == 3);
    CHECK(report.x.bit == 0 && report.x.bits == 12 && report.x.maximum == 4095);
    CHECK(report.y.bit == 12 && report.y.minimum == -2048 && report.y.maximum == 2047 && report.wheel.bits == 0);
    CHECK(report.buttons[0].bit == 24 && report.buttons[4].bit == 28);
    const u8 bytes[4]{0xbc, 0x0a, 0x80, 0x10}; // X 0xabc, Y 0x800, button 5
    i32 value = 0;
    CHECK(read_field(bytes, report.x, value) && value == 0xabc);
    CHECK(read_field(bytes, report.y, value) && value == -2048);
    CHECK(read_field(bytes, report.buttons[4], value) && value == 1);
}

void unsigned_maximum()
{
    // An 8-bit maximum of 0xff over a zero minimum means 255.
    const std::vector<u8>
        descriptor{0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x25, 0xff, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02};
    PointerReport report{};
    CHECK(parse_pointer(descriptor, report) && report.x.maximum == 255 && report.y.maximum == 255);
}

void refused()
{
    PointerReport report{};
    CHECK(!parse_pointer({}, report));
    // A relative mouse is no absolute pointer.
    const std::vector<u8>
        mouse{0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06};
    CHECK(!parse_pointer(mouse, report));
    auto broken = [&](std::vector<u8> bytes) { return !parse_pointer(bytes, report); };
    CHECK(broken({0x26, 0xff}));                                           // Truncated data.
    CHECK(broken({0xb4}));                                                 // Pop without a push.
    CHECK(broken({0xa4, 0xa4, 0xa4, 0xa4, 0xa4}));                         // Stack overflow.
    CHECK(broken({0x85, 0x00}));                                           // Report ID 0.
    CHECK(broken({0x29, 0x03}));                                           // Usage maximum without a minimum.
    CHECK(broken({0xfe, 0x10, 0x00, 0x00}));                               // Long item past the end.
    CHECK(broken({0x75, 0x40, 0x95, 0x01, 0x81, 0x02}));                   // 64-bit field.
    CHECK(broken({0x75, 0x20, 0x97, 0xff, 0xff, 0xff, 0xff, 0x81, 0x02})); // Overflowing count.
    CHECK(broken({0x75, 0x20, 0x95, 0x10, 0x81, 0x02, 0x81, 0x02}));       // More than 64 bytes.
    // An empty range would divide by zero later.
    CHECK(broken({0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x25, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02}));
}

// Every truncation and single-byte corruption of the tablet's descriptor must
// be handled without touching memory outside it (run under ASan and UBSan).
void corrupted()
{
    const u8 bytes[8]{1, 2, 3, 4, 5, 6, 7, 8};
    auto exercise = [&](const std::vector<u8>& descriptor)
    {
        PointerReport report{};
        i32 value = 0;
        if (!parse_pointer(descriptor, report))
        {
            return;
        }
        static_cast<void>(read_field(bytes, report.x, value));
        static_cast<void>(read_field(bytes, report.y, value));
        static_cast<void>(read_field(bytes, report.wheel, value));
        for (const auto& button : report.buttons)
        {
            static_cast<void>(read_field(bytes, button, value));
        }
    };
    for (usize length = 0; length <= tablet.size(); ++length)
    {
        exercise({tablet.begin(), tablet.begin() + static_cast<std::ptrdiff_t>(length)});
    }
    for (usize at = 0; at < tablet.size(); ++at)
    {
        for (unsigned value = 0; value < 256; ++value)
        {
            auto copy = tablet;
            copy[at] = static_cast<u8>(value);
            exercise(copy);
        }
    }
    ++checks;
}
} // namespace

int main()
{
    qemu_tablet();
    identified_reports();
    unsigned_maximum();
    refused();
    corrupted();
    std::printf("hid report: %u checks passed\n", checks);
    return 0;
}
