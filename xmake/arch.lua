OK_USER_ARCHES = {"i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"}

OK_USER_ARCH_SPECS = {
    i386 = {
        define = "OK_USER_ARCH_I386", source = "i386",
        triple = "i386-elf", qemu_system = "qemu-system-i386",
        cflags = {"-m32"}, asflags = {"-m32"}, ldflags = {"-m32"},
    },
    arm32 = {
        define = "OK_USER_ARCH_ARM32", source = "arm32",
        triple = "arm-none-eabi", qemu_system = "qemu-system-arm",
        cflags = {"-march=armv7-a", "-marm"}, asflags = {"-march=armv7-a", "-marm"}, ldflags = {"-march=armv7-a", "-marm"},
    },
    rv32 = {
        define = "OK_USER_ARCH_RV32", source = "rv32",
        triple = "riscv32-elf", qemu_system = "qemu-system-riscv32",
        cflags = {"-mcmodel=medany", "-msmall-data-limit=0"}, asflags = {"-mcmodel=medany"}, ldflags = {"-mcmodel=medany"},
    },
    mips = {
        define = "OK_USER_ARCH_MIPS", source = "mips",
        triple = "mips-elf", qemu_system = "qemu-system-mips",
        cflags = {"-march=mips32r2", "-G0", "-mno-abicalls", "-fno-pic"}, asflags = {"-march=mips32r2", "-G0", "-mno-abicalls", "-fno-pic"}, ldflags = {"-march=mips32r2", "-G0", "-mno-abicalls", "-fno-pic"},
    },
    mips64 = {
        define = "OK_USER_ARCH_MIPS64", source = "mips64",
        triple = "mips64-elf", qemu_system = "qemu-system-mips64",
        cflags = {"-march=mips64r2", "-mabi=64", "-G0", "-mno-abicalls", "-fno-pic"}, asflags = {"-march=mips64r2", "-mabi=64", "-G0", "-mno-abicalls", "-fno-pic"}, ldflags = {"-march=mips64r2", "-mabi=64", "-G0", "-mno-abicalls", "-fno-pic", "-Wl,--oformat=elf64-bigmips"},
    },
    ppc = {
        define = "OK_USER_ARCH_PPC", source = "ppc",
        triple = "powerpc-eabi", qemu_system = "qemu-system-ppc",
        cflags = {"-msoft-float", "-msdata=none"}, asflags = {"-msoft-float", "-msdata=none"}, ldflags = {"-msoft-float", "-msdata=none"},
    },
    x86_64 = {
        define = "OK_USER_ARCH_X86_64",
        source = "x86_64",
        triple = "x86_64-elf",
        qemu_system = "qemu-system-x86_64",
        cflags = {"-m64", "-mno-red-zone"},
        asflags = {"-m64"},
        ldflags = {"-no-pie", "-Wl,-z,max-page-size=0x1000"},
    },
    aarch64 = {
        define = "OK_USER_ARCH_AARCH64",
        source = "aarch64",
        triple = "aarch64-elf",
        qemu_system = "qemu-system-aarch64",
        cflags = {"-mno-outline-atomics", "-mgeneral-regs-only"},
        asflags = {},
        ldflags = {},
    },
    rv64 = {
        define = "OK_USER_ARCH_RV64",
        source = "rv64",
        triple = "riscv64-elf",
        qemu_system = "qemu-system-riscv64",
        cflags = {"-mcmodel=medany", "-msmall-data-limit=0"},
        asflags = {"-mcmodel=medany"},
        ldflags = {},
    },
    loongarch64 = {
        define = "OK_USER_ARCH_LOONGARCH64",
        source = "loongarch64",
        triple = "loongarch64-elf",
        qemu_system = "qemu-system-loongarch64",
        cflags = {"-msimd=none"},
        asflags = {"-msimd=none"},
        ldflags = {"-msimd=none"},
    },
}

function ok_user_normalize_arch(arch)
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

function ok_user_current_arch()
    return ok_user_normalize_arch(get_config("arch"))
end

function ok_user_arch_spec(arch)
    return OK_USER_ARCH_SPECS[ok_user_normalize_arch(arch)]
end

function ok_user_require_arch(arch)
    local normalized = ok_user_normalize_arch(arch)
    local spec = OK_USER_ARCH_SPECS[normalized]
    if spec == nil then
        raise("unsupported userland arch '%s'; use one of: %s",
              tostring(normalized), table.concat(OK_USER_ARCHES, ", "))
    end
    return normalized, spec
end

function ok_user_kernel_sdk()
    return path.absolute(get_config("kernel_sdk") or path.join(os.projectdir(), "..", "ObfuscationKernel", "build", "sdk", ok_user_current_arch(), get_config("mode") or "release"), os.projectdir())
end

function ok_user_kernel_uapi_include()
    return path.join(ok_user_kernel_sdk(), "include")
end

function ok_user_builddir()
    return path.join(os.projectdir(), "build", ok_user_current_arch(), get_config("mode") or "release")
end

