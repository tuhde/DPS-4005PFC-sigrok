#!/usr/bin/env python3
"""Run the built driver through sigrok-cli against the simulator.

    scripts/build.sh libsigrok && python3 -m unittest discover tests
"""

import os
import subprocess
import sys
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from simulator import Server, Supply  # noqa: E402

ENV = dict(os.environ, LC_ALL="C",
           LD_LIBRARY_PATH=os.path.join(ROOT, "build/prefix/lib"))
ACQUIRE = os.path.join(ROOT, "build/acquire")


def setUpModule():
    """Build the helper which changes settings during an acquisition."""
    env = dict(os.environ,
               PKG_CONFIG_PATH=os.path.join(ROOT, "build/prefix/lib/pkgconfig"))
    flags = subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "glib-2.0"], env=env, text=True)
    prefix = os.path.join(ROOT, "build/prefix")
    subprocess.check_call(
        ["cc", "-Wall", "-o", ACQUIRE, os.path.join(ROOT, "tests/acquire.c"),
         "-I" + prefix + "/include", "-L" + prefix + "/lib", "-lsigrok",
         *flags.split()])


class DriverTest(unittest.TestCase):
    def start(self, supply=None, replay=None):
        self.supply = supply or Supply()
        self.server = Server(self.supply, replay=replay)
        self.server.start()

    def cli(self, *args):
        dev = "dps-4005pfc:conn=tcp-raw/127.0.0.1/%d" % self.server.port
        return subprocess.run(["sigrok-cli", "-d", dev, *args], env=ENV,
                              capture_output=True, text=True, timeout=90)

    def set(self, setting):
        result = self.cli("--config", setting, "--set")
        self.assertEqual(result.returncode, 0, result.stderr)
        return result

    def assert_idle(self):
        self.assertIsNone(self.supply.mode, "left in setting mode")
        self.assertFalse(self.supply.fine, "step size not restored")

    def samples(self, count=3):
        result = self.cli("--samples", str(count), "-O", "analog")
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def test_monitor(self):
        self.start()
        self.supply.output = True
        out = self.samples()
        self.assertIn("V: 5.00 V DC", out)
        self.assertIn("I: 106 mA DC", out)
        self.assertIn("P: 0.5 W", out)
        self.assertEqual(self.supply.log, [], "monitoring must not send")

    def test_show(self):
        self.start()
        out = self.cli("--show").stdout
        self.assertIn("voltage_target", out)
        self.assertIn("current_limit", out)

    def test_recorded_frames(self):
        with open(os.path.join(ROOT, "tests/data/idle.bin"), "rb") as f:
            recorded = f.read()
        self.start(replay=recorded[:160])
        self.assertIn("V: 5.03 V DC", self.samples())
        self.assertIn("I: 98 mA DC", self.samples())

    def test_garbage_between_frames(self):
        good = Supply().frame()
        garbage = b"\x00\xeb\xeb\x90\xff\xff\xff" + good[:7]
        self.start(replay=garbage + good + good)
        out = self.samples(10)
        self.assertEqual(out.count("V: 5.00 V DC"), 10, out)

    def test_output(self):
        self.start()
        self.set("enabled=true")
        self.assertTrue(self.supply.output)
        self.set("enabled=true")
        self.assertTrue(self.supply.output, "I/O is a toggle")
        self.set("enabled=false")
        self.assertFalse(self.supply.output)

    def test_voltage(self):
        self.start()
        for volts in ("12", "3.3", "3.75", "0", "40", "7.01"):
            with self.subTest(volts=volts):
                self.set("voltage_target=" + volts)
                self.assertEqual(self.supply.voltage, round(float(volts) * 100))
                self.assertEqual(self.supply.u_limit, -(-self.supply.voltage // 100))
                self.assert_idle()

    def test_current(self):
        self.start()
        for amps in ("0.25", "5.1", "0", "1.23"):
            with self.subTest(amps=amps):
                self.set("current_limit=" + amps)
                self.assertEqual(self.supply.i_limit, round(float(amps) * 1000))
                self.assertEqual(self.supply.voltage, 500)
                self.assert_idle()

    def test_power(self):
        self.start()
        self.set("power_target=10")
        self.assertEqual(self.supply.i_limit, 2000)
        self.assert_idle()

    def test_out_of_range(self):
        self.start()
        for setting in ("voltage_target=41", "current_limit=6"):
            self.cli("--config", setting, "--set")
        self.assertEqual(self.supply.log, [])

    def test_not_remote(self):
        self.start(Supply(remote=False))
        result = self.cli("--config", "voltage_target=12", "--set")
        self.assertIn("REM", result.stderr)
        self.assertEqual(self.supply.u_limit, 5)

    def test_stuck_encoder(self):
        self.start()
        self.supply.stuck = True
        result = self.cli("--config", "voltage_target=12", "--set")
        self.assertIn("does not change", result.stderr)
        self.assertEqual(self.supply.u_limit, 5)
        self.assert_idle()

    def test_overtemperature(self):
        self.start()
        self.supply.output = True
        self.supply.overtemp = True
        self.cli("--config", "voltage_target=12", "--set")
        self.assertEqual(self.supply.u_limit, 5)
        self.set("enabled=false")
        self.assertFalse(self.supply.output)

    def test_leftover_setting_mode(self):
        self.start()
        self.supply.key(0x04)
        self.set("voltage_target=8")
        self.assertEqual(self.supply.voltage, 800)
        self.assert_idle()

    def acquire(self, seconds, *steps):
        conn = "tcp-raw/127.0.0.1/%d" % self.server.port
        result = subprocess.run(
            [ACQUIRE, conn, str(seconds), *map(str, steps)], env=ENV,
            capture_output=True, text=True, timeout=seconds + 30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result

    def test_set_while_acquiring(self):
        self.start()
        out = self.acquire(25, 500, "enabled", "true",
                           500, "voltage_target", 9.5,
                           100, "current_limit", 0.1).stdout
        self.assertTrue(self.supply.output)
        self.assertEqual(self.supply.voltage, 950)
        self.assertEqual(self.supply.i_limit, 100)
        self.assert_idle()
        self.assertIn("meta current_limit 0.1", out)
        self.assertIn("I 0.100", out)

    def test_newer_value_replaces_pending_one(self):
        self.start()
        self.acquire(20, 500, "voltage_target", 30,
                     2000, "voltage_target", 6.5)
        self.assertEqual(self.supply.voltage, 650)
        self.assertEqual(self.supply.u_limit, 7)
        self.assert_idle()

    def test_trim_without_leaving_the_limit(self):
        self.start()
        self.acquire(15, 500, "voltage_target", 3.3,
                     7000, "voltage_target", 3.4)
        self.assertEqual(self.supply.voltage, 340)
        entered_u_mode = self.supply.log.count((0xAA, 0x00))
        self.assertEqual(entered_u_mode, 1, "would overshoot to 4 V")

    def test_output_off_during_adjustment(self):
        self.start()
        self.supply.output = True
        self.acquire(20, 500, "voltage_target", 40, 800, "enabled", "false")
        self.assertFalse(self.supply.output)
        self.assertEqual(self.supply.voltage, 4000)
        self.assert_idle()

    def test_stop_during_adjustment(self):
        # The stop timer has about 1 s of slack, so try a range of moments.
        for delay in (1750, 1500, 1300, 900, 500):
            with self.subTest(delay=delay):
                self.start()
                self.acquire(2, delay, "voltage_target", 40)
                time.sleep(0.3)
                self.assertIsNone(self.supply.mode, "left in setting mode")


if __name__ == "__main__":
    unittest.main()
