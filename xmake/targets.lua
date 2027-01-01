local app_names = {"init", "oksh", "posix-check", "udp-probe", "hello", "cat", "ls", "stat", "mkdir", "rm", "mv", "ln", "pwd", "whoami", "uname", "uptime", "touch", "settings", "tasks", "notes", "about", "sync", "kmodload", "service-ctl", "logd", "logger", "timed", "timectl", "mountctl", "resolved", "resolvectl", "chcpu", "seatprobe", "seatd", "seatctl", "seatclient", "devd", "devctl", "sessiond", "sessionctl", "admind"}

local arch, arch_spec = ok_user_require_arch(ok_user_current_arch())
local project = os.projectdir()
local kernel_uapi_include = ok_user_kernel_uapi_include()
local run_python = ok_user_run_python
local build = ok_user_builddir()
local sdk = ok_user_kernel_sdk()
local mode = get_config("mode") or "release"

-- native_console_login (xmake.lua): y (true) puts getty and login on every
-- tree; unset (auto) only on the journalled product image (the rootfs-login
-- tree), and only when nothing runs before authentication; n (false) nowhere.
local startup_acceptance = get_config("native_init_acceptance") or get_config("native_vm_acceptance") or
    get_config("native_udp_probe")
local login_everywhere = get_config("native_console_login") == true
-- rootfs-desktop, the distribution image: the graphical session when it is
-- asked for (y) or, unset, when its three builds are configured; "stand-ins"
-- for scripts/test_desktop_services.py; false: a console login that says that
-- the image has no desktop.
local desktop_session = get_config("desktop_session")
if desktop_session == nil then
    desktop_session = get_config("compositor_build") and get_config("desktop_build") and
        (get_config("userland_build") or get_config("busybox_stage") or get_config("ports_set")) and true or false
end
-- The stand-in compositor speaks OKCOMP1 on /run/wayland/control.
local desktop_native = desktop_session ~= "stand-ins" and get_config("desktop_backend") == "native"
local login_product = login_everywhere or (get_config("native_console_login") == nil and not startup_acceptance and
    not get_config("managed_init_build") and not get_config("service_graph_build"))

local function add_sdk_identity(target)
    if os.getenv("OK_STARTUP_TRACE") == "1" then target:add("defines", "OK_STARTUP_TRACE=1") end
    -- A downloaded/relocated SDK may preserve timestamps older than existing
    -- objects. Bind the compile signature to content, not file modification time.
    target:add("defines", "OK_KERNEL_SDK_FINGERPRINT_" .. hash.sha256(path.join(sdk, "manifest.json")))
end

