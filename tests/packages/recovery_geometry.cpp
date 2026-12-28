#include "modules/boot/recovery_geometry.hpp"

#include <cstdint>

using namespace os::boot::raw;

static_assert(!fits<std::uint32_t>(0));
static_assert(fits<std::uint32_t>(524288)); // 256 MiB
static_assert(fits<std::uint32_t>(4194303));
static_assert(!fits<std::uint32_t>(4194304)); // 2 GiB
static_assert(!fits<std::uint32_t>(6291456)); // 3 GiB
static_assert(!fits<std::uint32_t>(8388608)); // 4 GiB
static_assert(!fits<std::uint32_t>(10485760));
static_assert(fits<std::uint64_t>(10485760));
static_assert(fits<std::uint64_t>(INT64_MAX / 512));
static_assert(!fits<std::uint64_t>(INT64_MAX / 512 + 1));

static_assert(end_sector(511u, 2u) == 2);
static_assert(end_sector(UINT32_MAX - 511u, 512u) == 8388608);
static_assert(end_sector(UINT32_MAX, 2u) == 8388609);
static_assert(end_sector(UINT64_MAX - 1023, 512) == UINT64_MAX / 512);
