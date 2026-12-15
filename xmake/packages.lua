-- WT3.4 packages (decision 0005, docs/PACKAGES.md): the package manager `pkg`
-- and the gate repositories, built by tools/build_packages.py and staged
-- into the full and release trees when configured with --packages_build
-- (rootfs-stage, tools/stage_rootfs.py). Default images are unchanged.
for _, name in ipairs({"packages_build", "packages_manifest_sha256"}) do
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
            {nil, "key", "kv", nil, "Existing okpkg.py keygen directory (default: a new key)"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local args = {"-B", path.join(os.projectdir(), "tools/build_packages.py")}
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "out"}) do
            assert(option.get(name), "packages-build requires --%s", name)
        end
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build",
                               "softfp-manifest-sha256", "key", "out"}) do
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
