-- WT3.4 packages (decision 0005, docs/PACKAGES.md): the package manager `pkg`
-- and the gate repositories, built by tools/build_packages.py and staged
-- into the full and release trees when configured with --packages_build
-- (rootfs-stage, tools/stage_rootfs.py). Default images are unchanged.
for _, name in ipairs({"packages_build", "packages_manifest_sha256",
                       "guest_e2fsprogs_build", "guest_e2fsprogs_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted package manager build input: " .. name)
    option_end()
end

task("packages-build")
    set_menu {usage = "xmake packages-build --arch=ARCH --mode=MODE --musl-build=DIR --toolchain=DIR --out=DIR",
        description = "Build pkg and the gate repositories for one profile without executing them",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "Optional MIPS64 binary128 runtime build"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "wayland-stage-manifest-sha256", "kv", nil, "Expected library stage for the bridge fixture"},
            {nil, "bridge-build", "kv", nil, "Optional wayland-bridge-build for the guest fixture"},
            {nil, "bridge-manifest-sha256", "kv", nil, "Exact bridge manifest hash"},
            {nil, "seed", "kv", nil, "Signed store repository directory"},
            {nil, "catalogue", "kv", nil, "Package source inventory JSON"},
            {nil, "public-key", "kv", nil, "Public trust anchor for this release track"},
            {nil, "next-public-key", "kv", nil, "Second public key during rotation"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_packages.py")}
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "out"}) do
            assert(option.get(name), "packages-build requires --%s", name)
        end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "softfp-manifest-sha256", "wayland-stage-manifest-sha256", "bridge-build", "bridge-manifest-sha256", "seed", "catalogue",
                               "public-key", "next-public-key", "out"}) do
            local value = option.get(name)
            if value then
                if name ~= "arch" and name ~= "mode" and not name:endswith("-sha256") then
                    value = path.absolute(value)
                end
                table.insert(args, "--" .. name)
                table.insert(args, value)
            end
        end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

-- The recovery image: the distribution kernel (drivers load as native
-- modules from the boot archive, as in distro_image) whose boot archive is the
-- recovery tree (tools/recovery_repo.py: the okcrt rescue root, pkg, its key
-- and the signed recovery repository with the base system package), built
-- with OS_RECOVERY_TARGET so the disk's ext4 is mounted at /target. The
-- installer is `pkg -R /target -r /srv/recovery bootstrap`
-- (scripts/test_installer.py). With --guest_e2fsprogs_build the recovery
-- tree carries mke2fs and e2fsck and the installer formats a zeroed disk
-- itself (`pkg format /disk/NAME`); rootfs-blank, an empty journalled volume
-- made on the host, remains for builds without the guest port.
local recovery_sdk = ok_user_kernel_sdk()
local recovery_project = path.absolute(os.projectdir())
local recovery_arch, recovery_spec = ok_user_require_arch(ok_user_current_arch())
local recovery_mode = get_config("mode") or "release"
local recovery_build = ok_user_builddir()
local recovery_tree = path.join(recovery_build, "rootfs-recovery")
local recovery_archive = path.join(recovery_build, "recovery", "boot.okar")
local recovery_run_python = ok_user_run_python

