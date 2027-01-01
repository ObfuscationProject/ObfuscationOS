# Application SDK walkthrough

## Starting point

I used the supplied x86_64 release export in a separate scratch directory
with no source includes or repository tools on the application command
line. The SDK already had `oksdk new` for C and C++ windows. Both original
tutorial projects passed lint, packaging, local signing and verification.
The seven original xmake targets built. The host already had cc, Python,
xmake, e2fsprogs and QEMU. No download was needed.

## Obstacles and fixes

| Where I got stuck | What changed |
| --- | --- |
| Setup sent me to a checkout README for the toolchain. The variables were described before the first command but assigned much later. The archive and manifest need different pins. | The tutorial starts with explicit environment values, the expected tool directory layout and the two checksums' roles. The guide identifies GNU env, the C++ frontend, host tools and optional guest tools. |
| The compiler version alone did not select a working compiler. The debug musl input and release SDK used different tool hashes. The C++ template also needs cc1plus on GCC even on a base export. | Tool mismatch errors include the path. `doctor --cxx` checks for the minimal frontend. The compiler pins still apply. |
| A missing project, a broken JSON file, a missing source, a bad launcher or a second attempt to index a snapshot could report a bare field, filename or subprocess command. | Project commands identify the file, field or missing step and explain how to retry. The guest parser still checks the launcher and icon. |
| Two similarly named AppKit headers shared a guard. The first include hid the other's declarations. The greeting helper and many low-level calls had no entry in the AppKit manual. | Separate guards allow the files example to use both. The exported reference covers both headers and the other GUI headers, including inline calls and callback types. |
| Sound symbols were linked into the desktop archive without a public header. Queue calls required the hosted C++ tree. The queue comments pointed to a kernel checkout. | Both base and hosted exports supply the sound client with C linkage, the queue wrapper, its records and the subset of error constants it uses. The SDK reference and runnable projects explain their lifetimes. |
| Signing stopped at a host directory. The manual installation assumed a transfer method, a differently encoded public key and an existing guest. Running rebuilt a different snapshot. | Passing `--pub` verifies the signed output and producer record and stages the packages, index, signature and converted public key on a private disk copy. |
| The ordinary desktop image starts getty. It cannot supply the maintenance prompt. The probe and a disk with pkg required distribution build outputs. | The native CI job builds and tests a separate maintenance tar including the loader, disk and probe. The runner diagnoses a login disk or missing pkg. The probe remains outside the application SDK. |
| A console greeting could pass without drawing. A headless interactive window would wait for input. | Both greeting templates accept `--window-test`. They exit after the presentation callback and print a line the guest check can recognize. |

## Checks and limits

The debug export used a validated x86_64 Kernel SDK with module ABI 110.
The supplied desktop and original font inputs failed source checks. I used
the matching admitted fonts from the release inputs and rebuilt the native
desktop, compositor and package manager with the debug musl compiler.
The maintenance root used the supplied native programs and matching
distribution loader. The [tutorial](../SDK_TUTORIAL.md) and
[application guide](../APP_SDK.md) describe the consumer steps.

The eleven C examples built, passed ELF checks and produced inspectable
packages. The five sample project templates packaged separately. The
read-only tutorial test covers both greeting languages, signing and
verification. Reference tests edit each installed header and check that
a stale manual is rejected. They also check package limits. The host
matrix tests check command construction for all ten profiles.

In separate x86_64 QEMU boots the guest installed the signed C and minimal
C++20 greetings. For each, the compositor reported a 360 by 96 window
and the program reported a presented frame before exiting successfully.
This checks the disposable window session. It does not qualify
other architectures, interactive input, audio playback, or the full
logged-in desktop.
