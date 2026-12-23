# Hosted C++ headers missing from the freestanding libstdc++

The `*-elf` GCCs ship libstdc++ configured with `_GLIBCXX_HOSTED 0`: `<new>`,
`<type_traits>`, `<utility>`, `<algorithm>`, `<atomic>` and the other
freestanding headers exist, but `<cassert>`, `<cmath>`, `<cstdio>` and
`<cstring>` do not, and `<cstdlib>` declares only the freestanding subset.
HarfBuzz includes these headers and uses only the C functions behind them plus
`std::isnan`/`std::isfinite`. `tools/build_desktop.py` puts this directory
first on the C++ include path of target builds; each header includes musl's C
header and declares the few `std::` names HarfBuzz uses. Host builds use the
host's libstdc++ and never see this directory. HarfBuzz is compiled without
exceptions, RTTI or thread-safe statics and links without libstdc++.

`<cstdint>` exists in the freestanding library, but takes the compiler's
`<stdint.h>`, whose fast types are not musl's; the one here takes musl's. The
window compositor (`tools/build_window_compositor.py`) uses the same directory.
