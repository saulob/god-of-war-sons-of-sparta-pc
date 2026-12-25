"""SOS-B8SL6N on the game's own code: the graphics heap runs out, a depth surface has no texture, and binding it crashes.

The size selection, the heap's allocator, CreateDepthSurface and the depth register setup run from the real boot images of
1.00 and 1.01 under Unicorn. Only the PS4 libraries are answered here: mspaces, mutexes and the PS4 Pro query.

    python tests/unicorn_graphics_heap.py --heap-site 0x9ab0488:80070000800700000e00000001010000 --heap-mib 2490

The site and the size are what the production patch uses for 3840 x 2160 (sos_b8sl6n_tests --export). --packages DIR is a
folder tests/emulation-requirements.txt was installed in. --probe only tells whether the emulation can run: exit 77 without
Unicorn or Capstone, 78 without a boot image.
"""
import argparse
import struct
import sys
import time
from pathlib import Path

if "--packages" in sys.argv[1:-1]:
    sys.path.insert(0, sys.argv[sys.argv.index("--packages") + 1])
try:
    import capstone
    from capstone import x86_const as cx
    from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_INVALID, UC_MODE_64, UC_QUERY_TIMEOUT, Uc, UcError
    from unicorn import x86_const as ux
except ImportError as error:
    print(f"{error}: install tests/emulation-requirements.txt, whose first lines have the command")
    sys.exit(77)

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import build_evidence as evidence  # noqa: E402

CALL_SECONDS, CALL_INSTRUCTIONS, TOTAL_SECONDS = 5, 1_000_000, 90
MIB = 1 << 20
BASE, STACK, HEAP, END, ARENA = 0x800000000, 0x10000000000, 0x11000000000, 0x12000000000, 0x20000000000
STACK_SIZE = HEAP_SIZE = 0x200000

SELECT, SELECT_END = 0xABC090, 0xABC0B3
ALLOCATE, CREATE_DEPTH, BIND_DEPTH, BIND_READ = 0x1417A70, 0x142D890, 0x143E5F0, 0x143E699
REPORT_RETURN = 0x14180E8
GOT_BASE_HEAP, GOT_PRO_HEAP, GOT_GUARD = 0x1C65018, 0x1C65028, 0x1C64FA0
MEMORY_MANAGER, GPU_MODE, SURFACES = 0x1F97CF8, 0x1F95784, 0x1F921D0
GRAPHICS_LABEL, DEPTH_FORMAT, DEPTH_TARGET_BYTES = 0x5F, 0x5D, 32 * MIB
TEXTURE = 0x40

failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print(f"  [fail] {what}")
    return ok


class Image:
    """The flat image of a boot.bin and the addresses its imports of other modules are bound to."""

    def __init__(self, path):
        data = Path(path).read_bytes()
        if data[:8] != b"SOSBOOT1":
            raise ValueError(f"{path} is not a boot image")
        size, _, segments, relocations, imports = struct.unpack_from("<5Q", data, 8)
        at = 96
        at += 8 + 56 * struct.unpack_from("<Q", data, at)[0]
        count = struct.unpack_from("<Q", data, at)[0]
        bindings = {index: address for index, address, _ in struct.iter_unpack("<3Q", data[at + 8:at + 8 + 24 * count])}
        at += 8 + 24 * (count + segments) + 128 * imports
        self.pointers, self.imported = [], {}
        for target, kind, value, addend in struct.iter_unpack("<4Q", data[at:at + 32 * relocations]):
            if not 0x1C00000 <= target < 0x2000000:
                continue
            if not kind:
                self.pointers.append((target, value + addend))
            elif value in bindings:
                self.pointers.append((target, bindings[value] + addend))
                self.imported[target] = bindings[value] + addend
        self.bytes = data[at + 32 * relocations:at + 32 * relocations + size]


class Stopped(Exception):
    pass


