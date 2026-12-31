-- WT3.3 desktop applications (docs/DESKTOP_APPS.md): FreeType, HarfBuzz, the
-- okgui toolkit, wlterm and wledit built by tools/build_desktop.py, the font
-- subsets, and the hosted model test. With --desktop_build (and the
-- compositor build) the full maintenance tree, and so rootfs-ext4, carries
-- them (xmake/targets.lua); default images are unchanged.
for _, name in ipairs({"desktop_build", "desktop_manifest_sha256"}) do
    option(name)
        set_showmenu(true)
        set_description("Explicit admitted desktop applications build input: " .. name)
    option_end()
end

-- The python3 arguments for a tool. The caller's on_run scope imports `option`
-- and runs them: neither import nor os.execv exists in this file's scope.
local function desktop_tool_arguments(option, tool, command, names, absolute)
    local args = {"-B", path.join(os.projectdir(), tool)}
    if command then table.insert(args, command) end
    for _, name in ipairs(names) do
        local value = option.get(name)
        if value == true then
            table.insert(args, "--" .. name)
        elseif value then
            table.insert(args, "--" .. name)
            table.insert(args, absolute[name] and path.absolute(value) or value)
        end
    end
    return args
end

task("desktop-fonts")
    set_menu {usage = "xmake desktop-fonts --archives=DIR --out=DIR",
        description = "Subset the pinned Noto fonts with a host build of the pinned HarfBuzz's hb-subset",
        options = {
            {nil, "archives", "kv", nil, "Directory with the pinned harfbuzz, noto-sans and noto-sans-mono-cjk files"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        assert(option.get("archives") and option.get("out"), "desktop-fonts requires --archives and --out")
        os.execv("python3", desktop_tool_arguments(option, "tools/build_desktop.py", "fonts",
            {"archives", "out"}, {archives = true, out = true}),
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("desktop-build")
    set_menu {usage = "xmake desktop-build --arch=ARCH --mode=MODE --musl-build=DIR --toolchain=DIR [--backend=wayland --scanner=DIR | --backend=native --kernel-sdk=DIR] --archives=DIR --fonts=DIR --fonts-manifest-sha256=HEX --out=DIR",
        description = "Build the Wayland or native desktop for one musl profile without executing them",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build (xmake port-build --name=musl)"},
            {nil, "toolchain", "kv", nil, "Explicit cross toolchain directory (the one that built musl)"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build (required on mips64)"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "backend", "kv", "wayland", "Window backend (wayland or native)"},
            {nil, "kernel-sdk", "kv", nil, "Kernel SDK for the native backend"},
            {nil, "ports-set", "kv", nil, "Explicit ObfuscationPorts release set directory"},
            {nil, "ports-set-manifest-sha256", "kv", nil, "Exact release set manifest SHA-256"},
            {nil, "wayland-stage", "kv", nil, "Explicit target Wayland library stage"},
            {nil, "wayland-stage-manifest-sha256", "kv", nil, "Exact Wayland stage manifest SHA-256"},
            {nil, "stage-app-sdk", "kv", nil, "Application SDK that produced the stage"},
            {nil, "stage-app-sdk-manifest-sha256", "kv", nil, "Exact application SDK manifest SHA-256"},
            {nil, "scanner", "kv", nil, "Host wayland-scanner build (tools/build_compositor.py scanner)"},
            {nil, "archives", "kv", nil, "Directory with the pinned archives"},
            {nil, "fonts", "kv", nil, "Font subsets (xmake desktop-fonts)"},
            {nil, "fonts-manifest-sha256", "kv", nil, "Exact font manifest hash"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"arch", "mode", "musl-build", "toolchain", "archives", "fonts",
                               "fonts-manifest-sha256", "out"}) do
            assert(option.get(name), "desktop-build requires --%s", name)
        end
        local absolute = {["musl-build"] = true, toolchain = true, ["ppc-clang"] = true, ["softfp-build"] = true,
                          ["kernel-sdk"] = true, scanner = true, archives = true, fonts = true, out = true,
                          ["ports-set"] = true, ["wayland-stage"] = true, ["stage-app-sdk"] = true}
        os.execv("python3", desktop_tool_arguments(option, "tools/build_desktop.py", "build",
            {"arch", "mode", "musl-build", "toolchain", "ppc-clang", "softfp-build", "softfp-manifest-sha256",
             "ports-set", "ports-set-manifest-sha256", "wayland-stage", "wayland-stage-manifest-sha256", "stage-app-sdk", "stage-app-sdk-manifest-sha256",
             "backend", "kernel-sdk", "scanner", "archives", "fonts", "fonts-manifest-sha256", "out"}, absolute),
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("desktop-host-test")
    set_menu {usage = "xmake desktop-host-test --archives=DIR --fonts=DIR [--backend=wayland --scanner=DIR | --backend=native --kernel-sdk=DIR] --output=DIR [--sanitize]",
        description = "Run the Wayland desktop tests or the native window service model on the host",
        options = {
            {nil, "archives", "kv", nil, "Directory with the pinned archives"},
            {nil, "fonts", "kv", nil, "Font subsets (xmake desktop-fonts)"},
            {nil, "backend", "kv", "wayland", "Window backend (wayland or native)"},
            {nil, "kernel-sdk", "kv", nil, "Kernel SDK for the native backend"},
            {nil, "scanner", "kv", nil, "Host wayland-scanner build"},
            {nil, "output", "kv", nil, "New evidence directory"},
            {nil, "sanitize", "k", nil, "Build with ASan and UBSan"}
        }}
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"archives", "fonts", "output"}) do
            assert(option.get(name), "desktop-host-test requires --%s", name)
        end
        os.execv("python3", desktop_tool_arguments(option, "tests/desktop/run_host_tests.py", nil,
            {"archives", "fonts", "backend", "kernel-sdk", "scanner", "output", "sanitize"},
            {archives = true, fonts = true, ["kernel-sdk"] = true, scanner = true, output = true}),
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("native-ime-host-test")
    set_menu {usage = "xmake native-ime-host-test --kernel-sdk=DIR [--sanitize] [--model-sockets]",
        description = "Hosted native text input tests with a debug x86_64 Kernel SDK",
        options = {
            {nil, "kernel-sdk", "kv", nil, "Exported debug x86_64 Kernel SDK"},
            {nil, "model-sockets", "k", nil, "Model restricted socket calls in a sandbox"},
            {nil, "sanitize", "k", nil, "Build with ASan and UBSan"}
        }}
    on_run(function ()
        import("core.base.option")
        assert(option.get("kernel-sdk"), "native-ime-host-test requires --kernel-sdk")
        os.execv("python3", desktop_tool_arguments(option, "tests/desktop/native_ime.py", nil,
            {"kernel-sdk", "sanitize", "model-sockets"}, {["kernel-sdk"] = true}))
    end)
task_end()

task("native-ime-build")
    set_menu {usage = "xmake native-ime-build --arch=ARCH --mode=MODE --kernel-sdk=DIR --musl-build=DIR --toolchain=DIR --out=DIR",
        description = "Build the native text input archive and pinyin engine for one musl profile",
        options = {
            {nil, "arch", "kv", nil, "Architecture profile"},
            {nil, "mode", "kv", nil, "debug or release"},
            {nil, "kernel-sdk", "kv", nil, "Exported Kernel SDK for this profile"},
            {nil, "musl-build", "kv", nil, "Admitted static musl build"},
            {nil, "toolchain", "kv", nil, "Toolchain that built musl"},
            {nil, "ppc-clang", "kv", nil, "Pinned Linux-targeted Clang frontend (ppc)"},
            {nil, "softfp-build", "kv", nil, "MIPS64 binary128 runtime build"},
            {nil, "softfp-manifest-sha256", "kv", nil, "Exact soft-fp manifest hash"},
            {nil, "out", "kv", nil, "New output directory"}
        }}
    on_run(function ()
        import("core.base.option")
        for _, name in ipairs({"arch", "mode", "kernel-sdk", "musl-build", "toolchain", "out"}) do
            assert(option.get(name), "native-ime-build requires --%s", name)
        end
        local absolute = {["kernel-sdk"] = true, ["musl-build"] = true, toolchain = true, out = true,
                          ["ppc-clang"] = true, ["softfp-build"] = true}
        os.execv("python3", desktop_tool_arguments(option, "tools/build_native_ime.py", nil,
            {"arch", "mode", "kernel-sdk", "musl-build", "toolchain", "ppc-clang", "softfp-build",
             "softfp-manifest-sha256", "out"}, absolute))
    end)
task_end()

task("native-session-host-test")
    set_menu {usage = "xmake native-session-host-test --desktop=DIR --host=DIR --kernel-sdk=DIR",
        description = "Run the native desktop programs, pinyin and a Wayland client on one modeled seat",
        options = {
            {nil, "desktop", "kv", nil, "Native desktop host build"},
            {nil, "host", "kv", nil, "Compositor host build with wlgrow"},
            {nil, "kernel-sdk", "kv", nil, "Same Kernel SDK as the native host build"}
        }}
    on_run(function ()
        import("core.base.option")
        local names = {"desktop", "host", "kernel-sdk"}
        for _, name in ipairs(names) do
            assert(option.get(name), "native-session-host-test requires --%s", name)
        end
        os.execv("python3", desktop_tool_arguments(option, "tests/desktop/native_session.py", nil,
            names, {desktop = true, host = true, ["kernel-sdk"] = true}))
    end)
task_end()
