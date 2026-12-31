local task_arches = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}

local task_arch_specs = {
    i386 = {qemu_system = "qemu-system-i386"},
    arm32 = {qemu_system = "qemu-system-arm"},
    rv32 = {qemu_system = "qemu-system-riscv32"},
    mips = {qemu_system = "qemu-system-mips"},
    mips64 = {qemu_system = "qemu-system-mips64"},
    ppc = {qemu_system = "qemu-system-ppc"},
    x86_64 = {qemu_system = "qemu-system-x86_64"},
    aarch64 = {qemu_system = "qemu-system-aarch64"},
    rv64 = {qemu_system = "qemu-system-riscv64"},
    loongarch64 = {qemu_system = "qemu-system-loongarch64"},
}

local function task_normalize_arch(arch)
    if arch == nil or arch == "" then
        return "x86_64"
    end
    if arch == "x64" or arch == "amd64" then
        return "x86_64"
    end
    if arch == "arm64" then
        return "aarch64"
    end
    if arch == "riscv64" then
        return "rv64"
    end
    if arch == "loong64" or arch == "loongarch" then
        return "loongarch64"
    end
    return arch
end

local function task_require_arch(arch)
    local normalized = task_normalize_arch(arch)
    local spec = task_arch_specs[normalized]
    if spec == nil then
        raise("unsupported first-stage userland arch '%s'; use one of: %s",
              tostring(normalized), table.concat(task_arches, ", "))
    end
    return normalized, spec
end

local function task_builddir(config, arch, mode)
    return path.join(os.projectdir(), "build", arch or task_normalize_arch(config.get("arch")), mode or config.get("mode") or "release")
end

local function task_configure_args(config, mode, arch)
    local args = {"f", "-y", "-m", mode, "-a", arch}
    for _, name in ipairs({"systoolchain_dir", "kernel_sdk"}) do
        if config.get(name) then
            table.insert(args, "--" .. name .. "=" .. path.absolute(config.get(name)))
        end
    end
    -- A userland port build belongs to one profile; keep it only when
    -- reconfiguring that same architecture and mode.
    if arch == task_normalize_arch(config.get("arch")) and mode == (config.get("mode") or "release") then
        for _, key in ipairs({"userland_build", "vim_build", "busybox_stage", "vim_stage", "wayland_stage", "ports_set",
                              "stage_app_sdk", "stage_musl_build"}) do
            if config.get(key) then
                table.insert(args, "--" .. key .. "=" .. path.absolute(config.get(key)))
            end
        end
        for _, name in ipairs({"userland", "vim", "busybox_stage", "vim_stage", "wayland_stage", "ports_set", "stage_app_sdk"}) do
            local key = name .. "_manifest_sha256"
            if config.get(key) then table.insert(args, "--" .. key .. "=" .. config.get(key)) end
        end
    end
    if config.get("shared_musl_build") and arch == task_normalize_arch(config.get("arch")) and
            mode == (config.get("mode") or "release") then
        table.insert(args, "--shared_musl_build=" .. path.absolute(config.get("shared_musl_build")))
        table.insert(args, "--shared_musl_manifest_sha256=" .. (config.get("shared_musl_manifest_sha256") or ""))
    end
    for _, name in ipairs({"native_init_acceptance", "native_vm_acceptance", "native_udp_probe"}) do
        table.insert(args, "--" .. name .. "=" .. (config.get(name) and "y" or "n"))
    end
    -- Unset (auto) cannot be passed back explicitly, and needs no argument.
    local login = config.get("native_console_login")
    if login ~= nil then
        table.insert(args, "--native_console_login=" .. (login and "y" or "n"))
    end
    return args
end

-- Whether the journalled product image runs getty and login (xmake.lua): y,
-- or unset (auto) without startup acceptance or an alternative PID1.
local function task_login_product(config)
    local login = config.get("native_console_login")
    if login ~= nil then
        return login == true
    end
    return not (config.get("native_init_acceptance") or config.get("native_vm_acceptance") or
        config.get("native_udp_probe") or config.get("managed_init_build") or config.get("service_graph_build"))
end

-- The configured SysToolchain directory, else the resolved systoolchain
-- package's; nil when neither is available. (Description scope has no assert:
-- the on_run callers check the result.)
local function task_toolchain_dir(config, project)
    local prefix = config.get("systoolchain_dir")
    if not prefix then
        local systoolchain = project.required_package("systoolchain")
        if not systoolchain then
            return nil
        end
        prefix = systoolchain:installdir()
    end
    return path.absolute(prefix)
