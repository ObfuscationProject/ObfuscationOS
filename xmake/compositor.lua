-- WT3.2 Wayland compositor (docs/COMPOSITOR.md): the static musl compositor
-- and its test client built by tools/build_compositor.py, the hosted model
-- test, and the explicit compositor fixture (the distribution with the two
-- programs in its rescue root) that scripts/test_compositor.py runs. Default
-- images are unchanged.
for _, name in ipairs({"compositor_build", "compositor_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted compositor build input: " .. name)
    option_end()
end

local function wayland_build(name, description, bridge)
task(name)
    set_menu {usage = "xmake " .. name .. " --arch=ARCH --mode=MODE --musl-build=DIR --toolchain=DIR --kernel-sdk=DIR --scanner=DIR --archives=DIR --out=DIR",
        description = description,
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build (required on mips64)"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "kernel-sdk", "kv", nil, "Explicit Kernel SDK of the profile"},
            {nil, "ports-set", "kv", nil, "Explicit ObfuscationPorts release set directory"},
            {nil, "ports-set-manifest-sha256", "kv", nil, "Exact release set manifest SHA-256"},
            {nil, "wayland-stage", "kv", nil, "Explicit target Wayland library stage"},
            {nil, "wayland-stage-manifest-sha256", "kv", nil, "Exact Wayland stage manifest SHA-256"},
            {nil, "stage-app-sdk", "kv", nil, "Application SDK that produced the stage"},
            {nil, "stage-app-sdk-manifest-sha256", "kv", nil, "Exact application SDK manifest SHA-256"},
            {nil, "scanner", "kv", nil, "Host wayland-scanner build (tools/build_compositor.py scanner)"},
            {nil, "archives", "kv", nil, "Directory with the pinned compositor archives"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_compositor.py"), "build"}
        if bridge then table.insert(args, "--bridge") end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "kernel-sdk", "out"}) do
            assert(option.get(name), "Wayland build requires --%s", name)
        end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "ports-set", "ports-set-manifest-sha256", "wayland-stage", "wayland-stage-manifest-sha256", "stage-app-sdk", "stage-app-sdk-manifest-sha256",
                               "softfp-manifest-sha256", "kernel-sdk", "scanner", "archives", "out"}) do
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
end

wayland_build("compositor-build", "Build the static musl Wayland compositor and clients for one profile", false)
wayland_build("wayland-bridge-build", "Build the optional Wayland bridge store package for one profile", true)

