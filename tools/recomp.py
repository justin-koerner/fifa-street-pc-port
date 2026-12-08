"""x86 -> C recompiler for default.xbe (see docs/recompiler.md).

Usage: python tools/recomp.py <default.xbe> <out.c> <func_va_hex> [...]
Function sizes come from symbols/functions.tsv. Unsupported instructions stop the run.
"""
import struct, sys, pathlib
import capstone
from capstone import x86

REGS = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
COND = {  # jcc -> C condition over the flag locals
    "je": "zf", "jne": "!zf", "js": "sf", "jns": "!sf", "jb": "cf", "jae": "!cf",
    "jbe": "(cf | zf)", "ja": "!(cf | zf)", "jl": "(sf != of)", "jge": "(sf == of)",
    "jle": "(zf | (sf != of))", "jg": "(!zf & (sf == of))",
}


class XBE:
    def __init__(self, path):
        self.d = pathlib.Path(path).read_bytes()
        base = struct.unpack_from("<I", self.d, 0x104)[0]
        n, sh = struct.unpack_from("<II", self.d, 0x11C)
        self.secs = []
        for i in range(n):
            _, va, vs, ra, rs = struct.unpack_from("<5I", self.d, sh - base + i * 56)
            self.secs.append((va, vs, ra, rs))

    def read(self, va, size):
        for sva, vs, ra, rs in self.secs:
            if sva <= va < sva + vs:
                return self.d[ra + va - sva: ra + va - sva + size]
        raise ValueError(f"address {va:#x} not in any section")


def func_sizes():
    sizes = {}
    for line in (pathlib.Path(__file__).parent.parent / "symbols" / "functions.tsv").read_text().splitlines():
        if line and not line.startswith("#"):
            cols = line.split("\t")
            sizes[int(cols[0], 16)] = int(cols[1])
    return sizes


