# 0012. Export a static application SDK for each target

2026-12-29. Initial decision. Extends [0001](0001-musl-primary-userland.md),
[0005](0005-package-format.md) and [0011](0011-native-window-protocol.md).
Supersedes no prior decision.

## Decision

Applications and ports can live in their own repositories. The distribution
publishes a directory for each architecture and build mode. A consumer pins
its manifest by SHA-256 and supplies the matching cross compiler. The
producer alone needs the Kernel SDK, the static musl build and the native
desktop build. Their identities must agree before any export is published.

One **application interface** number starts at 1. Raise it before a change
requires an existing consumer of the documented public contract to edit its
source, change its build or package, or rebuild to keep running on a matching
system. Additions and compatible fixes change the artifact digest. They
keep the number. The manifest schema, OKPKG format and kernel module ABI
keep their own meanings. A change to one of those numbers alone gives no
application compatibility guarantee.

## Why

An application should be buildable without a kernel or distribution checkout.
The desktop already selects the native toolkit, text libraries, fonts and
window interface together. Reusing that selection avoids maintaining a
second desktop recipe. Static linking also keeps the deployment contract
small while the dynamic loader and hosted C++ support are still developing.

## Consequences

- Ship the driver settings and support archives. Hosts supply the matching
  tools. Recheck their identities when binding a local profile.
- Export ordinary window clients only. Session policy, privileged roles,
  kernel modules and compatibility backends stay inside the system.
- Carry the same package parser and signing tools used by the distribution.
  Publish packages only before indexing and reject filename collisions
  between distinct package identities. Keep private producer paths and keys
  out of packages and SDKs. Check runtime identities before stripping the
  exporter's copies and pin the bytes that ship.
- Rebuild statically linked applications to take library fixes. Pin an exact
  SDK for provisional surfaces, including C++ and low-level window records.
  The [application guide](../APP_SDK.md) defines the boundary and the checks.
