# SPDX-License-Identifier: BSD-3-Clause
"""Exercise PA6 OScan1 at the U4 direction/clock boundary."""
from struct import pack
from mcu_link_pa6_test import BUF, GPIO, UC_HOOK_MEM_WRITE, UC_ARM_REG_R1, bits


def check_cjtag(p):
    def drive(values):
        return [(v << 1, True) for v in values]

    def oscan(cycles):
        return [slot for v in cycles for slot in
                (((1 ^ (v & 1)) << 1, True), (v & 2, True), (0, False))]

    def control(n):
        return [1] + [0]*(n + 1) + [1, 1, 0]

    # Long-form entry through STC1, STFMT, MSC and Idle.
    activation = drive([0] + [1]*22 + [0]*38 + control(0)*2 + control(1) +
                       control(1)*2 + control(3) + control(9) + [0]*4)
    activation += oscan([v*2 for v in control(7) + control(0) + [0]])
    activation += drive([0]*4) + oscan([2, 2, 0, 2, 2, 0])
    escapes = []

    def transition(cpu, access, addr, size, value, user):
        old = p.word(addr)
        if old & value & 1 and (old ^ value) & 4 and p.dir & 4:
            escapes.append(len(p.trace))

    hook = p.worker.hook_add(UC_HOOK_MEM_WRITE, transition, begin=GPIO+0x2180, end=GPIO+0x2180)
    p.control(0x21, pack("<II", 2, 8000000), status=2)
    for hz in (100000, 200000, 500000, 1000000, 2000000, 4000000):
        p.trace, p.samples = [], []
        escapes.clear()
        assert p.control(0x21, pack("<II", 2, hz))[0] == 2
        assert p.trace == activation and escapes == [1]*10 + [25]*7
        assert not p.dir & 6
        assert p.call("debug_transport_dmi_stream_bind", BUF+128) == 0
        tx, rx = 0x1a55aa51346, 0x123456789ab
        p.cpu.mem_write(BUF, tx.to_bytes(6, "little"))
        p.trace, p.samples = [], [0]*9 + [v for b in bits(rx, 41) for v in (0, 0, b << 2)]
        assert p.call("jtag_tap_scan_dr_41_idle", BUF, BUF+16, 3)
        assert p.cpu.mem_read(BUF+16, 6) == rx.to_bytes(6, "little")
        assert p.trace == oscan([3, 1, 1] + bits(tx, 40) + [3, 3] + [1]*6)
        if hz == 4000000:
            for write in (False, True):
                p.trace, p.samples = [], []
                for response in (0xabcdef01 << 2, 3):
                    p.samples += [0]*9 + [v for b in bits(response, 41) for v in (0, 0, b << 2)] + [0]*12
                data = BUF + 1
                p.cpu.mem_write(data, b"!"*12)
                assert p.call("cj_burst", data if write else 0, 0 if write else data,
                              3, 0xf0, 0, BUF+128, 0, 0) == 1
                assert p.worker.reg_read(UC_ARM_REG_R1) == 3
                assert len(p.trace) == 2*48*3
                first = b"!"*4 if write else pack("<I", 0xabcdef01)
                assert p.cpu.mem_read(data, 12) == first + b"!"*8
        p.trace, p.samples = [], [0, 0, 4]*13
        assert p.control(2, pack("<BH", 0, 13) + b"\xe4"*4, tunnel=5) == b"\r\0\xff\x1f"
        assert p.trace == oscan([i % 4 for i in range(13)])
    p.worker.hook_del(hook)
    p.trace, p.samples = [], [0, 0, 4]*18
    assert p.control(7, bytes([2, 0x45, 0x15, 0x8d, 0x47, 0x12]), tunnel=5) == b"\xff\x1f"
    assert p.trace == oscan([2 | b for b in bits(0x15, 5)] + bits(0x1247, 13))
    p.control(4, b"\x0a", tunnel=5)
    p.trace = []
    p.control(5, b"\x09\0", tunnel=5)
    assert p.trace == activation
    p.trace = []
    p.control(6, b"\x02\0", tunnel=5)
    assert p.trace == oscan([2, 0, 2, 2, 0]*2)
    p.trace = []
    assert not p.call("cjtag_gpio_execute", BUF, BUF+16, 16, interrupt_at=lambda: len(p.trace) == 4)
    assert len(p.trace) == 4 and not p.dir & 7 and not p.latch & (1 << 28)
    print("PASS  WCH unavailable, OScan1 entry, six rates, nTDI/TMS/TDO, DMI, raw, sequence, ZBS and USB abort")
