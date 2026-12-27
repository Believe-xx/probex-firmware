# SPDX-License-Identifier: BSD-3-Clause
"""Compile and run the bounded Cortex-M33 descriptor client in Unicorn."""
from pathlib import Path
from struct import pack, unpack
from subprocess import run, check_output
from tempfile import TemporaryDirectory
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_CPU_ARM_CORTEX_M33)
import pa6_ezh_jobs as j

SRC = 0x20001000


class Client:
    def __init__(self):
        c = self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        c.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
        c.mem_map(0x10000, 0x2000)
        c.mem_map(0x20000000, 0x20000)
        with TemporaryDirectory() as td:
            elf, binary = Path(td)/'job.elf', Path(td)/'job.bin'
            run(['arm-none-eabi-gcc', '-mcpu=cortex-m33+nodsp', '-mthumb', '-mfloat-abi=soft',
                 '-O3', '-nostdlib', '-Wall', '-Werror', '-Wl,-Ttext=0x10000,-e,submit',
                 Path(__file__).with_name('pa6_ezh_jobs_m33.c'), '-o', elf], check=True)
            nm = check_output(['arm-none-eabi-nm', elf], text=True)
            self.fn = {x.split()[-1]:int(x.split()[0], 16) for x in nm.splitlines() if ' T ' in x}
            run(['arm-none-eabi-objcopy','-O','binary','-j','.text',elf,binary], check=True)
            c.mem_write(0x10000, binary.read_bytes())
        c.hook_add(UC_HOOK_CODE, self.count)
        self.instructions = 0

    def count(self, *_):
        self.instructions += 1

    def call(self, name, *args):
        cpu = self.cpu
        cpu.reg_write(UC_ARM_REG_SP, 0x20010000)
        cpu.reg_write(UC_ARM_REG_LR, 0x11fff)
        for i, arg in enumerate(args):
            cpu.reg_write(UC_ARM_REG_R0+i, arg)
        cpu.emu_start(self.fn[name] | 1, 0x11ffe, count=1000)
        assert cpu.reg_read(UC_ARM_REG_PC) == 0x11ffe
        return cpu.reg_read(UC_ARM_REG_R0)

    def prepare(self, req, rv, v2):
        self.cpu.mem_write(j.BOX, bytes(17*4))
        self.cpu.mem_write(SRC, pack('<7I',*req))
        return self.call('submit', j.BOX, SRC, rv, v2)

    def submit(self, req, ram, payload, link):
        self.instructions = 0
        assert self.prepare(req, int(link == 'rv'), int(link.endswith('2')))
        words = unpack('<17I', self.cpu.mem_read(j.BOX, 17*4))
        assert list(words[:8]) == [1]+req
        ram.update({j.BOX+4*i:v for i,v in enumerate(words)})
        self.cpu.mem_write(j.BUF, pack(f'<{len(payload)}I', *payload))

    def collect(self, ram, code):
        self.cpu.mem_write(j.BOX, pack('<17I', *(ram[j.BOX+4*i] for i in range(17))))
        ptr = self.call('collect', j.BOX)
        assert ptr == (0 if code else j.BUF)
        assert bool(int.from_bytes(self.cpu.mem_read(j.BOX, 4), 'little')) == bool(code)
        return self.instructions

    def boundaries(self):
        for req in ([0,j.BUF,0,0,0,0,0], [1,j.BUF,2,0xfffffffc,0,0,0], [0,j.BUF+1,1,0,0,0,0],
                    [3,j.BUF,257,0,0,0,0], [7,j.BUF,65,0,0,0,0], [1,j.BUF,1,0,0,0,1],
                    [0,j.BUF,1,2,0,0,0], [4,j.BUF,2,0xfffffffc,0,0,0]):
            assert not self.prepare(req, int(req[0] >= 2), 0)
        assert not self.prepare([0,j.BUF,2,0xfffffffc,0xd00,0,0xffffffff],0,1)
        assert self.prepare([0,j.BUF,2,1020,0,0,0],0,0)
        assert not self.call('submit',j.BOX,SRC,0,0) and not self.call('collect',j.BOX)