class Guest:
    def __init__(self, image, patch=None, neo=True):
        self.uc = uc = Uc(UC_ARCH_X86, UC_MODE_64)
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.decoder.detail = True
        self.neo, self.upper, self.error, self.fault = neo, [0] * 16, None, None
        self.reports, self.report_returns, self.messages = 0, set(), 0
        self.spaces, self.blocks, self.heap = {}, {}, HEAP
        uc.mem_map(BASE, (len(image.bytes) + 0xFFFF) & ~0xFFFF)
        uc.mem_write(BASE, image.bytes)
        for target, value in image.pointers:
            uc.mem_write(BASE + target, struct.pack("<Q", BASE + value))
        for start, size in ((STACK, STACK_SIZE), (HEAP, HEAP_SIZE), (END, 0x1000)):
            uc.mem_map(start, size)
        if patch:
            uc.mem_write(BASE + patch[0], struct.pack("<I", patch[1]))
        guard, tree, leaf = self.new(16), self.new(64), self.new(64)
        uc.mem_write(guard, struct.pack("<Q", 0x5A17C0DE5A17C0DE))
        uc.mem_write(tree + 8, struct.pack("<Q", leaf))
        uc.mem_write(leaf + 0x19, b"\1")
        for target, value in ((GOT_GUARD, guard), (SURFACES, tree), (MEMORY_MANAGER, self.new(64))):
            uc.mem_write(BASE + target, struct.pack("<Q", value))
        uc.mem_write(BASE + GPU_MODE, struct.pack("<I", int(neo)))
        self.answers = {0x13FA410: self.is_neo, 0x18A8BD0: self.is_neo, 0x18A79F0: self.one, 0x18a79d0: self.zero, 0x7EDC10: self.game_malloc, 0x18A92D0: self.space_create,
                        0x18A92A0: self.space_memalign, 0x18A92E0: self.usable_size, 0x18A91D0: self.report,
                        0x18A92B0: self.zero, 0x18A86A0: self.zero, 0x18A8240: self.zero, 0x18A9F70: self.zero,
                        0x14722F0: self.zero, 0x907520: self.zero, 0x14D0E40: self.message, 0x18A9F50: self.guard_failed}
        uc.hook_add(UC_HOOK_CODE, self.on_code)
        uc.hook_add(UC_HOOK_MEM_INVALID, self.on_invalid)

    def new(self, size):
        at, self.heap = self.heap, (self.heap + size + 31) & ~31
        if self.heap > HEAP + HEAP_SIZE:
            raise Stopped("the test heap is full")
        return at

    def reg(self, name):
        return self.uc.reg_read(getattr(ux, "UC_X86_REG_" + name))

    def set(self, name, value):
        self.uc.reg_write(getattr(ux, "UC_X86_REG_" + name), value)

    def read(self, at, form="<Q"):
        return struct.unpack(form, self.uc.mem_read(at, struct.calcsize(form)))[0]

    # ---- the answers of the PS4 libraries and of the game's general allocator ----

    def is_neo(self):
        return int(self.neo)

    def zero(self):
        return 0

    def one(self):
        return 1

    def message(self):
        self.messages += 1
        return 0

    def guard_failed(self):
        raise Stopped("the guest's stack guard changed")

    def report(self):
        self.reports += 1
        self.report_returns.add(self.read(self.reg("RSP")) - BASE)
        return 0

    def game_malloc(self):
        if self.reg("RCX") & 0xFFFFFFFF != GRAPHICS_LABEL:
            return self.new(self.reg("RSI"))
        self.set("RDI", self.allocator)
        self.set("RIP", BASE + ALLOCATE)
        return None

    def space_create(self):
        handle = self.new(16)
        self.spaces[handle] = [self.reg("RSI"), self.reg("RSI") + self.reg("RDX")]
        return handle

    def space_memalign(self):
        space, align, size = self.spaces[self.reg("RDI")], self.reg("RSI"), self.reg("RDX")
        at = (space[0] + 32 + align - 1) & -align
        if at + size > space[1]:
            return 0
        space[0] = at + size
        self.blocks[at] = size
        return at

    def usable_size(self):
        return self.blocks.get(self.reg("RDI"), 0)

    # ---- execution ----

    def on_code(self, uc, address, size, _):
        try:
            answer = self.answers.get(address - BASE)
            if answer:
                value = answer()
                if value is not None:
                    stack = self.reg("RSP")
                    self.set("RAX", value)
                    self.set("RSP", stack + 8)
                    self.set("RIP", self.read(stack))
            elif uc.mem_read(address, 1)[0] in (0xC4, 0xC5):
                self.vector(address, size)
        except Exception as error:  # noqa: BLE001 - an exception must not be lost inside the emulator's callback
            self.error = f"{error} at image+0x{address - BASE:x}"
            uc.emu_stop()

    def on_invalid(self, uc, access, address, size, value, _):
        self.fault = (self.reg("RIP") - BASE, address)
        return False

    # Unicorn has no AVX: the few vector instructions of these functions are executed here.
    def vector(self, address, size):
        insn = next(self.decoder.disasm(bytes(self.uc.mem_read(address, 15)), address))
        name, ops = insn.mnemonic, insn.operands
        if not name.startswith("v"):
            return
        self.set("RIP", address + insn.size)

        def register(op):
            text = insn.reg_name(op.reg)
            return text, int(text[3:]) if text[1:3] == "mm" else None

        def load(op, width):
            if op.type == cx.X86_OP_MEM:
                return int.from_bytes(self.uc.mem_read(where(op), width), "little")
            text, index = register(op)
            if index is None:
                return self.reg(text.upper()) & ((1 << 8 * width) - 1)
            low = self.reg(f"XMM{index}")
            return low | self.upper[index] << 128 if width == 32 else low & ((1 << 8 * width) - 1)

        def where(op):
            mem = op.mem
            at = mem.disp + (insn.reg_name(mem.index) and self.reg(insn.reg_name(mem.index).upper()) * mem.scale or 0)
            base = insn.reg_name(mem.base)
            return at + (address + insn.size if base == "rip" else self.reg(base.upper()) if base else 0)

        def store(op, value, width):
            if op.type == cx.X86_OP_MEM:
                self.uc.mem_write(where(op), value.to_bytes(width, "little"))
                return
            text, index = register(op)
            if index is None:
                self.set(("R" + text[1:] if text[0] == "e" else text.rstrip("d")).upper(), value)
                return
            self.set(f"XMM{index}", value & ((1 << 128) - 1))
            self.upper[index] = value >> 128

        def lanes(value, width):
            return [value >> 32 * i & 0xFFFFFFFF for i in range(width // 4)]

        def pack(values):
            return sum((v & 0xFFFFFFFF) << 32 * i for i, v in enumerate(values))

        if name == "vzeroupper":
            self.upper = [0] * 16
            return
        width = max(op.size for op in ops)
        if name in ("vmovdqu", "vmovdqa", "vmovups", "vmovaps"):
            store(ops[0], load(ops[1], width), width)
        elif name in ("vmovd", "vmovq"):
            store(ops[0], load(ops[1], 4 if name == "vmovd" else 8), 4 if name == "vmovd" else 8)
        elif name in ("vpxor", "vxorps"):
            store(ops[0], load(ops[1], width) ^ load(ops[2], width), width)
        elif name == "vpand":
            store(ops[0], load(ops[1], width) & load(ops[2], width), width)
        elif name == "vpcmpeqd":
            store(ops[0], pack(-1 if a == b else 0 for a, b in zip(lanes(load(ops[1], width), width), lanes(load(ops[2], width), width))), width)
        elif name == "vpsubd":
            store(ops[0], pack(a - b for a, b in zip(lanes(load(ops[1], width), width), lanes(load(ops[2], width), width))), width)
        elif name == "vpsrld":
            store(ops[0], pack(value >> ops[2].imm for value in lanes(load(ops[1], width), width)), width)
        elif name == "vpblendw":
            mask = sum(0xFFFF << 16 * i for i in range(8) if ops[3].imm >> i & 1)
            store(ops[0], load(ops[1], 16) & ~mask | load(ops[2], 16) & mask, 16)
        elif name == "vbroadcastss":
            store(ops[0], pack([load(ops[1], 4)] * (ops[0].size // 4)), ops[0].size)
        elif name == "vpinsrd":
            values = lanes(load(ops[1], 16), 16)
            values[ops[3].imm & 3] = load(ops[2], 4)
            store(ops[0], pack(values), 16)
        else:
            raise Stopped(f"{name} {insn.op_str} is not emulated")

    def run(self, begin, end=None, may_fault=False, **registers):
        """Runs image+begin until image+end, or until it returns, and gives RAX. A fault that may happen is left in self.fault."""
        stack = STACK + STACK_SIZE - 0x1000
        self.uc.mem_write(stack, struct.pack("<Q", END))
        self.set("RSP", stack)
        self.set("RBP", stack)
        for name, value in registers.items():
            self.set(name, value)
        self.fault = None
        stop = END if end is None else BASE + end
        try:
            self.uc.emu_start(BASE + begin, stop, timeout=CALL_SECONDS * 1_000_000, count=CALL_INSTRUCTIONS)
        except UcError as error:
            if not self.fault or not may_fault:
                where = f" of 0x{self.fault[1]:x}" if self.fault else ""
                raise Stopped(f"{error}{where} at image+0x{self.reg('RIP') - BASE:x}") from error
            return None
        if self.error:
            raise Stopped(self.error)
        if self.uc.query(UC_QUERY_TIMEOUT):
            raise Stopped(f"image+0x{begin:x} timed out")
        if self.reg("RIP") != stop:
            raise Stopped(f"image+0x{begin:x} stopped at image+0x{self.reg('RIP') - BASE:x}: instruction limit")
        return self.reg("RAX")

    def arena_size(self):
        self.run(SELECT, SELECT_END)
        return self.reg("R15")

    def make_arena(self, size):
        self.allocator, arena = self.new(0x110), self.new(0x430)
        self.uc.mem_write(arena + 8, struct.pack("<4Q", ARENA, 0, 0, size))
        self.uc.mem_write(self.allocator + 0x100, struct.pack("<QB", arena, 1))

    def allocate(self, size, align=0x10000):
        return self.run(ALLOCATE, RDI=self.allocator, RSI=size, RDX=align)

    def create_depth(self, width, height):
        surface = self.new(0xD0)
        self.uc.mem_write(surface + 0x14, struct.pack("<4I2H", 1, 0, 2, 0, width, height))
        self.uc.mem_write(surface + 0x2C, struct.pack("<HB", 1, 1))
        self.uc.mem_write(surface + TEXTURE, struct.pack("<Q", 0xDEAD))
        created = self.run(CREATE_DEPTH, RDI=self.new(0x8000), RSI=surface, RDX=DEPTH_FORMAT)
        return created & 0xFF, surface

    def bind_depth(self, surface):
        self.run(BIND_DEPTH, may_fault=True, RDI=surface, RSI=self.new(0x40), RDX=0, RCX=0xFFFFFFFF, R8=0, R9=0)
        return self.fault


def fill(guest, limit=1000):
    """4K-sized targets until the heap refuses one."""
    count = 0
    while count < limit and guest.allocate(DEPTH_TARGET_BYTES):
        count += 1
    return count


def scenario(image, name, site, mib):
    offset, original = site[0] + 4, site[1]
    patch = offset, mib
    check(image.bytes[site[0]:site[0] + len(original)] == original and image.bytes.count(original) == 1,
          f"{name}: the site's bytes are in the image, once")
    check(image.imported.get(GOT_BASE_HEAP) == offset - 4 and image.imported.get(GOT_PRO_HEAP) == offset,
          f"{name}: the game reads its PS4 Pro heap size from the patched value, the base size from the one before it")

    base = Guest(image, patch, neo=False)
    check(base.arena_size() == 1920 * MIB, f"{name}: without Pro mode the heap keeps its size")

    # As shipped: the 4K targets fill the heap, and the next depth surface is the crash of the report.
    before = Guest(image)
    size = before.arena_size()
    check(size == 1920 * MIB, f"{name}: the shipped heap is 1920 MiB in Pro mode")
    before.make_arena(size)
    held = fill(before)
    check(before.reports == 1 and before.report_returns == {REPORT_RETURN},
          f"{name}: the refused allocation reports an abnormal termination that returns to 0x{REPORT_RETURN:x}")
    created, surface = before.create_depth(3840, 2160)
    check(created == 1 and before.read(surface + TEXTURE) == 0 and before.reports > 1,
          f"{name}: with the heap full, CreateDepthSurface succeeds and leaves the surface without a texture")
    check(before.bind_depth(surface) == (BIND_READ, 0x2C),
          f"{name}: binding it reads address 0x2C at image+0x{BIND_READ:x}, as in the report ({before.fault})")

    # Patched: the same targets leave room, and the surface is complete.
    after = Guest(image, patch)
    size = after.arena_size()
    check(size == mib * MIB, f"{name}: the patched heap is {mib} MiB in Pro mode")
    after.make_arena(size)
    check(all(after.allocate(DEPTH_TARGET_BYTES) for _ in range(held)), f"{name}: the patched heap holds the same {held} targets")
    created, surface = after.create_depth(3840, 2160)
    texture = after.read(surface + TEXTURE)
    check(created == 1 and texture and after.read(texture + 0x2C, "<I") and not after.reports,
          f"{name}: the depth surface gets its texture and nothing is refused")
    check(after.bind_depth(surface) is None, f"{name}: binding it completes")
    more = held + fill(after)
    check(more - held >= (mib - 1920) // 32 - 2, f"{name}: the added memory is usable ({more} targets instead of {held})")
    check(ARENA + size >= max(at + length for at, length in after.blocks.items()), f"{name}: no target lies past the heap")

    small = Guest(image)
    small.make_arena(small.arena_size())
    created, surface = small.create_depth(1920, 1080)
    check(created == 1 and small.read(surface + TEXTURE) and small.bind_depth(surface) is None and not small.reports,
          f"{name}: the shipped heap still serves a 1080p depth surface")
    print(f"  {name}: {held} 4K targets fill the shipped heap and the next depth surface crashes; the patched heap holds {more}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--heap-site", help="OFFSET:ORIGINAL_BYTES")
    parser.add_argument("--heap-mib", type=int)
    parser.add_argument("--packages")
    parser.add_argument("--probe", action="store_true")
    options = parser.parse_args()
    if options.probe:
        if any(evidence.boot_image(version)[0] for version in evidence.versions()):
            return 0
        print("no boot image of 1.00 or 1.01 in build/image")
        return 78
    if not options.heap_site or not options.heap_mib:
        parser.error("--heap-site and --heap-mib are required")
    offset, _, original = options.heap_site.partition(":")
    site = int(offset, 0), bytes.fromhex(original)
    begin = time.monotonic()
    for version in evidence.versions():
        boot, state = evidence.boot_image(version)
        if not boot:
            print(f"EVIDENCE|image|{evidence.key_of(version)}|{state}|no boot image; not run: the graphics heap and depth surface code")
            continue
        print(f"EVIDENCE|image|{evidence.key_of(version)}|{state}|graphics heap and depth surface code run under Unicorn")
        try:
            scenario(Image(boot), evidence.key_of(version), site, options.heap_mib)
        except Stopped as error:
            check(False, f"{evidence.key_of(version)}: the emulation stopped: {error}")
        if not check(time.monotonic() - begin < TOTAL_SECONDS, "the emulation stays within its time budget"):
            break
    print(f"graphics heap emulation: {'PASS' if not failures else f'{failures} FAILURES'} ({time.monotonic() - begin:.1f} s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
