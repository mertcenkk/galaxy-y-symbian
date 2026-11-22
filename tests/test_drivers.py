"""Late-driver policy objects (s5360.drivers)."""

import unittest

from s5360.drivers import AudioPath, BluetoothPath, ModemPath, WifiPath, inventory
from s5360.hw import PHYS


class TestDrivers(unittest.TestCase):
    def test_audio_path(self):
        a = AudioPath()
        self.assertEqual(a.i2s, PHYS["i2s"])
        self.assertEqual(a.vocoder_irq, 87)
        self.assertEqual(a.headset_gpio, 42)

    def test_wifi_path(self):
        w = WifiPath()
        self.assertEqual(w.sdio, PHYS["sdio1"])
        self.assertEqual(w.reset_gpio, 24)
        self.assertEqual(w.chip, "BCM4330")

    def test_bluetooth_path(self):
        b = BluetoothPath()
        self.assertEqual(b.uart, PHYS["uart_b"])
        self.assertEqual(b.irq, 3)
        self.assertEqual((b.vreg_gpio, b.reset_gpio), (21, 20))
        self.assertNotEqual(b.reset_gpio, WifiPath().reset_gpio)  # not shared with WL_REG_ON

    def test_modem_path(self):
        m = ModemPath()
        self.assertEqual(m.ipc_irqs, (94, 95))
        self.assertIn("unbrick", m.unbrick_bootimg)

    def test_inventory(self):
        inv = inventory()
        self.assertEqual(inv["order"], ["audio", "bluetooth", "wifi", "modem"])
        for key in inv["order"]:
            self.assertIsInstance(inv[key], dict)


if __name__ == "__main__":
    unittest.main()
