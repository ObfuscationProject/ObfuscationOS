task("glibc-build")
    set_menu {
        usage = "xmake glibc-build --arch=ARCH --archive=FILE --out=DIR [--cross-root=DIR] [--jobs=2]",
        description = "Stage the optional GNU libc runtime and its separate probes",
        options = {
            {nil, "arch", "kv", nil, "Linux ABI profile"},
            {nil, "archive", "kv", nil, "Pinned local glibc source archive"},
            {nil, "out", "kv", nil, "New build directory"},
            {nil, "cross-root", "kv", nil, "Unpacked Ubuntu cross packages"},
            {nil, "jobs", "kv", "2", "Make jobs (1 to 4)"}
        }
    }
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"arch", "archive", "out"}) do
            assert(option.get(name), "glibc-build requires --%s", name)
        end
        local args = {"-B", path.join(os.projectdir(), "tools/build_glibc.py"),
            "--arch", option.get("arch"), "--archive", path.absolute(option.get("archive")),
            "--out", path.absolute(option.get("out")), "--jobs", option.get("jobs")}
        if option.get("cross-root") then
            table.insert(args, "--cross-root")
            table.insert(args, path.absolute(option.get("cross-root")))
        end
        os.execv("python3", args)
    end)
task_end()

task("glibc-test")
    set_menu {
        usage = "xmake glibc-test --build=DIR --manifest-sha256=HEX --qemu=FILE --out=DIR [--smp=2]",
        description = "Run the GNU libc probes in QEMU TCG and package successful staged builds",
        options = {
            {nil, "build", "kv", nil, "glibc-build output"},
            {nil, "manifest-sha256", "kv", nil, "Pinned build manifest digest"},
            {nil, "qemu", "kv", nil, "QEMU executable"},
            {nil, "out", "kv", nil, "New result directory"},
            {nil, "smp", "kv", "1", "Number of guest processors (1 or 2)"},
            {nil, "timeout", "kv", "300", "Seconds per boot or command"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        config.load()
        local arch, mode = config.get("arch"), config.get("mode")
        assert(arch and mode, "configure the guest profile first")
        for _, name in ipairs({"build", "manifest-sha256", "qemu", "out"}) do
            assert(option.get(name), "glibc-test requires --%s", name)
        end
        local root = path.join(os.projectdir(), "build", arch, mode)
        os.execv("python3", {"-B", path.join(os.projectdir(), "scripts/test_glibc_guest.py"),
            "--arch", arch, "--smp", option.get("smp"), "--kernel", path.join(root, "fixtures/glibc/kernel.bin"),
            "--root", path.join(root, "rootfs"), "--qemu", path.absolute(option.get("qemu")),
            "--build", path.absolute(option.get("build")), "--manifest-sha256", option.get("manifest-sha256"),
            "--out", path.absolute(option.get("out")), "--timeout", option.get("timeout")})
    end)
task_end()
