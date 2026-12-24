#!/usr/bin/env python3
"""Tests for build_nvme_image.provision_data (the headless Data-volume setup)."""
from __future__ import annotations

import ipaddress
import os
import plistlib
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "malum-xlate"))

import build_nvme_image as bni  # noqa: E402

KEY = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAITestKey jeff@macmini"


class TestValidateNtpServer(unittest.TestCase):
    def test_valid_servers(self) -> None:
        for host in ("time.apple.com", "pool.ntp.org", "0.us.pool.ntp.org", "192.168.1.1"):
            self.assertTrue(bni.validate_ntp_server(host), host)

    def test_invalid_servers(self) -> None:
        for host in ("", "-bad.host", "bad.host-", ".leading", "trailing.", "a..b", "time.apple.com;id", "a b"):
            self.assertFalse(bni.validate_ntp_server(host), host)


class TestProvisionDataHost(unittest.TestCase):
    """Non-root unit tests for provision_data (mocking os.chown so they run in Linux CI)."""

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data = Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def disabled(self) -> dict:
        return plistlib.loads((self.data / "private/var/db/com.apple.xpc.launchd/disabled.plist").read_bytes())

    def test_lskdd_is_merged_into_launchds_overrides(self) -> None:
        path = self.data / "private/var/db/com.apple.xpc.launchd/disabled.plist"
        base = {**bni.DISABLED_SERVICES, **dict.fromkeys(bni.IDLE_DAEMONS, True)}
        self.assertTrue(base["com.apple.lskdd"])
        other = {"com.apple.ftpd": True, "org.example.kept": False}
        for before in (None, {}, other, {**other, "com.apple.lskdd": True}, {**other, "com.apple.lskdd": False}):
            with self.subTest(before=before), mock.patch("os.chown"):
                path.unlink(missing_ok=True)
                if before is not None:
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(plistlib.dumps(before, fmt=plistlib.FMT_BINARY))
                for _ in range(2):  # a second run changes nothing
                    bni.provision_data(self.data, None, None)
                    self.assertEqual(self.disabled(), {**(before or {}), **base})

    def test_ntp_server_configures_timed_and_netsetup(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, "malum", "America/Chicago", "time.apple.com")
        self.assertEqual(
            self.disabled(),
            {**bni.DISABLED_SERVICES, **dict.fromkeys(bni.IDLE_DAEMONS, True), "com.apple.timed": False},
        )
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(
            netsetup["ProgramArguments"],
            [
                "/bin/sh",
                "-c",
                "/usr/sbin/networksetup -detectnewhardware; /usr/sbin/scutil --set ComputerName malum; "
                "/usr/sbin/scutil --set LocalHostName malum; /usr/sbin/scutil --set HostName malum; "
                "/usr/sbin/systemsetup -settimezone America/Chicago; "
                "/usr/sbin/systemsetup -setnetworktimeserver time.apple.com; "
                "/usr/sbin/systemsetup -setusingnetworktime on",
            ],
        )

    def test_software_update_only_installs_security_data(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None)
        path = self.data / "Library/Preferences/com.apple.SoftwareUpdate.plist"
        prefs = plistlib.loads(path.read_bytes())
        self.assertEqual({k for k, on in prefs.items() if on},
                         {"ConfigDataInstall", "DisableSoftwareUpdateBadging"})
        self.assertIs(prefs["SplatEnabled"], False)
        self.assertNotIn("AutomaticCheckEnabled", prefs)  # turning the check off would stop the data updates

    def test_no_ntp_omits_timed_override_and_ntp_commands(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None)
        self.assertNotIn("com.apple.timed", self.disabled())
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(netsetup["ProgramArguments"], ["/bin/sh", "-c", "/usr/sbin/networksetup -detectnewhardware"])

    def test_display_keep_job_is_installed(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, "malum", "America/Chicago", None)
        scripts = Path(__file__).resolve().parent.parent / "scripts"
        job = self.data / "Library/LaunchAgents/local.malum.display-keep.plist"
        self.assertEqual(job.read_bytes(), (scripts / job.name).read_bytes())
        script = self.data / plistlib.loads(job.read_bytes())["ProgramArguments"][-1].lstrip("/")
        self.assertEqual(script.read_bytes(), (scripts / "malum-display-keep.js").read_bytes())

    def test_graphics_keeps_window_server_and_sshd_without_root_key(self) -> None:
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None, enable_sshd=True, graphics=True)
        disabled = self.disabled()
        self.assertNotIn("com.apple.WindowServer", disabled)
        self.assertNotIn("com.apple.DumpPanic", disabled)
        self.assertFalse(disabled["com.openssh.sshd"])
        for label in ("peakpowermanagerd", "iomfb_fdr_loader"):
            self.assertTrue(disabled["com.apple." + label])
        self.assertFalse((self.data / "private/var/root/.ssh").exists())
        self.assertEqual((self.data / "private/etc/ssh/sshd_config.d/000-malum.conf").read_text(), "UsePAM no\n")

    def test_airplay_on_vm_writes_the_preference_and_keeps_other_keys(self) -> None:
        prefs = self.data / "Library/Preferences/com.apple.airplay.plist"
        self.assertFalse(bni.build_parser().parse_args([]).airplay_on_vm)
        self.assertTrue(bni.build_parser().parse_args(["--airplay-on-vm"]).airplay_on_vm)
        prefs.parent.mkdir(parents=True)
        prefs.write_bytes(plistlib.dumps({"other": "kept", bni.AIRPLAY_VM_KEY: 0}))
        with mock.patch("os.chown") as chown:
            bni.airplay_on_vm(self.data)
        self.assertEqual(plistlib.loads(prefs.read_bytes()), {"other": "kept", "useWiFiAndAWDLOnVirtualMachine": 1})
        self.assertIs(type(plistlib.loads(prefs.read_bytes())[bni.AIRPLAY_VM_KEY]), int)  # APSSettingsGetInt64
        chown.assert_any_call(prefs, 0, 0)
        self.assertFalse((self.data / "Users").exists())

    def test_airplay_on_vm_lets_everyone_mirror_to_the_account(self) -> None:
        # A macOS 27.2.1 VM advertised _airplay._tcp only with both keys; with the default, Current User, an
        # iPhone or Mac without the account's Apple Account never sees the receiver.
        cc = self.data / "Users/malum/Library/Preferences/com.apple.controlcenter.plist"
        cc.parent.mkdir(parents=True)
        cc.write_bytes(plistlib.dumps({"other": "kept"}, fmt=plistlib.FMT_BINARY))
        with mock.patch("os.chown") as chown:
            bni.airplay_on_vm(self.data, "malum")
        prefs = plistlib.loads(cc.read_bytes())
        self.assertEqual(prefs, {"other": "kept", "AirplayReceiverAdvertising": 3})
        self.assertIs(type(prefs["AirplayReceiverAdvertising"]), int)
        chown.assert_any_call(cc, 501, 20)
        self.assertEqual(cc.stat().st_mode & 0o777, 0o600)
        self.assertEqual(plistlib.loads((self.data / "Library/Preferences/com.apple.airplay.plist").read_bytes()),
                         {"useWiFiAndAWDLOnVirtualMachine": 1})

    def test_airplay_on_vm_keeps_rapportd_running(self) -> None:
        # The receiver was only proven (macOS 27.2.1 VM, iPhone and Mac mirroring) with rapportd running, and
        # IDLE_DAEMONS / IDLE_AGENTS turn it off; an AirPlay image keeps the tested set.
        user = self.data / "private/var/db/com.apple.xpc.launchd/disabled.501.plist"
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None)
            self.assertTrue(self.disabled()["com.apple.rapportd"])
            bni.airplay_on_vm(self.data)
        self.assertIs(self.disabled()["com.apple.rapportd"], False)
        self.assertIs(plistlib.loads(user.read_bytes())["com.apple.rapportd"], False)
        self.assertTrue(self.disabled()["com.apple.backupd"])  # the rest of the diet stays

    def test_airplay_on_vm_keeps_the_display_on(self) -> None:
        daemon = self.data / "Library/LaunchDaemons/local.malum.awake.plist"
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None)
            self.assertFalse(daemon.exists())
            bni.airplay_on_vm(self.data)
        job = plistlib.loads(daemon.read_bytes())
        self.assertTrue(job["RunAtLoad"])
        self.assertEqual(job["ProgramArguments"], ["/usr/bin/pmset", "-a", "sleep", "0", "displaysleep", "0",
                                                   "disksleep", "0"])  # and nothing about the screen lock

    def test_coreauth_is_opt_in(self) -> None:
        user = self.data / "private/var/db/com.apple.xpc.launchd/disabled.501.plist"
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None)
        self.assertTrue(set(bni.COREAUTH_DAEMONS).isdisjoint(self.disabled()))
        self.assertTrue(set(bni.COREAUTH_AGENTS).isdisjoint(plistlib.loads(user.read_bytes())))
        self.assertFalse(bni.build_parser().parse_args([]).disable_coreauth)
        with mock.patch("os.chown"):
            bni.provision_data(self.data, None, None, ntp_server=None, disable_coreauth=True)
        self.assertEqual({k: self.disabled()[k] for k in bni.COREAUTH_DAEMONS},
                         {"com.apple.CoreAuthentication.daemon": True})
        self.assertEqual({k: plistlib.loads(user.read_bytes())[k] for k in bni.COREAUTH_AGENTS},
                         {"com.apple.CoreAuthentication.agent": True})
        # The measured labels from PR #33 that launchd can disable are in the lists.
        self.assertLessEqual({"com.apple.imagent", "com.apple.accessibility.axassetsd", "com.apple.rapportd"},
                             set(bni.IDLE_AGENTS))
        self.assertTrue(set(bni.COREAUTH_DAEMONS + bni.COREAUTH_AGENTS).isdisjoint(bni.IDLE_DAEMONS + bni.IDLE_AGENTS))


