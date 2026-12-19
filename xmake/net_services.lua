-- WT2.3 network programs (netd, ip, resolve, sntp, fetch): static musl
-- executables built by tools/build_net_services.py, and the explicit
-- net-services fixture (the net_probe distribution with the programs in its
-- rescue root) that scripts/test_net_services.py runs. Default images are
-- unchanged.
for _, name in ipairs({"net_services_build", "net_services_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted net-services build input: " .. name)
    option_end()
end

-- The fixture's PID1 supervises netd (config/services-net.conf, WT3.5).
option("net_services_supervised")
    set_default(false)
    set_showmenu(true)
    set_description("Net-services fixture: PID1 supervises netd instead of starting only the console")
option_end()

task("net-services-build")
    set_menu {usage = "xmake net-services-build --arch=ARCH --mode=MODE --musl-build=DIR --toolchain=DIR --out=DIR",
        description = "Build the static musl network programs for one profile without executing them",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "Optional MIPS64 binary128 runtime build"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_net_services.py")}
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "out"}) do
            assert(option.get(name), "net-services-build requires --%s", name)
        end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "softfp-manifest-sha256", "out"}) do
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

local services_sdk = ok_user_kernel_sdk()
local services_project = path.absolute(os.projectdir())
local services_arch, services_spec = ok_user_require_arch(ok_user_current_arch())
local services_mode = get_config("mode") or "release"
local services_build = ok_user_builddir()
local services_package = path.join(services_build, "fixtures/net-services/package")
local services_run_python = ok_user_run_python

target("net-services-fixture-archive")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("rootfs-rescue-stage", {inherit = false})
    on_buildcmd(function (target, batchcmds)
        local build = get_config("net_services_build")
        local pin = get_config("net_services_manifest_sha256")
        assert(build and pin, "the net-services fixture requires --net_services_build and --net_services_manifest_sha256")
        local toolchain = get_config("systoolchain_dir")
        assert(toolchain, "the net-services fixture requires --systoolchain_dir")
        services_run_python(batchcmds, "package_net_services_fixture.py", {
            "--arch", services_arch, "--mode", services_mode,
            "--net-services-build", path.absolute(build), "--net-services-manifest-sha256", pin,
            "--objcopy", path.join(toolchain, "bin", services_spec.triple .. "-objcopy"),
            "--rescue-root", path.join(services_build, "rootfs-rescue"),
            "--out", services_package, get_config("net_services_supervised") and "--supervised" or nil})
    end)
target_end()

-- The fixture image: the net_probe distribution with the programs in its
-- rescue root. The DHCP variant (OS_NET_DHCP) boots with the interface
-- unconfigured, so netd must acquire the address.
local function services_fixture_image(name, directory, defines)
    target(name)
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(services_build, directory, "distro"))
    add_deps("net-services-fixture-archive", {inherit = false})
    add_ok_user_toolchain()
    add_files(path.join(services_project, "modules/boot/archive.cpp"),
              path.join(services_project, "modules/boot/archive.S"),
              path.join(services_project, "modules/boot/storage.cpp"),
              path.join(services_project, "modules/boot/driver_modules.cpp"),
              path.join(services_project, "modules/boot/entropy.cpp"),
              path.join(services_project, "modules/system-gui/external_module.cpp"),
              path.join(services_project, "modules/system-gui/system_gui_runtime.cpp"))
    if is_mode("debug") then
        add_files(path.join(services_project, "modules/system-gui/system_gui_tests.cpp"))
    end
    -- The routed interface and the kernel link probe come up first (OS_NET_PROBE).
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. path.join(services_package, "boot.okar.inc") .. '"', "OS_NET_PROBE=1")
    if defines then add_defines(defines) end
    add_includedirs(services_project, path.join(services_project, "modules/system-gui"))
    on_load(function (target)
        import("core.base.json")
        os.execv("python3", {"-B", path.join(services_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", services_sdk, "--arch", services_arch, "--mode", services_mode})
        local manifest = json.loadfile(path.join(services_sdk, "manifest.json"))
        target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(services_sdk, "manifest.json")))
        target:add("includedirs", path.join(services_sdk, "include"))
        target:add("cxxflags", manifest.cxxflags, {force = true})
        target:add("asflags", manifest.asflags, {force = true})
        target:add("defines", manifest.defines)
        target:add("ldflags", manifest.ldflags, {force = true})
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(services_sdk, "boot/linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(services_sdk, "lib/libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(services_sdk, "lib/libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        for _, artifact in ipairs({path.join(services_package, "boot.okar"), path.join(services_sdk, "manifest.json"),
                path.join(services_sdk, "boot/linker.ld"), path.join(services_sdk, "lib/libokernel_boot.a"),
                path.join(services_sdk, "lib/libokernel.a")}) do
            target:data_add("linkdepfiles", artifact)
        end
    end)
    before_build(function (target)
        os.execv("python3", {"-B", path.join(services_project, "tools/kernel_sdk.py"), "validate",
            "--sdk", services_sdk, "--arch", services_arch, "--mode", services_mode,
            "--compiler", (target:tool("cxx"))})
    end)
    after_build(function (target)
        os.execv("python3", {"-B", path.join(services_project, "tools/kernel_sdk.py"), "assemble",
            "--sdk", services_sdk, "--arch", services_arch, "--mode", services_mode,
            "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory((target:tool("cxx"))), services_spec.triple .. "-objcopy")})
    end)
    target_end()
end

services_fixture_image("net-services-fixture-image", "fixtures/net-services")
services_fixture_image("net-services-dhcp-fixture-image", "fixtures/net-services-dhcp", "OS_NET_DHCP=1")