target("okcrt")
    set_kind("static")
    set_filename("libokcrt.a")
    set_targetdir(path.join(build, "lib"))
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(function (target)
        add_sdk_identity(target)
        local limits = os.iorunv("python3", {"-B", path.join(project, "tools/kernel_sdk.py"), "limits",
            "--sdk", sdk, "--arch", arch, "--mode", mode})
        for define in limits:gmatch("%S+") do
            target:add("defines", define, {public = true})
        end
    end)
    add_deps("kernel-sdk-check")
    add_files(path.join(project, "lib", "okcrt", "src", "*.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "syscall.S"))
    add_ok_user_cflags()
target_end()

-- Pure account policy is built separately until durable login is admitted.
target("account-policy")
    set_kind("static")
    set_default(false)
    set_filename("libokaccounts.a")
    set_targetdir(path.join(build, "lib"))
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_deps("kernel-sdk-check")
    add_files(path.join(project, "apps", "login", "password.c"))
    add_files(path.join(project, "apps", "login", "accounts.c"))
    add_ok_user_cflags()
target_end()

-- Selected by the explicit persistent console profile; maintenance stays separate.
target("app-login")
    set_kind("binary")
    set_default(false)
    set_filename("login.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "apps", "login", "*.c"))
    -- login registers its session with sessiond (apps/login/register.c).
    add_files(path.join(project, "apps", "session", "session.c"),
              path.join(project, "apps", "seat", "seat_protocol.c"),
              path.join(project, "apps", "seat", "seat_transport.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

-- The login profile's PID1 console service: runs login on a devpts session.
target("app-getty")
    set_kind("binary")
    set_default(false)
    set_filename("getty.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "apps", "getty", "main.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

-- login selects the login trees' PID1 (app-init-login, init-login.elf), whose
-- compiled fallback manifest runs getty instead of the maintenance oksh.
local function define_app(name, login)
    target(login and "app-init-login" or "app-" .. name)
        set_kind("binary")
        set_default(false)
        set_filename((login and "init-login" or name) .. ".elf")
        set_targetdir(path.join(build, "apps"))
        add_deps("okcrt")
        add_ok_user_toolchain()
        add_ok_user_include_dirs()
        on_load(add_sdk_identity)
        add_includedirs(path.join(project, "apps", "lib"))
        add_files(path.join(project, "apps", name, "main.c"))
        if name == "logd" or name == "logger" then
            add_files(path.join(project, "apps", "logging", "*.c"))
        end
        if name == "timed" or name == "timectl" then
            add_files(path.join(project, "apps", "time", "*.c"))
        end
        if name == "resolved" or name == "resolvectl" then
            add_files(path.join(project, "apps", "resolver", "*.c"))
        end
        if name == "notes" then
            add_files(path.join(project, "apps", "notes", "save.c"))
        end
        if name == "devd" then
            add_files(path.join(project, "apps", "devd", "inventory.c"))
        end
        if name == "sessiond" or name == "sessionctl" then
            add_files(path.join(project, "apps", "session", "session.c"))
        end
        if name == "sessiond" then
            -- The greeter's password checks use the console login's stores.
            add_files(path.join(project, "apps", "session", "compositor_protocol.c"),
                      path.join(project, "apps", "logging", "protocol.c"),
                      path.join(project, "apps", "sessiond", "accounts.c"),
                      path.join(project, "apps", "sessiond", "process.c"),
                      path.join(project, "apps", "sessiond", "runtime.c"),
                      path.join(project, "apps", "sessiond", "members.c"),
                      path.join(project, "apps", "init", "native_control_client.c"))
            if desktop_native then
                add_defines("SESSIOND_NATIVE=1")
                add_files(path.join(project, "apps", "sessiond", "desktop.c"),
                          path.join(project, "apps", "sessiond", "audio.c"))
            end
            for _, source in ipairs({"accounts", "home", "lock", "password", "store", "system_users", "users", "users_store"}) do
                add_files(path.join(project, "apps", "login", source .. ".c"))
            end
        end
        if name == "seatd" or name == "seatctl" or name == "seatclient" or name == "sessiond" or name == "sessionctl" then
            add_files(path.join(project, "apps", "seat", "seat_protocol.c"),
                      path.join(project, "apps", "seat", "seat_transport.c"))
            if name == "seatd" then add_files(path.join(project, "apps", "seat", "seat_broker.c")) end
        end
        if name == "setupd" then
            add_includedirs(path.join(project, "lib", "netproto", "include"))
            add_files(path.join(project, "apps", "setupd", "protocol.c"),
                      path.join(project, "apps", "setupd", "install.c"),
                      path.join(project, "apps", "setupd", "partition.c"),
                      path.join(project, "apps", "setupd", "volume.c"),
                      path.join(project, "apps", "seat", "seat_transport.c"),
                      path.join(project, "apps", "seat", "seat_protocol.c"),
                      path.join(project, "apps", "init", "native_control_client.c"),
                      path.join(project, "lib", "netproto", "src", "sha256.c"))
        end
        if name == "admind" then
            add_files(path.join(project, "apps", "init", "native_control_client.c"),
                      path.join(project, "apps", "admind", "protocol.c"),
                      path.join(project, "apps", "admind", "command.c"),
                      path.join(project, "apps", "admind", "change.c"),
                      path.join(project, "apps", "seat", "seat_protocol.c"),
                      path.join(project, "apps", "seat", "seat_transport.c"),
                      path.join(project, "apps", "login", "password.c"))
            for _, source in ipairs({"accounts", "lock", "store", "users", "users_store", "system_users"}) do
                add_files(path.join(project, "apps", "login", source .. ".c"))
            end
        end
        if name == "posix-check" then
            add_files(path.join(project, "apps", "posix-check", "fat.c"))
        end
        if name == "init" then
            add_defines("OK_NATIVE_CONSOLE_LEASE=1")
            if login then add_defines("OK_NATIVE_CONSOLE_LOGIN=1") end
            add_files(path.join(project, "apps", "init", "native_supervisor.c"))
            if get_config("native_init_control") then
                add_defines("OK_NATIVE_INIT_CONTROL=1")
                add_files(path.join(project, "apps", "init", "native_control.c"),
                          path.join(project, "apps", "login", "lock.c"))
            end
            -- The compiled fallback is the console service when /etc/services.conf
            -- is missing: a login PID1 must never fall back to a root oksh.
            after_build(function (target)
                local elf = io.readfile(target:targetfile(), {encoding = "binary"})
                local getty = elf:find("\nservice console simple /bin/getty - 0 0\n", 1, true) ~= nil
                local oksh = elf:find("\nservice console simple /bin/oksh -\n", 1, true) ~= nil
                local login_pid1 = target:name() == "app-init-login"
                assert(getty == login_pid1 and oksh == not login_pid1,
                    "%s carries the wrong fallback console (getty=%s oksh=%s)",
                    target:targetfile(), tostring(getty), tostring(oksh))
            end)
        end
        if name == "service-ctl" then
            add_files(path.join(project, "apps", "init", "native_control_client.c"))
        end
        if name == "init" and not login and startup_acceptance then
            add_defines("OK_USERLAND_SELFTEST=1")
            if get_config("native_udp_probe") then add_defines("OK_NATIVE_UDP_PROBE=1") end
        end
        if name == "udp-probe" then
            add_defines(is_mode("debug") and "OK_NATIVE_UDP_TEST_DEBUG" or "OK_NATIVE_UDP_TEST_RELEASE")
        end
        if name ~= "init" then
            add_files(path.join(project, "apps", "lib", "commands.c"))
        end
        add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
        add_ok_user_cflags()
        add_ok_user_linkflags()
        add_syslinks("gcc")
    target_end()
end

for _, name in ipairs(app_names) do
    define_app(name, false)
end
define_app("audio-probe", false)
define_app("setupd", false)
if login_product or not startup_acceptance then
    define_app("init", true)
end

-- The gate's compositor, greeter and session leader (scripts/test_desktop_services.py).
target("app-session-stand-in")
    set_kind("binary")
    set_default(false)
    set_filename("session-stand-in.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "session_stand_in.c"),
              path.join(project, "apps", "session", "session.c"),
              path.join(project, "apps", "seat", "seat_protocol.c"),
              path.join(project, "apps", "seat", "seat_transport.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-musl-test-runner")
    set_kind("binary")
    set_default(false)
    set_filename("musl-test-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "musl", "runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-dynamic-startup-runner")
    set_kind("binary")
    set_default(false)
    set_filename("dynamic-startup-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "dynamic_startup_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-static-entropy-runner")
    set_kind("binary")
    set_default(false)
    set_filename("static-entropy-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "static_entropy_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-unix-socketpair-runner")
    set_kind("binary")
    set_default(false)
    set_filename("unix-socketpair-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "unix_socketpair_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

-- Guest TTY/session/job-control probe; staged only by scripts/test_tty_sessions.py.
target("app-tty-sessions-probe")
    set_kind("binary")
    set_default(false)
    set_filename("tty-sessions.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "native_tty_sessions.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-unix-rights-runner")
    set_kind("binary")
    set_default(false)
    set_filename("unix-rights-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "unix_rights_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-unix-pathname-runner")
    set_kind("binary")
    set_default(false)
    set_filename("unix-pathname-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "unix_pathname_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-clock-set-runner")
    set_kind("binary")
    set_default(false)
    set_filename("clock-set-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "musl", "clock_set_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("app-ext4-timestamps-runner")
    set_kind("binary")
    set_default(false)
    set_filename("ext4-timestamps-runner.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "musl", "ext4_timestamps_runner.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

-- Native child for the oksh job-control guest check; staged only by scripts/test_oksh_jobs.py.
target("app-oksh-job-probe")
    set_kind("binary")
    set_default(false)
    set_filename("oksh-jobs.elf")
    set_targetdir(path.join(build, "apps"))
    add_deps("okcrt")
    add_ok_user_toolchain()
    add_ok_user_include_dirs()
    on_load(add_sdk_identity)
    add_files(path.join(project, "tests", "native", "oksh_job_probe.c"))
    add_files(path.join(project, "lib", "okcrt", "arch", arch_spec.source, "crt0.S"))
    add_ok_user_cflags()
    add_ok_user_linkflags()
    add_syslinks("gcc")
target_end()

target("apps")
    set_kind("phony")
    set_default(false)
    for _, name in ipairs(app_names) do
        add_deps("app-" .. name)
    end
    if login_product or not startup_acceptance then add_deps("app-init-login", "app-getty", "app-login") end
    if desktop_session == "stand-ins" then add_deps("app-session-stand-in") end
target_end()

target("sysroot")
    set_kind("phony")
    set_default(false)
    add_deps("okcrt")
    on_buildcmd(function (target, batchcmds)
        local project = os.projectdir()
        run_python(batchcmds, "install_sysroot.py", {
            "--project", project,
            "--sysroot", path.join(build, "sysroot"),
            "--lib", path.join(build, "lib", "libokcrt.a"),
            "--arch", arch,
            "--mode", mode,
            "--kernel-sdk", sdk,
        })
    end)
target_end()

target("kernel-sdk-check")
    set_kind("phony")
    set_default(false)
    on_buildcmd(function (target, batchcmds)
        run_python(batchcmds, "kernel_sdk.py", {"validate", "--sdk", sdk, "--arch", arch, "--mode", mode})
    end)
target_end()

target("uapi-test")
    set_kind("phony")
    set_default(false)
    add_deps("sysroot")
    on_buildcmd(function (target, batchcmds)
        run_python(batchcmds, "check_uapi.py", {"--include", path.join(build, "sysroot", "include")})
    end)
target_end()

target("virtio-net-queue-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "virtio-net-queue")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/virtio_net_queue_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("virtio-input-queue-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "virtio-input-queue")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-pthread",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/virtio_input_queue_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("pc-devices-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "pc-devices")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/pc_devices_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("hid-report-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "hid-report")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/hid_report_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("usb-hotplug-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "usb-hotplug")
        batchcmds:mkdir(path.directory(out))
        local probe = out .. "-seatprobe.o"
        batchcmds:vrunv("cc", {"-std=gnu11", "-O1", "-g", "-Wall", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project, "-c",
            path.join(project, "tests/drivers/usb_seatprobe.c"), "-o", probe})
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            "-fno-access-control", path.join(project, "tests/drivers/usb_hotplug_tests.cpp"), probe, "-o", out})
        batchcmds:vrunv(out, {})
        for _, scenario in ipairs({"limited", "retry", "priority", "gone", "disconnect", "late", "duplicate", "hub", "disk", "luns", "report-luns", "bounded", "pull", "reports"}) do
            batchcmds:vrunv(out, {scenario})
        end
    end)
target_end()

target("virtio-net-tx-queue-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "virtio-net-tx-queue")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/virtio_net_tx_queue_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("virtio-net-inactive-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "virtio-net-inactive")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
            "-I" .. path.join(sdk, "include"), "-I" .. project,
            path.join(project, "tests/drivers/virtio_net_inactive_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("virtio-net-receive-test")
    set_kind("phony")
    set_default(false)
    on_buildcmd(function (target, batchcmds)
        local out = path.join(build, "tests", "virtio-net-receive")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("c++", {"-std=c++23", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer", "-I" .. project, "-I" .. path.join(sdk, "include"),
            path.join(project, "tests/drivers/virtio_net_receive_tests.cpp"), "-o", out})
        batchcmds:vrunv(out, {})
    end)
target_end()

target("libc-test")
    set_kind("phony")
    add_deps("kernel-sdk-check")
    set_default(false)
    on_buildcmd(function (target, batchcmds)
        local project = os.projectdir()
        local out = path.join(build, "tests", "mock_libc")
        batchcmds:mkdir(path.directory(out))
        batchcmds:vrunv("cc", {
            "-Wall",
            "-Wextra",
            "-Isdk/include",
            "-I" .. kernel_uapi_include,
            "-Ilib/okcrt/include",
            "tests/mock_libc.c",
            "lib/okcrt/src/errno.c",
            "lib/okcrt/src/string.c",
            "lib/okcrt/src/syscalls.c",
            "-o",
            out,
        })
        batchcmds:vrunv(out, {})
    end)
target_end()

-- Rootfs profiles: full (build/rootfs: every program, the musl userland and its
-- tests), rescue (build/rootfs-rescue: okcrt only, packed into SimpleFS) and
-- release (build/rootfs-release: no acceptance programs or test suites). The
-- login tree (build/rootfs-login) is the full profile with getty and login as
-- the console; it feeds only the journalled product image.
-- The distribution's driver modules (tools/kernel_sdk.py module packages and
-- checks each against the SDK); the rescue tree carries them in /lib/modules.
local driver_module_sources = {
    ["nvme"] = {"drivers/storage/nvme.cpp"},
    ["ahci"] = {"drivers/storage/ahci.cpp"},
    ["virtio-blk"] = {"drivers/virtio/block.cpp", "drivers/virtio/block_module.cpp"},
    ["virtio-net"] = {"drivers/virtio/net.cpp", "drivers/virtio/net_module.cpp"},
    ["virtio-rng"] = {"drivers/virtio/rng.cpp", "drivers/virtio/rng_module.cpp"},
    ["virtio-gpu"] = {"drivers/display/virtio_gpu.cpp"},
    ["ramfb"] = {"drivers/display/ramfb.cpp"},
    ["intel-hda"] = {"drivers/audio/intel_hda.cpp"},
    ["virtio-snd"] = {"drivers/audio/virtio_sound.cpp"},
    ["virtio-input"] = {"drivers/input/virtio_input.cpp"},
    ["ps2"] = {"drivers/input/ps2.cpp"},
    ["xhci"] = {"drivers/usb/xhci.cpp"},
    ["usb-hid"] = {"drivers/usb/usb_hid.cpp"},
    ["files-fixture"] = {"drivers/test/files_fixture.cpp"},
}
local wired = get_config("wired_nics")
local wired_omit = ""
for _, name in ipairs({"e1000", "e1000e", "igb", "rtl8168"}) do
    if wired == "all" or wired == name then
        driver_module_sources[name] = {"drivers/net/wired/" .. name .. ".cpp"}
        wired_omit = wired_omit .. ",lib_modules_" .. name .. ".okmod"
    end
end
-- Test fixture modules: built and checked with the driver modules on every
-- profile, but never staged in the rescue tree (so no product image carries
-- or preloads them). Fixture images stage them explicitly
-- (xmake/module_files_fixture.lua).
local fixture_modules = {["files-fixture"] = true}
local module_names = {}
for name in pairs(driver_module_sources) do table.insert(module_names, name) end
table.sort(module_names)
local maintenance = not login_everywhere and not startup_acceptance

local function image_stages(args, desktop)
    -- An option that is not set reads as false.
    local directory, digest = get_config("ports_set") or nil, get_config("ports_set_manifest_sha256") or nil
    if (directory ~= nil) ~= (digest ~= nil) then raise("ports_set requires its manifest SHA-256") end
    if directory then
        for _, key in ipairs({"userland_build", "vim_build", "busybox_stage", "vim_stage", "wayland_stage"}) do
            if get_config(key) then raise("ports_set cannot be combined with %s", key) end
        end
        table.insert(args, "--ports-set")
        table.insert(args, path.absolute(directory))
        table.insert(args, "--ports-set-manifest-sha256")
        table.insert(args, digest)
    end
    local selected = directory ~= nil
    for _, name in ipairs({"busybox", "vim"}) do
        local directory = get_config(name .. "_stage")
        local pin = get_config(name .. "_stage_manifest_sha256")
        if (directory ~= nil) ~= (pin ~= nil) then
            raise("%s_stage needs its exact stage manifest SHA-256", name)
        end
        if directory then
            local prefix = name == "busybox" and "userland" or name
            if get_config(prefix .. "_build") then raise("choose only one %s build or stage", name) end
            table.insert(args, "--" .. name .. "-stage")
            table.insert(args, path.absolute(directory))
            table.insert(args, "--" .. name .. "-stage-manifest-sha256")
            table.insert(args, pin)
            selected = true
        end
    end
    local library = get_config("wayland_stage")
    local pin = get_config("wayland_stage_manifest_sha256")
    if (library ~= nil) ~= (pin ~= nil) then raise("wayland_stage requires its manifest SHA-256") end
    if library and desktop then
        table.insert(args, "--wayland-stage")
        table.insert(args, path.absolute(library))
        table.insert(args, "--wayland-stage-manifest-sha256")
        table.insert(args, pin)
        selected = true
    end
    if selected then
        if not (get_config("stage_app_sdk") and (directory or get_config("stage_app_sdk_manifest_sha256")) and
                get_config("stage_musl_build") and get_config("systoolchain_dir")) then
            raise("stages need a pinned stage_app_sdk, stage_musl_build and systoolchain_dir")
        end
        if get_config("stage_app_sdk_manifest_sha256") then
            table.insert(args, "--stage-app-sdk-manifest-sha256")
            table.insert(args, get_config("stage_app_sdk_manifest_sha256"))
        end
        for _, value in ipairs({"--stage-app-sdk", path.absolute(get_config("stage_app_sdk")),
                "--stage-musl-build", path.absolute(get_config("stage_musl_build")),
                "--stage-toolchain", path.absolute(get_config("systoolchain_dir"))}) do
            table.insert(args, value)
        end
    end
    return selected
end

local function stage_rootfs(batchcmds, profile, out, login, session)
    local project = os.projectdir()
    local args = {
        "--apps-dir", path.join(build, "apps"),
        "--out", path.join(build, out),
        "--profile", profile,
    }
    if profile == "rescue" or profile == "product-boot" then
        for _, name in ipairs(module_names) do
            if not fixture_modules[name] then
                table.insert(args, "--driver-module")
                table.insert(args, path.join(build, "modules", name .. ".okmod"))
            end
        end
    end
    for _, kind in ipairs({"network", "graphics"}) do
        local package = get_config("linux_" .. kind .. "_driver")
        if package and package ~= "" and (profile == "rescue" or profile == "product-boot") then
            table.insert(args, "--linux-" .. kind .. "-driver")
            table.insert(args, path.absolute(package, project))
        end
    end
    if profile == "product-boot" then
        run_python(batchcmds, "stage_rootfs.py", args)
        return
    end
    if profile == "full" and maintenance and not login and session == nil then
        table.insert(args, "--audio-probe")
    end
    if login or login_everywhere then table.insert(args, "--console-login") end
    if session then table.insert(args, "--desktop-session") end
    if out == "rootfs-setup" then table.insert(args, "--setup") end
    if session == false then table.insert(args, "--no-desktop") end
    if session == "stand-ins" then table.insert(args, "--session-stand-ins") end
    if startup_acceptance then
        table.insert(args, "--acceptance")
    end
    local desktop = get_config("desktop_build")
    local include_desktop = desktop and (profile == "full" or session == true) and
        session ~= "stand-ins" and session ~= false and not (login or login_everywhere)
    local userland = get_config("userland_build")
    local userland_pin = get_config("userland_manifest_sha256")
    if (userland ~= nil) ~= (userland_pin ~= nil) then
        raise("userland_build and userland_manifest_sha256 must be supplied together")
    end
    local vim = get_config("vim_build")
    local vim_pin = get_config("vim_manifest_sha256")
    if (vim ~= nil) ~= (vim_pin ~= nil) or ((vim or get_config("vim_stage")) and not (userland or get_config("busybox_stage"))) then
        raise("vim_build and vim_manifest_sha256 must be supplied together, and with userland_build")
    end
    if profile ~= "rescue" then
        if image_stages(args, include_desktop) then
            table.insert(args, "--kernel-sdk")
            table.insert(args, sdk)
        end
        if userland or get_config("busybox_stage") or get_config("ports_set") or (include_desktop and get_config("wayland_stage")) then
            for _, value in ipairs({"--arch", arch, "--mode", mode}) do table.insert(args, value) end
        end
        for _, name in ipairs({"userland", "vim"}) do
            if get_config(name .. "_build") then
                table.insert(args, "--" .. name .. "-build")
                table.insert(args, path.absolute(get_config(name .. "_build")))
                table.insert(args, "--" .. name .. "-manifest-sha256")
                table.insert(args, get_config(name .. "_manifest_sha256"))
            end
        end
    end
    -- The network programs join the full and release /bin; the rescue tree
    -- stays okcrt-only and the console login product admits an exact inventory.
    local services = get_config("net_services_build")
    local services_pin = get_config("net_services_manifest_sha256")
    if (services ~= nil) ~= (services_pin ~= nil) then
        raise("net_services_build and net_services_manifest_sha256 must be supplied together")
    end
    if services and profile ~= "rescue" and not (login or login_everywhere) then
        table.insert(args, "--net-services-build")
        table.insert(args, path.absolute(services))
        table.insert(args, "--net-services-manifest-sha256")
        table.insert(args, services_pin)
        table.insert(args, "--arch")
        table.insert(args, arch)
    end
    -- The dynamic musl loader and its guest programs join the full profile
    -- only (WT3.1); static musl stays the default userland.
    local shared_musl = get_config("shared_musl_build")
    local shared_musl_pin = get_config("shared_musl_manifest_sha256")
    if (shared_musl ~= nil) ~= (shared_musl_pin ~= nil) then
        raise("shared_musl_build and shared_musl_manifest_sha256 must be supplied together")
    end
    if shared_musl and profile == "full" and not (login or login_everywhere) then
        table.insert(args, "--shared-musl-build")
        table.insert(args, path.absolute(shared_musl))
        table.insert(args, "--shared-musl-manifest-sha256")
        table.insert(args, shared_musl_pin)
        table.insert(args, "--arch")
        table.insert(args, arch)
    end
    -- The package manager joins the full and release trees (WT3.4); the full
    -- tree also carries the gate repositories under /srv.
    local packages = get_config("packages_build")
    local packages_pin = get_config("packages_manifest_sha256")
    if (packages ~= nil) ~= (packages_pin ~= nil) then
        raise("packages_build and packages_manifest_sha256 must be supplied together")
    end
    if packages and profile ~= "rescue" and not (login or login_everywhere) then
        table.insert(args, "--packages-build")
        table.insert(args, path.absolute(packages))
        table.insert(args, "--packages-manifest-sha256")
        table.insert(args, packages_pin)
        table.insert(args, "--arch")
        table.insert(args, arch)
    end
    local managed = get_config("managed_init_build")
    local pin = get_config("managed_init_manifest_sha256")
    if (managed ~= nil) ~= (pin ~= nil) then
        raise("managed_init_build and managed_init_manifest_sha256 must be supplied together")
    end
    if managed then
        table.insert(args, "--managed-init-build")
        table.insert(args, path.absolute(managed))
        table.insert(args, "--managed-init-manifest-sha256")
        table.insert(args, pin)
        table.insert(args, "--arch")
        table.insert(args, arch)
    end
    local graph = get_config("service_graph_build")
    local graph_pin = get_config("service_graph_manifest_sha256")
    if (graph ~= nil) ~= (graph_pin ~= nil) then
        raise("service_graph_build and service_graph_manifest_sha256 must be supplied together")
    end
    if graph and managed then raise("only one explicit production init profile may be installed") end
    if graph then
        table.insert(args, "--service-graph-build")
        table.insert(args, path.absolute(graph))
        table.insert(args, "--service-graph-manifest-sha256")
        table.insert(args, graph_pin)
        table.insert(args, "--arch")
        table.insert(args, arch)
    end
    -- The desktop (docs/DESKTOP_APPS.md): the compositor and the desktop
    -- applications join the full maintenance tree when both are configured.
    local compositor = get_config("compositor_build")
    if include_desktop then
        if not (compositor and get_config("compositor_manifest_sha256") and get_config("desktop_manifest_sha256")) then
            raise("desktop_build needs desktop_manifest_sha256 and the compositor build it runs under")
        end
        local toolchain = get_config("systoolchain_dir")
        if not toolchain then raise("the desktop staging requires --systoolchain_dir (objcopy)") end
        for _, value in ipairs({"--compositor-build", path.absolute(compositor),
                                "--compositor-manifest-sha256", get_config("compositor_manifest_sha256"),
                                "--desktop-build", path.absolute(desktop),
                                "--desktop-manifest-sha256", get_config("desktop_manifest_sha256"),
                                "--desktop-backend", desktop_native and "native" or "wayland",
                                "--objcopy", path.join(toolchain, "bin", arch_spec.triple .. "-objcopy"),
                                "--arch", arch}) do
            table.insert(args, value)
        end
    end
    run_python(batchcmds, "stage_rootfs.py", args)
end

target("rootfs-stage")
    if maintenance then add_deps("app-audio-probe") end
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("apps")
    on_buildcmd(function (target, batchcmds)
        stage_rootfs(batchcmds, "full", "rootfs")
    end)
target_end()

target("rootfs-rescue-stage")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("apps", "driver-modules")
    on_buildcmd(function (target, batchcmds)
        stage_rootfs(batchcmds, "rescue", "rootfs-rescue")
    end)
target_end()

target("rootfs-release-stage")
    set_kind("phony")
    set_default(false)
    set_policy("build.fence", true)
    add_deps("apps")
    on_buildcmd(function (target, batchcmds)
        stage_rootfs(batchcmds, "release", "rootfs-release")
    end)
target_end()

-- Explicit e2fsprogs selection for image tools: the pinned host build when
-- configured (its manifest hash is checked), else mke2fs/e2fsck from PATH.
local function e2fsprogs_args()
    local dir = get_config("e2fsprogs_build")
    if not dir then return {} end
    local digest = get_config("e2fsprogs_manifest_sha256")
    if not digest then raise("e2fsprogs_build requires e2fsprogs_manifest_sha256") end
    return {"--e2fsprogs", path.absolute(dir), "--e2fsprogs-manifest-sha256", digest}
end

-- The distribution image: the full tree under config/services-desktop.conf,
-- or under config/services-login.conf when it has no desktop.
if not startup_acceptance then
    target("rootfs-desktop")
        set_kind("phony")
        set_default(false)
        set_policy("build.fence", true)
        add_deps("apps")
        on_buildcmd(function (target, batchcmds)
            stage_rootfs(batchcmds, "full", "rootfs-desktop", false, desktop_session)
            local args = {
                "--root", path.join(build, "rootfs-desktop"),
                "--out", path.join(build, "rootfs.desktop.img"),
                "--format", "journalled", "--size", "64M",
            }
            for _, value in ipairs(e2fsprogs_args()) do table.insert(args, value) end
            run_python(batchcmds, "mkext4.py", args)
        end)
    target_end()
end

-- The image a release hands out (tools/build_release.py): the graphical session
-- without the test programs, with room for the user's files.
local product = mode == "release" and desktop_session == true and not startup_acceptance
if product then
    target("product-boot-archive")
        set_kind("phony")
        set_default(false)
        set_policy("build.fence", true)
        add_deps("driver-modules")
        on_buildcmd(function (target, batchcmds)
            stage_rootfs(batchcmds, "product-boot", "product-boot")
            run_python(batchcmds, "mkarchive.py", {
                "--root", path.join(build, "product-boot"),
                "--out", path.join(build, "boot.product.okar"),
            })
        end)
    target_end()

    target("rootfs-product")
        set_kind("phony")
        set_default(false)
        set_policy("build.fence", true)
        add_deps("apps", "distro_image")
        on_buildcmd(function (target, batchcmds)
            assert(get_config("journal_root") == "durable", "rootfs-product requires --journal_root=durable")
            assert(not get_config("net_probe"), "rootfs-product requires --net_probe=n")
            assert(not get_config("virtio_polling"), "rootfs-product requires interrupt-driven virtio")
            assert(get_config("net_services_build"), "rootfs-product requires the network programs")
            assert(get_config("packages_build"), "rootfs-product requires pkg and the signed offline seed")
            stage_rootfs(batchcmds, "release", "rootfs-product", false, true)
            local args = {"product", "--build", build, "--arch", arch, "--mode", mode, "--sdk", sdk}
            image_stages(args, true)
            local inputs = {"compositor", "desktop", "net_services", "packages"}
            if not get_config("ports_set") and not get_config("busybox_stage") then table.insert(inputs, "userland") end
            if not get_config("ports_set") and not get_config("vim_stage") then table.insert(inputs, "vim") end
            for _, name in ipairs(inputs) do
                table.insert(args, "--input")
                table.insert(args, path.absolute(get_config(name .. "_build")))
                table.insert(args, get_config(name .. "_manifest_sha256"))
            end
            for _, value in ipairs(e2fsprogs_args()) do table.insert(args, value) end
            run_python(batchcmds, "build_release.py", args)
        end)
    target_end()
end

if login_product then
    target("rootfs-login-stage")
        set_kind("phony")
        set_default(false)
        set_policy("build.fence", true)
        add_deps("apps")
        on_buildcmd(function (target, batchcmds)
            stage_rootfs(batchcmds, "full", "rootfs-login", true)
        end)
    target_end()
end

-- SimpleFS is the fixed 32-entry rescue/test image; its on-disk format is kept
-- unchanged. It packs the okcrt-only rescue tree, which still exceeds that cap,
-- so the supervised service programs (started only from ext4 roots through
-- services*.conf) are omitted here. The archive unit tests still require an unfiltered 33+-entry root to
-- be rejected.
-- The driver modules load from the boot archive, never from a SimpleFS root.
local simplefs_omit = "logd,logger,timed,timectl,resolved,resolvectl,mountctl,service-ctl,chcpu," ..
    "seatd,seatctl,seatclient,devd,devctl,sessiond,sessionctl,admind," ..
    "lib_modules_nvme.okmod,lib_modules_ahci.okmod," ..
    "lib_modules_virtio-blk.okmod,lib_modules_virtio-net.okmod,lib_modules_virtio-rng.okmod," ..
    "lib_modules_virtio-gpu.okmod,lib_modules_ramfb.okmod,lib_modules_virtio-input.okmod,lib_modules_ps2.okmod," ..
    "lib_modules_xhci.okmod,lib_modules_usb-hid.okmod,lib_modules_virtio-snd.okmod,lib_modules_intel-hda.okmod" .. wired_omit ..
    (get_config("linux_network_driver") and ",lib_modules_linux-net.okdrv" or "") ..
    (get_config("linux_graphics_driver") and ",lib_modules_linux-gpu.okdrv" or "")

target("rootfs-simplefs")
    set_kind("phony")
    set_default(false)
    add_deps("rootfs-rescue-stage")
    on_buildcmd(function (target, batchcmds)
        local project = os.projectdir()
        local root = path.join(build, "rootfs-rescue")
        local image = path.join(build, "rootfs.simplefs.img")
        run_python(batchcmds, "mksimplefs.py", {"pack", "--root", root, "--out", image, "--omit", simplefs_omit})
        run_python(batchcmds, "mksimplefs.py", {"verify", image, "--root", root, "--omit", simplefs_omit})
    end)
target_end()

-- The embedded fallback root is the okcrt rescue tree: the archive format holds
-- regular files and directories only, never the musl userland's links.
target("boot-archive")
    set_policy("build.fence", true)
    set_kind("phony")
    set_default(false)
    add_deps("rootfs-rescue-stage")
    on_buildcmd(function (target, batchcmds)
        run_python(batchcmds, "mkarchive.py", {
            "--root", path.join(build, "rootfs-rescue"),
            "--out", path.join(build, "boot.okar"),
        })
    end)
target_end()

-- The default ext4 root is journalled: the kernel mounts it with its durable
-- writer (JBD2 ordered mode). rootfs-ext4-legacy keeps the non-journalled
-- format for the retained qualification lanes.
target("rootfs-ext4")
    set_kind("phony")
    set_default(false)
    add_deps("rootfs-stage")
    on_buildcmd(function (target, batchcmds)
        local args = {
            "--root", path.join(build, "rootfs"),
            "--out", path.join(build, "rootfs.ext4.img"),
            "--format", "journalled",
        }
        -- The shared musl loader, its debug libc.so (11 MiB on MIPS64) and the
        -- C++ program do not fit the default 32 MiB root, nor do the desktop's
        -- programs, fonts and dictionary.
        if get_config("shared_musl_build") or get_config("desktop_build") then
            table.insert(args, "--size")
            table.insert(args, "64M")
        end
        for _, value in ipairs(e2fsprogs_args()) do table.insert(args, value) end
        run_python(batchcmds, "mkext4.py", args)
    end)
target_end()

target("rootfs-ext4-legacy")
    set_kind("phony")
    set_default(false)
    add_deps("rootfs-stage")
    on_buildcmd(function (target, batchcmds)
        local args = {
            "--root", path.join(build, "rootfs"),
            "--out", path.join(build, "rootfs.ext4-legacy.img"),
            "--format", "legacy",
        }
        for _, value in ipairs(e2fsprogs_args()) do table.insert(args, value) end
        run_python(batchcmds, "mkext4.py", args)
    end)
target_end()

target("rootfs-release")
    set_kind("phony")
    set_default(false)
    add_deps("rootfs-release-stage")
    on_buildcmd(function (target, batchcmds)
        run_python(batchcmds, "mkext4.py", {
            "--root", path.join(build, "rootfs-release"),
            "--out", path.join(build, "rootfs.release.img"),
        })
    end)
target_end()

-- The journalled product image: the login tree when login_product, else the
-- maintenance full tree.
target("rootfs-ext4-journalled")
    set_kind("phony")
    set_default(false)
    add_deps(login_product and "rootfs-login-stage" or "rootfs-stage")
    on_buildcmd(function (target, batchcmds)
        assert(get_config("linux_journal_image") and get_config("linux_journal_image_sha256"),
            "journalled root requires explicit pinned Linux activation image")
        local args = {
            "--root", path.join(build, login_product and "rootfs-login" or "rootfs"),
            "--out", path.join(build, login_product and
                "rootfs.login.ext4-journalled.img" or "rootfs.ext4-journalled.img"),
            "--linux-image", get_config("linux_journal_image"),
            "--linux-image-sha256", get_config("linux_journal_image_sha256"),
        }
        if login_product then table.insert(args, "--console-login") end
        run_python(batchcmds, "mkext4_journalled.py", args)
    end)
target_end()

-- Only distribution sources compile here. Boot/runtime objects and core kernel
-- are immutable inputs supplied by the selected kernel SDK.
local function add_kernel_sdk_flags(target)
    import("core.base.json")
    local identity = os.iorunv("python3", {path.join(project, "tools", "kernel_sdk.py"), "identity",
        "--sdk", sdk, "--arch", arch, "--mode", mode}):trim()
    target:add("defines", 'OK_DISTRO_SDK_ID="' .. identity .. '"')
    local manifest = json.loadfile(path.join(sdk, "manifest.json"))
    add_sdk_identity(target)
    target:add("includedirs", path.join(sdk, "include"))
    target:add("cxxflags", manifest.cxxflags, {force = true})
    target:add("asflags", manifest.asflags, {force = true})
    target:add("defines", manifest.defines)
    target:add("ldflags", manifest.ldflags, {force = true})
end

-- Each driver module compiles against one validated SDK with the SDK's module
-- flags; driver-modules merges each set of objects with `ld -r` and checks the
-- result (descriptor name and ABI, imports against the kernel export list).
for _, name in ipairs(module_names) do
    target("module-" .. name)
        set_kind("object")
        set_default(false)
        set_languages("c++23")
        add_ok_user_toolchain()
        for _, source in ipairs(driver_module_sources[name]) do
            add_files(path.join(project, source))
        end
        add_includedirs(project)
        if get_config("virtio_polling") then add_defines("OS_VIRTIO_POLLING=1") end
        -- Load only reads the manifest; before_build validates the SDK with
        -- this target's compiler (one validation per module, not per load).
        on_load(function (target)
            import("core.base.json")
            local manifest = json.loadfile(path.join(sdk, "manifest.json"))
            add_sdk_identity(target)
            target:add("includedirs", path.join(sdk, "include"))
            target:add("cxxflags", manifest.cxxflags, {force = true})
            target:add("cxxflags", manifest.module_cxxflags, {force = true})
            target:add("defines", manifest.defines)
        end)
        before_build(function (target)
            os.execv("python3", {path.join(project, "tools", "kernel_sdk.py"), "validate",
                "--sdk", sdk, "--arch", arch, "--mode", mode, "--compiler", (target:tool("cxx"))})
        end)
    target_end()
end

target("driver-modules")
    set_kind("phony")
    set_default(false)
    for _, name in ipairs(module_names) do
        add_deps("module-" .. name)
    end
    on_build(function (target)
        -- `project` is this file's project directory; alias the API.
        import("core.project.project", {alias = "project_api"})
        for _, name in ipairs(module_names) do
            local objects = project_api.target("module-" .. name)
            local argv = {path.join(project, "tools", "kernel_sdk.py"), "module",
                "--sdk", sdk, "--arch", arch, "--mode", mode, "--compiler", objects:tool("cxx"),
                "--name", name, "--out", path.join(build, "modules", name .. ".okmod")}
            for _, object in ipairs(objects:objectfiles()) do
                table.insert(argv, "--object")
                table.insert(argv, object)
            end
            os.vrunv("python3", argv)
        end
    end)
target_end()

target("linux-driver-compat")
    set_kind("static")
    set_default(false)
    set_languages("c++23")
    set_targetdir(path.join(build, "lib"))
    add_ok_user_toolchain()
    add_files(path.join(project, "compat/linux/src/*.cpp"))
    add_includedirs(path.join(project, "compat/linux/include"), {public = true})
    on_load(add_kernel_sdk_flags)
    before_build(function (target)
        os.execv("python3", {path.join(project, "tools", "kernel_sdk.py"), "validate",
            "--sdk", sdk, "--arch", arch, "--mode", mode, "--compiler", (target:tool("cxx"))})
    end)
target_end()

if desktop_session == true and not startup_acceptance then
    target("rootfs-setup")
        set_kind("phony")
        set_default(false)
        set_policy("build.fence", true)
        add_deps("apps", "app-setupd")
        on_buildcmd(function (target, batchcmds)
            assert(get_config("journal_root") == "durable", "setup requires the durable root writer")
            assert(get_config("native_init_control"), "setup requires PID1 restart control")
            local tree = path.join(build, "rootfs-setup")
            local payload = path.join(build, "setup.desktop.img")
            local live = path.join(build, "rootfs.setup.img")
            stage_rootfs(batchcmds, product and "release" or "full", "rootfs-setup", false, true)
            local function image(output, size)
                local args = {"--root", tree, "--out", output, "--format", "journalled", "--size", size}
                for _, value in ipairs(e2fsprogs_args()) do table.insert(args, value) end
                run_python(batchcmds, "mkext4.py", args)
            end
            run_python(batchcmds, "setup_image.py", {"prepare", "--tree", tree})
            image(payload, "64M")
            run_python(batchcmds, "setup_image.py", {"live", "--tree", tree, "--image", payload})
            image(live, "128M")
            run_python(batchcmds, "setup_image.py", {"mark", "--image", live})
        end)
    target_end()
end

local function distribution_image(name, directory, prelinked_desktop)
    target(name)
    local release = product and not prelinked_desktop
    local archive = path.join(build, release and "boot.product.okar" or "boot.okar")
    add_deps(release and "product-boot-archive" or "boot-archive", {inherit = false})
    if release then add_defines("OS_PRODUCT_ROOT=1") end
    if name == "setup_image" then
        add_defines("OS_SETUP_TARGET=1")
        add_deps("rootfs-setup", {inherit = false})
    end
    -- Drivers are native modules in the boot archive, not linked here.
    add_ok_distribution_sources(project, prelinked_desktop)
    add_defines('OK_BOOT_ARCHIVE_INCLUDE="' .. archive .. ".inc" .. '"')
    add_ok_root_timestamps(desktop_session or name == "glibc-guest-image")
    if get_config("journal_root") == "mounted-metadata" then add_defines("OK_JOURNAL_ROOT_MOUNTED_METADATA=1") end
    if get_config("virtio_polling") then add_defines("OS_VIRTIO_POLLING=1") end
    if get_config("net_probe") then add_defines("OS_NET_PROBE=1") end
    -- netd configures the graphical image's link; without it the link is static.
    if desktop_session and get_config("net_services_build") then add_defines("OS_NET_DHCP=1") end
    set_kind("binary")
    set_default(false)
    set_languages("c++23")
    set_filename("kernel.elf")
    set_targetdir(path.join(build, directory))
    add_ok_user_toolchain()
    add_includedirs(project)
    on_load(function (target)
        add_kernel_sdk_flags(target)
        target:add("ldflags", "-nostdlib", "-static", "-no-pie", "-Wl,--build-id=none",
            "-Wl,-z,max-page-size=0x1000", "-Wl,-T," .. path.join(sdk, "boot", "linker.ld"),
            "-Wl,--start-group", "-Wl,--whole-archive", path.join(sdk, "lib", "libokernel_boot.a"),
            "-Wl,--no-whole-archive", path.join(sdk, "lib", "libokernel.a"),
            "-lgcc", "-Wl,--end-group", {force = true})
        target:data_add("linkdepfiles", archive)
        for _, artifact in ipairs({"manifest.json", "boot/linker.ld", "lib/libokernel_boot.a", "lib/libokernel.a"}) do
            target:data_add("linkdepfiles", path.join(sdk, artifact))
        end
    end)
    before_build(function (target)
        os.execv("python3", {path.join(project, "tools", "kernel_sdk.py"), "validate",
            "--sdk", sdk, "--arch", arch, "--mode", mode, "--compiler", (target:tool("cxx")),
            "--require-fat-filesystem"})
    end)
    after_build(function (target)
        os.execv("python3", {path.join(project, "tools", "kernel_sdk.py"), "assemble",
            "--sdk", sdk, "--arch", arch, "--mode", mode,
            "--verify-image-sdk", "--elf", target:targetfile(), "--out", path.join(target:targetdir(), "kernel.bin"),
            "--objcopy", path.join(path.directory(target:tool("cxx")), arch_spec.triple .. "-objcopy")})
    end)
    target_end()
end

distribution_image("distro_image", "distro")
-- Only the guest runner adds glibc to its disposable copy of the full root.
if mode == "debug" and not startup_acceptance and not login_everywhere then
    distribution_image("glibc-guest-image", "fixtures/glibc")
end
if desktop_session == true and not startup_acceptance then
    distribution_image("setup_image", "setup")
end
-- The prelinked desktop of modules/system-gui, frozen by decision 0002, in an
-- image of its own: its model tests run in the debug kernel's self-test and
-- tests/gui/capture_qemu.py photographs it. No distribution image links it.
distribution_image("system-gui-fixture-image", "fixtures/system-gui/distro", true)


target("compat-test")
    set_kind("phony")
    set_default(false)
    add_deps("kernel-sdk-check")
    on_buildcmd(function (target, batchcmds)
        batchcmds:vrunv("python3", {path.join(project, "tests", "run_compat_tests.py"), "--kernel-sdk", sdk})
    end)
target_end()

target("artifact-test")
    set_kind("phony")
    set_default(false)
    on_buildcmd(function (target, batchcmds)
        -- Fifteen tool suites compile fixtures against the configured SDK and
        -- require OK_TEST_KERNEL_SDK; run the whole discovery with it, and the
        -- architecture and mode it was exported for, set.
        batchcmds:vrunv("python3", {"-B", "-m", "unittest", "discover", "-s", path.join(project, "tests", "tools"), "-p", "test_*.py"},
            {envs = {OK_TEST_KERNEL_SDK = sdk, OK_TEST_KERNEL_ARCH = arch, OK_TEST_KERNEL_MODE = mode,
                     PYTHONDONTWRITEBYTECODE = "1"}})
    end)
target_end()

task("notes-boundary-test")
    set_category("action")
    set_menu {
        usage = "xmake notes-boundary-test [options]",
        description = "Check staged Notes writes at qualified file-block boundaries",
        options = {
            {nil, "output", "kv", nil, "Fresh hosted evidence directory"},
            {nil, "cc", "kv", "cc", "Host C compiler"},
            {nil, "sanitize", "k", nil, "Enable ASan and UBSan"},
            {nil, "predecessor-root", "kv", nil, "Explicit unchanged OS source for counterexample"}
        }
    }
    on_run(function ()
        import("core.base.option")
        local output = option.get("output")
        assert(output, "--output is required")
        local argv = {"-B", "tools/test_notes_boundaries.py", "--output", output,
                      "--cc", option.get("cc")}
        if option.get("sanitize") then table.insert(argv, "--sanitize") end
        if option.get("predecessor-root") then
            table.insert(argv, "--predecessor-root")
            table.insert(argv, option.get("predecessor-root"))
        end
        os.execv("python3", argv, {envs = {PYTHONDONTWRITEBYTECODE = "1"}})
    end)
