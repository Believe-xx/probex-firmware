"""Check the ten AG32 CI images against their wiring and pin patch contract."""

import sys
from pathlib import Path
from unittest import TestCase, main

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "firmware/ports/ag32"))
from ag32_pinmap import BOARD_DB, find_pincfg, patch_blob


class ImageTest(TestCase):
    def test_wiring(self):
        for board in ("l100", "l48", "q32", "l48-tcx", "q32-tcx"):
            for mode in ("fpga", "gpio-allpins"):
                with self.subTest(board=board, mode=mode):
                    self.check_image(board, mode)

    def check_image(self, board, mode):
        package = board.split("-")[0]
        image = (ROOT / f"dist/ProbeX-AG32-{board}-{mode}.bin").read_bytes()
        base = ROOT / "fpga/ag32_fpga/prebuilt"
        if board in ("l48", "q32"):
            base /= "legacy"
        kind = "fpga_probex" if mode == "fpga" else "gpio_allpins"
        self.assertTrue((base / f"ag32_{kind}_{package}.bin").read_bytes() in image)
        if board == package:
            with self.assertRaisesRegex(ValueError, "Legacy"):
                find_pincfg(image)
            return

        off, cfg = find_pincfg(image)
        self.assertEqual(cfg["package_id"], int(package[1:]))
        self.assertEqual(cfg["bitstream_id"], 1 if mode == "fpga" else 2)
        for signal, pin in BOARD_DB[cfg["package_id"]]["defaults"].items():
            self.assertEqual(cfg[signal], pin)

        cfg["swclk"], cfg["swdio"] = cfg["swdio"], cfg["swclk"]
        changed = patch_blob(bytearray(image), off, cfg)
        self.assertEqual(image[:off], changed[:off])
        self.assertEqual(image[off+32:], changed[off+32:])
        _, check = find_pincfg(changed)
        self.assertTrue(check["crc_ok"] and check["crc32"])
        self.assertEqual(check["swclk"], cfg["swclk"])
        if mode == "gpio-allpins":
            self.assertEqual(check["gpio_bits"][:2], [1, 0])
            with self.assertRaisesRegex(ValueError, "GPIO8"):
                patch_blob(changed, off, dict(check, swclk=21))
        changed[off+12] ^= 1
        with self.assertRaisesRegex(ValueError, "CRC"):
            patch_blob(changed, off, find_pincfg(changed)[1])


if __name__ == "__main__":
    main()
