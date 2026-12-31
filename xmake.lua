set_project("ObfuscationOS")
set_version("0.1.0")
set_languages("c11")

add_rules("mode.debug", "mode.release")

option("systoolchain_dir")
    set_showmenu(true)
    set_description("Use an existing SysToolchain installation instead of resolving the package")
option_end()

if not get_config("systoolchain_dir") then
    add_repositories("obfuscation-repo https://github.com/ObfuscationProject/ObfuscationRepo.git")
    add_requires("systoolchain 0.1.1", {
        system = false,
        configs = {build_from_source = false}
    })
end


option("kernel_sdk")
    set_showmenu(true)
    set_description("Exported kernel SDK directory; default ../ObfuscationKernel/build/sdk/<arch>/<mode>")
option_end()

option("journal_root")
    set_default("durable")
    set_showmenu(true)
    set_values("durable", "mounted-metadata")
    set_description("Journalled root writer: the kernel durable ext4 writer, or the retained mounted-metadata lane")
option_end()

option("e2fsprogs_build")
    set_showmenu(true)
    set_description("Pinned e2fsprogs 1.47.2 host build (tools/e2fsprogs.py build); images use its mke2fs/e2fsck")
option_end()

option("e2fsprogs_manifest_sha256")
    set_showmenu(true)
    set_description("SHA-256 of the e2fsprogs build manifest.json")
option_end()

option("linux_journal_image")
    set_showmenu(true)
    set_description("Explicit Linux x86_64 kernel image for ext4 journal activation")
option_end()

option("linux_journal_image_sha256")
    set_showmenu(true)
    set_description("SHA-256 pin for the Linux journal activation image")
option_end()

option("managed_init_build")
    set_showmenu(true)
    set_description("Explicit pinned static-musl production init build directory")
option_end()

option("managed_init_manifest_sha256")
    set_showmenu(true)
    set_description("Exact SHA-256 of the managed init build manifest")
option_end()

option("userland_build")
    set_showmenu(true)
    set_description("Explicit static musl userland port build (xmake port-build --name=busybox)")
option_end()

option("userland_manifest_sha256")
    set_showmenu(true)
    set_description("Exact SHA-256 of the userland port build manifest")
option_end()

option("vim_build")
    set_showmenu(true)
    set_description("Static system Vim build for the musl userland")
option_end()

option("vim_manifest_sha256")
    set_showmenu(true)
    set_description("Exact SHA-256 of the Vim build manifest")
option_end()

option("ports_set")
    set_showmenu(true)
    set_description("Explicit ObfuscationPorts release set directory")
option_end()

option("ports_set_manifest_sha256")
    set_showmenu(true)
    set_description("Reviewed SHA-256 of the release set manifest")
option_end()

for _, name in ipairs({"busybox", "vim", "wayland"}) do
    option(name .. "_stage")
        set_showmenu(true)
        set_description("Explicit ObfuscationPorts " .. name .. " stage directory")
    option_end()
    option(name .. "_stage_manifest_sha256")
        set_showmenu(true)
        set_description("Reviewed SHA-256 of the " .. name .. " stage manifest")
    option_end()
end

option("stage_app_sdk")
    set_showmenu(true)
    set_description("Application SDK used for the image stages")
option_end()

option("stage_app_sdk_manifest_sha256")
    set_showmenu(true)
    set_description("Reviewed SHA-256 of the application SDK manifest")
option_end()

option("stage_musl_build")
    set_showmenu(true)
    set_description("Static musl build matching the application SDK")
option_end()

option("native_udp_probe")
    set_default(false)
    set_showmenu(true)
    set_description("Run the native UDP user socket probe from init")
option_end()

option("net_probe")
    set_default(false)
    set_showmenu(true)
    set_description("Configure the NIC as a routed interface and run the kernel link probe against QEMU user networking")
option_end()

option("wired_nics")
    set_default("none")
    set_values("none", "all", "e1000", "e1000e", "igb", "rtl8168")
    set_showmenu(true)
    set_description("PCI Ethernet modules to include alongside virtio-net")
option_end()

