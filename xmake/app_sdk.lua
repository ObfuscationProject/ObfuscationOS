task("app-sdk")
    set_menu {usage = "xmake app-sdk --arch=ARCH --mode=MODE --kernel-sdk=DIR --toolchain=DIR --musl-build=DIR --desktop-build=DIR --desktop-manifest-sha256=HEX --out=DIR",
        description = "Export the musl application SDK with optional hosted C++",
        options = {
            {nil, "arch", "kv", nil, "Target architecture"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "kernel-sdk", "kv", nil, "Kernel SDK used for the native desktop"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory"},
            {nil, "musl-build", "kv", nil, "Static musl build"},
            {nil, "desktop-build", "kv", nil, "Native desktop build"},
            {nil, "desktop-manifest-sha256", "kv", nil, "Pinned native desktop manifest"},
            {nil, "ppc-clang", "kv", nil, "Linux Clang frontend for ppc"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Pinned MIPS64 runtime manifest"},
            {nil, "libstdcxx-build", "kv", nil, "Hosted libstdc++ build (also supply shared musl and both pins)"},
            {nil, "libstdcxx-manifest-sha256", "kv", nil, "Pinned libstdc++ manifest"},
            {nil, "shared-build", "kv", nil, "Shared musl used to build libstdc++"},
            {nil, "shared-manifest-sha256", "kv", nil, "Pinned shared musl manifest"},
            {nil, "out", "kv", nil, "New SDK directory"}
        }}
    on_run(function ()
        import("core.base.option")
        local argv = {"-B", path.join(os.projectdir(), "tools", "export_app_sdk.py")}
        for _, name in ipairs({"arch", "mode", "kernel-sdk", "toolchain", "musl-build", "desktop-build",
                               "desktop-manifest-sha256", "ppc-clang", "softfp-build", "softfp-manifest-sha256",
                               "libstdcxx-build", "libstdcxx-manifest-sha256", "shared-build",
                               "shared-manifest-sha256", "out"}) do
            if option.get(name) then
                table.insert(argv, "--" .. name)
                table.insert(argv, option.get(name))
            end
        end
        os.execv("python3", argv)
    end)
task_end()
