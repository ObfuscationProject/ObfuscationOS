-- The module files gate (docs/DRIVER_MODULES.md, "Module files gate"): the
-- files-fixture test module (built by driver-modules on every profile), the
-- native and static musl builds of tests/native/module_files_probe.c, and the
-- explicit fixture image (the distribution image whose boot archive carries
-- the three) that scripts/test_module_files.py boots. Default images are
-- unchanged: no product tree stages the module or the probes.
for _, name in ipairs({"module_files_musl_probe", "module_files_musl_probe_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted musl module-files probe build (xmake module-files-musl-probe): " .. name)
    option_end()
end

task("module-files-musl-probe")
    set_menu {usage = "xmake module-files-musl-probe --arch=ARCH --musl-build=DIR --toolchain=DIR --out=DIR",
        description = "Build the static musl module-files probe for one profile without executing it",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build (mips64)"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"arch", "musl-build", "toolchain", "out"}) do
            assert(option.get(name), "module-files-musl-probe requires --%s", name)
        end
        local project = os.projectdir()
        local args = {"-B", path.join(project, "tools/build_musl_probe.py"),
            "--source", path.join(project, "tests/native/module_files_probe.c"),
            "--linker-script", path.join(project, "tests/musl/bootstrap.ld")}
        for _, name in ipairs({"arch", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "softfp-manifest-sha256", "out"}) do
            local value = option.get(name)
            if value then
                if name ~= "arch" and name ~= "softfp-manifest-sha256" then value = path.absolute(value) end
                table.insert(args, "--" .. name)
                table.insert(args, value)
            end
        end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

local module_files_sdk = ok_user_kernel_sdk()
local module_files_project = path.absolute(os.projectdir())
local module_files_arch, module_files_spec = ok_user_require_arch(ok_user_current_arch())
local module_files_mode = get_config("mode") or "release"
local module_files_builddir = ok_user_builddir()
local module_files_package = path.join(module_files_builddir, "fixtures/module-files/package")
local module_files_run_python = ok_user_run_python

-- The native probe (okcrt); not one of the image's applications.
target("app-module-files-native")
    set_kind("binary")
    set_default(false)
    set_filename("module-files-native.elf")
    set_targetdir(path.join(module_files_builddir, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(function (target)
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(module_files_sdk, "manifest.json")))
    end)
    add_defines("OK_MODULE_FILES_NATIVE=1")
    add_files(path.join(module_files_project, "tests/native/module_files_probe.c"))
    add_files(path.join(module_files_project, "lib/okcrt/arch", module_files_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("module-files-fixture-archive")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("rootfs-rescue-stage", "app-module-files-native", "driver-modules", {inherit = false})
    on_buildcmd(function (target, batchcmds)
        local probe = get_config("module_files_musl_probe")
        local pin = get_config("module_files_musl_probe_manifest_sha256")
        assert(probe and pin,
            "the module-files fixture requires --module_files_musl_probe and --module_files_musl_probe_manifest_sha256")
        local toolchain = get_config("systoolchain_dir")
        assert(toolchain, "the module-files fixture requires --systoolchain_dir")
        module_files_run_python(batchcmds, "package_module_files_fixture.py", {
            "--arch", module_files_arch, "--mode", module_files_mode,
            "--rescue-root", path.join(module_files_builddir, "rootfs-rescue"),
            "--module", path.join(module_files_builddir, "modules", "files-fixture.okmod"),
            "--native-probe", path.join(module_files_builddir, "apps", "module-files-native.elf"),
            "--musl-probe-build", path.absolute(probe), "--musl-probe-manifest-sha256", pin,
            "--objcopy", path.join(toolchain, "bin", module_files_spec.triple .. "-objcopy"),
            "--out", module_files_package})
    end)
target_end()

-- The fixture image: the distribution image (driver modules preloaded and
-- seat0 devices attached) whose boot archive carries the module and probes.
target("module-files-fixture-image")
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(module_files_builddir, "fixtures/module-files", "distro"))
    add_deps("module-files-fixture-archive", {inherit = false})
    add_ok_user_toolchain()
    add_files(path.join(module_files_project, "modules/boot/archive.cpp"),
              path.join(module_files_project, "modules/boot/archive.S"),
              path.join(module_files_project, "modules/boot/storage.cpp"),
              path.join(module_files_project, "modules/boot/driver_modules.cpp"),
              path.join(module_files_project, "modules/boot/entropy.cpp"),
              path.join(module_files_project, "modules/system-gui/external_module.cpp"),
              path.join(module_files_project, "modules/system-gui/system_gui_runtime.cpp"))
    if is_mode("debug") then
        add_files(path.join(module_files_project, "modules/system-gui/system_gui_tests.cpp"))
    end
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. path.join(module_files_package, "boot.okar.inc") .. '"')
    -- The boot glue loads the fixture module in this image only.
    add_defines("OS_MODULE_FILES_FIXTURE=1")
    add_includedirs(module_files_project, path.join(module_files_project, "modules/system-gui"))
    on_load(function (target)
        import("core.base.json")
        os.execv("python3", {"-B", path.join(module_files_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", module_files_sdk, "--arch", module_files_arch, "--mode", module_files_mode})
        local manifest = json.loadfile(path.join(module_files_sdk, "manifest.json"))
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(module_files_sdk, "manifest.json")))
        target:add("includedirs", path.join(module_files_sdk, "include"))
        target:add("cxxflags", manifest.cxxflags, {force = true})
        target:add("asflags", manifest.asflags, {force = true})
        target:add("defines", manifest.defines)
        target:add("ldflags", manifest.ldflags, {force = true})
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(module_files_sdk, "boot/linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(module_files_sdk, "lib/libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(module_files_sdk, "lib/libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        for _, artifact in ipairs({path.join(module_files_package, "boot.okar"),
                path.join(module_files_sdk, "manifest.json"), path.join(module_files_sdk, "boot/linker.ld"),
                path.join(module_files_sdk, "lib/libokernel_boot.a"), path.join(module_files_sdk, "lib/libokernel.a")}) do
            target:data_add("linkdepfiles", artifact)
        end
    end)
    before_build(function (target)
        os.execv("python3", {"-B", path.join(module_files_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", module_files_sdk, "--arch", module_files_arch, "--mode", module_files_mode,
            "--compiler", (target:tool("cxx"))})
    end)
    after_build(function (target)
        os.execv("python3", {"-B", path.join(module_files_project, "tools/kernel_sdk.py"), "assemble",
            "--sdk", module_files_sdk, "--arch", module_files_arch, "--mode", module_files_mode,
            "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory((target:tool("cxx"))), module_files_spec.triple .. "-objcopy")})
    end)
target_end()
