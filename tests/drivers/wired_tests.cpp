#include "wired_model.hpp"

namespace
{

template <Family family>
void exercise(u16 id)
{
    constexpr bool rtl = family == Family::rtl8168;
    constexpr bool advanced = family == Family::igb;
    using Owner = Module<family, Nic<family>>;
    m.init(id);
    assert(Owner::init(context));
    assert(m.published && m.charged && m.resets == 1 && !(m.config[1] & 4));
    assert(Owner::exit(context));
    assert(Owner::init(context));
    auto& driver = *m.device;
    assert(driver.mac() == station_mac && driver.start() && m.binding && m.timer);
    assert(!Owner::exit(context) && m.charged && m.published);
    assert(m.shutdown(ModuleShutdownPhase::capability) && m.shutdown(ModuleShutdownPhase::preflight));
    assert(!m.shutdown(ModuleShutdownPhase::stop));
    const auto reg = [](u32 address) { return m.mmio[address / 4]; };
    assert(reg(rtl ? 0xe4 : 0x2800) == static_cast<u32>(bus));
    assert(reg(rtl ? 0x24 : 0x3804) == 1);
    assert(reg(rtl ? 0x20 : 0x3800) == static_cast<u32>(bus) + offsetof(Pool, tx));
    if (rtl)
    {
        assert((reg(0x44) & 15) == 14 && (reg(0xec) & 255) == 12);
    }
    else
    {
        assert((reg(0x100) & 0x04008016) == 0x04008012 && reg(0x2818) == rx_count - 1);
        assert(reg(advanced ? 0x1680 : 0xc4) == 256);
        if (advanced)
        {
            assert(reg(0x280c) == 0x02000002 && (reg(0x3828) & 0x02000000));
        }
        if (identify(0x8086, id, 1)->integrated())
        {
            assert(reg(0x18) & (1u << 28));
        }
    }

    std::array<std::byte, max_frame + 1> bytes{};
    std::span packet{bytes.data(), usize{60}};
    assert(!driver.try_transmit(bytes) && !driver.try_transmit(packet.first(13)));
    assert(!driver.poll_transmit(0) && !driver.poll_transmit(9));
    auto posts = m.posts;
    m.fire(0);
    assert(m.posts == posts);
    m.fire(1);
    assert(m.posts == posts + 1);
    if (rtl)
    {
        assert(!(reg(0x3c) & 0xffff));
    }
    m.tick();
    assert(m.posts == posts + 2 && driver.poll_transmit(8));
    if (rtl)
    {
        assert(reg(0x3c) & 1);
    }
    for (unsigned round = 0; round < 6; ++round)
    {
        for (usize j = 0; j < 8; ++j)
        {
            const usize i = (round * 8 + j) % tx_count;
            packet[5] = std::byte(round * 8 + j);
            assert(driver.try_transmit(packet));
            auto& d = pool->tx[i];
            assert(d.points_to(rtl ? 2 : 0, bus + offsetof(Pool, output) + i * 2048));
            assert((d.get(rtl ? 0 : 2) & 0xffff) == 60 && pool->output[i][5] == packet[5]);
            if (rtl)
            {
                assert(d.get(0) == (0xb000003cu | (i == 15 ? 0x40000000 : 0)));
            }
            else
            {
                assert(d.get(2) == (advanced ? 0x2b30003cu : 0x0b00003cu));
            }
            if (advanced)
            {
                assert(d.get(3) == 60u << 14);
            }
        }
        assert(!driver.transmit_credit() && driver.try_transmit(packet).code() == StatusCode::would_block);
        assert(driver.poll_transmit(8).value() == 0);
        for (usize j = 8; j > 0; --j)
        {
            auto& d = pool->tx[(round * 8 + j - 1) % tx_count];
            if (rtl)
            {
                d.set(0, d.get(0) & ~(1u << 31));
            }
            else if (advanced)
            {
                // The advanced writeback replaces every field.
                d.address(0, 0x1234567800000000);
                d.set(2, 0x5eed);
                d.set(3, 1);
            }
            else
            {
                d.set(3, d.get(3) | 1);
            }
            if (j == 2)
            {
                assert(driver.poll_transmit(8).value() == 0);
            }
        }
        // Lose every completion interrupt.
        posts = m.posts;
        m.tick();
        assert(m.posts == posts + 1 && driver.poll_transmit(3).value() == 3);
        assert(driver.poll_transmit(8).value() == 5 && driver.transmit_credit() == 8);
    }
    assert(m.doorbells == 48);
    auto deliver = [&](usize i, u32 length, bool error = false, bool last = true)
    {
        auto& d = pool->rx[i];
        assert(d.points_to(rtl ? 2 : 0, bus + offsetof(Pool, input) + i * 2048));
        pool->input[i][5] = std::byte(i);
        if (rtl)
        {
            assert(d.get(0) & 0x80000000);
            d.set(
                0,
                (d.get(0) & 0x40000000) | 0x20000000 | (last ? 0x10000000 : 0) | (error ? 0x200000 : 0) | (length + 4)
            );
        }
        else
        {
            if (advanced)
            {
                d.address(0, 0);
            }
            d.set(advanced ? 3 : 2, length);
            d.set(advanced ? 2 : 3, (last ? 3 : 1) | (error ? (advanced ? 1u << 24 : 256) : 0));
        }
    };
    for (usize j = 0; j < rx_count * 2; ++j)
    {
        auto i = j % rx_count;
        deliver(i, 60);
        assert(driver.receive(packet.first(59)).status().code() == StatusCode::overflow);
        assert(driver.receive(packet).value() == 60 && packet[5] == std::byte(i));
        assert(driver.receive(packet).status().code() == StatusCode::not_found);
        if (!rtl)
        {
            assert(reg(0x2818) == i);
        }
    }
    deliver(0, 10);
    deliver(1, 3000);
    deliver(2, 60, true);
    deliver(3, 60, false, false);
    deliver(4, 60);
    deliver(5, 60);
    assert(driver.receive(packet).value() == 60 && packet[5] == std::byte{5});
    assert(Owner::nic.statistics().rx_errors >= 5);
    m.link(false);
    m.fire(rtl ? 32 : 4);
    assert(driver.carrier() && driver.poll_transmit(8) && !driver.transmit_credit() && !driver.carrier());
    assert(driver.try_transmit(packet).code() == StatusCode::would_block);
    m.link(true);
    assert(driver.poll_transmit(8) && driver.transmit_credit() == 8 && m.link_changes == 3 && driver.carrier());
    auto resets = m.resets;
    assert(driver.try_transmit(packet) && driver.poll_transmit(8));
    m.now += 5'000'000'001;
    assert(driver.poll_transmit(8).value() == 0 && m.resets == resets + 1 && driver.transmit_credit() == 8);
    assert(driver.try_transmit(packet));
    if (!advanced)
    {
        auto& tx = pool->tx[0];
        tx.set(rtl ? 2 : 0, 0);
        tx.set(rtl ? 0 : 3, rtl ? 0 : 1);
        assert(!driver.shutdown_preflight());
        assert(driver.poll_transmit(1) && m.resets == resets + 2);
        assert(driver.try_transmit(packet));
    }
    usize pending = 0;
    assert(driver.shutdown_transmit_idle(pending) && pending == 1);
    assert(driver.stop() && !driver.active() && !driver.transmit_credit() && !(m.config[1] & 4));
    assert(!driver.try_transmit(packet) && !driver.receive(packet) && !m.timer && !m.binding);
    assert(m.shutdown(ModuleShutdownPhase::stop) && !m.charged);
    assert(Owner::exit(context));
}

void faults()
{
    using Owner = Module<Family::igb, Nic<Family::igb>>;
    m.init(0x10c9);
    m.bad_bus = true;
    assert(!Owner::init(context) && !m.charged && !m.resets);
    m.bad_bus = false;
    m.dma_failure = true;
    assert(!Owner::init(context) && !m.charged);
    m.dma_failure = false;
    m.refuse_publish = true;
    assert(!Owner::init(context) && !m.charged && !m.published);
    m.refuse_publish = false;
    m.stuck_queue = true;
    assert(Owner::init(context) && !m.device->start() && !m.binding && !(m.config[1] & 4));
    assert(Owner::exit(context));
    m.stuck_queue = false;
    m.irq_failure = true;
    assert(Owner::init(context) && m.device->start() && !m.binding);
    m.irq_failure = false;
    assert(m.device->poll_transmit(8) && m.binding);
    m.unbind_failure = true;
    assert(!m.device->stop() && m.charged && m.binding && !(m.config[1] & 4));
    m.unbind_failure = false;
    m.stuck_reset = true;
    assert(!Owner::exit(context) && m.charged && !m.binding && !m.timer);
    assert(!m.device->start() && !m.device->shutdown_preflight());
    m.stuck_reset = false;
    m.restore_failure = true;
    assert(!Owner::exit(context) && m.charged && !(m.config[1] & 7));
    m.restore_failure = false;
    assert(Owner::exit(context));
    m.init(0x8168);
    m.mmio[0x40 / 4] |= 1u << 23;
    using Real = Module<Family::rtl8168, Nic<Family::rtl8168>>;
    assert(!Real::init(context) && !m.resets && !m.charged);
    m.init(0x100e);
    m.mmio[0x5404 / 4] = 0;
    Nic<Family::e1000> eeprom;
    assert(eeprom.probe(context) && eeprom.mac() == station_mac && eeprom.release());
    m.freeze = true;
    Io io;
    assert(!wait_for(io, [] { return false; }));
}

void messages()
{
    for (unsigned scenario = 0; scenario < 4; ++scenario)
    {
        m.init(0x10d3);
        m.config[1] = 1u << 20;
        m.config[13] = 0x40;
        m.config[16] = 0x00015011; // two vectors, then MSI
        m.config[17] = scenario == 0 ? 3 : 0x4003;
        m.config[20] = scenario == 1 ? 0x00800005 : 5;
        m.reject_message = scenario == 3;
        Nic<Family::e1000e> nic;
        assert(nic.probe(context) && nic.start() && m.binding);
        if (!scenario)
        {
            assert(m.config[16] >> 30 == 2 && m.table[0] == 0xfee00000 && m.table[1] == 1 && m.table[2] == 0x51);
            assert(!m.table[3] && m.table[7] == 1 && m.mmio[0xe4 / 4] == 0x80808);
        }
        else if (scenario != 3)
        {
            assert((m.config[20] & (1u << 16)) && m.config[21] == 0xfee00000);
            assert(scenario == 1 ? (m.config[22] == 1 && m.config[23] == 0x51) : m.config[22] == 0x51);
        }
        else
        {
            assert(m.binding->line() == 7);
        }
        assert(nic.stop() && nic.release() && !m.binding);
        assert(!(m.config[16] >> 31) && !(m.config[20] & (1u << 16)));
    }
    m.init(0x10d3);
    m.config[1] = 1u << 20;
    m.config[13] = 0x40;
    m.config[16] = 0x4011;
    Nic<Family::e1000e> nic;
    assert(!nic.probe(context) && !m.charged);
}

void admission()
{
    using Queue = Rings<Family::igb>;
    DmaCoherentBuffer span{allocation, (u64{1} << 32) - sizeof(Pool), {}, sizeof(Pool)};
    assert(Queue::fits(span, 0xffffffff));
    span.bus += 256;
    assert(!Queue::fits(span, 0xffffffff) && Queue::fits(span, ~u64{}));
    --span.size;
    assert(!Queue::fits(span, ~u64{}));
    Descriptor desc{};
    desc.address(0, 0x8877665544332211);
    const u8 expected[]{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    assert(!std::memcmp(&desc, expected, 8));
    for (const auto& card : cards)
    {
        assert(identify(card.vendor, card.device, 1) == &card);
    }
    assert(!identify(0x10ec, 0x8139, 1) && !identify(0x10ec, 0x8168, 2));
    assert(!identify(0x8086, 0x1531, 1) && !identify(0x8086, 0x10ca, 1));
    m.init(0x100e);
    pci::Function function;
    assert(!select(function, "igb") && !select(function, "none"));
    assert(select(function, "all")->chip == Chip::em && select(function, "e1000")->chip == Chip::em);
    m.config[1] = 0x406;
    assert(!discover(function, [](Family) { return true; }));
}
} // namespace

// An 82576 whose PHY stays idle after the MAC reset needs a new negotiation.
void negotiation()
{
    using Owner = Module<Family::igb, Nic<Family::igb>>;
    enum class Case
    {
        idle,
        up,
        firmware,
        fiber,
        other
    };
    for (auto which : {Case::idle, Case::up, Case::firmware, Case::fiber, Case::other})
    {
        m.init(which == Case::other ? 0x1533 : 0x10c9);
        m.idle_phy = which != Case::up;
        if (which == Case::firmware)
        {
            m.mmio[0x5b5c / 4] = 0x20000;
        }
        if (which == Case::fiber)
        {
            m.mmio[0x18 / 4] = 3u << 22;
        }
        assert(Owner::init(context) && m.device->start());
        assert(m.negotiations == (which == Case::idle ? 1 : 0));
        // Nothing keeps the ownership bits.
        assert((m.mmio[0x5b5c / 4] & 0x6) == 0 && !(m.mmio[0x5b50 / 4] & 3));
        const bool linked = which == Case::idle || which == Case::up;
        assert(m.device->poll_transmit(8) && (m.device->transmit_credit() == 8) == linked);
        // A link that comes up later still arrives.
        m.link(true);
        assert(m.device->poll_transmit(8) && m.device->transmit_credit() == 8);
        assert(m.device->stop() && Owner::exit(context));
    }
}

int main()
{
    admission();
    negotiation();
    exercise<Family::e1000>(0x100e);
    exercise<Family::e1000e>(0x10d3);
    exercise<Family::e1000e>(0x153a);
    exercise<Family::e1000e>(0x1559);
    exercise<Family::e1000e>(0x156f);
    exercise<Family::igb>(0x10c9);
    exercise<Family::igb>(0x1533);
    exercise<Family::igb>(0x1539);
    exercise<Family::rtl8168>(0x8168);
    messages();
    faults();
}