WEBKIT_GPU_PROFILE = Path("/System/Cryptexes/OS/System/Library/Frameworks/WebKit.framework/Versions/A/Resources/"
                          "com.apple.WebKit.GPUProcess.sb")


def map_exec_subpaths(profile: str) -> list[str]:
    """The subpaths of a sandbox profile's top-level (allow file-map-executable ...) rules."""
    paths = []
    for start in (m.start() for m in re.finditer(r"^\(allow file-map-executable\b", profile, re.M)):
        depth = 0
        for end in range(start, len(profile)):
            depth += {"(": 1, ")": -1}.get(profile[end], 0)
            if not depth:
                break
        for group in re.findall(r"\(subpath([^()]*)\)", profile[start:end + 1]):
            paths += re.findall(r'"([^"]+)"', group)
    return paths


class TestInstallHalPlugin(unittest.TestCase):
    """install_hal_plugin copies with ditto to Data's HAL plug-ins, makes root:wheel and read-only for others,
    and verifies the signature."""

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data = Path(self.tmp.name) / "data"
        self.data.mkdir()

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def calls(self, bundle: Path) -> list[tuple[str, ...]]:
        with mock.patch.object(bni, "run") as run:
            bni.install_hal_plugin(bundle, self.data)
        return [c.args for c in run.call_args_list]

    def test_audio_driver_goes_to_hal_plug_ins(self) -> None:
        calls = self.calls(Path("/x/MalumNullAudio.driver"))
        dest = self.data / "Library/Audio/Plug-Ins/HAL/MalumNullAudio.driver"
        self.assertTrue(dest.parent.is_dir())
        self.assertEqual(calls[0], ("ditto", "/x/MalumNullAudio.driver", str(dest)))
        self.assertIn(("chown", "-R", "0:0", str(dest)), calls)
        self.assertIn(("chmod", "-R", "u+rwX,go+rX,go-w", str(dest)), calls)
        self.assertEqual(calls[-1][:2], ("codesign", "--verify"))

    def test_refuses_to_overwrite(self) -> None:
        (self.data / "Library/Audio/Plug-Ins/HAL/MalumNullAudio.driver").mkdir(parents=True)
        with mock.patch.object(bni, "run") as run, self.assertRaises(SystemExit):
            bni.install_hal_plugin(Path("/x/MalumNullAudio.driver"), self.data)
        run.assert_not_called()