end

-- The explicit override, else the toolchain's QEMU, or nil.
local function task_qemu(config, project, spec, explicit)
    if explicit then
        return path.absolute(explicit)
    end
    local prefix = task_toolchain_dir(config, project)
    return prefix and path.join(prefix, "bin", spec.qemu_system)
end

task("toolchain-dir")
    set_menu {
        usage = "xmake toolchain-dir",
        description = "Print the SysToolchain directory of the configured profile, for the options that need an explicit one",
        options = {}
    }
    on_run(function ()
        import("core.project.config")
        import("core.project.project")
        config.load()
        local prefix = task_toolchain_dir(config, project)
        assert(prefix, "no SysToolchain: configure a profile (xmake f) first")
        print("%s", prefix)
    end)
task_end()

task("arch-matrix")
    set_menu {
        usage = "xmake arch-matrix [-m MODE]",
        description = "Build sysroot and apps for every first-stage userland architecture",
        options = {
            {"m", "check-mode", "kv", nil, "Build mode used for the matrix"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        config.load()

        if config.get("kernel_sdk") then
            raise("arch-matrix requires the default per-architecture SDK layout; a single --kernel_sdk override cannot represent ten architectures")
        end
        if config.get("systoolchain_dir") then
            local bindir = path.join(path.absolute(config.get("systoolchain_dir")), "bin")
            for _, triple in ipairs({"i386-elf", "x86_64-elf", "aarch64-elf", "arm-none-eabi", "riscv64-elf", "riscv32-elf", "loongarch64-elf", "mips-elf", "mips64-elf", "powerpc-eabi"}) do
                assert(os.isfile(path.join(bindir, triple .. "-gcc")),
                    "arch-matrix local toolchain must contain all ten compilers; missing %s-gcc", triple)
            end
        end

        local current_arch = task_normalize_arch(config.get("arch") or "x86_64")
        local current_mode = config.get("mode") or "release"
        local mode = option.get("check-mode") or current_mode
        local failed = {}

        for _, arch in ipairs(task_arches) do
            task_require_arch(arch)
            print(string.format("[arch-matrix] %s (%s)", arch, mode))
            local config_code = os.execv("xmake", task_configure_args(config, mode, arch), {try = true})
            local sysroot_code = config_code == 0 and os.execv("xmake", {"-y", "-b", "sysroot"}, {try = true}) or config_code
            local apps_code = sysroot_code == 0 and os.execv("xmake", {"-y", "-b", "apps"}, {try = true}) or sysroot_code
            if config_code ~= 0 or sysroot_code ~= 0 or apps_code ~= 0 then
                table.insert(failed, arch)
            end
        end

        os.execv("xmake", task_configure_args(config, current_mode, current_arch))
        if #failed > 0 then
            raise("arch matrix failed for: %s", table.concat(failed, ", "))
        end
    end)
task_end()

task("distro-test")
    set_menu {
        usage = "xmake distro-test [-k KERNEL] [--no-qemu]",
        description = "Run userland, image, UAPI, SDK, and QEMU distro smoke tests",
        options = {
            {"k", "kernel", "kv", nil, "Explicit kernel image override (otherwise build distro_image from the selected SDK)"},
            {"m", "check-mode", "kv", nil, "Build mode used for userland images"},
            {nil, "timeout", "kv", "20", "QEMU timeout in seconds"},
            {nil, "no-qemu", "k", nil, "Skip QEMU distro smoke tests"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        config.load()

        local current_arch = task_normalize_arch(config.get("arch") or "x86_64")
        local current_mode = config.get("mode") or "release"
        local mode = option.get("check-mode") or current_mode
        local failed = {}

        local function checked(label, args)
            print("[distro-test] " .. label)
            local code = os.execv("xmake", args, {try = true})
            if code ~= 0 then
                table.insert(failed, label)
            end
            return code
        end

        local restore_args = task_configure_args(config, current_mode, current_arch)
        local acceptance_args = task_configure_args(config, mode, current_arch)
        if mode == "debug" then
            for i, arg in ipairs(acceptance_args) do
                if arg:find("--native_init_acceptance=", 1, true) == 1 then
                    acceptance_args[i] = "--native_init_acceptance=y"
                elseif arg == "--native_console_login=y" then
                    -- Acceptance images keep the maintenance console.
                    acceptance_args[i] = "--native_console_login=n"
                end
            end
        end
        local configured = checked("configure", acceptance_args)
        if configured ~= 0 then
            os.execv("xmake", restore_args)
            raise("distro-test configuration failed")
        end
        checked("distro_image", {"-y", "-b", "distro_image"})
        checked("kernel-sdk-check", {"-y", "-b", "kernel-sdk-check"})
        checked("uapi-test", {"-y", "-b", "uapi-test"})
        checked("libc-test", {"-y", "-b", "libc-test"})
        checked("rootfs-simplefs", {"-y", "-b", "rootfs-simplefs"})
        checked("rootfs-ext4", {"-y", "-b", "rootfs-ext4"})

        if not option.get("no-qemu") then
            local kernel = option.get("kernel") or path.join(task_builddir(config, current_arch, mode), "distro", "kernel.bin")
            if not os.isfile(kernel) then
                table.insert(failed, "qemu-distro")
                print("[distro-test] qemu-distro skipped: kernel image not found")
            else
                local simplefs_args = {
                    "qemu-distro", "--fs=simplefs", "-k", kernel, "--timeout=" .. (option.get("timeout") or "20")
                }
                local ext4_args = {
                    "qemu-distro", "--fs=ext4", "-k", kernel, "--timeout=" .. (option.get("timeout") or "20")
                }
                if mode == "debug" then
                    table.insert(simplefs_args, "--require-native")
                    table.insert(ext4_args, "--require-native")
                end
                checked("qemu-distro simplefs", simplefs_args)
                checked("qemu-distro ext4", ext4_args)
            end
        end

        os.execv("xmake", restore_args)
        if #failed > 0 then
            raise("distro test failed for: %s", table.concat(failed, ", "))
        end
    end)
task_end()

task("qemu-distro")
    set_menu {
        usage = "xmake qemu-distro --fs=<simplefs|ext4|ext4-journalled|release>",
        description = "Run the external kernel with an ObfuscationOS rootfs image",
        options = {
            {"f", "fs", "kv", "simplefs", "Root filesystem image: simplefs, ext4, ext4-journalled or release (ext4)"},
            {"k", "kernel", "kv", nil, "Explicit kernel image override (otherwise build distro_image from the selected SDK)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable override"},
            {nil, "timeout", "kv", "20", "QEMU timeout in seconds"},
            {nil, "display", "kv", "none", "QEMU display backend: none or sdl"},
            {nil, "storage", "kv", "virtio", "Root disk controller (virtio, nvme, ahci)"},
            {nil, "sound", "kv", nil, "Virtio sound backend on QEMU 8.2+ (none, sdl, ...)"},
            {nil, "sound-wav", "kv", nil, "Capture Virtio sound in a WAV file"},
            {nil, "smp", "kv", "1", "QEMU vCPUs; above 1 requires the kernel's OK_SMP hardware report to fit them"},
            {nil, "persist", "k", nil, "Reuse the ext4 disk and preserve guest writes"},
            {nil, "require-native", "k", nil, "Select and require explicit native init/timer acceptance"},
            {nil, "interactive", "k", nil, "Keep QEMU running until the window/process exits"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        if config.get("native_console_login") == true and option.get("require-native") then
            raise("native_console_login=y cannot run startup acceptance before authentication")
        end
        if option.get("fs") == "release" and option.get("require-native") then
            raise("the release image omits the acceptance programs that --require-native runs")
        end
        if option.get("require-native") and not (config.get("native_init_acceptance") or
                config.get("native_vm_acceptance") or config.get("native_udp_probe")) then
            -- Re-pass the saved toolchain/SDK options: a partial `xmake f` evaluates
            -- the description scope without them and resolves (and builds) the
            -- systoolchain package instead of using the configured local directory.
            local argv = task_configure_args(config, config.get("mode") or "release",
                                             task_normalize_arch(config.get("arch")))
            local prefix = "--native_init_acceptance="
            for i, a in ipairs(argv) do
                if a:sub(1, #prefix) == prefix then argv[i] = prefix .. "y" end
            end
            os.execv("xmake", argv)
            config.load()
        end
        local fs = option.get("fs") or "simplefs"
        if fs ~= "simplefs" and fs ~= "ext4" and fs ~= "ext4-journalled" and fs ~= "release" then
            raise("unsupported fs: %s", fs)
        end
        -- With y every image runs login; with auto only the journalled product
        -- image does, and the other images keep the maintenance console.
        local login = task_login_product(config) and
            (fs == "ext4-journalled" or config.get("native_console_login") == true)
        if login and fs ~= "ext4-journalled" then
            raise("native_console_login=y runs login on every image and requires --fs=ext4-journalled " ..
                  "--interactive; leave it unset (auto) to boot this image with the maintenance console")
        end
        if login and not option.get("interactive") then
            raise("the journalled image runs getty and login and requires --interactive; configure " ..
                  "--native_console_login=n for a maintenance journalled image")
        end
        local images = {
            simplefs = {"rootfs-simplefs", "rootfs.simplefs.img"},
            ext4 = {"rootfs-ext4", "rootfs.ext4.img"},
            ["ext4-journalled"] = {"rootfs-ext4-journalled", "rootfs.ext4-journalled.img"},
            release = {"rootfs-release", "rootfs.release.img"},
        }
        local image_target = images[fs][1]
        if login then images[fs][2] = "rootfs.login.ext4-journalled.img" end
        local image = path.join(task_builddir(config), images[fs][2])
        local persist = option.get("persist") or login
        if persist and fs == "simplefs" then raise("--persist requires an ext4 filesystem") end
        if not persist or not os.isfile(image) then
            os.execv("xmake", {"-y", "-b", image_target})
        end

        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        local project_dir = os.projectdir()
        local kernel = option.get("kernel")
        if not kernel then
            os.execv("xmake", {"-y", "-b", "distro_image"})
            kernel = path.join(task_builddir(config), "distro", "kernel.bin")
        end
        if login then
            os.execv("python3", {"-B", path.join(project_dir, "tools", "console_login_disk.py"),
                "--image", image, "--root", path.join(task_builddir(config), "rootfs-login")})
        end

        local args = {
            path.join(project_dir, "scripts", "qemu_distro.py"),
            "--qemu", qemu,
            "--arch", arch,
            "--kernel", kernel,
            "--rootfs", image,
            "--fs", fs,
            "--timeout", option.get("timeout") or "20",
            "--display", option.get("display") or "none",
        }
        for _, name in ipairs({"storage", "sound", "sound-wav"}) do
            if option.get(name) then
                table.insert(args, "--" .. name)
                table.insert(args, option.get(name))
            end
        end
        if option.get("interactive") then
            table.insert(args, "--interactive")
        end
        if persist then
            table.insert(args, "--persist")
        end
        local smp = option.get("smp") or "1"
        if smp ~= "1" then
            table.insert(args, "--smp")
            table.insert(args, smp)
        end
        if option.get("require-native") then
            table.insert(args, "--require-native")
            -- Native PPC ELF admission exists only for the measured e500v2
            -- single-CPU profile; without it startup is refused by design.
            if arch == "ppc" then
                table.insert(args, "--native-profile")
            end
        end
        os.execv("python3", args)
    end)
task_end()

task("tty-sessions-test")
    set_menu {
        usage = "xmake tty-sessions-test [--out=DIR]",
        description = "Run the native TTY/session/job-control probe in QEMU for the configured profile",
        options = {
            {nil, "out", "kv", nil, "New output directory (default build/<arch>/<mode>/tty-sessions, replaced)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable override"},
            {nil, "runs", "kv", "2", "Probe runs in one boot"},
            {nil, "timeout", "kv", "300", "Seconds for the boot and for each run"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        local mode = config.get("mode") or "release"
        if config.get("native_console_login") == true then
            raise("native_console_login=y makes getty the console service of every image; the TTY probe needs the maintenance oksh console")
        end
        -- Startup acceptance (which `qemu-distro --require-native` leaves
        -- configured) runs posix-check and the shell pipeline before the
        -- maintenance shell; the probe needs only that shell.
        local acceptance = {"native_init_acceptance", "native_vm_acceptance", "native_udp_probe"}
        for _, name in ipairs(acceptance) do
            if config.get(name) then
                print("[tty-sessions] reconfiguring %s/%s without native startup acceptance", arch, mode)
                local argv = task_configure_args(config, mode, arch)
                for i, a in ipairs(argv) do
                    for _, option_name in ipairs(acceptance) do
                        local prefix = "--" .. option_name .. "="
                        if a:sub(1, #prefix) == prefix then argv[i] = prefix .. "n" end
                    end
                end
                os.execv("xmake", argv)
                config.load()
                break
            end
        end
        local out = option.get("out")
        if out then
            out = path.absolute(out)
        else
            out = path.join(task_builddir(config), "tty-sessions")
            os.tryrm(out)
        end
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        os.execv("python3", {"-B", path.join(os.projectdir(), "scripts", "test_tty_sessions.py"),
            "--arch", arch, "--mode", mode, "--qemu", qemu,
            "--out", out, "--runs", option.get("runs") or "2", "--timeout", option.get("timeout") or "300"},
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("musl-shell-test")
    set_menu {
        usage = "xmake musl-shell-test [--out=DIR] [--suite-plan=FILE]",
        description = "Run the musl sh acceptance and the BusyBox gate suite in QEMU on the configured userland image",
        options = {
            {nil, "out", "kv", nil, "New receipt directory (default build/<arch>/<mode>/musl-shell, replaced)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable override"},
            {nil, "suite-plan", "kv", "ports/busybox/testsuite-gate.txt", "BusyBox suite plan with its reviewed failures"},
            {nil, "timeout", "kv", "300", "Seconds for the boot and each step; the suite gets 20 times this"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        local mode = config.get("mode") or "release"
        if not (config.get("userland_build") or config.get("busybox_stage") or config.get("ports_set")) then
            raise("musl-shell-test needs an image staged with BusyBox, Vim and their manifest pins")
        end
        if config.get("native_console_login") == true then
            raise("native_console_login=y makes getty the console service of every image; the gate needs the maintenance oksh console")
        end
        -- The full-profile ext4 root and the kernel that mounts it with
        -- maintained timestamps; both rebuild only when their inputs changed.
        os.execv("xmake", {"-y", "-b", "distro_image"})
        os.execv("xmake", {"-y", "-b", "rootfs-ext4"})
        local out = option.get("out")
        if out then
            out = path.absolute(out)
        else
            out = path.join(task_builddir(config), "musl-shell")
            os.tryrm(out)
        end
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        local plan = path.absolute(option.get("suite-plan") or "ports/busybox/testsuite-gate.txt", os.projectdir())
        os.execv("python3", {"-B", path.join(os.projectdir(), "scripts", "test_musl_shell.py"),
            "--arch", arch, "--qemu", qemu,
            "--kernel", path.join(task_builddir(config), "distro", "kernel.bin"),
            "--rootfs", path.join(task_builddir(config), "rootfs.ext4.img"),
            "--suite-plan", plan, "--out", out, "--timeout", option.get("timeout") or "300"},
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("shared-musl-test")
    set_menu {
        usage = "xmake shared-musl-test [--out=DIR]",
        description = "Run the dynamic musl guest programs (ld.so, dlopen, TLS, threads, cancellation) in QEMU",
        options = {
            {nil, "out", "kv", nil, "New receipt directory (default build/<arch>/<mode>/shared-musl, replaced)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable override"},
            {nil, "timeout", "kv", "300", "Seconds for the boot and each program"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        if not config.get("shared_musl_build") then
            raise("shared-musl-test needs an image staged with --shared_musl_build and --shared_musl_manifest_sha256")
        end
        if config.get("native_console_login") == true then
            raise("native_console_login=y makes getty the console service of every image; the test needs the maintenance oksh console")
        end
        os.execv("xmake", {"-y", "-b", "distro_image"})
        os.execv("xmake", {"-y", "-b", "rootfs-ext4"})
        local out = option.get("out")
        if out then
            out = path.absolute(out)
        else
            out = path.join(task_builddir(config), "shared-musl")
            os.tryrm(out)
        end
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        os.execv("python3", {"-B", path.join(os.projectdir(), "scripts", "test_shared_musl_guest.py"),
            "--arch", arch, "--qemu", qemu,
            "--kernel", path.join(task_builddir(config), "distro", "kernel.bin"),
            "--rootfs", path.join(task_builddir(config), "rootfs.ext4.img"),
            "--shared-build", path.absolute(config.get("shared_musl_build")),
            "--out", out, "--timeout", option.get("timeout") or "300"},
            {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

-- Not in CI: the journalled image needs the pinned Linux activation image.
task("getty-login-test")
    set_menu {
        usage = "xmake getty-login-test [--out=DIR]",
        description = "Drive getty, login and oksh job control over serial on the journalled login image in QEMU",
        options = {
            {nil, "out", "kv", nil, "New output directory (default build/<arch>/<mode>/getty-login, replaced)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable override"},
            {nil, "timeout", "kv", "300", "Seconds for the boot and each step without a password derivation"},
            {nil, "no-second-boot", "k", nil, "Skip the second boot of the same disk"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        local mode = config.get("mode") or "release"
        if not task_login_product(config) then
            raise("the login lane needs getty and login on the journalled image: leave native_console_login " ..
                  "unset (auto) or y, without startup acceptance or an alternative PID1")
        end
        local linux, linux_sha256 = config.get("linux_journal_image"), config.get("linux_journal_image_sha256")
        if not (linux and linux_sha256) then
            raise("the login lane needs --linux_journal_image and --linux_journal_image_sha256")
        end
        local out = option.get("out")
        if out then
            out = path.absolute(out)
        else
            out = path.join(task_builddir(config), "getty-login")
            os.tryrm(out)
        end
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        local argv = {"-B", path.join(os.projectdir(), "scripts", "test_getty_login.py"),
            "--arch", arch, "--mode", mode, "--qemu", qemu, "--out", out,
            "--linux-image", path.absolute(linux), "--linux-image-sha256", linux_sha256,
            "--timeout", option.get("timeout") or "300", "--ordinary"}
        if option.get("no-second-boot") then
            table.insert(argv, "--no-second-boot")
        end
        os.execv("python3", argv, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
task_end()

task("qemu-desktop")
    set_menu {
        usage = "xmake qemu-desktop [--smp=1] [--size=1024x768] [--fresh]",
        description = "Build the desktop image and run it in a window; the machine keeps its disk between runs",
        options = {
            {nil, "smp", "kv", "1", "Number of guest CPUs"},
            {nil, "size", "kv", "1024x768", "Screen size: 800x600, 1024x768, 1280x720, 1280x800, 1366x768, 1600x900, 1920x1080"},
            {nil, "memory", "kv", nil, "RAM, such as 1024M (default: 512M on most profiles)"},
            {nil, "fresh", "k", nil, "Start over with a new disk; accounts and documents on the old one are lost"},
            {nil, "disk", "kv", nil, "The machine's disk (default build/<arch>/<mode>/desktop-disk.img)"},
            {nil, "qemu", "kv", nil, "Explicit QEMU executable, such as one with user networking"},
            {nil, "display", "kv", "sdl", "QEMU display backend"},
            {nil, "storage", "kv", "virtio", "Root disk controller (virtio, nvme, ahci)"},
            {nil, "sound", "kv", nil, "Virtio sound backend on QEMU 8.2+ (none, sdl, ...)"},
            {nil, "sound-wav", "kv", nil, "Capture Virtio sound in a WAV file"},
            {nil, "no-network", "k", nil, "No network card"},
            {nil, "text-console", "k", nil, "A second window with the kernel's text console"}
        }
    }
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        config.load()
        local arch, spec = task_require_arch(config.get("arch") or "x86_64")
        for _, name in ipairs({"compositor_build", "desktop_build", "userland_build", "vim_build", "systoolchain_dir"}) do
            local stage = ({userland_build = "busybox_stage", vim_build = "vim_stage"})[name]
            if not (config.get(name) or (stage and (config.get(stage) or config.get("ports_set")))) then
                raise("this configuration has no desktop: --%s is not set (docs/RUNNING_THE_DESKTOP.md)", name)
            end
        end
        local qemu = task_qemu(config, project, spec, option.get("qemu"))
        assert(qemu and os.isfile(qemu), "QEMU executable is missing: %s", tostring(qemu))
        os.execv("xmake", {"-y", "-b", "distro_image"})
        os.execv("xmake", {"-y", "-b", "rootfs-desktop"})
        local build = task_builddir(config)
        local args = {"-B", path.join(os.projectdir(), "scripts", "qemu_desktop.py"), "--arch", arch, "--qemu", qemu,
            "--kernel", path.join(build, "distro", "kernel.bin"),
            "--rootfs", path.join(build, "rootfs.desktop.img"),
            "--smp", option.get("smp") or "1",
            "--disk", option.get("disk") or path.join(build, "desktop-disk.img"),
            "--size", option.get("size") or "1024x768", "--display", option.get("display") or "sdl"}
        if option.get("memory") then
            table.insert(args, "--memory")
            table.insert(args, option.get("memory"))
        end
        for _, name in ipairs({"storage", "sound", "sound-wav"}) do
            if option.get(name) then
                table.insert(args, "--" .. name)
                table.insert(args, option.get(name))
            end
        end
        for _, flag in ipairs({"fresh", "no-network", "text-console"}) do
            if option.get(flag) then table.insert(args, "--" .. flag) end
        end
        os.execv("python3", args)
    end)
task_end()