target("recovery-archive")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_ok_user_toolchain()
    add_deps("rootfs-rescue-stage", {inherit = false})
    on_buildcmd(function (target, batchcmds)
        local build = get_config("packages_build")
        local pin = get_config("packages_manifest_sha256")
        assert(build and pin, "the recovery image requires --packages_build and --packages_manifest_sha256")
        local args = {"--arch", recovery_arch, "--mode", recovery_mode, "--packages-build", path.absolute(build),
            "--packages-manifest-sha256", pin,
            "--rescue-root", path.join(recovery_build, "rootfs-rescue"), "--out", recovery_tree,
            "--objcopy", path.join(path.directory((target:tool("cxx"))), recovery_spec.triple .. "-objcopy")}
        -- The guest e2fsprogs port lets the installer format a blank disk.
        local e2fs = get_config("guest_e2fsprogs_build")
        local e2fs_pin = get_config("guest_e2fsprogs_manifest_sha256")
        if (e2fs ~= nil) ~= (e2fs_pin ~= nil) then
            raise("guest_e2fsprogs_build and guest_e2fsprogs_manifest_sha256 must be supplied together")
        end
        if e2fs then
            table.insert(args, "--e2fsprogs-build")
            table.insert(args, path.absolute(e2fs))
            table.insert(args, "--e2fsprogs-manifest-sha256")
            table.insert(args, e2fs_pin)
        end
        recovery_run_python(batchcmds, "recovery_repo.py", args)
        recovery_run_python(batchcmds, "mkarchive.py", {"--root", recovery_tree, "--out", recovery_archive})
    end)
target_end()

target("recovery_image")
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(recovery_build, "recovery"))
    add_deps("recovery-archive", {inherit = false})
    add_ok_user_toolchain()
    add_ok_distribution_sources(recovery_project)
    add_ok_root_timestamps(true)
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. recovery_archive .. '.inc"', "OS_RECOVERY_TARGET=1")
    if get_config("virtio_polling") then add_defines("OS_VIRTIO_POLLING=1") end
    add_includedirs(recovery_project)
    on_load(function (target)
        import("core.base.json")
        os.execv("python3", {"-B", path.join(recovery_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", recovery_sdk, "--arch", recovery_arch, "--mode", recovery_mode})
        local manifest = json.loadfile(path.join(recovery_sdk, "manifest.json"))
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(recovery_sdk, "manifest.json")))
        target:add("includedirs", path.join(recovery_sdk, "include"))
        target:add("cxxflags", manifest.cxxflags, {force = true})
        target:add("asflags", manifest.asflags, {force = true})
        target:add("defines", manifest.defines)
        target:add("ldflags", manifest.ldflags, {force = true})
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(recovery_sdk, "boot/linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(recovery_sdk, "lib/libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(recovery_sdk, "lib/libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        for _, artifact in ipairs({recovery_archive, path.join(recovery_sdk, "manifest.json"),
                path.join(recovery_sdk, "boot/linker.ld"), path.join(recovery_sdk, "lib/libokernel_boot.a"),
                path.join(recovery_sdk, "lib/libokernel.a")}) do
            target:data_add("linkdepfiles", artifact)
        end
    end)
    before_build(function (target)
        os.execv("python3", {"-B", path.join(recovery_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", recovery_sdk, "--arch", recovery_arch, "--mode", recovery_mode,
            "--compiler", (target:tool("cxx")), "--require-fat-filesystem"})
    end)
    after_build(function (target)
        os.execv("python3", {"-B", path.join(recovery_project, "tools/kernel_sdk.py"), "assemble",
            "--sdk", recovery_sdk, "--arch", recovery_arch, "--mode", recovery_mode,
            "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory((target:tool("cxx"))), recovery_spec.triple .. "-objcopy")})
    end)
target_end()

target("rootfs-blank")
    set_kind("phony")
    set_default(false)
    on_buildcmd(function (target, batchcmds)
        local empty = path.join(recovery_build, "rootfs-blank")
        batchcmds:rmdir(empty)
        batchcmds:mkdir(empty)
        local args = {"--root", empty, "--out", path.join(recovery_build, "rootfs.blank.img"), "--format", "journalled"}
        local dir = get_config("e2fsprogs_build")
        if dir then
            local digest = get_config("e2fsprogs_manifest_sha256")
            if not digest then raise("e2fsprogs_build requires e2fsprogs_manifest_sha256") end
            table.insert(args, "--e2fsprogs")
            table.insert(args, path.absolute(dir))
            table.insert(args, "--e2fsprogs-manifest-sha256")
            table.insert(args, digest)
        end
        recovery_run_python(batchcmds, "mkext4.py", args)
    end)
target_end()