# The attach and partition cases are from Sven Guenther's PR #33 (github.com/Cam396/ProjectMalum/pull/33,
# 1860236), where they tested his parse_hdiutil_attach_disk and validate_partition_for_container.
class TestAttachedImage(unittest.TestCase):
    @staticmethod
    def disk_list(*contents: str) -> dict:
        parts = [{"DeviceIdentifier": f"disk6s{i}", "Content": c} for i, c in enumerate(contents, 1)]
        return {"AllDisksAndPartitions": [{"DeviceIdentifier": "disk6", "Partitions": parts}]}

    def test_whole_disk_skips_the_synthesized_apfs_container(self) -> None:
        # hdiutil can list the container disk macOS synthesizes before the image's own GPT disk.
        entities = [
            {"dev-entry": "/dev/disk10", "content-hint": bni.APFS_CONTAINER_HINT},
            {"dev-entry": "/dev/disk10s1", "content-hint": "41504653-0000-11AA-AA11-00306543ECAC"},
            {"dev-entry": "/dev/disk6", "content-hint": "GUID_partition_scheme"},
            {"dev-entry": "/dev/disk6s1", "content-hint": "Microsoft Basic Data"},
        ]
        self.assertEqual(bni.whole_disk(entities), "/dev/disk6")
        self.assertEqual(bni.whole_disk([{"dev-entry": "/dev/disk8", "content-hint": ""}]), "/dev/disk8")

    def test_apfs_partition_must_be_the_only_apfs_partition(self) -> None:
        with mock.patch.object(bni, "plist", return_value=self.disk_list("EFI", "Apple_APFS")):
            self.assertEqual(bni.apfs_partition("/dev/disk6"), "/dev/disk6s2")
        for contents in (("EFI", "Microsoft Basic Data"), ("Apple_APFS", "Apple_APFS")):
            with mock.patch.object(bni, "plist", return_value=self.disk_list(*contents)):
                with self.assertRaises(SystemExit, msg=str(contents)):
                    bni.apfs_partition("/dev/disk6")

    def test_isc_partition_by_name_or_type(self) -> None:
        for isc in ("Apple_APFS_ISC", bni.ISC_TYPE):
            with mock.patch.object(bni, "plist", return_value=self.disk_list("EFI", "Apple_APFS", isc)):
                self.assertEqual(bni.isc_partition("/dev/disk6"), "/dev/disk6s3")
        with mock.patch.object(bni, "plist", return_value=self.disk_list("EFI", "Apple_APFS", "Microsoft Basic Data")):
            with self.assertRaises(SystemExit):
                bni.isc_partition("/dev/disk6")