class Func:
    def __init__(self, xbe, va, size):
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        md.detail = True
        self.va = va
        self.ins = list(md.disasm(xbe.read(va, size), va))
        self.targets = {i.operands[0].imm for i in self.ins
                        if i.group(capstone.CS_GRP_JUMP) and i.operands[0].type == x86.X86_OP_IMM}
        self.calls = set()

    def mem(self, i, op):
        m = op.mem
        if m.segment != 0:
            raise NotImplementedError(f"{i.address:#x}: segment override")
        parts = []
        if m.base:
            parts.append(i.reg_name(m.base))
        if m.index:
            parts.append(f"{i.reg_name(m.index)} * {m.scale}")
        if m.disp or not parts:
            parts.append(f"0x{m.disp & 0xffffffff:x}u")
        return "(uint32_t)(" + " + ".join(parts) + ")"

    def get(self, i, op):
        if op.type == x86.X86_OP_REG:
            r = i.reg_name(op.reg)
            if r in REGS:
                return r
            raise NotImplementedError(f"{i.address:#x}: register {r}")
        if op.type == x86.X86_OP_IMM:
            return f"0x{op.imm & 0xffffffff:x}u"
        return f"RD{op.size * 8}({self.mem(i, op)})"

    def put(self, i, op, val):
        if op.type == x86.X86_OP_REG:
            return f"{self.get(i, op)} = {val};"
        return f"WR{op.size * 8}({self.mem(i, op)}, {val});"

    def emit_ins(self, i):
        m, ops = i.mnemonic, i.operands
        if m == "mov":
            return [self.put(i, ops[0], self.get(i, ops[1]))]
        if m in ("movsx", "movzx"):
            t = {1: "int8_t", 2: "int16_t"}[ops[1].size] if m == "movsx" else {1: "uint8_t", 2: "uint16_t"}[ops[1].size]
            return [self.put(i, ops[0], f"(uint32_t)({t}){self.get(i, ops[1])}")]
        if m == "lea":
            return [self.put(i, ops[0], self.mem(i, ops[1]))]
        if m == "push":
            return [f"esp -= 4; WR32(esp, {self.get(i, ops[0])});"]
        if m == "pop":
            return [self.put(i, ops[0], "RD32(esp)"), "esp += 4;"]
        if m in ("test", "and", "or", "xor"):
            op = {"test": "&", "and": "&", "or": "|", "xor": "^"}[m]
            a, b = self.get(i, ops[0]), self.get(i, ops[1])
            out = [f"r = {a} {op} {b};", "zf = r == 0; sf = r >> 31; cf = 0; of = 0;"]
            return out if m == "test" else out + [self.put(i, ops[0], "r")]
        if m in ("add", "sub", "cmp"):
            a, b = self.get(i, ops[0]), self.get(i, ops[1])
            if m == "add":
                out = [f"t = {a}; u = {b}; r = t + u;", "cf = r < t; of = (~(t ^ u) & (t ^ r)) >> 31;"]
            else:
                out = [f"t = {a}; u = {b}; r = t - u;", "cf = t < u; of = ((t ^ u) & (t ^ r)) >> 31;"]
            out.append("zf = r == 0; sf = r >> 31;")
            return out if m == "cmp" else out + [self.put(i, ops[0], "r")]
        if m in ("inc", "dec"):
            a = self.get(i, ops[0])
            d, ovf = ("+ 1", "0x80000000u") if m == "inc" else ("- 1", "0x7fffffffu")
            return [f"r = {a} {d}; of = r == {ovf}; zf = r == 0; sf = r >> 31;", self.put(i, ops[0], "r")]
        if m == "imul" and len(ops) == 3:
            a, b = self.get(i, ops[1]), self.get(i, ops[2])
            return [f"w = (int64_t)(int32_t){a} * (int32_t){b}; r = (uint32_t)w;",
                    "cf = of = w != (int64_t)(int32_t)r; zf = r == 0; sf = r >> 31;", self.put(i, ops[0], "r")]
        if m == "jmp" and ops[0].type == x86.X86_OP_IMM:
            return [f"goto L_{ops[0].imm:08x};"]
        if m in COND:
            return [f"if ({COND[m]}) goto L_{ops[0].imm:08x};"]
        if m == "call" and ops[0].type == x86.X86_OP_IMM:
            self.calls.add(ops[0].imm)
            return ["esp -= 4; WR32(esp, 0); SAVE();", f"f_{ops[0].imm:08x}(c);", "LOAD();"]
        if m == "ret":
            n = ops[0].imm if ops else 0
            return [f"esp += {4 + n}; SAVE(); return;"]
        raise NotImplementedError(f"{i.address:#x}: {m} {i.op_str}")

    def emit(self):
        body = []
        for i in self.ins:
            if i.address in self.targets:
                body.append(f"L_{i.address:08x}:")
            body += ["    " + s for s in self.emit_ins(i)] + []
            body[-1] += f"  /* {i.address:08x} {i.mnemonic} {i.op_str} */"
        head = [f"void f_{self.va:08x}(struct cpu *c)", "{",
                "    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, r, t, u;",
                "    int64_t w; int zf, sf, cf, of;", "    (void)t; (void)u; (void)w; (void)cf; (void)of; (void)sf;",
                "    LOAD();"]
        return head + body + ["}"]


def main(argv):
    xbe, out, vas = XBE(argv[1]), argv[2], [int(a, 16) for a in argv[3:]]
    sizes = func_sizes()
    funcs = [Func(xbe, va, sizes[va]) for va in vas]
    lines = ["/* generated by tools/recomp.py from the user's default.xbe - do not commit */",
             '#include "guest.h"']
    bodies = [f.emit() for f in funcs]
    for va in sorted({c for f in funcs for c in f.calls} | set(vas)):
        lines.append(f"void f_{va:08x}(struct cpu *c);")
    for b in bodies:
        lines += [""] + b
    pathlib.Path(out).write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(sys.argv)
