# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Exercise the QNX transaction in a temporary fake filesystem with mocked QNX tools.

Run on a POSIX host: python3 -m unittest discover -s tests -p test_installer_remote.py
No SSH connection or real head-unit paths are used.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "tools" / "installer_remote.sh"
WRAPPER = Path(__file__).resolve().parents[1] / "hook" / "mm-ipod-wrapper.sh"


class RemoteInstallerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="cphud-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.stage = self.root / "tmp" / "cphud-installer-test"
        self.stage.mkdir(parents=True)
        self.bin = self.root / "fs/sda0/opt/conn/bin/carplay/mm-ipod"
        self.cfg = self.root / "var/opt/conn/carplay/iap2_Wifi.cfg"
        self.dest = self.root / "fs/sda0/opt/aa-cp"
        self.bin.parent.mkdir(parents=True)
        self.cfg.parent.mkdir(parents=True)
        self.bin.write_bytes(b"stock executable\n")
        self.cfg.write_bytes(b"[wifi]\noriginal=yes\n")
        self.tools = self.root / "tools"
        self.tools.mkdir()
        self.tool("mount", 'echo "$*" >> "$TEST_ROOT/mounts"\n'
                  '[ "$1" != -ur ] || [ "${FAIL_REMOUNT:-0}" = 0 ]\n')
        self.tool("sync", "exit 0\n")
        self.tool("pidin", '[ "${FAIL_PIDIN:-0}" = 0 ] || exit 1\n'
                  'if [ "${LIVE_CARPLAY:-0}" = 1 ]; then echo "123 cphud-waze"; fi\n')
        self.tool("uname", '[ "${FAIL_SELFTEST:-0}" = 0 ] || exit 1\necho QNX\n')
        self.tool("cp", 'for arg do\n'
                  '  if [ "$arg" = "${FAIL_COPY_DEST:-}" ] && [ ! -f "$TEST_ROOT/injected" ]; then\n'
                  '    touch "$TEST_ROOT/injected"; exit 1\n'
                  '  fi\n'
                  'done\nexec /bin/cp "$@"\n')
        self.tool("grep", '[ "${FAIL_GREP:-0}" = 0 ] || exit 2\n'
                  'if [ "${FAIL_CONFIG_GREP:-0}" = 1 ]; then\n'
                  '  case "$*" in *new-config*) exit 2 ;; esac\n'
                  'fi\nexec /bin/grep "$@"\n')
        self.env = dict(os.environ, PATH=str(self.tools) + ":" + os.environ["PATH"],
                        TEST_ROOT=str(self.root))
        script = SCRIPT.read_text()
        for path in ("/fs/sda0", "/var/opt/conn", "/var/opt/aa-cp", "/tmp/cphud-installer"):
            script = script.replace(path, str(self.root) + path)
        script = script.replace("/bin/uname", str(self.tools / "uname"))
        self.script = self.root / "transaction.sh"
        self.script.write_text(script)
        self.payload()

    def tool(self, name, body):
        path = self.tools / name
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(0o755)

    def payload(self):
        (self.stage / "libnbt_carplay_hud.so").write_bytes(b"test hook\n")
        for name in ("cphud-waze", "cphud-hg"):
            path = self.stage / name
            path.write_text('#!/bin/sh\n[ "${FAIL_SIDECAR:-0}" = 0 ]\n')
            path.chmod(0o755)
        (self.stage / "mm-ipod-wrapper.sh").write_bytes(WRAPPER.read_bytes())
        (self.stage / "VERSION").write_text("v0.9.0-beta\n")
        (self.stage / "iap2_ident.cfgfrag").write_text(
            "\n[ident]\nsendmsgs=0x5200,0x5203\nrecvmsgs=0x5201,0x5202,0x5204\n")
        (self.stage / "stock-mm-ipod").write_bytes(b"stock executable\n")
        self.expected()

    def expected(self):
        shutil.copyfile(self.bin, self.stage / "expected-mm-ipod")
        shutil.copyfile(self.cfg, self.stage / "expected-config")

    def run_action(self, action="install", **env):
        return subprocess.run(
            ["/bin/sh", str(self.script), action, str(self.stage)],
            env=dict(self.env, **env), text=True, capture_output=True, timeout=10)

    def assert_stock(self):
        self.assertEqual(self.bin.read_bytes(), b"stock executable\n")
        self.assertEqual(self.cfg.read_bytes(), b"[wifi]\noriginal=yes\n")
        self.assertFalse(self.dest.exists())

    def test_install_update_and_uninstall(self):
        result = self.run_action()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.bin.read_bytes(), WRAPPER.read_bytes())
        self.assertEqual(self.bin.with_name("mm-ipod.real").read_bytes(), b"stock executable\n")
        self.assertIn("[ident]", self.cfg.read_text())
        self.assertEqual((self.dest / "VERSION").read_text(), "v0.9.0-beta\n")
        self.expected()
        (self.stage / "VERSION").write_text("v0.9.1-beta\n")
        result = self.run_action()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.cfg.read_text().count("[ident]"), 1)
        self.assertEqual((self.dest / "VERSION").read_text(), "v0.9.1-beta\n")
        data = self.root / "var/opt/aa-cp"
        data.mkdir()
        (data / "hg.off").write_text("")
        self.expected()
        result = self.run_action("uninstall")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_stock()
        self.assertFalse(data.exists())
        self.assertIn("-uw", (self.root / "mounts").read_text())
        self.assertIn("-ur", (self.root / "mounts").read_text())

    def test_failed_selftest_does_not_mount_or_install(self):
        for failure in ("FAIL_SELFTEST", "FAIL_SIDECAR"):
            with self.subTest(failure=failure):
                result = self.run_action(**{failure: "1"})
                self.assertNotEqual(result.returncode, 0)
                self.assert_stock()
                self.assertFalse((self.root / "mounts").exists())

    def test_copy_failure_rolls_back_fresh_install(self):
        result = self.run_action(FAIL_COPY_DEST=str(self.dest / "cphud-hg.new"))
        self.assertNotEqual(result.returncode, 0)
        self.assert_stock()
        self.assertFalse(self.bin.with_name("mm-ipod.real").exists())
        self.assertIn("Restoring previous files", result.stderr)
        self.assertIn("-ur", (self.root / "mounts").read_text())

    def test_copy_failure_rolls_back_update(self):
        self.assertEqual(self.run_action().returncode, 0)
        old_config = self.cfg.read_bytes()
        self.expected()
        (self.stage / "VERSION").write_text("v9.0.0\n")
        result = self.run_action(FAIL_COPY_DEST=str(self.dest / "VERSION.new"))
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.bin.read_bytes(), WRAPPER.read_bytes())
        self.assertEqual(self.cfg.read_bytes(), old_config)
        self.assertEqual((self.dest / "VERSION").read_text(), "v0.9.0-beta\n")

    def test_uninstall_failure_restores_installed_state(self):
        self.assertEqual(self.run_action().returncode, 0)
        self.expected()
        old_config = self.cfg.read_bytes()
        result = self.run_action("uninstall", FAIL_COPY_DEST=str(self.cfg))
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.bin.read_bytes(), WRAPPER.read_bytes())
        self.assertEqual(self.cfg.read_bytes(), old_config)
        self.assertTrue((self.dest / "VERSION").exists())

    def test_reinstall_refreshes_original_config_backup(self):
        self.assertEqual(self.run_action().returncode, 0)
        self.expected()
        self.assertEqual(self.run_action("uninstall").returncode, 0)
        self.cfg.write_text("[wifi]\nchanged=after-uninstall\n")
        self.expected()
        self.assertEqual(self.run_action().returncode, 0)
        self.expected()
        self.assertEqual(self.run_action("uninstall").returncode, 0)
        self.assertEqual(self.cfg.read_text(), "[wifi]\nchanged=after-uninstall\n")

    def test_live_or_unreadable_process_list_blocks_writes(self):
        for failure in ("LIVE_CARPLAY", "FAIL_PIDIN", "FAIL_GREP"):
            with self.subTest(failure=failure):
                result = self.run_action(**{failure: "1"})
                self.assertNotEqual(result.returncode, 0)
                self.assert_stock()
                self.assertFalse((self.root / "mounts").exists())

    def test_config_read_error_rolls_back_instead_of_appending(self):
        result = self.run_action(FAIL_CONFIG_GREP="1")
        self.assertNotEqual(result.returncode, 0)
        self.assert_stock()
        self.assertIn("Restoring previous files", result.stderr)

    def test_concurrent_change_blocks_writes(self):
        self.cfg.write_text("changed since preflight\n")
        result = self.run_action()
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.cfg.read_text(), "changed since preflight\n")
        self.assertFalse((self.root / "mounts").exists())

    def test_existing_lock_blocks_writes(self):
        (self.root / "tmp/cphud-installer.lock").mkdir()
        result = self.run_action()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("interrupted installer", result.stderr)
        self.assert_stock()

    def test_remount_failure_is_reported_as_failure(self):
        result = self.run_action(FAIL_REMOUNT="1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Could not remount", result.stderr)


if __name__ == "__main__":
    unittest.main()