@unittest.skipUnless(os.geteuid() == 0, "chowns to root")
class TestProvisionData(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.data = Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def disabled(self, name: str = "disabled.plist") -> dict:
        return plistlib.loads((self.data / "private/var/db/com.apple.xpc.launchd" / name).read_bytes())

    def test_ssh_and_static_ip(self) -> None:
        bni.provision_data(self.data, KEY, ipaddress.IPv4Interface("10.0.2.250/24"), "malum", "America/Chicago")
        self.assertEqual(self.disabled(), {"com.apple.WindowServer": True, "com.apple.DumpPanic": True,
                                           **dict.fromkeys(bni.IDLE_DAEMONS, True), "com.openssh.sshd": False})
        self.assertEqual(self.disabled("disabled.501.plist"), dict.fromkeys(bni.IDLE_AGENTS, True))
        self.assertNotIn("com.apple.mobileactivationd", self.disabled())  # launchd would ignore it
        self.assertIs(self.disabled()["com.apple.fairplayd"], True)  # Music waits for it forever
        self.assertTrue(self.disabled("disabled.501.plist")["com.apple.intelligenceplatformd"])
        keys = self.data / "private/var/root/.ssh/authorized_keys"
        self.assertEqual(keys.read_text(), KEY + "\n")
        self.assertEqual(keys.stat().st_mode & 0o777, 0o600)
        self.assertEqual(keys.parent.stat().st_mode & 0o777, 0o700)
        self.assertEqual((self.data / "private/etc/ssh/sshd_config.d/000-malum.conf").read_text(), "UsePAM no\n")
        daemon = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.en0.plist").read_bytes())
        self.assertEqual(daemon["ProgramArguments"],
                         ["/sbin/ifconfig", "en0", "inet", "10.0.2.250", "netmask", "255.255.255.0", "alias"])
        self.assertTrue(daemon["RunAtLoad"])
        netsetup = plistlib.loads((self.data / "Library/LaunchDaemons/local.malum.netsetup.plist").read_bytes())
        self.assertEqual(netsetup["ProgramArguments"], ["/bin/sh", "-c",
                         "/usr/sbin/networksetup -detectnewhardware; /usr/sbin/scutil --set ComputerName malum; "
                         "/usr/sbin/scutil --set LocalHostName malum; /usr/sbin/scutil --set HostName malum; "
                         "/usr/sbin/systemsetup -settimezone America/Chicago"])

    def test_keeps_existing_overrides_and_skips_optional_parts(self) -> None:
        path = self.data / "private/var/db/com.apple.xpc.launchd/disabled.plist"
        path.parent.mkdir(parents=True)
        path.write_bytes(plistlib.dumps({"com.apple.ftpd": True}))
        bni.provision_data(self.data, None, None)
        self.assertEqual(self.disabled(), {"com.apple.ftpd": True, "com.apple.WindowServer": True,
                                           "com.apple.DumpPanic": True, **dict.fromkeys(bni.IDLE_DAEMONS, True)})
        self.assertFalse((self.data / "private/var/root/.ssh").exists())
        self.assertEqual([f.name for f in (self.data / "Library/LaunchDaemons").iterdir()],
                         ["local.malum.netsetup.plist"])


if __name__ == "__main__":
    unittest.main()
