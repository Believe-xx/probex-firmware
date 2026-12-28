# SPDX-License-Identifier: BSD-3-Clause
"""Check the OB register-only DMI schedule before hardware qualification."""
from pathlib import Path
import subprocess
import sys

board = Path(__file__).resolve().parents[1] / "boards/probex_ob"
source = subprocess.check_output([sys.executable, str(board / "gen_dmi_kernels.py")], text=True)
if source != (board / "jtag_dmi_kernels.S").read_text():
    sys.exit("Regenerate boards/probex_ob/jtag_dmi_kernels.S")
prefix, kernel = source.split("probex_ob_dmi_30:\n")
kernel, suffix = kernel.split("    .size probex_ob_dmi_30,")
assert "0x7d0" not in prefix + suffix
lines = [line.strip() for line in kernel.splitlines()]
guard = lines.index("csrrci t0, 0x7d0, 8")
assert lines[guard + 1] == "andi t0, t0, 8"
end = lines.index(".Ldmi_done_30:")
fall = "sw a4, PROBEX_OB_GPIOB_CLEAR(a3)"
assert lines[end + 1:end + 3] == [fall, "csrs 0x7d0, t0"]
assert all("t0" not in line and "0x7d0" not in line for line in lines[guard + 2:end])
frame = lines[guard + 2:lines.index(".Ldmi_idle_30:")]
assert len(frame) == 46 * 12
for instruction, offset in [(fall, 0), ("sw a4, PROBEX_OB_GPIOB_SET(a3)", 6)]:
    assert [i for i, line in enumerate(frame) if line == instruction] == list(range(offset, 46 * 12, 12))
loads = [i for i, line in enumerate(frame) if line == "lw t3, PROBEX_OB_GPIOB_DI(a3)"]
assert loads == [12 * clock + (16 if 5 <= clock < 37 else 17) for clock in range(3, 44)]
print("PASS OB 30 MHz DMI: prediction guard, 46 clocks, 41 TDO loads")
