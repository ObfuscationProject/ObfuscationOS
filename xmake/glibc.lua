task("glibc-build")
    set_menu {
        usage = "xmake glibc-build --arch=x86_64 --archive=FILE --out=DIR [--jobs=4]",
        description = "Build the optional GNU libc OAP and its separate probes",
        options = {
            {nil, "arch", "kv", nil, "Linux ABI profile"},
            {nil, "archive", "kv", nil, "Pinned local glibc source archive"},
            {nil, "out", "kv", nil, "New build directory"},
            {nil, "jobs", "kv", "4", "Make jobs (1 to 4)"}
        }
    }
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"arch", "archive", "out"}) do
            assert(option.get(name), "glibc-build requires --%s", name)
        end
        os.execv("python3", {"-B", path.join(os.projectdir(), "tools/build_glibc.py"),
            "--arch", option.get("arch"), "--archive", path.absolute(option.get("archive")),
            "--out", path.absolute(option.get("out")), "--jobs", option.get("jobs")})
    end)
task_end()

task("glibc-test")
    set_menu {
        usage = "xmake glibc-test --build=DIR --manifest-sha256=HEX --qemu=FILE --out=DIR",
        description = "Run the GNU libc guest probes on a disposable debug root in QEMU TCG",
        options = {
            {nil, "build", "kv", nil, "glibc-build output"},
            {nil, "manifest-sha256", "kv", nil, "Pinned build manifest digest"},
            {nil, "qemu", "kv", nil, "QEMU executable"},
            {nil, "out", "kv", nil, "New result directory"},
            {nil, "timeout", "kv", "300", "Seconds per boot or command"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        config.load()
        assert(config.get("arch") == "x86_64" and config.get("mode") == "debug",
               "glibc-test requires x86_64 debug")
        for _, name in ipairs({"build", "manifest-sha256", "qemu", "out"}) do
            assert(option.get(name), "glibc-test requires --%s", name)
        end
        local root = path.join(os.projectdir(), "build", "x86_64", "debug")
        os.execv("python3", {"-B", path.join(os.projectdir(), "scripts/test_glibc_guest.py"),
            "--arch", "x86_64", "--kernel", path.join(root, "fixtures/glibc/kernel.bin"),
            "--root", path.join(root, "rootfs"), "--qemu", path.absolute(option.get("qemu")),
            "--build", path.absolute(option.get("build")), "--manifest-sha256", option.get("manifest-sha256"),
            "--out", path.absolute(option.get("out")), "--timeout", option.get("timeout")})
    end)
task_end()
