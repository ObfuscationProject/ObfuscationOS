# Application interface 1

An application can rebuild on a compatible export for the same architecture
and mode. An installed static application can keep running on a compatible
system. A change requiring source edits, a different build or package, or
a rebuild to keep running requires a new interface number. Compatible
additions change the manifest pin. The kernel module ABI is independent.

Every export carries a hashed `interface.json`. Its lists are relative to
the export. Public includes are relative to `sysroot/usr/include`.
Run `oksdk reference` to check the generated reference against those headers
and print its location. The GUI library is GPL-3.0 (GPL-3.0-only).
The kernel interface headers in `include/ok/uapi` are being moved to MPL-2.0.

* **Headers and symbols.** Use musl's public C declarations, the documented
  window client headers gui/gui.h, gui/theme.h, gui/find.h and
  gui/appkit.h, gui/appkit.hpp, appkit/appkit.h, image/image.h and
  image/png_encode.h. Sound clients include audio/audio.h and link libokgui.
  The header-only eq/eq.h supplies the event queue. Its fixed-width records
  are in ok/uapi/event_queue.h. The exported ok/uapi/syscall.h contains
  only error constants for eq_errno. The symbols map lists the
  corresponding definitions in libc, libokgui and libimage. The exporter
  intersects global archive definitions with identifiers in the headers.
  Inline functions and macros live in the headers. Do not import internal
  names, implementation headers, the underlying font libraries, service
  or kernel interfaces. Direct input and window records are provisional
  at the recorded window version. Keep public structs in memory only.
  C++ runtime support, fonts' glyph coverage, colours, metrics and syscall
  availability require testing at the exact pin.
* **Files.** The files list gives required relative paths, including the
  startup objects, archives, cross tools, rule, fonts and licences.
  Exports with C++ support also list the required versioned headers,
  startup objects and runtime archives for that toolchain.
  Archives can change internally. The object format remains stripped static
  Linux ET_EXEC for the recorded ABI. Never mix exports within a link.
* **Launchers.** A UTF-8 share/applications/ID.desktop has unique ID, EXEC,
  NAME_EN, NAME_ZH and ORDER lines. APP_ID and ICON are optional. EXEC
  starts with /usr/pkg/bin/ and an exported command. An icon is built in
  or a readable PNG in share/icons, at most 64 by 64 pixels and 32 KiB.
  The declaration fits 4096 bytes. The SDK templates specify an icon.
* **Packages.** The package record names the current format, filename
  suffix, bounds and field order. A length-prefixed ASCII store manifest
  precedes the ordered payload. The signed index binds architecture,
  serial and package rows. Its detached signature covers exact bytes.
  The producer record binds SHA-256 and private build roots. Licence files
  are regular files under share/licenses. Publication uses the matching
  guest parser. Keep the project and producer records outside the repo.

## Check a built package against a release

SDK builders add `app_sdk` to the private producer record, next to the
package SHA-256. It records the exact SDK manifest SHA-256 and the
compatibility fields in `interface.json` under `package.app_sdk`.
Accept a different SDK pin only if `target_release`, application `interface`,
`arch`, `mode`, `package_format` and the provisional `window_version` match
the destination SDK exactly. The first policy supports one release at a
time. There is no numeric ordering of prerelease labels or inference from
the kernel module ABI. A record predating these fields has no verifiable
target. The SDK refuses it with a rebuild instruction.

Use `oksdk check-package FILE --record RECORD` before publication.
Treat the record as trusted producer input. It cannot authenticate itself
or prove the history of a bare ELF file. The low-level `tools/oap.py`
format tool and the guest have no destination SDK. Release operators must
still separate incompatible signing tracks. Keep testing older applications
on the target image, especially ones using experimental C++ or direct UAPI.

## Compare two exports

Run `oksdk compare OLD NEW` on two authenticated export directories.
It checks file inventories and compares profiles, the recorded public
symbols, required paths, header declarations and record rules. A profile
includes the presence, target and flags of a separate compiler frontend
such as PowerPC Clang. A compiler digest change alone is compatible.
Aggregate declarations include their trailing names and typedef aliases.
The command returns nonzero for incompatible changes or an unreadable
export. Added declarations,
symbols and optional launcher fields are compatible. The check is conservative
about changed declarations and limits. It does not preprocess every macro
branch, prove calling conventions or detect semantic changes. Review those
and test existing binaries in a guest before declaring compatibility.
