"""CAP-10 to CAP-12, CAP-21 and CAP-24."""

import re

import pytest
from unicorn import (
    UC_ARCH_RISCV,
    UC_ERR_WRITE_UNMAPPED,
    UC_HOOK_BLOCK,
    UC_HOOK_CODE,
    UC_MODE_RISCV32,
    Uc,
    UcError,
)
from unicorn.riscv_const import UC_RISCV_REG_A0, UC_RISCV_REG_A1, UC_RISCV_REG_PC

from nict.rv32_image import instructions_in

CODE = 0x80000000
DEVICE = 0x40000000


def test_cap_10_qemu_generic_vhost_user_device(tool):
    device = "vhost-user-test-device-pci"
    listed = tool("qemu-system-x86_64", "-device", f"{device},help")
    assert listed.returncode == 0
    for option in ("vq_size", "num_vqs", "config_size", "virtio-id"):
        assert re.search(rf"^\s*{option}=", listed.stdout, re.MULTILINE), option

    machine = ["qemu-system-x86_64", "-M", "q35", "-display", "none", "-device"]
    known = tool(*machine, f"{device},vq_size=256")
    assert "not found" not in known.stdout
    unknown = tool(*machine, f"{device},vq_sise=256")
    assert unknown.returncode == 1
    assert f"Property '{device}.vq_sise' not found" in unknown.stdout


@pytest.fixture
def assemble(tool, tmp_path):
    def run(source):
        (tmp_path / "code.s").write_text(source)
        prefix = "riscv64-unknown-elf-"
        flags = ["-march=rv32imc_zicsr", "-mabi=ilp32", "-o", "code.o", "code.s"]
        built = tool(f"{prefix}as", *flags)
        assert built.returncode == 0, built.stdout
        copied = tool(f"{prefix}objcopy", "-O", "binary", "code.o", "code.bin")
        assert copied.returncode == 0, copied.stdout
        return (tmp_path / "code.bin").read_bytes()

    return run


def machine_with(code: bytes) -> Uc:
    machine = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    machine.mem_map(CODE, 0x1000)
    machine.mem_write(CODE, code)
    return machine


def test_cap_11_unicorn_device_access_and_instruction_count(assemble):
    # The compressed instructions show the C extension, and mul shows M.
    code = assemble("c.sw a1, 4(a0)\nc.lw a1, 8(a0)\nc.addi a1, 1\nmul a1, a1, a1\nc.nop\n")
    accesses: list[tuple[str, int, int]] = []

    def read(_machine, offset, _size, _data):
        accesses.append(("read", offset, 0))
        return 6

    def write(_machine, offset, _size, value, _data):
        accesses.append(("write", offset, value))

    machine = machine_with(code)
    machine.mmio_map(DEVICE, 0x1000, read, None, write, None)
    machine.reg_write(UC_RISCV_REG_A0, DEVICE)
    machine.reg_write(UC_RISCV_REG_A1, 17)
    machine.emu_start(CODE, CODE + len(code), count=4)
    assert accesses == [("write", 4, 17), ("read", 8, 0)]
    # Four of the five instructions ran: 2 + 2 + 2 + 4 bytes.
    assert machine.reg_read(UC_RISCV_REG_A1) == 49
    assert machine.reg_read(UC_RISCV_REG_PC) == CODE + 10

    machine = machine_with(code)
    machine.reg_write(UC_RISCV_REG_A0, DEVICE)
    with pytest.raises(UcError) as unmapped:
        machine.emu_start(CODE, CODE + len(code))
    assert unmapped.value.errno == UC_ERR_WRITE_UNMAPPED


@pytest.mark.parametrize(("remove_cache", "second"), [(True, 2), (False, 1)])
def test_cap_12_unicorn_rewritten_code(assemble, remove_cache, second):
    """A device access rewrites code while the machine runs. A new run would drop
    the old translation by itself, so the change must happen inside one run."""
    old = assemble(".option norvc\nli a1, 1\nsw a1, 0(a0)\nj .-8\n")
    new = assemble(".option norvc\nli a1, 2\n")
    seen: list[int] = []

    def write(machine, _offset, _size, value, _data):
        seen.append(value)
        if len(seen) == 1:
            machine.mem_write(CODE, new)
            if remove_cache:
                machine.ctl_remove_cache(CODE, CODE + len(old))

    machine = machine_with(old)
    machine.mmio_map(DEVICE, 0x1000, None, None, write, None)
    machine.reg_write(UC_RISCV_REG_A0, DEVICE)
    machine.emu_start(CODE, CODE + 0x100, count=6)
    assert bytes(machine.mem_read(CODE, len(new))) == new
    assert seen == [1, second]


def test_cap_21_unicorn_ends_a_run_at_wfi(assemble):
    """The runner takes the end behind `wfi` as the wait of the loop."""
    waiting = assemble("li a1, 1\nwfi\nli a1, 2\n")
    end = CODE + len(waiting)
    machine = machine_with(waiting)
    machine.emu_start(CODE, end)
    behind = machine.reg_read(UC_RISCV_REG_PC)
    assert machine.reg_read(UC_RISCV_REG_A1) == 1
    assert machine.mem_read(behind - 4, 4) == assemble("wfi\n")

    machine.emu_start(behind, end)
    assert machine.reg_read(UC_RISCV_REG_A1) == 2
    assert machine.reg_read(UC_RISCV_REG_PC) == end

    # Without `wfi` the same code runs to its end.
    busy = assemble("li a1, 1\nnop\nli a1, 2\n")
    machine = machine_with(busy)
    machine.emu_start(CODE, CODE + len(busy))
    assert machine.reg_read(UC_RISCV_REG_A1) == 2


def test_cap_24_unicorn_blocks_give_the_number_of_instructions(assemble):
    """The runner counts whole blocks, because a call for each instruction is slow. A block
    ends with a jump. It goes on behind `wfi`, although the run ends there."""
    code = assemble("li a1, 3\n1: addi a1, a1, -1\nmul a2, a1, a1\nbnez a1, 1b\nwfi\nnop\nj .\n")
    blocks: list[tuple[int, int]] = []
    steps: list[int] = []
    machine = machine_with(code)
    machine.hook_add(UC_HOOK_BLOCK, lambda _m, address, size, _d: blocks.append((address, size)))
    machine.hook_add(UC_HOOK_CODE, lambda _m, address, _size, _d: steps.append(address))
    machine.emu_start(CODE, 0)
    counted = [instructions_in(bytes(machine.mem_read(*block))) for block in blocks]
    # li with the first round, two more rounds, wfi.
    assert counted == [4, 3, 3, 1]
    assert len(steps) == sum(counted)
    address, size = blocks[-1]
    assert machine.mem_read(address, 4) == assemble("wfi\n")
    assert size > 4
