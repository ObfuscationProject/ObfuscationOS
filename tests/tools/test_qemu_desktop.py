"""The machine `xmake qemu-desktop` starts and what it does with its disk.
QEMU is a stand-in script here; scripts/test_desktop_workflow.py boots it."""
import os
from datetime import timedelta
from pathlib import Path
from types import SimpleNamespace
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import qemu_desktop as desktop
import test_desktop_workflow as workflow
import test_input_burst as burst
from test_display_input import MMIO, RAMFB

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class QemuDesktopTests(unittest.TestCase):
    def command(self, arch, **options):
        kernel = Path("/k.bin" if arch in ("i386", "x86_64") else "/k")
        return desktop.desktop_command(Path("/q"), arch, kernel, Path("/d.img"), **options)

    def test_pc_functions(self):
        import test_pc_devices_guest as guest
        for arch in ARCHES:
            args = SimpleNamespace(arch=arch, device="usb-audio", out=Path("/out"),
                                   qemu=Path("/q"), kernel=Path("/k.bin"), rootfs=Path("/disk"), smp=1,
                                   backend="absent" if arch in MMIO else "wav")
            command, marker = guest.machine(args)
            self.assertIn("file=/disk,format=raw,if=none,id=fsdisk,snapshot=on", command)
            if arch in MMIO:
                self.assertFalse(any("xhci" in item for item in command))
                with self.assertRaises(ValueError):
                    self.command(arch, usb_hub=True)
                continue
            self.assertEqual(sum(item.endswith(",path=/out/playback.wav") for item in command), 1)
            for device in ("usb-hub", "usb-storage", "usb-uas", "usb-audio", "usb-tablet", "qemu-xhci"):
                self.assertEqual(sum(item.startswith(device + ",") for item in command), 1)
            self.assertIn("scsi-hd,bus=uas.0,scsi-id=0,lun=0,drive=scsidisk", command)
            self.assertIn("usb-storage,id=bot,bus=xhci.0,port=1.3,drive=stick", command)
            for codec in ("hda-duplex", "hda-output"):
                command = self.command(arch, intel_hda=codec)
                self.assertIn("intel-hda,id=hda", command)
                self.assertIn(codec + ",bus=hda.0,audiodev=pcpcm", command)
            boot = (b"OK_USB host=xhci0 devices=5 hid=bound\nOK_SEAT_DEVICE name=usb-tablet0\n"
                    b"disk=uas ready\ndisk=bot ready\nOK_AUDIO device=pc-sound0 attached=pass\n")
            guest.verify(boot + marker, len(boot), arch, args.device, marker)
            with self.assertRaises(RuntimeError):
                guest.verify(boot.replace(b"uas", b"bot") + marker, len(boot), arch, args.device, marker)

    def test_start_sizes(self):
        self.assertEqual(desktop.SIZES, ("800x600", "1024x768", "1280x720", "1280x800", "1366x768", "1600x900", "1920x1080"))
        for size in desktop.SIZES:
            w, h = map(int, size.split("x"))
            self.assertIn(f"virtio-gpu-pci,id=gpu0,xres={w},yres={h}", self.command("x86_64", size=(w, h)))

    def test_every_profile_gets_one_screen_with_a_keyboard_and_a_tablet(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                bus = "device" if arch in MMIO else "pci"
                self.assertIn(f"virtio-gpu-{bus},id=gpu0,xres=1024,yres=768", command)
                self.assertIn(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0", command)
                self.assertIn(f"virtio-tablet-{bus},id=seattablet,display=gpu0", command)
                self.assertFalse([item for item in command if "ramfb" in item or "gpu1" in item or "seatmouse" in item])
                self.assertIn("-no-reboot", command)
                self.assertEqual(command[command.index("-nic") + 1], "none")
                if arch in MMIO:  # the kernel's console takes the lowest-addressed keyboard, the last one here
                    self.assertLess(command.index(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0"),
                                    command.index("virtio-keyboard-device"))

    def test_no_board_brings_a_second_screen(self):
        for arch in ARCHES:
            command = self.command(arch)
            self.assertEqual(command.count("-vga"), 1, arch)
            self.assertEqual(command[command.index("-vga") + 1], "none", arch)

    def test_workflow_uses_the_launchers_machine(self):
        import test_desktop_workflow as workflow
        for arch in ARCHES:
            with self.subTest(arch=arch):
                args = SimpleNamespace(qemu=Path("/q"), kernel=Path("/k.bin"), arch=arch,
                                       size=workflow.DEFAULT_SIZE, memory=None, smp=1)
                guest = SimpleNamespace(offset=timedelta())
                command, (fd,) = workflow.Guest.machine(guest, args, Path("/d.img"), Path("/qmp"))
                guest.backend.close()
                guest.wire.close()
                expected = desktop.desktop_command(args.qemu, arch, args.kernel, Path("/d.img"),
                                                   network=f"socket,fd={fd}", restart=True)
                self.assertEqual(command[:command.index("-rtc")], expected)
                self.assertIn("rng-builtin,id=entropy0", command)
                if arch in ("i386", "x86_64"):
                    self.assertIn("file=/k.bin,format=raw,if=ide,snapshot=on", command)

    def test_workflow_selects_the_tablet_on_boards_with_a_mouse(self):
        from unittest.mock import Mock
        import test_desktop_workflow as workflow
        guest = SimpleNamespace(qmp=Mock())
        tablet, mouse = {"name": "QEMU Virtio Tablet", "index": 3}, {"name": "board mouse", "index": 0}
        guest.qmp.command.side_effect = [[tablet, mouse], {}, [mouse, tablet]]
        workflow.Guest.use_tablet(guest)
        guest.qmp.command.assert_any_call("human-monitor-command", **{"command-line": "mouse_set 3"})
        guest.qmp.command.side_effect = [[mouse]]
        with self.assertRaisesRegex(RuntimeError, "tablet"):
            workflow.Guest.use_tablet(guest)

    def test_cpu_count(self):
        for arch in ARCHES:
            default = self.command(arch)
            self.assertEqual(default, self.command(arch, cpus=1))
            self.assertEqual(default.count("-smp"), int(arch == "ppc"))
        for arch in ("x86_64", "aarch64", "rv64"):
            for cpus in (2, 4):
                args = SimpleNamespace(arch=arch, qemu=Path("/q"), kernel=Path("/k.bin"),
                                       size="640x480", smp=cpus, memory=None)
                guest = workflow.Guest.__new__(workflow.Guest)
                guest.offset = timedelta()
                with patch.object(workflow.socket, "socketpair", return_value=(Mock(), Mock())):
                    machine, _ = guest.machine(args, Path("/d"), Path("/qmp"))
                for command in (self.command(arch, cpus=cpus), machine):
                    self.assertEqual(command.count("-smp"), 1)
                    self.assertEqual(command[command.index("-smp") + 1], str(cpus))
        for count in (0, 17, True):
            with self.assertRaises(ValueError):
                self.command("x86_64", cpus=count)

    def test_burst_passes_the_cpu_count(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "disk").touch()
            args = ["test_input_burst", "--arch", "rv64", "--qemu", "/q", "--kernel", "/k",
                    "--rootfs", str(root / "disk"), "--out", str(root / "run"), "--smp", "4", "--trace-queue-full"]
            with patch.object(sys, "argv", args), patch.object(burst.subprocess, "Popen", side_effect=OSError) as launch:
                with self.assertRaises(OSError):
                    burst.main()
            command = launch.call_args.args[0]
            self.assertEqual(command[command.index("-smp") + 1], "4")
            self.assertEqual(command[command.index("-trace") + 1],
                             f"enable=virtio_input_queue_full,file={root / 'run' / 'input.trace'}")

    def test_smp_requires_a_matching_boot_report(self):
        report = b"OK_SMP scope=hardware cpus=4 online=4 ap_start=sipi ipi=pass\r\n"
        self.assertEqual(desktop.check_smp(report, "x86_64", 4)["online"], "4")
        for serial in (b"", report.replace(b"online=4", b"online=1"), report.replace(b"pass", b"fail"),
                       b"OK_SMP scope=hardware cpus=4 online=1 ap_start=unsupported ipi=none reason=up"):
            with self.assertRaises(RuntimeError):
                desktop.check_smp(serial, "x86_64", 4)

    def test_desktop_reports_require_user_entries_and_clean_checks(self):
        from test_smp_stress import CHECK_NAMES
        boot = (b"OK_MODE debug\nOK_SMP scope=hardware cpus=2 online=2 ap_start=sipi ipi=pass\n"
                b"OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed\n"
                b"OK_SMP_CPUS scope=hardware online=2 cpu0=16:0:2:1:0 cpu1=8:1:1:2:0\n"
                b"OK_SMP_LOCKS scope=hardware debug=1 task_table=65:2 task=70:0\n")
        checks = b"OK_SMP_KERNEL_CHECKS scope=hardware debug=1" + b"".join(
            b" " + key.encode() + b"=0" for key in CHECK_NAMES) + b"\n"
        serial = boot + checks + b"OK_SHUTDOWN clean=1 action=poweroff\n"
        report = desktop.check_desktop_smp(serial, "x86_64", 2)
        self.assertEqual(report["user_entries"], {0: 16, 1: 8})
        for bad in (boot, boot + serial, serial.replace(b"clean_sealed", b"failed"),
                    serial.replace(b"OK_SHUTDOWN", b"missing"),
                    serial.replace(b" held_asserts=0", b" held_asserts=2 held_asserts=0"), serial.replace(b"cpu1=8", b"cpu1=0"),
                    serial.replace(b"OK_SMP_LOCKS", b"missing"), serial.replace(b"debug=1", b"debug=0"),
                    serial.replace(b" max_lock_depth=0", b" max_lock_depth=13"),
                    serial.replace(b" rcu_block_asserts=0", b""), serial + b"OK_SMP_CHECK_SITE scope=hardware cpu=0\n"):
            with self.assertRaises(RuntimeError):
                desktop.check_desktop_smp(bad, "x86_64", 2)
        # A later zero report cannot erase an earlier failed assertion.
        with self.assertRaisesRegex(RuntimeError, "held_asserts=1782"):
            desktop.check_desktop_smp(serial.replace(b"held_asserts=0", b"held_asserts=1782") + checks, "x86_64", 2)

    def test_package_load_requires_a_successful_copy(self):
        import test_product_packages as packages
        args = SimpleNamespace(package="lua", version="5.4.9", run="lua -v", answer="Lua", load=True)
        with patch.object(workflow, "started"), patch.object(workflow, "admin_password"), \
                patch.object(workflow, "network"), patch.object(workflow, "output") as output:
            for prepared, copies in (("prepare-failed", ""), ("prepared", "load-failed"), ("prepared", "copies=0")):
                output.side_effect = ["", "", prepared, "", "", "", copies]
                with self.subTest(prepared=prepared, copies=copies), self.assertRaises(RuntimeError):
                    packages.installed(Mock(), args)

    def test_package_reboot_checks_the_second_serial_log(self):
        import test_product_packages as packages
        guest = Mock(label="boot2", serial=b"OK_SHUTDOWN clean=1 action=poweroff\n")
        with patch.object(workflow, "clean") as clean, self.assertRaisesRegex(RuntimeError, "OK_SMP hardware"):
            packages.finish(guest, SimpleNamespace(arch="rv64", smp=4), Path("/disk"), Path("/out"))
        clean.assert_not_called()

    def test_service_stand_ins_need_the_matching_control_protocol(self):
        from test_desktop_services import check_stand_ins
        ready = "OK_SESSIOND ready pid=61 protocols=OKCOMP1-ready,OKSESS1-enroll-login,desktop-start-fd\r\n"
        check_stand_ins(ready)
        with self.assertRaisesRegex(RuntimeError, "OKCOMP1"):
            check_stand_ins(ready.replace("OKCOMP1-ready", "windows-3"))

    def test_service_inventory_names_each_online_cpu_once(self):
        from test_session_devices import check_cpus
        listing = "cpu id=1 online=1\r\ncpu id=0 online=1\r\n"
        check_cpus(listing, 2)
        for bad in (listing.replace("id=1", "id=0"), listing.replace("online=1", "online=0"),
                    listing.replace("id=1", "id=2"), listing.splitlines()[0]):
            with self.assertRaises(RuntimeError):
                check_cpus(bad, 2)

    def test_tap_cannot_stall_on_a_qmp_reply_while_the_key_is_held(self):
        guest = workflow.apps.Guest.__new__(workflow.apps.Guest)
        guest.qmp, guest.pump = Mock(), Mock()
        for modifier in (None, "shift"):
            guest.qmp.reset_mock()
            guest.tap("d", modifier)
            guest.qmp.command.assert_called_once()
            events = guest.qmp.command.call_args.kwargs["events"]
            changes = [(e["data"]["key"]["data"], e["data"]["down"]) for e in events]
            pair = [("d", True), ("d", False)]
            self.assertEqual(changes, [("shift", True), *pair, ("shift", False)] if modifier else pair)

    def test_shutdown_requires_the_service_decision_and_clean_poweroff(self):
        ending = "OK_SESSIOND event=ending id=1 reason=shutdown\n"
        accepted = "NATIVE_PID1 scope=hardware profile=dependency-graph-v1 event=quiesced service=none pid=1 errno=0\n"
        clean = "OK_SHUTDOWN clean=1 action=poweroff\n"
        reply = "OK_DESKTOP request=shutdown result=ok\n"
        trace = ending + accepted + clean
        for text in (reply + trace, trace, ending + reply + accepted + clean):
            desktop.check_poweroff(text)
        for text in (reply + clean, ending + clean, accepted + clean, accepted + ending + clean,
                     trace.replace("clean=1", "clean=0"), trace.replace("poweroff", "reboot"),
                     "OK_SESSIOND event=power operation=poweroff result=refused\n" + trace,
                     reply.replace("ok", "refused") + trace):
            with self.assertRaises(RuntimeError):
                desktop.check_poweroff(text)

    def test_shell_passes_the_count_and_reports_host_crashes(self):
        args = SimpleNamespace(arch="rv64", qemu=Path("/q"), kernel=Path("/k"), native_profile=False, smp=4)
        guest = workflow.gate.Guest.__new__(workflow.gate.Guest)
        command, _ = guest.machine(args, Path("/d"), Path("/qmp"))
        self.assertEqual(command[command.index("-smp") + 1], "4")
        guest.process, guest.label = Mock(), "boot"
        for sig in (7, 11):
            guest.process.wait.return_value = -sig
            with patch.object(workflow.apps.select, "select", return_value=([1], [], [])), \
                    patch.object(workflow.apps.os, "read", return_value=b""), \
                    self.assertRaisesRegex(RuntimeError, f"host process died from signal {sig}"):
                guest.pump(0)

    def test_options(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                full = arch in ("rv32", "rv64")  # eight virtio-mmio slots
                command = self.command(arch, size=(800, 600), network="user", mouse=not full, text_console=True, restart=True)
                self.assertTrue(any(item.endswith("id=gpu0,xres=800,yres=600") for item in command))
                self.assertIn("user,id=net0", command)
                self.assertEqual(sum("netdev=net0" in item for item in command), 1)
                self.assertEqual(any("id=seatmouse" in item for item in command), not full)
                if full:
                    self.assertEqual(sum(bool(re.match(r"virtio-\w+-device", item)) for item in command), 8)
                    with self.assertRaises(ValueError):
                        self.command(arch, mouse=True)
                self.assertEqual("ramfb,id=ramfb0" in command, arch in RAMFB)
                self.assertNotIn("-no-reboot", command)
        for arch in ARCHES:
            command = self.command(arch, memory="1024M")
            self.assertEqual((command.count("-m"), command[command.index("-m") + 1]), (1, "1024M"))
        self.assertIn("socket,id=net0,fd=7", self.command("rv64", network="socket,fd=7"))

    def test_the_disk_is_kept_until_a_fresh_one_is_asked_for(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            for name, backends in (("qemu", "user"), ("bare", "socket")):
                (work / name).write_text(f"#!/bin/sh\n[ \"$2\" = help ] && echo {backends}\n[ \"$2\" = help ] || echo \"$@\"\n")
                (work / name).chmod(0o755)
            (work / "kernel.bin").write_bytes(b"kernel")
            (work / "image").write_bytes(b"new")
            disk = work / "disk.img"

            def run(*extra, qemu="qemu"):
                return subprocess.run([sys.executable, "-B", str(ROOT / "scripts/qemu_desktop.py"), "--arch", "x86_64",
                                       "--qemu", str(work / qemu), "--kernel", str(work / "kernel.bin"), "--rootfs",
                                       str(work / "image"), "--disk", str(disk), *extra], capture_output=True, text=True)
            printed = run("--print", "--smp", "2")
            self.assertIn("-smp 2", printed.stdout)
            self.assertEqual((printed.returncode, disk.exists()), (0, False), printed.stderr)
            first = run()
            self.assertEqual(first.returncode, 0, first.stderr)
            self.assertIn("user,id=net0", first.stdout)
            self.assertEqual(disk.read_bytes(), b"new")
            disk.write_bytes(b"used")
            os.utime(disk, (1, 1))
            again = run(qemu="bare")
            self.assertEqual(disk.read_bytes(), b"used")
            self.assertIn("keeps its older programs", again.stdout)
            self.assertIn("without a network", again.stdout)
            self.assertIn("-nic none", again.stdout)
            self.assertEqual(run("--fresh").returncode, 0)
            self.assertEqual(disk.read_bytes(), b"new")
            self.assertEqual(sorted(p.name for p in work.iterdir()), ["bare", "disk.img", "image", "kernel.bin", "qemu"])


if __name__ == "__main__":
    unittest.main()
