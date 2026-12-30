"""A kernel boot marker must not hide a failed distribution extension."""

import contextlib
import importlib.util
import io
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


source = Path(__file__).resolve().parents[2] / "scripts/qemu_distro.py"
spec = importlib.util.spec_from_file_location("qemu_distro", source)
distro = importlib.util.module_from_spec(spec)
spec.loader.exec_module(distro)


# What modules/boot/driver_modules.cpp prints when every driver module loads.
DRIVER_MODULE_MARKERS = ["OK_DRIVER_MODULE name=virtio-blk state=loaded\n",
                         "OK_DRIVER_MODULE name=virtio-rng state=loaded\n",
                         "OK_DRIVER_MODULE name=virtio-net state=loaded\n"]


class DistroMarkerTests(unittest.TestCase):
    def test_failure_preserves_guest_disk_without_mutating_input(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            qemu, kernel, disk = (root / name for name in ("qemu", "kernel.bin", "root.img"))
            for path in (qemu, kernel, disk):
                path.write_bytes(b"pristine")
            failed = root / "failure"

            def failed_guest(command, *args):
                attached = next(value for value in command if value.startswith("file=") and ",if=none" in value)
                Path(attached[5:].split(",")[0]).write_bytes(b"guest mutation")
                return 124

            argv = ["qemu_distro", "--arch", "loongarch64", "--qemu", str(qemu),
                    "--kernel", str(kernel), "--rootfs", str(disk), "--fs", "ext4",
                    "--failure-dir", str(failed)]
            with patch.object(sys, "argv", argv), patch.object(distro, "run_until_marker", failed_guest), \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(distro.main(), 124)
            self.assertEqual(disk.read_bytes(), b"pristine")
            self.assertEqual((failed / "root.img").read_bytes(), b"guest mutation")
            result = json.loads((failed / "result.json").read_text())
            self.assertEqual(result["disk_sha256"], hashlib.sha256(b"guest mutation").hexdigest())
            self.assertEqual(result["exit_code"], 124)

    def run_guest_output(self, lines, native=False, storage=False, journalled=False, release=False):
        # The script deliberately uses real pipes/process exit, including the
        # case where a core marker is followed by an extension failure.
        code = "import os\n"
        code += "\n".join(f"os.write(1, {line.encode()!r})" for line in lines)
        with contextlib.redirect_stdout(io.StringIO()):
            return distro.run_until_marker([sys.executable, "-u", "-c", code], 1.0,
                                           native, storage, journalled, release)

    def test_native_run_requires_actual_userland_and_preemption(self):
        gui = "OK_DISTRIBUTION boot=complete\n"
        user = "OK_USERLAND scope=hardware acceptance=pass shell_pipeline=pass\n"
        timer = "OK_NATIVE scope=hardware timer=preempted\n"
        paths = "OK_PATH scope=hardware relative_exec=pass symlink=pass\n"
        vm = "OK_VM_NATIVE scope=hardware map=pass zero=pass protect=pass unmap=pass fork=pass pressure=pass\n"
        paged_vm = "OK_VM_PAGED scope=hardware pages=192 fork=pass none=pass remap=pass rollback=pass cleanup=pass\n"
        shared_vm = "OK_VM_SHARED scope=hardware fork=pass private_isolation=pass protect=pass none=pass partial_unmap=pass fixed=pass exec_exit=pass pressure=pass cleanup=pass\n"
        clock = "OK_TIME_NATIVE scope=hardware monotonic=pass sleep=pass absolute=pass sibling=pass validation=pass\n"
        sleep = "OK_SLEEP_NATIVE scope=hardware sole_sleeper=pass\n"
        poll = "OK_POLL_NATIVE scope=hardware nonblock=pass readiness=pass timeout=pass wake=pass peer_close=pass\n"
        quota = "OK_VM_QUOTA scope=hardware resource=address-space refused=enomem restored=pass\n"
        fork_copy = ("OK_VM_FORK_COPY scope=hardware parent_store=pass parent_kernel_copy=pass "
                     "child_kernel_copy=pass child_store=pass\n")
        file_ram = ("OK_VM_FILE_PRIVATE scope=hardware ram=pass offset=pass short_length=pass tail_zero=pass "
                    "errno=pass unlink=pass private_write=pass fork=pass\n")
        self.assertEqual(self.run_guest_output([gui], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, user], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, timer, user], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, timer, user], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, timer, user], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, timer, user, clock], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, timer, user, clock, sleep], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, timer, user, clock, sleep, poll], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, paged_vm, timer, user, clock, sleep, poll], native=True), 124)
        # The pressure phase must have run against a real per-process quota.
        self.assertEqual(self.run_guest_output([gui, paths, vm, paged_vm, shared_vm, timer, user, clock, sleep, poll], native=True), 124)
        self.assertEqual(self.run_guest_output([gui, paths, vm, paged_vm, shared_vm, quota, timer, user, clock, sleep, poll], native=True), 124)
        # Both directions of fork private-page isolation must have been observed.
        self.assertEqual(self.run_guest_output([gui, paths, vm, paged_vm, shared_vm, quota, fork_copy, timer, user, clock, sleep, poll], native=True), 124)
        # A file mapping on the RAM root, whose marker an ext4 run does not give.
        ext4 = file_ram.replace("ram=pass", "ext4=pass")
        self.assertEqual(self.run_guest_output([*DRIVER_MODULE_MARKERS, gui, paths, vm, paged_vm, shared_vm, quota, fork_copy, ext4, timer, user, clock, sleep, poll], native=True), 124)
        # And the driver modules must have loaded.
        self.assertEqual(self.run_guest_output([*DRIVER_MODULE_MARKERS, gui, paths, vm, paged_vm, shared_vm, quota, fork_copy, file_ram, timer, user, clock, sleep, poll], native=True), 0)
        self.assertEqual(self.run_guest_output([gui, "POSIX_CHECK failed: fork\n"], native=True), 1)

    def test_symlink_gap_is_rejected_on_every_filesystem(self):
        lines = ["OK_DISTRIBUTION boot=complete\n",
                 "OK_USERLAND scope=hardware acceptance=pass shell_pipeline=pass\n",
                 "OK_NATIVE scope=hardware timer=preempted\n",
                 "OK_TIME_NATIVE scope=hardware monotonic=pass sleep=pass absolute=pass sibling=pass validation=pass\n",
                 "OK_SLEEP_NATIVE scope=hardware sole_sleeper=pass\n",
                 "OK_POLL_NATIVE scope=hardware nonblock=pass readiness=pass timeout=pass wake=pass peer_close=pass\n",
                 "OK_VM_NATIVE scope=hardware map=pass zero=pass protect=pass unmap=pass fork=pass pressure=pass\n",
                 "OK_PATH scope=hardware relative_exec=pass symlink=unsupported-filesystem\n",
                 "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=none\n"]
        self.assertEqual(self.run_guest_output(lines, native=True), 124)
        self.assertEqual(self.run_guest_output(lines, native=True, storage=True), 124)

    def test_ext4_requires_a_real_storage_mount(self):
        gui = "OK_DISTRIBUTION boot=complete\n"
        mounted = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=none\n"
        file_private = "OK_VM_FILE_PRIVATE scope=hardware ext4=pass offset=pass short_length=pass tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass\n"
        self.assertEqual(self.run_guest_output([gui], storage=True), 124)
        self.assertEqual(self.run_guest_output([gui, mounted], storage=True), 124)
        self.assertEqual(self.run_guest_output([gui, mounted, file_private], storage=True), 0)
        self.assertEqual(self.run_guest_output([gui, "OK_STORAGE source=archive reason=non-ext4-media\n"], storage=True), 1)

    def test_release_image_requires_the_mount_without_acceptance_markers(self):
        gui = "OK_DISTRIBUTION boot=complete\n"
        mounted = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=none\n"
        self.assertEqual(self.run_guest_output([gui], storage=True, release=True), 124)
        self.assertEqual(self.run_guest_output([gui, mounted], storage=True, release=True), 0)
        self.assertEqual(self.run_guest_output([gui, "OK_STORAGE source=archive reason=non-ext4-media\n"],
                                               storage=True, release=True), 1)

    def test_journalled_profile_requires_its_exact_mount_marker(self):
        gui = "OK_DISTRIBUTION boot=complete\n"
        legacy = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=none\n"
        journalled = "OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw journal=ordered-data\n"
        file_private = "OK_VM_FILE_PRIVATE scope=hardware ext4=pass offset=pass short_length=pass tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass\n"
        self.assertEqual(self.run_guest_output([gui, legacy, file_private], storage=True, journalled=True), 124)
        self.assertEqual(self.run_guest_output([gui, journalled, file_private], storage=True, journalled=True), 0)

    def test_all_profiles_have_native_qemu_commands(self):
        arches = ("i386", "x86_64", "arm32", "aarch64", "rv32", "rv64", "loongarch64", "mips", "mips64", "ppc")
        for arch in arches:
            command = distro.command_for(Path("qemu"), arch, Path("kernel.bin"), Path("root.img"), "none")
            self.assertIn("stdio", command)
            self.assertEqual(command.count("rng-random,id=entropy0,filename=/dev/urandom"), 1)
            self.assertEqual(command.count("-object"), 1)
            if arch in {"arm32", "aarch64", "rv32", "rv64"}:
                self.assertIn("virtio-blk-device,drive=fsdisk", command)
                self.assertEqual(command.count("virtio-mmio.force-legacy=false"), 1)
                self.assertEqual(command.count("virtio-rng-device,rng=entropy0"), 1)
            else:
                self.assertNotIn("virtio-mmio.force-legacy=false", command)
                self.assertEqual(command.count("virtio-rng-pci-non-transitional,rng=entropy0"), 1)
            if arch == "i386":
                self.assertIn("max", command)
            if arch == "ppc":
                self.assertNotIn("-cpu", command)
                self.assertNotIn("-smp", command)
                self.assertNotIn("-accel", command)

    def test_every_profile_names_its_guest_memory_once(self):
        arches = ("i386", "x86_64", "arm32", "aarch64", "rv32", "rv64", "loongarch64", "mips", "mips64", "ppc")
        for arch in arches:
            for kernel in ("kernel.bin", "kernel.elf"):
                with self.subTest(arch=arch, kernel=kernel):
                    command = distro.command_for(Path("qemu"), arch, Path(kernel), Path("root.img"), "none")
                    self.assertEqual(command.count("-m"), 1)
        for arch in ("i386", "x86_64"):
            command = distro.command_for(Path("qemu"), arch, Path("kernel.bin"), Path("root.img"), "none")
            self.assertIn("file=kernel.bin,format=raw,if=ide,snapshot=on", command)
            self.assertEqual(command[command.index("-m") + 1], "512M")

    def test_explicit_no_entropy_controls_have_no_rng_device(self):
        arches = ("i386", "x86_64", "arm32", "aarch64", "rv32", "rv64", "loongarch64", "mips", "mips64", "ppc")
        for arch in arches:
            with self.subTest(arch=arch):
                command = distro.command_for(Path("qemu"), arch, Path("kernel.bin"), Path("root.img"), "none",
                                             entropy="none")
                self.assertNotIn("-object", command)
                self.assertFalse(any("virtio-rng" in item for item in command))
                self.assertEqual(command.count("virtio-mmio.force-legacy=false"),
                                 int(arch in {"arm32", "aarch64", "rv32", "rv64"}))
        with self.assertRaisesRegex(ValueError, "entropy"):
            distro.command_for(Path("qemu"), "ppc", Path("kernel.bin"), Path("root.img"), "none",
                               entropy="invalid")

    def test_explicit_native_ppc_profile_has_one_cpu_selection(self):
        command = distro.command_for(Path("qemu"), "ppc", Path("kernel.bin"), Path("root.img"), "none",
                                     native_profile=True)
        self.assertEqual(command.count("-cpu"), 1)
        self.assertEqual(command[command.index("-cpu") + 1], "e500v2_v22")
        self.assertEqual(command.count("-smp"), 1)
        self.assertEqual(command[command.index("-smp") + 1], "1")
        self.assertEqual(command.count("-accel"), 1)
        self.assertEqual(command[command.index("-accel") + 1], "tcg,thread=single")

    def test_single_cpu_command_lines_name_no_cpu_count(self):
        arches = ("i386", "x86_64", "arm32", "aarch64", "rv32", "rv64", "loongarch64", "mips", "mips64", "ppc")
        for arch in arches:
            with self.subTest(arch=arch):
                default = distro.command_for(Path("qemu"), arch, Path("kernel.bin"), Path("root.img"), "none")
                self.assertEqual(distro.command_for(Path("qemu"), arch, Path("kernel.bin"), Path("root.img"),
                                                    "none", cpus=1), default)
                self.assertNotIn("-smp", default)
        # The explicit native PPC profile keeps its own single-CPU selection.
        native = distro.command_for(Path("qemu"), "ppc", Path("kernel.bin"), Path("root.img"), "none",
                                    native_profile=True, cpus=1)
        self.assertEqual(native[native.index("-smp") + 1], "1")
        self.assertEqual(native.count("-smp"), 1)

    def test_multi_cpu_command_lines_add_one_cpu_count(self):
        arches = ("i386", "x86_64", "arm32", "aarch64", "rv32", "rv64", "loongarch64", "mips", "mips64", "ppc")
        for arch in arches:
            for kernel in ("kernel.bin", "kernel.elf"):
                with self.subTest(arch=arch, kernel=kernel):
                    default = distro.command_for(Path("qemu"), arch, Path(kernel), Path("root.img"), "none")
                    command = distro.command_for(Path("qemu"), arch, Path(kernel), Path("root.img"), "none",
                                                 cpus=4)
                    self.assertEqual(command.count("-smp"), 1)
                    at = command.index("-smp")
                    self.assertEqual(command[at + 1], "4")
                    # Nothing else changes: the count is the only addition.
                    self.assertEqual(command[:at] + command[at + 2:], default)
        x86 = distro.command_for(Path("qemu"), "x86_64", Path("kernel.bin"), Path("root.img"), "none", cpus=2)
        self.assertEqual(x86[x86.index("-display") + 2:x86.index("-display") + 4], ["-smp", "2"])

    def test_cpu_count_is_bounded_and_native_ppc_stays_single_cpu(self):
        for cpus in (0, -1, 17, True, 2.0, "2"):
            with self.subTest(cpus=cpus), self.assertRaisesRegex(ValueError, "cpus"):
                distro.command_for(Path("qemu"), "x86_64", Path("kernel.bin"), Path("root.img"), "none",
                                   cpus=cpus)
        with self.assertRaisesRegex(ValueError, "single-CPU"):
            distro.command_for(Path("qemu"), "ppc", Path("kernel.bin"), Path("root.img"), "none",
                               native_profile=True, cpus=2)
        plain = distro.command_for(Path("qemu"), "ppc", Path("kernel.bin"), Path("root.img"), "none", cpus=2)
        self.assertEqual(plain[plain.index("-smp") + 1], "2")

    def test_smp_reports_are_judged_per_profile(self):
        def problem(line, arch, cpus, **kwargs):
            fields = distro.smp_fields(line)
            self.assertIsNotNone(fields)
            return distro.smp_problem(fields, arch, cpus, **kwargs)
        up = "OK_SMP scope=hardware cpus=1 online=1 ap_start=unsupported ipi=unsupported reason=profile-up"
        self.assertIsNone(distro.smp_fields("OK_SMP scope=model topology=pass per_cpu=pass ap_start=unsupported"))
        for arch, method in (("x86_64", "sipi"), ("aarch64", "psci"), ("rv64", "clint-msip")):
            with self.subTest(arch=arch, method=method):
                self.assertIsNone(problem(f"OK_SMP scope=hardware cpus=2 online=2 ap_start={method} ipi=pass",
                                          arch, 2))
                self.assertIsNotNone(problem(f"OK_SMP scope=hardware cpus=4 online=3 ap_start={method} "
                                             "ipi=pass reason=secondary-start-failed", arch, 4))
                self.assertIsNotNone(problem(f"OK_SMP scope=hardware cpus=2 online=2 ap_start={method} ipi=fail",
                                             arch, 2))
                self.assertIsNotNone(problem(f"OK_SMP scope=hardware cpus=4 online=4 ap_start={method} ipi=pass",
                                             arch, 2))
                self.assertIsNotNone(problem(up, arch, 2))
                self.assertIsNone(problem(up, arch, 2, allow_up=True))
                self.assertIsNotNone(problem(f"OK_SMP scope=hardware cpus=4 online=2 ap_start={method} ipi=pass "
                                             "reason=secondary-start-failed", arch, 4, allow_up=True))
                self.assertIsNone(problem("OK_SMP scope=hardware cpus=1 online=1 ap_start=unsupported "
                                          "ipi=unsupported reason=single-cpu", arch, 1))
        self.assertIsNotNone(problem("OK_SMP scope=hardware cpus=2 online=2 ap_start=unsupported ipi=pass",
                                     "x86_64", 2))
        for arch in ("i386", "arm32", "rv32", "loongarch64", "mips", "mips64", "ppc"):
            with self.subTest(arch=arch):
                self.assertIsNone(problem(up, arch, 2))
                self.assertIsNone(problem("OK_SMP scope=hardware cpus=2 online=1 ap_start=unsupported "
                                          "ipi=unsupported reason=profile-up", arch, 2))
                self.assertIsNotNone(problem("OK_SMP scope=hardware cpus=2 online=2 ap_start=sipi ipi=pass",
                                             arch, 2))
                self.assertIsNotNone(problem("OK_SMP scope=hardware cpus=1 online=1 ap_start=unsupported "
                                             "ipi=unsupported", arch, 2))
        self.assertEqual(problem("OK_SMP scope=hardware cpus=two online=1", "x86_64", 2), "malformed OK_SMP report")

    def test_multi_cpu_run_requires_a_fitting_smp_report(self):
        gui = "OK_DISTRIBUTION boot=complete\n"
        smp = "OK_SMP scope=hardware cpus=2 online=2 ap_start=sipi ipi=pass\n"
        up = "OK_SMP scope=hardware cpus=1 online=1 ap_start=unsupported ipi=unsupported reason=profile-up\n"

        def run(lines, arch, cpus):
            code = "import os\n" + "\n".join(f"os.write(1, {line.encode()!r})" for line in lines)
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                return distro.run_until_marker([sys.executable, "-u", "-c", code], 1.0, arch=arch, cpus=cpus)
        self.assertEqual(run([gui], "x86_64", 2), 124)
        self.assertEqual(run([smp, gui], "x86_64", 2), 0)
        self.assertEqual(run([up, gui], "x86_64", 2), 1)
        self.assertEqual(run([up, gui], "arm32", 2), 0)
        self.assertEqual(run([smp, gui], "arm32", 2), 1)
        # A single-CPU run neither needs nor judges the report.
        self.assertEqual(run([gui], "x86_64", 1), 0)
        self.assertEqual(run([smp, gui], "x86_64", 1), 0)
        with self.assertRaisesRegex(ValueError, "architecture"):
            distro.run_until_marker([sys.executable, "-c", "pass"], 1.0, cpus=2)

    def test_smp_irq_reports_must_spread_device_lines(self):
        problem = distro.smp_irqs_problem
        self.assertIsNone(problem("OK_SMP_IRQS scope=hardware cpu0=0:3:175 cpu1=3:0:0 routes=1@1,4@0,11@1,12@0"))
        self.assertIsNone(problem("OK_SMP_IRQS scope=hardware cpu0=0:3:9 cpu1=0:0:0 cpu2=0:0:0 cpu3=3:0:0 "
                                  "routes=1@1,4@0,11@3,12@0"))
        # rv64's acceptance drives almost no device line: none ran on CPU 1.
        self.assertIsNone(problem("OK_SMP_IRQS scope=hardware cpu0=1:0:148 cpu1=0:1:0 routes=6@0,7@1,8@0,10@0"))
        self.assertIn("not online", problem("OK_SMP_IRQS scope=hardware cpu0=4:3:9 cpu1=0:1:0 routes=1@2,4@0"))
        self.assertIn("routed to CPUs [0]", problem("OK_SMP_IRQS scope=hardware cpu0=4:3:9 cpu1=2:0:0 routes=1@0,4@0"))
        self.assertIn("fewer than two", problem("OK_SMP_IRQS scope=hardware cpu0=4:3:9 routes=1@0"))
        self.assertEqual(problem("OK_SMP_IRQS scope=hardware cpu0=x:3:9 cpu1=1:0:0 routes=1@1"),
                         "malformed OK_SMP_IRQS report")

    def test_native_multi_cpu_run_requires_spread_device_lines(self):
        smp = "OK_SMP scope=hardware cpus=2 online=2 ap_start=sipi ipi=pass\n"
        none = "OK_SMP_IRQS scope=hardware cpu0=3:3:9 cpu1=0:0:0 routes=1@0,4@0\n"
        served = "OK_SMP_IRQS scope=hardware cpu0=3:3:9 cpu1=0:0:0 routes=1@1,4@0\n"
        markers = ["OK_DISTRIBUTION boot=complete\n", "OK_USERLAND scope=hardware acceptance=pass shell_pipeline=pass\n",
                   *DRIVER_MODULE_MARKERS,
                   "OK_NATIVE scope=hardware timer=preempted\n",
                   "OK_PATH scope=hardware relative_exec=pass symlink=pass\n",
                   "OK_VM_NATIVE scope=hardware map=pass zero=pass protect=pass unmap=pass fork=pass pressure=pass\n",
                   "OK_VM_PAGED scope=hardware pages=192 fork=pass none=pass remap=pass rollback=pass cleanup=pass\n",
                   "OK_VM_SHARED scope=hardware fork=pass private_isolation=pass protect=pass none=pass "
                   "partial_unmap=pass fixed=pass exec_exit=pass pressure=pass cleanup=pass\n",
                   "OK_TIME_NATIVE scope=hardware monotonic=pass sleep=pass absolute=pass sibling=pass validation=pass\n",
                   "OK_SLEEP_NATIVE scope=hardware sole_sleeper=pass\n",
                   "OK_POLL_NATIVE scope=hardware nonblock=pass readiness=pass timeout=pass wake=pass peer_close=pass\n",
                   "OK_VM_QUOTA scope=hardware resource=address-space refused=enomem restored=pass\n",
                   "OK_VM_FORK_COPY scope=hardware parent_store=pass parent_kernel_copy=pass "
                   "child_kernel_copy=pass child_store=pass\n",
                   "OK_VM_FILE_PRIVATE scope=hardware ram=pass offset=pass short_length=pass "
                   "tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass\n"]

        def run(lines, arch="x86_64"):
            code = "import os\n" + "\n".join(f"os.write(1, {line.encode()!r})" for line in lines)
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                return distro.run_until_marker([sys.executable, "-u", "-c", code], 1.0, True, arch=arch, cpus=2)
        self.assertEqual(run([smp, *markers]), 124)
        self.assertEqual(run([smp, none, *markers]), 124)
        self.assertEqual(run([smp, none, served, *markers]), 0)
        self.assertEqual(run([smp, "OK_SMP_IRQS scope=hardware cpu0=x routes=\n", *markers]), 1)

    def test_native_run_requires_the_driver_modules(self):
        native = ["OK_DISTRIBUTION boot=complete\n", "OK_USERLAND scope=hardware acceptance=pass shell_pipeline=pass\n",
                  "OK_NATIVE scope=hardware timer=preempted\n",
                  "OK_PATH scope=hardware relative_exec=pass symlink=pass\n",
                  "OK_VM_NATIVE scope=hardware map=pass zero=pass protect=pass unmap=pass fork=pass pressure=pass\n",
                  "OK_VM_PAGED scope=hardware pages=192 fork=pass none=pass remap=pass rollback=pass cleanup=pass\n",
                  "OK_VM_SHARED scope=hardware fork=pass private_isolation=pass protect=pass none=pass "
                  "partial_unmap=pass fixed=pass exec_exit=pass pressure=pass cleanup=pass\n",
                  "OK_TIME_NATIVE scope=hardware monotonic=pass sleep=pass absolute=pass sibling=pass validation=pass\n",
                  "OK_SLEEP_NATIVE scope=hardware sole_sleeper=pass\n",
                  "OK_POLL_NATIVE scope=hardware nonblock=pass readiness=pass timeout=pass wake=pass peer_close=pass\n",
                  "OK_VM_QUOTA scope=hardware resource=address-space refused=enomem restored=pass\n",
                  "OK_VM_FORK_COPY scope=hardware parent_store=pass parent_kernel_copy=pass "
                  "child_kernel_copy=pass child_store=pass\n",
                  "OK_VM_FILE_PRIVATE scope=hardware ram=pass offset=pass short_length=pass "
                  "tail_zero=pass errno=pass unlink=pass private_write=pass fork=pass\n"]
        cycle = "OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=pass\n"

        def run(lines):
            code = "import os\n" + "\n".join(f"os.write(1, {line.encode()!r})" for line in lines)
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                return distro.run_until_marker([sys.executable, "-u", "-c", code], 1.0, True)
        self.assertEqual(run(native), 124)
        self.assertEqual(run([*DRIVER_MODULE_MARKERS, *native]), 0)
        for nic in ("e1000", "e1000e", "igb", "rtl8168"):
            self.assertEqual(run([*DRIVER_MODULE_MARKERS[:2], f"OK_DRIVER_MODULE name={nic} state=loaded\n", *native]), 0)
        self.assertEqual(run([*DRIVER_MODULE_MARKERS[:2], "OK_DRIVER_MODULE name=rtl8139 state=loaded\n", *native]), 124)
        absent_rng = [DRIVER_MODULE_MARKERS[0], "OK_DRIVER_MODULE name=virtio-rng state=absent\n",
                      DRIVER_MODULE_MARKERS[2]]
        self.assertEqual(run([*absent_rng, *native]), 0)
        # A debug image must also show the virtio-rng unload, reload and refusal.
        self.assertEqual(run(["OK_MODE debug\n", *DRIVER_MODULE_MARKERS, *native]), 124)
        self.assertEqual(run(["OK_MODE debug\n", *DRIVER_MODULE_MARKERS, cycle, *native]), 0)
        self.assertEqual(run(["OK_DRIVER_MODULE name=virtio-blk state=failed\n", *native]), 1)
        self.assertEqual(run(["OK_DRIVER_MODULE name=virtio-rng cycle=fail\n", *native]), 1)
        self.assertEqual(run([cycle.replace("unload_refusal=pass", "unload_refusal=fail"), *native]), 1)
        self.assertEqual(run(["OK_DRIVER_MODULE code_sync=fail online_cpus=4\n", *DRIVER_MODULE_MARKERS, *native]), 1)
        self.assertEqual(run([*DRIVER_MODULE_MARKERS, "OK_DRIVER_MODULE code_sync=pass online_cpus=4\n", *native]), 0)

    def test_cli_forwards_the_cpu_count(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            qemu, kernel, disk = (root / name for name in ("qemu", "kernel.bin", "root.img"))
            for path in (qemu, kernel, disk):
                path.write_bytes(b"pristine")
            seen = []

            def guest(command, *args):
                seen.append((command, args))
                return 0

            base = ["qemu_distro", "--arch", "x86_64", "--qemu", str(qemu), "--kernel", str(kernel),
                    "--rootfs", str(disk), "--fs", "simplefs"]
            for extra, cpus, storage in (([], 1, "virtio"), (["--smp", "3", "--storage", "nvme"], 3, "nvme")):
                with patch.object(sys, "argv", base + extra), patch.object(distro, "run_until_marker", guest), \
                        contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(distro.main(), 0)
                command, args = seen.pop()
                self.assertEqual(args[-3:], ("x86_64", cpus, storage))
                self.assertEqual("-smp" in command, cpus > 1)
                if cpus > 1:
                    self.assertEqual(command[command.index("-smp") + 1], "3")
            for extra in (["--smp", "0"], ["--smp", "17"], ["--arch", "ppc", "--native-profile", "--smp", "2"]):
                with patch.object(sys, "argv", base + extra), patch.object(distro, "run_until_marker", guest), \
                        contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit):
                    distro.main()

    def test_core_boot_does_not_complete_distro_validation(self):
        self.assertEqual(self.run_guest_output(["OK_DEBUG boot=complete\n"]), 124)

    def test_core_test_pass_does_not_complete_distro_validation(self):
        self.assertEqual(self.run_guest_output(["OK_TEST_PASS arch=x86_64\n"]), 124)

    def test_extension_failure_is_not_reported_as_success(self):
        self.assertEqual(self.run_guest_output(["OK_TEST_FAIL extension-start=failed\n"]), 1)

    def test_release_extension_failure_is_detected(self):
        self.assertEqual(self.run_guest_output(["OK_BOOT_EXTENSION boot=failed\n"]), 1)

    def test_os_completion_marker_passes(self):
        self.assertEqual(self.run_guest_output(["OK_DISTRIBUTION boot=complete\n"]), 0)

    def test_markers_in_one_pipe_chunk_are_drained(self):
        self.assertEqual(self.run_guest_output([
            "OK_DEBUG boot=complete\nOK_TEST_PASS arch=x86_64\nOK_DISTRIBUTION boot=complete\n"
        ]), 0)

    def test_failure_after_core_boot_is_detected(self):
        self.assertEqual(self.run_guest_output([
            "OK_DEBUG boot=complete\nOK_TEST_PASS arch=x86_64\nOK_TEST_FAIL extension-start=failed\n"
        ]), 1)


if __name__ == "__main__":
    unittest.main()