task("wayland-bridge-host-test")
    set_menu {usage = "xmake wayland-bridge-host-test --host=DIR --kernel-sdk=DIR --out=DIR [--sanitize]",
        description = "Test the bridge with a pinned compositor host build and a modeled window service",
        options = {
            {nil, "host", "kv", nil, "tools/build_compositor.py host output"},
            {nil, "kernel-sdk", "kv", nil, "Exported Kernel SDK"},
            {nil, "out", "kv", nil, "Test output directory"},
            {nil, "sanitize", "k", nil, "Build with ASan and UBSan"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "apps/wayland-bridge/test.py")}
        for _, name in ipairs({"host", "kernel-sdk", "out"}) do
            assert(option.get(name), "wayland-bridge-host-test requires --%s", name)
            table.insert(args, "--" .. name)
            table.insert(args, path.absolute(option.get(name)))
        end
        if option.get("sanitize") then table.insert(args, "--sanitize") end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("compositor-host-test")
    set_menu {usage = "xmake compositor-host-test --archives=DIR --output=DIR [--sanitize]",
        description = "Hosted model test: build the Wayland stack with the host compiler and run the compositor (in-memory seat) with wlprobe and wlgrow",
        options = {
            {nil, "archives", "kv", nil, "Directory with the pinned wayland, wayland-protocols and pixman archives"},
            {nil, "output", "kv", nil, "New evidence directory"},
            {nil, "sanitize", "k", nil, "Build with ASan and UBSan"}
        }}
    on_run(function ()
        import("core.base.option")
        assert(option.get("archives") and option.get("output"), "compositor-host-test requires --archives and --output")
        local args = {"-B", path.join(os.projectdir(), "tests/compositor/run_host_tests.py"),
            "--archives", path.absolute(option.get("archives")), "--output", path.absolute(option.get("output"))}
        if option.get("sanitize") then table.insert(args, "--sanitize") end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

local compositor_sdk = ok_user_kernel_sdk()
local compositor_project = path.absolute(os.projectdir())
local compositor_arch, compositor_spec = ok_user_require_arch(ok_user_current_arch())
local compositor_mode = get_config("mode") or "release"
local compositor_builddir = ok_user_builddir()
local compositor_package = path.join(compositor_builddir, "fixtures/compositor/package")
local compositor_run_python = ok_user_run_python

target("compositor-fixture-archive")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("rootfs-rescue-stage", {inherit = false})
    on_buildcmd(function (target, batchcmds)
        local build = get_config("compositor_build")
        local pin = get_config("compositor_manifest_sha256")
        assert(build and pin, "the compositor fixture requires --compositor_build and --compositor_manifest_sha256")
        local toolchain = get_config("systoolchain_dir")
        assert(toolchain, "the compositor fixture requires --systoolchain_dir")
        local args = {
            "--arch", compositor_arch, "--mode", compositor_mode,
            "--compositor-build", path.absolute(build), "--compositor-manifest-sha256", pin,
            "--objcopy", path.join(toolchain, "bin", compositor_spec.triple .. "-objcopy"),
            "--rescue-root", path.join(compositor_builddir, "rootfs-rescue"),
            "--out", compositor_package}
        local stage_pin = get_config("wayland_stage_manifest_sha256")
        if stage_pin then
            table.insert(args, "--wayland-stage-manifest-sha256")
            table.insert(args, stage_pin)
        end
        compositor_run_python(batchcmds, "package_compositor_fixture.py", args)
    end)
target_end()

-- The fixture image: the distribution image (driver modules preloaded and
-- seat0 devices attached) whose boot archive carries the two programs.
target("compositor-fixture-image")
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(compositor_builddir, "fixtures/compositor", "distro"))
    add_deps("compositor-fixture-archive", {inherit = false})
    add_ok_user_toolchain()
    add_ok_distribution_sources(compositor_project)
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. path.join(compositor_package, "boot.okar.inc") .. '"')
    add_includedirs(compositor_project)
    on_load(function (target)
        import("core.base.json")
        os.execv("python3", {"-B", path.join(compositor_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", compositor_sdk, "--arch", compositor_arch, "--mode", compositor_mode})
        local manifest = json.loadfile(path.join(compositor_sdk, "manifest.json"))
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(compositor_sdk, "manifest.json")))
        target:add("includedirs", path.join(compositor_sdk, "include"))
        target:add("cxxflags", manifest.cxxflags, {force = true})
        target:add("asflags", manifest.asflags, {force = true})
        target:add("defines", manifest.defines)
        target:add("ldflags", manifest.ldflags, {force = true})
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(compositor_sdk, "boot/linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(compositor_sdk, "lib/libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(compositor_sdk, "lib/libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        for _, artifact in ipairs({path.join(compositor_package, "boot.okar"), path.join(compositor_sdk, "manifest.json"),
                path.join(compositor_sdk, "boot/linker.ld"), path.join(compositor_sdk, "lib/libokernel_boot.a"),
                path.join(compositor_sdk, "lib/libokernel.a")}) do
            target:data_add("linkdepfiles", artifact)
        end
    end)
    before_build(function (target)
        os.execv("python3", {"-B", path.join(compositor_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", compositor_sdk, "--arch", compositor_arch, "--mode", compositor_mode,
            "--compiler", (target:tool("cxx"))})
    end)
    after_build(function (target)
        os.execv("python3", {"-B", path.join(compositor_project, "tools/kernel_sdk.py"), "assemble",
            "--sdk", compositor_sdk, "--arch", compositor_arch, "--mode", compositor_mode,
            "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory((target:tool("cxx"))), compositor_spec.triple .. "-objcopy")})
    end)
target_end()
