#pragma once

#include <ok/driver/entropy.hpp>

namespace os::drivers
{

// Static-lifetime modern Virtio RNG source. The original
// probe result is retained; failed static queue owners are never reconstructed.
ok::Result<ok::driver::EntropySource*> probe_virtio_rng();

// Module init only, before any consumer can submit requests.
ok::Status abort_virtio_rng_probe();

// Only the drained check requires an idle queue. Stop retains DMA storage.
ok::Status capability_virtio_rng_shutdown(const ok::driver::EntropySource* source);
ok::Status preflight_virtio_rng_shutdown(const ok::driver::EntropySource* source);
ok::Status stop_virtio_rng_shutdown(const ok::driver::EntropySource* source);

} // namespace os::drivers
