-- The window compositor (docs/WINDOW_COMPOSITOR.md): its build by
-- tools/build_window_compositor.py and the explicit fixture that
-- scripts/test_window_compositor.py runs. Default images are unchanged.
for _, name in ipairs({"window_compositor_build", "window_compositor_manifest_sha256",
                              "window_desktop_build", "window_desktop_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted window compositor build input: " .. name)
    option_end()
end

task("window-compositor-build")
    set_menu {usage = "xmake window-compositor-build --arch=ARCH --mode=MODE --musl-build=DIR --toolchain=DIR --kernel-sdk=DIR --archives=DIR --fonts=DIR --out=DIR",
        description = "Build the window compositor and its guest probe as static musl programs for one profile without executing them",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build (required on mips64)"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "kernel-sdk", "kv", nil, "Explicit Kernel SDK of the profile (the window service UAPI headers)"},
            {nil, "archives", "kv", nil, "Directory with the pinned FreeType archive"},
            {nil, "fonts", "kv", nil, "Admitted font build (tools/build_desktop.py fonts)"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_window_compositor.py")}
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "kernel-sdk", "archives", "fonts", "out"}) do
            assert(option.get(name), "window-compositor-build requires --%s", name)
        end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "softfp-manifest-sha256", "kernel-sdk", "archives", "fonts", "out"}) do
            local value = option.get(name)
            if value then
                if name ~= "arch" and name ~= "mode" and name ~= "softfp-manifest-sha256" then
                    value = path.absolute(value)
                end
                table.insert(args, "--" .. name)
                table.insert(args, value)
            end
        end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

local window_compositor_sdk = ok_user_kernel_sdk()
local window_compositor_project = path.absolute(os.projectdir())
local window_compositor_arch, window_compositor_spec = ok_user_require_arch(ok_user_current_arch())
local window_compositor_mode = get_config("mode") or "release"
local window_compositor_builddir = ok_user_builddir()
local window_compositor_package = path.join(window_compositor_builddir, "fixtures/window-compositor/package")
local window_compositor_run_python = ok_user_run_python

target("window-compositor-fixture-archive")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("rootfs-rescue-stage", {inherit = false})
    on_buildcmd(function (target, batchcmds)
        local build = get_config("window_compositor_build")
        local pin = get_config("window_compositor_manifest_sha256")
        assert(build and pin, "the window compositor fixture requires --window_compositor_build and --window_compositor_manifest_sha256")
        local toolchain = get_config("systoolchain_dir")
        assert(toolchain, "the window compositor fixture requires --systoolchain_dir")
        local args = {
            "--arch", window_compositor_arch, "--mode", window_compositor_mode,
            "--kernel-sdk", window_compositor_sdk,
            "--window-compositor-build", path.absolute(build), "--window-compositor-manifest-sha256", pin,
            "--objcopy", path.join(toolchain, "bin", window_compositor_spec.triple .. "-objcopy"),
            "--rescue-root", path.join(window_compositor_builddir, "rootfs-rescue"),
            "--out", window_compositor_package}
        local desktop = get_config("window_desktop_build")
        local desktop_pin = get_config("window_desktop_manifest_sha256")
        if desktop or desktop_pin then
            assert(desktop and desktop_pin, "supply --window_desktop_build and --window_desktop_manifest_sha256 together")
            table.insert(args, "--native-desktop-build")
            table.insert(args, path.absolute(desktop))
            table.insert(args, "--native-desktop-manifest-sha256")
            table.insert(args, desktop_pin)
        end
        window_compositor_run_python(batchcmds, "package_window_compositor_fixture.py", args)
    end)
target_end()

-- The distribution image whose boot archive carries the two programs and the fonts.
target("window-compositor-fixture-image")
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(window_compositor_builddir, "fixtures/window-compositor", "distro"))
    add_deps("window-compositor-fixture-archive", {inherit = false})
    add_ok_user_toolchain()
    add_ok_distribution_sources(window_compositor_project)
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. path.join(window_compositor_package, "boot.okar.inc") .. '"')
    add_includedirs(window_compositor_project)
    on_load(function (target)
        import("core.base.json")
        os.execv("python3", {"-B", path.join(window_compositor_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", window_compositor_sdk, "--arch", window_compositor_arch, "--mode", window_compositor_mode})
        local manifest = json.loadfile(path.join(window_compositor_sdk, "manifest.json"))
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(window_compositor_sdk, "manifest.json")))
        target:add("includedirs", path.join(window_compositor_sdk, "include"))
        target:add("cxxflags", manifest.cxxflags, {force = true})
        target:add("asflags", manifest.asflags, {force = true})
        target:add("defines", manifest.defines)
        target:add("ldflags", manifest.ldflags, {force = true})
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(window_compositor_sdk, "boot/linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(window_compositor_sdk, "lib/libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(window_compositor_sdk, "lib/libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        for _, artifact in ipairs({path.join(window_compositor_package, "boot.okar"), path.join(window_compositor_sdk, "manifest.json"),
                path.join(window_compositor_sdk, "boot/linker.ld"), path.join(window_compositor_sdk, "lib/libokernel_boot.a"),
                path.join(window_compositor_sdk, "lib/libokernel.a")}) do
            target:data_add("linkdepfiles", artifact)
        end
    end)
    before_build(function (target)
        os.execv("python3", {"-B", path.join(window_compositor_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", window_compositor_sdk, "--arch", window_compositor_arch, "--mode", window_compositor_mode,
            "--compiler", (target:tool("cxx"))})
    end)
    after_build(function (target)
        os.execv("python3", {"-B", path.join(window_compositor_project, "tools/kernel_sdk.py"), "assemble",
            "--sdk", window_compositor_sdk, "--arch", window_compositor_arch, "--mode", window_compositor_mode,
            "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory((target:tool("cxx"))), window_compositor_spec.triple .. "-objcopy")})
    end)
target_end()
