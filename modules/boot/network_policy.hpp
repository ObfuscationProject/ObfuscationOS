#pragma once
#include <ok/core/types.hpp>

#include <array>
#include <optional>
#include <span>
#include <string_view>

namespace os::boot
{
// The network service gate cannot sleep for entropy or read the root disk.
struct NetworkPolicy
{
    bool enabled{true}, temporary{};
    std::array<ok::u64, 32> identifiers{};
    ok::usize left{};

    void parse(std::string_view text)
    {
        enabled = !text.starts_with("ipv6 off\n");
        temporary = enabled && text.find("\ntemporary yes\n") != std::string_view::npos;
    }

    template <class Config, class Source>
    void prepare(Source& source)
    {
        if constexpr (requires(Config c) { c.temporary_iid; })
        {
            if (source.fill(std::as_writable_bytes(std::span{identifiers})))
            {
                left = identifiers.size();
            }
        }
    }

    std::optional<ok::u64> take()
    {
        if (!left)
        {
            return {};
        }
        return identifiers[--left];
    }
};

inline constinit NetworkPolicy network_policy;

template <class Config>
Config network_config(Config config)
{
    config.ipv6 = network_policy.enabled;
    if constexpr (requires { config.temporary_iid; })
    {
        if (network_policy.temporary)
        {
            config.temporary_iid = [] { return network_policy.take(); };
        }
    }
    return config;
}
} // namespace os::boot
