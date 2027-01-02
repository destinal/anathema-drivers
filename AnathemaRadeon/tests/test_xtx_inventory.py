# SPDX-License-Identifier: MIT
"""Run the portable XTX inventory against invented trees, never real devices."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "user/xtx/xtx-inventory.sh"


def node(depth, name, kind, props=""):
    pad = "  " * depth
    title = f"{pad}+-o {name}  <class {kind}, id 0xdead, active>\n"
    return title + "".join(f"{pad}      {line}\n" for line in props.splitlines())


def card(depth=0):
    return node(depth, "display@0", "IOPCIDevice",
                '"vendor-id" = <02100000>\n"device-id" = <4c740000>\n'
                '"class-code" = <00000300>\n"serial-number" = "private"\n'
                '"assigned-addresses" = <abcd1234>')


def service(depth, value):
    return node(depth, "AnathemaRadeonP0", "AnathemaRadeonP0",
                f'"OffscreenGuard" = "{value}"\n"QueueRead" = "unknown"\n'
                '"HarvestTable" = "parsed"\n"VGAWaitMs" = 280\n'
                '"QueueControls" = "RB0=00000000 IB0=00000000 RB1=00000000 IB1=00000000"\n'
                '"Firmware" = ("private")')


class Inventory(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = dict(os.environ, PATH=str(self.root) + os.pathsep + os.environ["PATH"])
        self.tool("uname", 'if [ "$1" = -s ]; then echo Darwin; else echo 27.3.0; fi')
        self.tool("ioreg", 'cat; exit "$STATUS"')

    def tool(self, name, body):
        path = self.root / name
        path.write_text("#!/bin/sh\n" + body + "\n")
        path.chmod(0o700)

    def guest(self, tree, status=0, fail=False):
        p = subprocess.run(["sh", SCRIPT], env=dict(self.env, STATUS=str(status)),
                           input=tree, text=True, capture_output=True, timeout=10)
        if fail:
            self.assertNotEqual(p.returncode, 0)
            self.assertEqual(p.stdout, "")
            self.assertIn("inventory", p.stderr)
        else:
            self.assertEqual((p.returncode, p.stderr), (0, ""))
        for secret in ("private", "abcd1234", "0xdead", "serial-number"):
            self.assertNotIn(secret, p.stdout + p.stderr)
        return p.stdout

    def test_two_identical_boards(self):
        s = self.guest(card() + service(1, "first") + card() + service(1, "second"))
        a, b = s.split("pci display-2")
        self.assertIn("parent=display-1\n  OffscreenGuard = first", a)
        self.assertIn("parent=display-2\n  OffscreenGuard = second", b)
        self.assertEqual(s.count("QueueRead = unknown"), 2)
        self.assertEqual(s.count("HarvestTable = parsed"), 2)
        self.assertEqual(s.count("VGAWaitMs = 280"), 2)
        self.assertIn("Cached registry", s)
        self.assertIn("IB1=00000000", s)

    def test_controller_subclass(self):
        tree = card().replace("00000300", "00020300") + service(1, "3d")
        self.assertIn("parent=display-1", self.guest(tree))
        tree = card().replace("00000300", "00000200") + service(1, "other")
        self.assertIn("parent=unknown", self.guest(tree))

    def test_only_second_card_has_service(self):
        s = self.guest(card() + card() + service(1, "second"))
        self.assertNotIn("parent=display-1", s)
        self.assertIn("parent=display-2", s)

    def test_wrong_depth_or_parent(self):
        middle = node(1, "other", "IOService")
        for tree in (card() + middle + service(2, "deep"),
                     card() + service(0, "sibling") + card(),
                     card() + node(0, "other", "IOService") + service(1, "stale"),
                     card() + service(2, "skipped")):
            with self.subTest(tree=tree):
                s = self.guest(tree)
                self.assertIn("parent=unknown", s)
                self.assertNotIn("parent=display-", s)

    def test_skipped_level_forgets_parent(self):
        # After the gap, return to the old card's child depth. Its
        # parent must stay unknown until a new display is observed.
        tree = (card() + node(2, "gap", "IOService") + service(1, "lost") +
                card() + service(1, "found"))
        s = self.guest(tree)
        self.assertIn("Partial registry tree", s)
        self.assertNotIn("parent=display-1", s)
        self.assertIn("parent=unknown\n  OffscreenGuard = lost", s)
        self.assertIn("parent=display-2\n  OffscreenGuard = found", s)

    def test_odd_values_on_known_keys(self):
        for value in ('"private!"', '"private' + 'x' * 250 + '"',
                      '("private")', '<abcd1234>', '42 trailing'):
            with self.subTest(value=value):
                props = ('"Result" = ' + value + '\n"VRAMMiB" = 24560\n'
                         '"ProfileIssue" = "' + 'x' * 256 + '"')
                s = self.guest(card() + node(1, "P0", "AnathemaRadeonP0", props))
                self.assertNotIn("Result", s)
                self.assertIn("parent=display-1\n  VRAMMiB = 24560", s)
                self.assertIn("ProfileIssue = " + "x" * 256 + "\n", s)

    def test_partial_and_absent(self):
        s = self.guest(service(1, "orphan") + card())
        self.assertIn("Partial registry tree", s)
        self.assertIn("parent=unknown", s)
        self.assertNotIn("parent=display-", s)
        self.assertIn("No matching", self.guest(node(0, "root", "IORegistryEntry")))

    def test_nested_properties_and_render_service(self):
        tree = card() + node(1, "service", "AnathemaRadeon",
                             '"Result" = 42\n  "QueueRead" = "private"')
        s = self.guest(tree)
        self.assertIn("radeon AnathemaRadeon parent=display-1\n  Result = 42", s)
        self.assertNotIn("QueueRead", s)

    def test_incomplete_or_duplicate(self):
        s = card() + service(1, "seen")
        self.guest(s, status=3, fail=True)
        self.guest("", fail=True)
        self.guest(s + '        "QueueRead" = "different"\n', fail=True)

    def test_linux_two_cards_and_integrated(self):
        self.tool("uname", 'if [ "$1" = -s ]; then echo Linux; else echo test; fi')
        base = self.root / "pci"
        script = self.root / "inventory"
        # Substitute the sysfs root only in this copy of the script.
        script.write_text(SCRIPT.read_text().replace("/sys/bus/pci/devices", str(base)))
        for bus, dev in (("03", "744c"), ("04", "744c"), ("75", "13c0")):
            d = base / f"0000:{bus}:00.0"
            d.mkdir(parents=True)
            for k, v in [("class", "030000"), ("vendor", "1002"), ("device", dev)]:
                (d / k).write_text(f"0x{v}\n")
            if bus != "04":
                (d / "driver").symlink_to("vfio-pci" if bus == "03" else "amdgpu")
            if bus == "03":
                (d / "resource").write_text("0x2000000000 0x27ffffffff 0x0\n" +
                                           "0x0000000000000000 0x0000000000000000 0x0\n" * 5)
            if bus == "04":
                ip = d / "ip_discovery/die/0/271/0"
                ip.mkdir(parents=True)
                for k, v in [("major", 3), ("minor", 2), ("revision", 0),
                             ("harvest", 0), ("num_base_addresses", 5)]:
                    (ip / k).write_text(f"{v}\n")
        p = subprocess.run(["sh", script], env=self.env, text=True, capture_output=True, timeout=12)
        self.assertEqual((p.returncode, p.stderr), (0, ""))
        self.assertIn("1002:744c functions=2", p.stdout)
        _, first, second, integrated = p.stdout.split("PCI 0000:")
        self.assertIn("03:00.0 driver=vfio-pci", first)
        self.assertIn("04:00.0 driver=absent", second)
        self.assertIn("75:00.0 driver=amdgpu", integrated)
        self.assertIn("BAR0 bytes=34359738368", first)
        self.assertIn("BAR2 unassigned", first)
        self.assertIn("BAR sizes unavailable", second)
        self.assertNotIn("0x2000000000", p.stdout)
        self.assertIn("IP 271=3.2.0 harvest=0 slots=5", second)
        self.assertIn("IP 271 unavailable", first)
        self.assertNotIn("IP 271", integrated)


if __name__ == "__main__":
    unittest.main()