function add_ok_user_toolchain()
    local _, spec = ok_user_require_arch(ok_user_current_arch())
    if get_config("systoolchain_dir") then
        set_toolchains("ok-user-local-cross")
    else
        set_toolchains("cross@systoolchain")
        add_packages("systoolchain")
    end
    add_defines(spec.define)
    if is_mode("release") then
        add_cxflags("-ffile-prefix-map=" .. os.projectdir() .. "=/usr/src/os",
                    "-ffile-prefix-map=" .. ok_user_kernel_sdk() .. "=/usr/src/sdk", {force = true})
    end
end

function add_ok_user_include_dirs()
    local project = os.projectdir()
    add_includedirs(
        path.join(project, "sdk", "include"),
        ok_user_kernel_uapi_include(),
        path.join(project, "lib", "okcrt", "include"),
        {public = true}
    )
end

function add_ok_user_cflags()
    local _, spec = ok_user_require_arch(ok_user_current_arch())
    add_cflags(
        "-ffreestanding",
        "-fno-builtin",
        "-fno-stack-protector",
        "-fdata-sections",
        "-ffunction-sections",
        "-Wall",
        "-Wextra",
        {force = true}
    )
    add_asflags("-ffreestanding", {force = true})
    for _, flag in ipairs(spec.cflags or {}) do
        add_cflags(flag, {force = true})
    end
    for _, flag in ipairs(spec.asflags or {}) do
        add_asflags(flag, {force = true})
    end
end

function add_ok_user_linkflags()
    if is_mode("release") then
        add_ldflags("-Wl,--strip-debug", "-Wl,--discard-all", {force = true})
    end
    if ok_user_current_arch() == "aarch64" or ok_user_current_arch() == "arm32" then
        add_ldflags("-Wl,--defsym,OK_USER_BASE=0x10000000", {force = true})
    end
    local _, spec = ok_user_require_arch(ok_user_current_arch())
    add_ldflags(
        "-nostdlib",
        "-static",
        "-Wl,-e,_start",
        "-Wl,-T," .. path.join(os.projectdir(), "lib/okcrt/user.ld"),
        "-Wl,-z,max-page-size=4096",
        "-Wl,--gc-sections",
        {force = true}
    )
    for _, flag in ipairs(spec.ldflags or {}) do
        add_ldflags(flag, {force = true})
    end
end

-- Linux stat and account creation need maintained ext4 timestamps.
function add_ok_root_timestamps(required)
    if required or get_config("packages_build") or get_config("userland_build") or
            get_config("busybox_stage") or get_config("ports_set") or get_config("shared_musl_build") then
        add_defines("OK_MAINTAINED_ROOT=1")
    end
end

-- The distribution's kernel side, linked into every image: the boot archive,
-- the driver-module and storage glue, and the kernel extension.
function add_ok_distribution_sources(project, prelinked_desktop)
    local wired = get_config("wired_nics") or "none"
    if wired ~= "none" then add_defines('OS_WIRED_NICS="' .. wired .. '"') end
    for _, name in ipairs({"archive.cpp", "archive.S", "storage.cpp", "entropy.cpp", "driver_modules.cpp",
                           "distribution.cpp"}) do
        add_files(path.join(project, "modules/boot", name))
    end
    if not prelinked_desktop then
        add_files(path.join(project, "modules/boot/extension.cpp"))
        return
    end
    -- The fixture image of the prelinked desktop (docs/GUI.md) only.
    add_files(path.join(project, "modules/system-gui/external_module.cpp"),
              path.join(project, "modules/system-gui/system_gui_runtime.cpp"))
    if is_mode("debug") then
        add_files(path.join(project, "modules/system-gui/system_gui_tests.cpp"))
    end
    add_includedirs(path.join(project, "modules/system-gui"))
end

function ok_user_run_python(batchcmds, script, args)
    local project = os.projectdir()
    local argv = {path.join(project, "tools", script)}
    for _, arg in ipairs(args) do
        table.insert(argv, arg)
    end
    batchcmds:vrunv("python3", argv)
end

if get_config("systoolchain_dir") then
    toolchain("ok-user-local-cross")
        set_kind("standalone")
        local _, spec = ok_user_require_arch(ok_user_current_arch())
        local bindir = path.join(path.absolute(get_config("systoolchain_dir"), os.projectdir()), "bin")
        set_bindir(bindir)
        on_check(function (toolchain)
            for _, tool in ipairs({"gcc", "g++", "ar", "objcopy"}) do
                assert(os.isfile(path.join(bindir, spec.triple .. "-" .. tool)),
                    "local SysToolchain is missing %s-%s in %s", spec.triple, tool, bindir)
            end
            assert(os.iorunv(path.join(bindir, spec.triple .. "-gcc"), {"-dumpmachine"}):trim() == spec.triple,
                "local SysToolchain compiler target mismatch")
            return true
        end)
        set_toolset("cc", path.join(bindir, spec.triple .. "-gcc"))
        set_toolset("cxx", path.join(bindir, spec.triple .. "-g++"))
        set_toolset("as", path.join(bindir, spec.triple .. "-gcc"))
        set_toolset("ld", path.join(bindir, spec.triple .. "-g++"))
        set_toolset("ar", path.join(bindir, spec.triple .. "-ar"))
        set_toolset("objcopy", path.join(bindir, spec.triple .. "-objcopy"))
    toolchain_end()
end
