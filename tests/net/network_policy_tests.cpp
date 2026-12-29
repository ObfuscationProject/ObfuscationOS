#include "modules/boot/network_policy.hpp"

#include <cassert>

namespace
{
struct Old
{
    bool ipv6;
};

struct Current
{
    bool ipv6;
    std::optional<ok::u64> (*temporary_iid)(){};
};

struct Source
{
    bool ready{};

    bool fill(std::span<std::byte> bytes) const
    {
        assert(bytes.size() <= 256);
        for (auto& byte : bytes)
        {
            byte = std::byte{7};
        }
        return ready;
    }
};
} // namespace

int main()
{
    using namespace os::boot;
    Source source;
    assert(network_config(Old{}).ipv6);
    network_policy.parse("ipv6 off\ntemporary yes\n");
    assert(!network_config(Old{}).ipv6 && !network_config(Current{}).temporary_iid);
    network_policy.parse("ipv6 auto\ntemporary yes\n");
    network_policy.prepare<Current>(source);
    auto config = network_config(Current{});
    assert(config.ipv6 && config.temporary_iid && !config.temporary_iid());
    source.ready = true;
    network_policy.prepare<Old>(source);
    assert(!config.temporary_iid());
    network_policy.prepare<Current>(source);
    for (unsigned i = 0; i < 32; i++)
    {
        assert(config.temporary_iid() == 0x0707070707070707ULL);
    }
    assert(!config.temporary_iid());
    network_policy.parse("ipv6 on\ntemporary no\n");
    assert(!network_config(Current{}).temporary_iid);
}
