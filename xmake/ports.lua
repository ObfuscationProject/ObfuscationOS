-- Third-party ports for the static musl userland (ports/README.md). The task
-- drives tools/ports.py with explicit inputs; it never resolves an archive,
-- toolchain or dependency build by search and never executes target code.
-- Without --toolchain it uses the configured toolchain of the configured
-- profile (--systoolchain_dir, else the pinned systoolchain package), and
-- refuses any other --arch.
task("port-build")
    set_menu {usage = "xmake port-build --name=PORT --arch=ARCH --mode=MODE (--archive=FILE | --archives=DIR) [--toolchain=DIR] --out=DIR",
        description = "Build one pinned port (musl, busybox, vim, e2fsprogs) for one profile without executing it",
        options = {
            {nil, "name", "kv", nil, "Port directory under ports/"},
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "archive", "kv", nil, "Pinned upstream source archive (checksum enforced)"},
            {nil, "archives", "kv", nil, "Directory of pinned Vim and ncurses archives"},
            {nil, "toolchain", "kv", nil, "Cross toolchain directory (default: the configured profile's toolchain)"},
            {nil, "out", "kv", nil, "New build output directory"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (ports depending on musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "Pinned MIPS64 binary128 runtime build (mips64)"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "jobs", "kv", "8", "Parallel make jobs"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/ports.py"), "build"}
        local vim = option.get("name") == "vim"
        local archive = vim and "archives" or "archive"
        if vim then
            args = {"-B", path.join(os.projectdir(), "tools/build_vim.py")}
            assert(option.get("musl-build"), "Vim requires --musl-build")
        end
        for _, name in ipairs({"name", "arch", "mode", archive, "out"}) do
            assert(option.get(name), "port-build requires --%s", name)
        end
        local toolchain = option.get("toolchain")
        if not toolchain then
            import("core.project.config")
            import("core.project.project")
            config.load()
            assert(config.get("arch") == option.get("arch"),
                "port-build without --toolchain needs --arch=%s, the configured profile (got %s)",
                tostring(config.get("arch")), option.get("arch"))
            toolchain = config.get("systoolchain_dir")
            if not toolchain then
                local systoolchain = project.required_package("systoolchain")
                assert(systoolchain, "port-build needs --toolchain or a configured systoolchain package")
                toolchain = systoolchain:installdir()
            end
        end
        for _, name in ipairs({"name", "arch", "mode", archive, "toolchain", "out", "musl-build",
                               "ppc-clang", "softfp-build", "softfp-manifest-sha256", "jobs"}) do
            local value = name == "toolchain" and toolchain or option.get(name)
            if value and not (vim and name == "name") then
                if name ~= "name" and name ~= "arch" and name ~= "mode" and name ~= "jobs" and
                        name ~= "softfp-manifest-sha256" then
                    value = path.absolute(value)
                end
                table.insert(args, "--" .. name)
                table.insert(args, value)
            end
        end
        os.execv("python3", args)
    end)
task_end()