option("linux_network_driver")
    set_showmenu(true)
    set_description("A driver package (.okdrv) from the liblinux repository for the boot archive, for a kernel built with --liblinux=y")
option_end()

option("linux_graphics_driver")
    set_showmenu(true)
    set_description("A graphics driver package (.okdrv) from the liblinux repository for the boot archive, for a kernel built with --liblinux=y")
option_end()

option("virtio_polling")
    set_default(false)
    set_showmenu(true)
    set_description("Poll the distribution image's virtio block, RNG and net completions instead of taking their interrupts")
option_end()

option("service_graph_build")
    set_showmenu(true)
    set_description("Explicit sealed static-musl production service graph build directory")
option_end()

option("service_graph_manifest_sha256")
    set_showmenu(true)
    set_description("Exact SHA-256 of the production service graph manifest")
option_end()

option("native_vm_acceptance")
    set_default(false)
    set_showmenu(true)
    set_description("Run native userland acceptance from init in an explicit Release qualifier")
option_end()

option("native_init_acceptance")
    set_default(false)
    set_showmenu(true)
    set_description("Explicitly run native init acceptance before production supervision")
option_end()

option("native_init_control")
    set_default(true)
    set_showmenu(true)
    set_description("Bounded native PID1 status and authenticated restart control")
option_end()

-- What rootfs-desktop, the distribution image, boots into. Unset (auto): the
-- graphical session when the compositor, desktop and userland builds are
-- configured, else a console login that says the image has no desktop.
option("desktop_session")
    set_default("auto")
    set_showmenu(true)
    set_description("rootfs-desktop: auto (the desktop, when its builds are configured), y, n (console login only) or stand-ins (scripts/test_desktop_services.py)")
    after_check(function ()
        import("core.project.config")
        local session = config.get("desktop_session")
        if session ~= nil and type(session) ~= "boolean" and session ~= "stand-ins" and session ~= "auto" then
            raise("desktop_session is auto, y, n or stand-ins")
        end
    end)
option_end()

-- Whose windows the desktop image uses. native: the kernel's window service
-- with the window compositor and the native desktop build. wayland:
-- apps/compositor and the Wayland desktop build. An image has one of them.
option("desktop_backend")
    set_default("native")
    set_showmenu(true)
    set_values("native", "wayland")
    set_description("Window system of the desktop image: native or wayland")
option_end()

-- Unset (xmake shows it as auto) selects getty and login for the journalled
-- product image only, and only when nothing runs before authentication; every
-- other tree keeps the maintenance console. y selects them for every tree and
-- refuses startup acceptance; n never selects them.
option("native_console_login")
    set_default("auto")
    set_showmenu(true)
    set_description("Native console login: auto (journalled product image), y (every image, strict) or n (none)")
    after_check(function ()
        import("core.project.config")
        local login = config.get("native_console_login")
        if login ~= nil and type(login) ~= "boolean" then
            raise("native_console_login is y or n; leave it unset (reconfigure with -c) for auto")
        end
        if login ~= true then return end
        if config.get("managed_init_build") or config.get("service_graph_build") then
            raise("native_console_login requires the ordinary native PID1")
        end
        if config.get("native_init_acceptance") or config.get("native_vm_acceptance") or config.get("native_udp_probe") then
            raise("native_console_login cannot run startup acceptance before authentication")
        end
    end)
option_end()


includes("xmake/arch.lua")
includes("xmake/targets.lua")
includes("xmake/tasks.lua")
includes("xmake/contracts.lua")
includes("xmake/ports.lua")
includes("xmake/zero_truncate_fixture.lua")
includes("xmake/musl_udp_fixture.lua")
includes("xmake/musl_udp_sockname_fixture.lua")
includes("xmake/musl_udp_connected_fixture.lua")

includes("xmake/native_tcp_fixture.lua")
includes("xmake/net_socketcall_fixture.lua")
includes("xmake/net_services.lua")
includes("xmake/compositor.lua")
includes("xmake/window_compositor.lua")
includes("xmake/desktop.lua")
includes("xmake/app_sdk.lua")
includes("xmake/shared_musl.lua")
includes("xmake/glibc.lua")
includes("xmake/packages.lua")
includes("xmake/module_files_fixture.lua")
