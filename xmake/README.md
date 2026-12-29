# Build definition layout

Files included from the repository `xmake.lua`, in order:

| File | Content |
| --- | --- |
| `arch.lua` | Ten userland architecture specs, SDK path resolution, shared toolchain/flag helpers |
| `targets.lua` | Product targets: `okcrt`, `apps`, `sysroot`, `kernel-sdk-check`, rootfs images, `distro_image`, drivers, compat, tests |
| `tasks.lua` | `arch-matrix`, `distro-test`, `qemu-distro`, `tty-sessions-test`, `musl-shell-test`, `getty-login-test`, `qemu-desktop` |
| `contracts.lua` | Ledger, musl and qualification tasks that do not claim guest execution |
| `ports.lua` | `port-build`: one pinned third-party port (`ports/`) for one profile |
| `zero_truncate_fixture.lua`, `musl_udp*_fixture.lua`, `native_tcp_fixture.lua` | Fixture targets/tasks for specific qualification campaigns |
| `net_socketcall_fixture.lua`, `net_services.lua` | Network fixtures and the musl network programs |
| `compositor.lua`, `window_compositor.lua` | Wayland and native window compositor builds |
| `desktop.lua` | Desktop fonts and applications |
| `app_sdk.lua` | `app-sdk` exports a native application SDK for one architecture and mode |
| `shared_musl.lua` | Shared musl sysroot and program tasks |
| `packages.lua` | `packages-build`, `--packages_build` options, `recovery_image` and `rootfs-blank` (docs/PACKAGES.md) |
| `module_files_fixture.lua` | Module file fixture |

Standalone fixture projects, **not** included from `xmake.lua`. Tools copy or pin
them as the `xmake.lua` of a private build directory, which is why they define
their own `okcrt`/`kernel-sdk-check` targets:

| File | Owner |
| --- | --- |
| `linux_stat_runner.lua` | `tools/build_linux_stat_runner.py`, `tools/test_linux_stat_user.py` |
| `shared_files_fixture.lua` | `tools/write_seal_recipe_inputs.py` |

`app.lua` is the consumer rule shipped in the [application SDK](../docs/APP_SDK.md).
External application projects include it directly.

Keep new included files in the first table and new standalone projects in the
second; a file must not appear in both roles.
