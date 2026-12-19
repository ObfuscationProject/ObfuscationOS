-- WT3.1 dynamic musl: the shared musl loader (xmake musl-shared-build) and the
-- dynamic guest programs built against it (tools/build_shared_musl_tests.py).
-- With --shared_musl_build the full rootfs profile carries /usr/lib/libc.so,
-- /lib/ld-musl-<arch>.so.1 and the programs; `xmake shared-musl-test` runs
-- them in QEMU (scripts/test_shared_musl_guest.py). Default images are unchanged.
for _, name in ipairs({"shared_musl_build", "shared_musl_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted shared musl guest-program build input: " .. name)
    option_end()
end

task("shared-musl-tests-build")
    set_menu {usage = "xmake shared-musl-tests-build --arch=ARCH --mode=MODE --shared-build=DIR "
                   .. "--shared-manifest-sha256=SHA --toolchain=DIR --out=DIR",
        description = "Build the dynamic musl guest programs against one shared musl build without executing them",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "shared-build", "kv", nil, "Admitted shared musl build (xmake musl-shared-build)"},
            {nil, "shared-manifest-sha256", "kv", nil, "Exact shared musl manifest hash"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built the shared musl)"},
            {nil, "out", "kv", nil, "New output directory"},
            {nil, "libstdcxx-build", "kv", nil, "Optional hosted libstdc++ build (xmake libstdcxx-build): adds cxx-probe"},
            {nil, "libstdcxx-manifest-sha256", "kv", nil, "Exact libstdc++ manifest hash"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_shared_musl_tests.py")}
        for _, name in ipairs({"arch", "mode", "shared-build", "shared-manifest-sha256", "toolchain", "out"}) do
            local value = option.get(name)
            assert(value, "shared-musl-tests-build requires --%s", name)
            if name == "shared-build" or name == "toolchain" or name == "out" then value = path.absolute(value) end
            table.insert(args, "--" .. name)
            table.insert(args, value)
        end
        if option.get("libstdcxx-build") then
            table.insert(args, "--libstdcxx-build")
            table.insert(args, path.absolute(option.get("libstdcxx-build")))
            table.insert(args, "--libstdcxx-manifest-sha256")
            table.insert(args, option.get("libstdcxx-manifest-sha256") or "")
        end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("libstdcxx-build")
    set_menu {usage = "xmake libstdcxx-build --arch=ARCH --mode=MODE --archive=FILE --shared-build=DIR "
                   .. "--shared-manifest-sha256=SHA --toolchain=DIR --out=DIR",
        description = "Build hosted libstdc++ from the pinned GCC 14.2.0 source against one shared musl build",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "archive", "kv", nil, "Pinned gcc-14.2.0.tar.xz (python3 tools/ports.py fetch --name libstdcxx)"},
            {nil, "shared-build", "kv", nil, "Admitted shared musl build (xmake musl-shared-build)"},
            {nil, "shared-manifest-sha256", "kv", nil, "Exact shared musl manifest hash"},
            {nil, "toolchain", "kv", nil, "The cross toolchain that built the shared musl"},
            {nil, "out", "kv", nil, "New output directory"},
            {nil, "jobs", "kv", "8", "Build jobs, from 1 through 64"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_libstdcxx.py")}
        for _, name in ipairs({"arch", "mode", "archive", "shared-build", "shared-manifest-sha256", "toolchain",
                               "out", "jobs"}) do
            local value = option.get(name)
            assert(value, "libstdcxx-build requires --%s", name)
            if name == "archive" or name == "shared-build" or name == "toolchain" or name == "out" then
                value = path.absolute(value)
            end
            table.insert(args, "--" .. name)
            table.insert(args, value)
        end
        os.execv("python3", args, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()
