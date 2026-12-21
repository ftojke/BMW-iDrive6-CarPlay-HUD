# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test the exact QNX shell commands emitted by windows_installer.ps1.

Critically, PATH is restricted ONLY to the minimal QNX /bin whitelist proven on
real NBT Evo hu-omap units. Utilities from /usr/bin that may be absent on BMW
head units (id, cmp, cksum, hostname, rmdir, awk, grep, sed, etc.) are NOT in
PATH, so any accidental use of them immediately fails with exit code 127.
"""
import os
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
WRAPPER = ROOT / "hook" / "mm-ipod-wrapper.sh"

# Strict whitelist of external commands proven to exist in QNX /bin on hu-omap.
ALLOWED_BIN = ("cat", "chmod", "cp", "mv", "mkdir", "rm", "echo", "true", "false")


class QnxCommandTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="cphud-qnx-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

        # Build an isolated minimal /bin directory with ONLY the allowed tools.
        self.minbin = self.root / "minbin"
        self.minbin.mkdir()
        for name in ALLOWED_BIN:
            for cand in (f"/bin/{name}", f"/usr/bin/{name}"):
                if os.path.exists(cand):
                    os.symlink(cand, self.minbin / name)
                    break
            else:
                self.fail(f"Host missing basic POSIX tool {name}")

        self.mock("mount", 'echo "$*" >> "$TEST_ROOT/mounts"\n'
                  '[ "$1" != -ur ] || [ "${FAIL_REMOUNT:-0}" = 0 ]\n')
        self.mock("sync", 'echo sync >> "$TEST_ROOT/mounts"\n')
        self.mock("slay", 'echo "slay $*" >> "$TEST_ROOT/slay.log"\n')
        self.mock("sleep", "exit 0\n")
        self.mock("uname", '[ "${FAIL_SELFTEST:-0}" = 0 ] || exit 1\necho QNX\n')

        # Override cp ONLY when injecting a simulated disk-write failure.
        real_cp = os.readlink(self.minbin / "cp")
        (self.minbin / "cp").unlink()
        self.mock("cp", f'for arg do\n'
                  f'  if [ "$arg" = "${{FAIL_COPY_DEST:-}}" ]; then exit 1; fi\n'
                  f'done\nexec {real_cp} "$@"\n')

        # Deliberately create NO /tmp inside fake root; only /dev/shmem, /fs/sda0, /var/opt.
        (self.root / "dev/shmem").mkdir(parents=True)
        self.bin = self.root / "fs/sda0/opt/conn/bin/carplay/mm-ipod"
        self.cfg = self.root / "var/opt/conn/carplay/iap2_Wifi.cfg"
        self.dest = self.root / "fs/sda0/opt/aa-cp"
        self.bin.parent.mkdir(parents=True)
        self.cfg.parent.mkdir(parents=True)
        self.bin.write_bytes(b"\x7fELF\x01" + b"\x00" * 13 + b"\x28" + b"\x00" * 5)
        self.stock_bytes = self.bin.read_bytes()
        self.cfg.write_bytes(b"[wifi]\noriginal=yes\n")

        self.install_cmd = self.rewrite(os.environ["CPHUD_INSTALL_CMD"])
        self.uninstall_cmd = self.rewrite(os.environ["CPHUD_UNINSTALL_CMD"])
        self.selftest_cmd = self.rewrite(os.environ["CPHUD_SELFTEST_CMD"])

    def mock(self, name, body):
        p = self.minbin / name
        p.write_text("#!/bin/sh\n" + body)
        p.chmod(0o755)

    def rewrite(self, cmd):
        for p in ("/fs/sda0", "/var/opt", "/dev/shmem"):
            cmd = cmd.replace(p, str(self.root) + p)
        cmd = cmd.replace("/bin/uname", str(self.minbin / "uname"))
        return cmd

    def stage_payload(self, version="v0.9.0-beta\n", with_cfg=True):
        shmem = self.root / "dev/shmem"
        (shmem / "cphud_stage.so").write_bytes(b"hook-so-binary")
        for n in ("cphud_stage_waze", "cphud_stage_hg"):
            p = shmem / n
            p.write_text('#!/bin/sh\n[ "${FAIL_SIDECAR:-0}" = 0 ]\n')
        (shmem / "cphud_stage_wrapper.sh").write_bytes(WRAPPER.read_bytes())
        (shmem / "cphud_stage_version").write_text(version)
        if with_cfg:
            (shmem / "cphud_stage_cfg").write_text(
                "[wifi]\noriginal=yes\n\n[ident]\nsendmsgs=0x5200,0x5203\nrecvmsgs=0x5201,0x5202,0x5204\n"
            )

    def run_sh(self, cmd, **extra_env):
        env = {"PATH": str(self.minbin), "TEST_ROOT": str(self.root), **extra_env}
        return subprocess.run(["/bin/sh", "-c", cmd], env=env, text=True, capture_output=True, timeout=10)

    def test_missing_usr_bin_tools_would_fail(self):
        for forbidden in ("id", "cmp", "cksum", "hostname", "rmdir", "awk", "grep"):
            res = self.run_sh(f"{forbidden}")
            self.assertNotEqual(res.returncode, 0, f"{forbidden} should not be in minimal PATH")

    def test_fresh_install_legacy_update_and_uninstall(self):
        self.stage_payload()
        res = self.run_sh(self.selftest_cmd)
        self.assertEqual(res.returncode, 0, res.stderr)

        res = self.run_sh(self.install_cmd)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(self.bin.read_bytes(), WRAPPER.read_bytes())
        self.assertEqual(self.bin.with_name("mm-ipod.real").read_bytes(), self.stock_bytes)
        self.assertEqual((self.dest / "VERSION").read_text(), "v0.9.0-beta\n")
        self.assertIn("[ident]", self.cfg.read_text())
        self.assertEqual(self.cfg.with_name("iap2_Wifi.cfg.orig").read_text(), "[wifi]\noriginal=yes\n")
        self.assertTrue(self.bin.stat().st_mode & stat.S_IXUSR)
        self.assertEqual(list((self.root / "dev/shmem").glob("cphud_stage*")), [])

        # Simulate legacy installation (no VERSION file, active PID files) then update
        (self.dest / "VERSION").unlink()
        (self.root / "dev/shmem/cphud_hg.pid").write_text("123\n")
        self.stage_payload(version="v0.9.1-beta\n", with_cfg=False)
        res = self.run_sh(self.install_cmd)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(self.bin.with_name("mm-ipod.real").read_bytes(), self.stock_bytes)
        self.assertEqual((self.dest / "VERSION").read_text(), "v0.9.1-beta\n")
        self.assertEqual(self.cfg.read_text().count("[ident]"), 1)
        self.assertIn("slay -s TERM -Q cphud-hg", (self.root / "slay.log").read_text())

        # Uninstall restores stock binary & config and cleans up /opt/aa-cp + /var/opt/aa-cp
        var_data = self.root / "var/opt/aa-cp"
        var_data.mkdir(parents=True)
        (var_data / "hg.off").write_text("1\n")
        res = self.run_sh(self.uninstall_cmd)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(self.bin.read_bytes(), self.stock_bytes)
        self.assertFalse(self.bin.with_name("mm-ipod.real").exists())
        self.assertEqual(self.cfg.read_text(), "[wifi]\noriginal=yes\n")
        self.assertFalse(self.dest.exists())
        self.assertFalse(var_data.exists())

    def test_no_sync_both_actions(self):
        (self.minbin / "sync").unlink()
        self.stage_payload()
        for command in (self.install_cmd, self.uninstall_cmd):
            res = self.run_sh(command)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertNotIn("sync", res.stderr)
        self.assertEqual((self.root / "mounts").read_text().count("-ur"), 2)

    def test_sync_error_still_remounts(self):
        self.mock("sync", "exit 1\n")
        self.stage_payload()
        for command in (self.install_cmd, self.uninstall_cmd):
            self.assertNotEqual(self.run_sh(command).returncode, 0)
        self.assertEqual((self.root / "mounts").read_text().count("-ur"), 2)

    def test_hangup_after_mount(self):
        self.stage_payload()
        result = self.run_sh(self.install_cmd.replace("ok=0", "kill -HUP $$", 1))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("-ur", (self.root / "mounts").read_text())

    def test_failed_remount_never_reports_success(self):
        self.stage_payload()
        for command in (self.install_cmd, self.uninstall_cmd):
            res = self.run_sh(command, FAIL_REMOUNT="1")
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("Read-only remount failed", res.stderr)

    def test_exit_after_mount_restores_read_only(self):
        for command in (self.install_cmd, self.uninstall_cmd):
            res = self.run_sh(command.replace("ok=0", "exit 9", 1))
            self.assertEqual(res.returncode, 9)
        self.assertEqual((self.root / "mounts").read_text().count("-ur"), 2)

    def test_copy_failure_leaves_mm_ipod_stock_and_remounts_ro(self):
        self.stage_payload()
        res = self.run_sh(self.install_cmd, FAIL_COPY_DEST=str(self.dest / "cphud-hg"))
        self.assertNotEqual(res.returncode, 0)
        self.assertEqual(self.bin.read_bytes(), self.stock_bytes)
        self.assertFalse(self.bin.with_name("mm-ipod.real").exists())
        mounts = (self.root / "mounts").read_text()
        self.assertIn("-uw", mounts)
        self.assertIn("-ur", mounts)

    def test_uninstall_succeeds_even_if_cfg_orig_missing(self):
        self.stage_payload()
        self.assertEqual(self.run_sh(self.install_cmd).returncode, 0)
        self.cfg.with_name("iap2_Wifi.cfg.orig").unlink()
        res = self.run_sh(self.uninstall_cmd)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(self.bin.read_bytes(), self.stock_bytes)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
