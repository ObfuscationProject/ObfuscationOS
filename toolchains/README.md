# Toolchains

[The project](../xmake.lua) requests the prebuilt `systoolchain` 0.1.1
package from ObfuscationRepo. Xmake keeps it in the package cache.
`--systoolchain_dir=PATH` selects an existing installation with the
cross tools under `PATH/bin`. `xmake toolchain-dir` reports the selected
location.

[arch.lua](../xmake/arch.lua) defines i386, x86_64, aarch64, arm32, rv64,
rv32, loongarch64, mips, mips64 and ppc. See the
[triples and SDK checks](../docs/ARCHITECTURE.md#how-the-two-userlands-and-the-boot-image-are-built)
and [build instructions](../CONTRIBUTING.md). The compiler target and GCC
version must match the Kernel SDK for that architecture and mode.
