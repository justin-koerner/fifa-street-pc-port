"""x86 -> C recompiler for default.xbe (see docs/recompiler.md).

Usage:
  python tools/recomp.py <default.xbe> <out.c> <func_va_hex> [...]   translate single functions
  python tools/recomp.py <default.xbe> --all <out_dir>                translate every function
Function starts come from symbols/functions.tsv and symbols/pending_functions.tsv; jump and call
targets found while decoding become functions too. Instructions the translator does not cover
become host_trap() calls and are listed in <out_dir>/report.txt.
"""
import bisect, collections, hashlib, pathlib, struct, sys
import capstone
from capstone import x86

ROOT = pathlib.Path(__file__).resolve().parent.parent
R32 = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
SUB = {}  # sub-register -> (parent, bits, shift)
for p, b in zip(R32, ["a", "c", "d", "b", "sp", "bp", "si", "di"]):
    SUB[b + "x" if len(b) == 1 else b] = (p, 16, 0)
    if len(b) == 1:
        SUB[b + "l"], SUB[b + "h"] = (p, 8, 0), (p, 8, 8)
MASK = {8: "0xffu", 16: "0xffffu", 32: "0xffffffffu"}
ALL = frozenset("zscop")
FLAGVAR = {"z": "zf", "s": "sf", "c": "cf", "o": "of", "p": "pf"}
CC = {  # condition suffix -> (C expression, flags read)
    "e": ("zf", "z"), "ne": ("!zf", "z"), "s": ("sf", "s"), "ns": ("!sf", "s"),
    "b": ("cf", "c"), "ae": ("!cf", "c"), "be": ("(cf | zf)", "cz"), "a": ("!(cf | zf)", "cz"),
    "l": ("(sf != of)", "so"), "ge": ("(sf == of)", "so"), "le": ("(zf | (sf != of))", "zso"),
    "g": ("(!zf & (sf == of))", "zso"), "p": ("pf", "p"), "np": ("!pf", "p"), "o": ("of", "o"), "no": ("!of", "o"),
}
TRAP = {"int3", "int", "int1", "into", "hlt", "cli", "sti", "insb", "insd", "outsb", "outsd",
        "sgdt", "lgdt", "retf", "lcall", "ljmp", "les", "lds", "daa", "das", "aaa", "aas", "salc",
        "fnsave", "frstor", "ud2", "invd", "rdmsr", "wrmsr", "cpuid", "bound", "arpl", "iretd"}
MMX = {"pmaddwd", "paddb", "paddd", "paddw", "paddusb", "psubw", "pmulhw", "pand", "por", "pxor", "packssdw", "packuswb",
       "punpckldq", "punpckhdq", "punpcklwd", "punpckhwd", "psrlq", "psrad", "psrld", "pslld", "psllq", "psraw",
       "psrlw", "psllw"}
SSE_SCALAR = {"addss": "+", "subss": "-", "mulss": "*", "divss": "/"}
SSE_PACKED = {"addps": "+", "subps": "-", "mulps": "*", "divps": "/"}
X87_ARITH = {"fadd": "+", "fsub": "-", "fsubr": "r-", "fmul": "*", "fdiv": "/", "fdivr": "r/"}
FCONST = {"fld1": "1.0", "fldz": "0.0", "fldpi": "3.14159265358979323846", "fldl2e": "1.4426950408889634074",
          "fldln2": "0.69314718055994530942", "fldlg2": "0.30102999566398119521", "fldl2t": "3.3219280948873623479"}


class XBE:
    def __init__(self, path):
        self.d = pathlib.Path(path).read_bytes()
        base = struct.unpack_from("<I", self.d, 0x104)[0]
        n, sh = struct.unpack_from("<II", self.d, 0x11C)
        self.secs = []
        for k in range(n):
            _, va, vs, ra, rs = struct.unpack_from("<5I", self.d, sh - base + k * 56)
            self.secs.append((va, vs, ra, rs))

    def offset(self, va):
        for sva, vs, ra, rs in self.secs:
            if sva <= va < sva + min(vs, rs):
                return ra + va - sva
        return None  # zero fill behind a section's raw data

    def read(self, va, size):
        for sva, vs, ra, rs in self.secs:
            if sva <= va < sva + vs:
                off = va - sva
                return self.d[ra + off: ra + min(off + size, rs)].ljust(min(size, vs - off), b"\0")
        raise ValueError(f"address {va:#x} not in any section")


def func_starts():
    starts = set()
    for name in ("functions.tsv", "pending_functions.tsv"):
        for line in (ROOT / "symbols" / name).read_text().splitlines()[1:]:
            if line and not line.startswith("#"):
                starts.add(int(line.split("\t")[0], 16))
    return starts


class Unsupported(Exception):
    pass


def cc_of(m, prefix):
    return CC[m[len(prefix):]] if m.startswith(prefix) and m[len(prefix):] in CC else None


class Decoder:
    def __init__(self, xbe):
        self.xbe = xbe
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.cache = {}

    def at(self, a):
        if a not in self.cache:
            try:
                ins = next(self.md.disasm(self.xbe.read(a, 16), a, 1), None)
            except ValueError:
                ins = None
            self.cache[a] = ins
        return self.cache[a]


class Func:
    def __init__(self, dec, va, end, end_of=None):
        self.dec, self.va, self.end, self.end_of = dec, va, end, end_of
        self.ins = {}       # address -> capstone instruction
        self.labels = set()
        self.ext = set()    # functions this one calls or tail-jumps to
        self.tables = {}    # jump address -> list of in-function targets
        self.table_bytes = []  # (address, size) of the jump tables the generated code reads at run time
        self.traps = []
        self.decode()

    def inside(self, a):
        return self.va <= a < self.end

    def mnem(self, i):
        m = i.mnemonic
        return m[5:] if m.startswith("lock ") else m

    def cases(self, i, index):
        """entry count of a switch guarded by `cmp index, n; ja default` right before the jump, else None"""
        for jl in (2, 6):
            j = self.dec.at(i.address - jl)
            if j is None or j.address + j.size != i.address or j.mnemonic != "ja":
                continue
            for cl in (3, 5, 6):
                p = self.dec.at(j.address - cl)
                if (p is not None and p.address + p.size == j.address and p.mnemonic == "cmp" and
                        p.operands[0].type == x86.X86_OP_REG and p.operands[0].reg == index and
                        p.operands[1].type == x86.X86_OP_IMM):
                    return (p.operands[1].imm & 0xffffffff) + 1
        return None

    def table(self, i):
        """targets of `jmp [index*4 + table]`: as many as the switch bound allows (entries behind the
        function's end, cut short by a wrong start in the symbol lists, become tail jumps), else read
        until an entry leaves the function"""
        op = i.operands[0]
        if op.type != x86.X86_OP_MEM or op.mem.base or not op.mem.index or op.mem.scale != 4:
            return None
        n = self.cases(i, op.mem.index)
        if n and n <= 1024:
            try:
                out = list(struct.unpack(f"<{n}I", self.dec.xbe.read(op.mem.disp & 0xffffffff, 4 * n)))
                if all(0x11000 <= e < CODE_END for e in out):
                    self.table_bytes.append((op.mem.disp & 0xffffffff, 4 * n))
                    return out
            except (ValueError, struct.error):
                pass
        out, a = [], op.mem.disp & 0xffffffff
        # CRT memmove 0x23af91 never uses entry 0 of its table (index = edi & 3 with edi unaligned); skip it
        start = a
        try:
            first, second = struct.unpack("<2I", self.dec.xbe.read(a, 8))
            if not self.inside(first) and self.inside(second):
                start = a + 4
        except (ValueError, struct.error):
            pass
        while len(out) < 1024:
            try:
                t = struct.unpack("<I", self.dec.xbe.read(start + 4 * len(out), 4))[0]
            except (ValueError, struct.error):
                break
            if not self.inside(t):
                break
            out.append(t)
        self.table_bytes.append((start, 4 * len(out)))
        # CRT memcpy/memmove: `neg ecx; jmp [ecx*4 + table]` (and `sub ecx, 4; jb` -> `jmp [ecx*4 + table]` at
        # 0x23ae04, whose table address holds code) index entries below the table address
        p = self.dec.at(i.address - 2)
        if not out or p is not None and p.mnemonic == "neg" and p.operands[0].type == x86.X86_OP_REG and p.operands[0].reg == op.mem.index:
            back = 1
            while back <= 64:
                t = struct.unpack("<I", self.dec.xbe.read(a - 4 * back, 4))[0]
                if not self.inside(t):
                    break
                out.append(t)
                back += 1
            self.table_bytes.append((a - 4 * (back - 1), 4 * (back - 1)))
        return out or None

    def decode(self):
        work = [self.va]
        while work:
            a, fell = work.pop(), False
            while a not in self.ins:
                if not self.inside(a):
                    # code that runs on into the next function start is one function split in two (Ghidra's
                    # 0xc80fd starts after a cmp whose flags the next jump reads): translate it on
                    if not (fell and a == self.end and self.end_of):
                        break
                    self.end = self.end_of(a)
                i = self.dec.at(a)
                if i is None:
                    break
                self.ins[a] = i
                m, ops = self.mnem(i), i.operands
                nxt = a + i.size
                if m == "jmp":
                    if ops[0].type == x86.X86_OP_IMM:
                        work.append(ops[0].imm & 0xffffffff)
                    else:
                        t = self.table(i)
                        if t:
                            self.tables[a] = t
                            work += t
                    break
                if m in ("ret", "retn") or m in TRAP:
                    break
                if (cc_of(m, "j") or m in ("jecxz", "loop", "loope", "loopne")) and ops[0].type == x86.X86_OP_IMM:
                    work.append(ops[0].imm & 0xffffffff)
                a, fell = nxt, True

    # ---- flag liveness -------------------------------------------------------------------------
    def effect(self, i):
        """(flags read, flags written, successors inside the function)"""
        m, ops = self.mnem(i), i.operands
        nxt = i.address + i.size
        use, dfn, succ = set(), set(), [nxt]
        base = m.split()[-1]
        if m == "jmp":
            succ = [ops[0].imm & 0xffffffff] if ops[0].type == x86.X86_OP_IMM else list(self.tables.get(i.address, []))
        elif m in ("ret", "retn") or m in TRAP:
            succ = []
        elif cc_of(m, "j"):
            use = set(cc_of(m, "j")[1]); succ = [nxt, ops[0].imm & 0xffffffff]
        elif m in ("jecxz", "loop"):
            succ = [nxt, ops[0].imm & 0xffffffff]
        elif m in ("loope", "loopne"):
            use = {"z"}; succ = [nxt, ops[0].imm & 0xffffffff]
        elif cc_of(m, "set") or cc_of(m, "cmov"):
            use = set((cc_of(m, "set") or cc_of(m, "cmov"))[1])
        elif m in ("add", "sub", "cmp", "neg", "and", "or", "xor", "test", "xadd", "cmpxchg",
                   "comiss", "ucomiss", "fcomi", "fcompi", "fucomi", "fucompi", "popfd", "sahf"):
            dfn = set(ALL) if m != "sahf" else set("zscp")
        elif m in ("adc", "sbb"):
            use, dfn = {"c"}, set(ALL)
        elif m in ("inc", "dec"):
            dfn = set("zsop")
        elif m in ("shl", "sal", "shr", "sar", "shld", "shrd", "rol", "ror", "rcl", "rcr"):
            dfn = set(ALL) if m not in ("rol", "ror", "rcl", "rcr") else set("co")
            if m in ("rcl", "rcr"):
                use = {"c"}
            if ops[-1].type != x86.X86_OP_IMM and len(ops) > 1:
                use |= dfn  # count may be zero: flags pass through
        elif m in ("mul", "imul"):
            dfn = set("co")
        elif m == "bsf":
            dfn = {"z"}
        elif m in ("lahf", "pushfd"):
            use = set(ALL) if m == "pushfd" else set("zscp")
        elif m.startswith("call"):
            dfn = set(ALL)
        elif base in ("cmpsb", "cmpsw", "cmpsd", "scasb", "scasw", "scasd") and m.startswith("rep"):
            use, dfn = set(ALL), set(ALL)
        elif base in ("cmpsb", "cmpsw", "cmpsd", "scasb", "scasw", "scasd"):
            dfn = set(ALL)
        return use, dfn, [s for s in succ if s in self.ins]

    def liveness(self):
        eff = {a: self.effect(i) for a, i in self.ins.items()}
        live_in = {a: set() for a in self.ins}
        changed = True
        while changed:
            changed = False
            for a in sorted(self.ins, reverse=True):
                use, dfn, succ = eff[a]
                out = set().union(*(live_in[s] for s in succ)) if succ else set()
                new = use | (out - dfn)
                if new != live_in[a]:
                    live_in[a], changed = new, True
        self.live_out = {a: set().union(*(live_in[s] for s in eff[a][2])) if eff[a][2] else set() for a in self.ins}

    # ---- operands ------------------------------------------------------------------------------
    def addr(self, i, op):
        m = op.mem
        parts = []
        if m.segment == x86.X86_REG_FS:
            parts.append("c->fs_base")
        elif m.segment not in (0, x86.X86_REG_DS, x86.X86_REG_ES, x86.X86_REG_SS, x86.X86_REG_CS):
            raise Unsupported("segment " + i.reg_name(m.segment))
        if m.base:
            parts.append(self.reg(i.reg_name(m.base)))
        if m.index:
            parts.append(f"{self.reg(i.reg_name(m.index))} * {m.scale}")
        if m.disp or not parts:
            parts.append(f"0x{m.disp & 0xffffffff:x}u")
        return "(uint32_t)(" + " + ".join(parts) + ")"

    @staticmethod
    def reg(r):
        if r in R32:
            return r
        if r not in SUB:
            raise Unsupported("register " + r)
        p, bits, sh = SUB[r]
        return f"(({p} >> {sh}) & {MASK[bits]})" if sh else f"({p} & {MASK[bits]})"

    def get(self, i, op, size=None):
        if op.type == x86.X86_OP_REG:
            return self.reg(i.reg_name(op.reg))
        if op.type == x86.X86_OP_IMM:
            bits = 8 * (size or op.size or 4)
            return f"0x{op.imm & ((1 << bits) - 1):x}u"
        return f"RD{op.size * 8}({self.addr(i, op)})"

    def put(self, i, op, val):
        if op.type == x86.X86_OP_REG:
            r = i.reg_name(op.reg)
            if r in R32:
                return f"{r} = {val};"
            if r not in SUB:
                raise Unsupported("register " + r)
            p, bits, sh = SUB[r]
            keep = ~(((1 << bits) - 1) << sh) & 0xffffffff
            return f"{p} = ({p} & 0x{keep:x}u) | ((({val}) & {MASK[bits]}) << {sh});"
        return f"WR{op.size * 8}({self.addr(i, op)}, {val});"

    # ---- flag snippets (t, u operands, r result already masked to s bits) ------------------------
    @staticmethod
    def flags_szp(lv, s):
        out = []
        if "z" in lv: out.append("zf = r == 0;")
        if "s" in lv: out.append(f"sf = (r >> {s - 1}) & 1;")
        if "p" in lv: out.append("pf = PARITY(r & 0xff);")
        return out

    def arith(self, kind, s, lv, carry_in=False):
        """r = t op u for add/sub with flags; kind 'add' or 'sub'"""
        msk = "" if s == 32 else f" & {MASK[s]}"
        cin = " + v" if carry_in else ""
        out = []
        if kind == "add":
            out.append(f"w = (uint64_t)t + u{cin}; r = (uint32_t)w{msk};")
            if "c" in lv: out.append(f"cf = (int)(w >> {s}) & 1;")
            if "o" in lv: out.append(f"of = ((~(t ^ u) & (t ^ r)) >> {s - 1}) & 1;")
        else:
            out.append(f"r = (t - u{' - v' if carry_in else ''}){msk};")
            if "c" in lv: out.append(f"cf = (uint64_t)t < (uint64_t)u{cin};")
            if "o" in lv: out.append(f"of = (((t ^ u) & (t ^ r)) >> {s - 1}) & 1;")
        return out + self.flags_szp(lv, s)

    def fsrc(self, i, op):
        if op.type == x86.X86_OP_REG:
            return f"ST({int(i.reg_name(op.reg)[3])})"
        a = self.addr(i, op)
        return {4: f"fld32(c, {a})", 8: f"fld64(c, {a})", 10: f"rd_f80({a})"}[op.size]

    def fdst(self, i, op, val):
        if op.type == x86.X86_OP_REG:
            return f"ST({int(i.reg_name(op.reg)[3])}) = {val};"
        a = self.addr(i, op)
        return {4: f"fst32(c, {a}, {val});", 8: f"WRF64({a}, {val});", 10: f"wr_f80({a}, {val});"}[op.size]

    def xmm(self, i, op):
        return f"c->x[{int(i.reg_name(op.reg)[3:])}]"

    def xsrc(self, i, op):
        return self.xmm(i, op) if op.type == x86.X86_OP_REG else f"RDX({self.addr(i, op)})"

    def mm(self, i, op):
        return f"c->mm[{int(i.reg_name(op.reg)[2:])}]"

    def mmsrc(self, i, op):
        if op.type == x86.X86_OP_REG:
            r = i.reg_name(op.reg)
            return self.mm(i, op) if r.startswith("mm") else f"(uint64_t){self.reg(r)}"
        if op.type == x86.X86_OP_IMM:
            return f"0x{op.imm & 0xff:x}u"
        return f"RD{op.size * 8}({self.addr(i, op)})"

    def tail(self, target):
        self.ext.add(target)
        return [f"SAVE(); f_{target:08x}(c); return;"]

    def goto(self, target):
        if target in self.ins:
            self.labels.add(target)
            # a backward jump closes a loop: let a waiting guest thread run (preemption, guest.h)
            return [f"{'PREEMPT(); ' if target <= self.cur else ''}goto L_{target:08x};"]
        return self.tail(target)

    # ---- instructions --------------------------------------------------------------------------
    def emit_ins(self, i):
        m, ops, lv, a = self.mnem(i), i.operands, self.live_out[i.address], i.address
        self.cur = a
        nxt = a + i.size
        if m in TRAP:
            raise Unsupported(m)
        s = 8 * ops[0].size if ops and ops[0].size in (1, 2, 4) else 32
        msk = "" if s == 32 else f" & {MASK[s]}"
        g = lambda k, size=None: self.get(i, ops[k], size)
        p = lambda k, v: self.put(i, ops[k], v)

        if m == "nop" or m in ("wait", "fwait", "prefetchnta", "prefetcht0", "sfence", "emms", "fnop"):
            return []
        if m in ("wbinvd", "out"):  # cache flush and hardware port writes (XDK D3D/XAPI): nothing to do on a PC
            return []
        if m == "mov":
            if ops[0].type == x86.X86_OP_REG and i.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss"):
                raise Unsupported("mov to segment register")
            return [p(0, g(1, ops[0].size))]
        if m in ("movsx", "movzx"):
            sz = ops[1].size
            t = ({1: "int8_t", 2: "int16_t"} if m == "movsx" else {1: "uint8_t", 2: "uint16_t"})[sz]
            return [p(0, f"(uint32_t)({t}){g(1)}")]
        if m == "lea":
            return [p(0, self.addr(i, ops[1]))]
        if m == "push":
            n = ops[0].size if ops[0].type != x86.X86_OP_IMM else 4
            return [f"t = {g(0, 4)}; esp -= {n}; WR{8 * n}(esp, t);"]
        if m == "pop":
            n = ops[0].size
            if ops[0].type == x86.X86_OP_REG and i.reg_name(ops[0].reg) == "esp":
                return ["esp = RD32(esp);"]
            return [f"t = RD{8 * n}(esp); esp += {n};", p(0, "t")]
        if m in ("test", "and", "or", "xor"):
            op = {"test": "&", "and": "&", "or": "|", "xor": "^"}[m]
            out = [f"r = {g(0)} {op} {g(1, ops[0].size)};"]
            out += [f"{FLAGVAR[f]} = 0;" for f in "co" if f in lv] + self.flags_szp(lv, s)
            return out if m == "test" else out + [p(0, "r")]
        if m in ("add", "sub", "cmp", "adc", "sbb"):
            out = [f"t = {g(0)}; u = {g(1, ops[0].size)};"]
            if m in ("adc", "sbb"):
                out.append("v = cf;")
            out += self.arith("add" if m in ("add", "adc") else "sub", s, lv, m in ("adc", "sbb"))
            return out if m == "cmp" else out + [p(0, "r")]
        if m == "neg":
            out = [f"t = 0; u = {g(0)};"] + self.arith("sub", s, lv)
            return out + [p(0, "r")]
        if m == "not":
            return [p(0, f"~{g(0)}")]
        if m in ("inc", "dec"):
            out = [f"t = {g(0)}; u = 1;"] + self.arith("add" if m == "inc" else "sub", s, lv - {"c"})
            return out + [p(0, "r")]
        if m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr"):
            cnt = g(1) if len(ops) > 1 else "1u"
            out = [f"u = {cnt} & 31; t = {g(0)};", "if (u) {"]
            if m in ("shl", "sal"):
                out.append(f"w = (uint64_t)t << u; r = (uint32_t)w{msk};")
                if "c" in lv: out.append(f"cf = (int)(w >> {s}) & 1;")
                if "o" in lv: out.append(f"of = ((r >> {s - 1}) & 1) ^ (int)((w >> {s}) & 1);")
                out += self.flags_szp(lv, s)
            elif m == "shr":
                out.append("r = (uint32_t)((uint64_t)t >> u);")
                if "c" in lv: out.append("cf = (int)(((uint64_t)t >> (u - 1)) & 1);")
                if "o" in lv: out.append(f"of = (t >> {s - 1}) & 1;")
                out += self.flags_szp(lv, s)
            elif m == "sar":
                sx = "(int32_t)t" if s == 32 else f"(int32_t)(t << {32 - s}) >> {32 - s}"
                out.append(f"v = (uint32_t)({sx}); r = (uint32_t)((int32_t)v >> (u > 31 ? 31 : u)){msk};")
                if "c" in lv: out.append("cf = ((int32_t)v >> (u - 1)) & 1;")
                if "o" in lv: out.append("of = 0;")
                out += self.flags_szp(lv, s)
            elif m in ("rol", "ror"):
                out.append(f"u %= {s};" if s != 32 else "")
                rot = f"(t << u) | (t >> (({s} - u) % {s}))" if m == "rol" else f"(t >> u) | (t << (({s} - u) % {s}))"
                out.append(f"r = ({rot}){msk};")
                if "c" in lv: out.append("cf = r & 1;" if m == "rol" else f"cf = (r >> {s - 1}) & 1;")
                if "o" in lv: out.append(f"of = ((r >> {s - 1}) ^ {'r' if m == 'rol' else '(r >> ' + str(s - 2) + ')'}) & 1;")
            else:  # rcl/rcr one bit at a time through CF
                step = (f"v = (t >> {s - 1}) & 1; t = ((t << 1) | cf){msk}; cf = v;" if m == "rcl"
                        else f"v = t & 1; t = (t >> 1) | ((uint32_t)cf << {s - 1}); cf = v;")
                out += [f"while (u--) {{ {step} }}", "r = t;"]
                if "o" in lv: out.append(f"of = ((r >> {s - 1}) & 1) ^ {'cf' if m == 'rcl' else f'((r >> {s - 2}) & 1)'};")
            out += [p(0, "r"), "}"]
            return out
        if m in ("shld", "shrd"):
            cnt = g(2)
            out = [f"u = {cnt} & 31; t = {g(0)}; v = {g(1)};", "if (u) {"]
            if m == "shld":
                out.append("r = (t << u) | (u == 32 ? 0 : (uint32_t)((uint64_t)v >> (32 - u)));")
                if "c" in lv: out.append("cf = (t >> (32 - u)) & 1;")
            else:
                out.append("r = (t >> u) | (uint32_t)((uint64_t)v << (32 - u));")
                if "c" in lv: out.append("cf = (t >> (u - 1)) & 1;")
            if "o" in lv: out.append("of = ((r ^ t) >> 31) & 1;")
            out += self.flags_szp(lv, 32) + [p(0, "r"), "}"]
            return out
        if m in ("mul", "imul") and len(ops) == 1:
            sg = m == "imul"
            if s == 8:
                e = f"(int32_t)(int8_t)(eax & 0xff) * (int32_t)(int8_t){g(0)}" if sg else f"(eax & 0xff) * {g(0)}"
                out = [f"r = (uint32_t)({e}) & 0xffff; eax = (eax & 0xffff0000u) | r;"]
                chk = "(uint32_t)(int32_t)(int8_t)r != (r | (r & 0x8000 ? 0xffff0000u : 0))" if sg else "(r >> 8) != 0"
            elif s == 16:
                e = f"(int32_t)(int16_t)(eax & 0xffff) * (int32_t)(int16_t){g(0)}" if sg else f"(eax & 0xffff) * {g(0)}"
                out = [f"r = (uint32_t)({e}); eax = (eax & 0xffff0000u) | (r & 0xffff); edx = (edx & 0xffff0000u) | (r >> 16);"]
                chk = "(int32_t)(int16_t)r != (int32_t)r" if sg else "(r >> 16) != 0"
            else:
                e = f"(uint64_t)((int64_t)(int32_t)eax * (int32_t){g(0)})" if sg else f"(uint64_t)eax * {g(0)}"
                out = [f"w = {e}; eax = (uint32_t)w; edx = (uint32_t)(w >> 32);"]
                chk = "(int64_t)w != (int64_t)(int32_t)eax" if sg else "edx != 0"
            if lv & {"c", "o"}:
                out.append(f"cf = of = {chk};")
            return out
        if m == "imul":
            src = [g(1), g(2)] if len(ops) == 3 else [g(0), g(1)]
            out = [f"w = (uint64_t)((int64_t)(int32_t){src[0]} * (int32_t){src[1]}); r = (uint32_t)w;"]
            if s == 16:
                out = [f"r = (uint32_t)((int32_t)(int16_t){src[0]} * (int32_t)(int16_t){src[1]});"]
                if lv & {"c", "o"}: out.append("cf = of = (int32_t)(int16_t)r != (int32_t)r;")
            elif lv & {"c", "o"}:
                out.append("cf = of = (int64_t)w != (int64_t)(int32_t)r;")
            return out + [p(0, "r")]
        if m in ("div", "idiv"):
            v = g(0)
            if s == 32:
                if m == "div":
                    return [f"u = {v}; w = ((uint64_t)edx << 32) | eax;",
                            f"if (u == 0 || (w / u) >> 32) {{ host_trap(c, 0x{a:x}u, \"divide error\"); return; }}",
                            "eax = (uint32_t)(w / u); edx = (uint32_t)(w % u);"]
                return [f"u = {v}; w = ((uint64_t)edx << 32) | eax;",
                        f"if (u == 0 || (int64_t)w / (int32_t)u != (int32_t)((int64_t)w / (int32_t)u)) {{ host_trap(c, 0x{a:x}u, \"divide error\"); return; }}",
                        "t = (uint32_t)((int64_t)w / (int32_t)u); edx = (uint32_t)((int64_t)w % (int32_t)u); eax = t;"]
            lo, hi = ("(eax & 0xffff)", "") if s == 8 else ("(((edx & 0xffff) << 16) | (eax & 0xffff))", "")
            if m == "div":
                q, rr = "t / u", "t % u"
                ok = f"u != 0 && (t / u) <= {MASK[s]}"
            else:
                sx = "(int32_t)(int16_t)t" if s == 8 else "(int32_t)t"
                d = f"(int32_t)(int8_t)u" if s == 8 else "(int32_t)(int16_t)u"
                q, rr = f"(uint32_t)({sx} / {d})", f"(uint32_t)({sx} % {d})"
                lim = 127 if s == 8 else 32767
                ok = f"u != 0 && ({sx} / {d}) <= {lim} && ({sx} / {d}) >= -{lim + 1}"
            out = [f"t = {lo}; u = {v};", f"if (!({ok})) {{ host_trap(c, 0x{a:x}u, \"divide error\"); return; }}",
                   f"r = {q}; v = {rr};"]
            if s == 8:
                return out + ["eax = (eax & 0xffff0000u) | (r & 0xff) | ((v & 0xff) << 8);"]
            return out + ["eax = (eax & 0xffff0000u) | (r & 0xffff); edx = (edx & 0xffff0000u) | (v & 0xffff);"]
        if m == "cdq":
            return ["edx = (uint32_t)((int32_t)eax >> 31);"]
        if m == "cwde":
            return ["eax = (uint32_t)(int16_t)eax;"]
        if m == "cbw":
            return ["eax = (eax & 0xffff0000u) | ((uint32_t)(int8_t)eax & 0xffff);"]
        if m == "cwd":
            return ["edx = (edx & 0xffff0000u) | ((eax & 0x8000) ? 0xffff : 0);"]
        if cc_of(m, "set"):
            return [p(0, f"(uint32_t)({cc_of(m, 'set')[0]} != 0)")]
        if cc_of(m, "cmov"):
            return [f"if ({cc_of(m, 'cmov')[0]}) {{ {p(0, g(1))} }}"]
        if m == "xchg":
            return [f"t = {g(0)}; u = {g(1)};", p(0, "u"), p(1, "t")]
        if m == "xadd":
            return [f"t = {g(0)}; u = {g(1)};"] + self.arith("add", s, lv) + [p(1, "t"), p(0, "r")]
        if m == "cmpxchg":
            acc = {8: "(eax & 0xffu)", 16: "(eax & 0xffffu)", 32: "eax"}[s]
            accw = {8: "eax = (eax & 0xffffff00u) | u;", 16: "eax = (eax & 0xffff0000u) | u;", 32: "eax = u;"}[s]
            return [f"t = {acc}; u = {g(0)};"] + self.arith("sub", s, lv) + [f"if (t == u) {{ {p(0, g(1))} }} else {{ {accw} }}"]
        if m == "bsf":
            out = [f"t = {g(1)};"]
            if "z" in lv: out.append("zf = t == 0;")
            return out + ["if (t) { r = 0; while (!((t >> r) & 1)) r++;", p(0, "r"), "}"]
        if m == "leave":
            return ["esp = ebp; ebp = RD32(esp); esp += 4;"]
        if m == "enter":
            if ops[1].imm != 0:
                raise Unsupported("enter with nesting level")
            return [f"esp -= 4; WR32(esp, ebp); ebp = esp; esp -= 0x{ops[0].imm:x}u;"]
        if m == "cld":
            return ["df = 0;"]
        if m == "std":
            return ["df = 1;"]
        if m == "rdtsc":
            return ["w = host_rdtsc(); eax = (uint32_t)w; edx = (uint32_t)(w >> 32);"]
        if m == "in":  # hardware port read (XDK D3D: field parity at 0x80c0); the runtime answers
            return [p(0, f"host_port_in({g(1, 2)})")]
        if m == "lahf":
            return ["eax = (eax & 0xffff00ffu) | ((uint32_t)(sf << 7 | zf << 6 | pf << 2 | 2 | cf) << 8);"]
        if m == "sahf":
            return ["t = eax >> 8; sf = (t >> 7) & 1; zf = (t >> 6) & 1; pf = (t >> 2) & 1; cf = t & 1;"]
        if m == "pushfd":
            return ["esp -= 4; WR32(esp, (uint32_t)(cf | pf << 2 | zf << 6 | sf << 7 | df << 10 | of << 11 | 2));"]
        if m == "popfd":
            return ["t = RD32(esp); esp += 4; cf = t & 1; pf = (t >> 2) & 1; zf = (t >> 6) & 1; sf = (t >> 7) & 1; df = (t >> 10) & 1; of = (t >> 11) & 1;"]
        if m == "pushal":
            return ["t = esp; esp -= 32; WR32(esp + 28, eax); WR32(esp + 24, ecx); WR32(esp + 20, edx); WR32(esp + 16, ebx);"
                    " WR32(esp + 12, t); WR32(esp + 8, ebp); WR32(esp + 4, esi); WR32(esp, edi);"]
        if m == "popal":
            return ["edi = RD32(esp); esi = RD32(esp + 4); ebp = RD32(esp + 8); ebx = RD32(esp + 16);"
                    " edx = RD32(esp + 20); ecx = RD32(esp + 24); eax = RD32(esp + 28); esp += 32;"]
        if m == "xlatb":
            return ["eax = (eax & 0xffffff00u) | RD8(ebx + (eax & 0xff));"]

        # ---- string instructions ----
        words = m.split()
        base, rep = words[-1], words[0] if len(words) > 1 else ""
        if base[:4] in ("movs", "stos", "lods", "cmps", "scas") and base[-1] in "bwd" and len(base) == 5:
            n = {"b": 1, "w": 2, "d": 4}[base[-1]]
            bits, kind = 8 * n, base[:4]
            step = f"d = df ? -{n} : {n};"
            acc = {1: "(eax & 0xffu)", 2: "(eax & 0xffffu)", 4: "eax"}[n]
            accw = {1: "eax = (eax & 0xffffff00u) | t;", 2: "eax = (eax & 0xffff0000u) | t;", 4: "eax = t;"}[n]
            body = {
                "movs": f"WR{bits}(edi, RD{bits}(esi)); esi += d; edi += d;",
                "stos": f"WR{bits}(edi, {acc}); edi += d;",
                "lods": f"t = RD{bits}(esi); {accw} esi += d;",
                "cmps": f"t = RD{bits}(esi); u = RD{bits}(edi); esi += d; edi += d;",
                "scas": f"t = {acc}; u = RD{bits}(edi); edi += d;",
            }[kind]
            fl = " ".join(self.arith("sub", bits, set(ALL) if rep else lv)) if kind in ("cmps", "scas") else ""
            if not rep:
                return ["{ int32_t " + step + " " + body + " " + fl + " }"]
            stop = {"repe": " if (!zf) break;", "repne": " if (zf) break;"}.get(rep, "") if kind in ("cmps", "scas") else ""
            return ["{ int32_t " + step + f" while (ecx) {{ {body} ecx--; {fl}{stop} }} }}"]

        # ---- control flow ----
        if m == "jmp":
            if ops[0].type == x86.X86_OP_IMM:
                return self.goto(ops[0].imm & 0xffffffff)
            out = [f"t = {g(0)};"]
            if a in self.tables:
                out.append("switch (t) {")
                for tgt in sorted(set(self.tables[a])):
                    out.append(f"case 0x{tgt:x}u: {' '.join(self.goto(tgt))}")
                out.append("}")
            return out + ["SAVE(); call_guest(c, t); return;"]
        if cc_of(m, "j"):
            return [f"if ({cc_of(m, 'j')[0]}) {{ {' '.join(self.goto(ops[0].imm & 0xffffffff))} }}"]
        if m in ("jecxz", "loop", "loope", "loopne"):
            cond = {"jecxz": "ecx == 0", "loop": "--ecx != 0", "loope": "--ecx != 0 && zf", "loopne": "--ecx != 0 && !zf"}[m]
            return [f"if ({cond}) {{ {' '.join(self.goto(ops[0].imm & 0xffffffff))} }}"]
        if m == "call":
            if ops[0].type == x86.X86_OP_IMM:
                tgt = ops[0].imm & 0xffffffff
                self.ext.add(tgt)
                return [f"esp -= 4; WR32(esp, 0x{nxt:x}u); SAVE(); f_{tgt:08x}(c); LOAD();"]
            return [f"t = {g(0)}; esp -= 4; WR32(esp, 0x{nxt:x}u); SAVE(); call_guest(c, t); LOAD();"]
        if m in ("ret", "retn"):
            n = ops[0].imm if ops else 0
            return [f"esp += {4 + n}; SAVE(); return;"]

        # ---- x87 ----
        if m in FCONST:
            return [f"fpush(c, {FCONST[m]});"]
        if m == "fld":
            return [f"d = {self.fsrc(i, ops[0])}; fpush(c, d);"]
        if m == "fild":
            return [f"fpush(c, (double)(int{ops[0].size * 8}_t)RD{ops[0].size * 8}({self.addr(i, ops[0])}));"]
        if m in ("fst", "fstp"):
            return [self.fdst(i, ops[0], "ST(0)")] + (["fpop(c);"] if m == "fstp" else [])
        if m in ("fist", "fistp", "fisttp"):
            n = ops[0].size * 8
            fn = "ftrunc_int" if m == "fisttp" else "fist"
            return [f"WR{n}({self.addr(i, ops[0])}, ({'uint64_t' if n == 64 else 'uint32_t'}){fn}(c, ST(0), {n}));"] + (["fpop(c);"] if m != "fist" else [])
        if m == "fxch":
            k = int(i.reg_name(ops[-1].reg)[3]) if ops else 1  # capstone lists st(0) first
            return [f"d = ST(0); ST(0) = ST({k}); ST({k}) = d;"]
        if m.rstrip("p") in X87_ARITH or (m.startswith("fi") and m[0] + m[2:] in X87_ARITH):
            pop = m.endswith("p")
            op = X87_ARITH[m.rstrip("p") if not m.startswith("fi") else m[0] + m[2:]]
            if m.startswith("fi"):
                n = ops[0].size * 8
                dst, src = "ST(0)", f"(double)(int{n}_t)RD{n}({self.addr(i, ops[0])})"
            elif not ops:
                dst, src = "ST(1)", "ST(0)"
            elif len(ops) == 1 and ops[0].type == x86.X86_OP_MEM:
                dst, src = "ST(0)", self.fsrc(i, ops[0])
            elif len(ops) == 1:
                k = self.fsrc(i, ops[0])
                dst, src = (k, "ST(0)") if pop else ("ST(0)", k)
            else:
                dst, src = self.fsrc(i, ops[0]), self.fsrc(i, ops[1])
            fn = {"+": "x87_add", "-": "x87_sub", "*": "x87_mul", "/": "x87_div"}[op[-1]]
            lhs, rhs = (src, dst) if op.startswith("r") else (dst, src)
            e = f"{fn}(c, {lhs}, {rhs})"
            return [f"d = {e}; {dst} = d;"] + (["fpop(c);"] if pop else [])
        if m in ("fcom", "fcomp", "fcompp", "fucom", "fucomp", "fucompp", "ftst"):
            src = "0.0" if m == "ftst" else (self.fsrc(i, ops[0]) if ops else "ST(1)")
            npop = 2 if m.endswith("pp") else (1 if m.endswith("p") else 0)
            return [f"fcom(c, ST(0), {src}, {int(m.startswith('fu'))});"] + ["fpop(c);"] * npop
        if m in ("fcomi", "fcompi", "fucomi", "fucompi"):
            out = [f"d = ST(0); d2 = {self.fsrc(i, ops[0])};",
                   "zf = d == d2 || d != d || d2 != d2; pf = d != d || d2 != d2; cf = d < d2 || pf; sf = of = 0;"]
            return out + (["fpop(c);"] if "p" in m[4:] else [])
        if m == "fnstsw":
            v = "(c->fsw & 0xc7ff) | ((c->top & 7) << 11)"
            if ops[0].type == x86.X86_OP_REG:
                return [f"eax = (eax & 0xffff0000u) | {v};"]
            return [f"WR16({self.addr(i, ops[0])}, {v});"]
        if m == "fnstcw":
            return [f"WR16({self.addr(i, ops[0])}, c->fcw);"]
        if m == "fldcw":
            return [f"c->fcw = (uint16_t)RD16({self.addr(i, ops[0])});"]
        if m == "fnclex":
            return ["c->fsw &= 0x7f00;"]
        if m == "fninit":
            return ["c->top = 0; c->fsw = 0; c->fcw = 0x37f;"]
        unary = {"fchs": "-ST(0)", "fabs": "fabs(ST(0))", "fsqrt": "x87_sqrt(c, ST(0))", "f2xm1": "exp2(ST(0)) - 1.0",
                 "frndint": "x87_round(c, ST(0))", "fscale": "fscale(ST(0), ST(1))", "fprem": "x87_rem(c, ST(0), ST(1))"}
        if m in unary:
            return [f"ST(0) = {unary[m]};"]
        # the trigonometric instructions leave |x| >= 2^63 unchanged and set C2 instead
        trig = {"fsin": "ST(0) = sin(d);", "fcos": "ST(0) = cos(d);", "fptan": "ST(0) = tan(d); fpush(c, 1.0);",
                "fsincos": "ST(0) = sin(d); fpush(c, cos(d));"}
        if m in trig:
            return [f"d = ST(0); if (fabs(d) < 9223372036854775808.0) {{ c->fsw &= ~0x400; {trig[m]} }} else c->fsw |= 0x400;"]
        if m == "fpatan":
            return ["d = atan2(ST(1), ST(0)); fpop(c); ST(0) = d;"]
        if m == "fyl2x":
            return ["d = ST(1) * log2(ST(0)); fpop(c); ST(0) = d;"]
        if m == "fxam":
            return ["fxam(c);"]

        # ---- SSE (Pentium III: single precision only) ----
        if m == "movss":
            if ops[0].type == x86.X86_OP_MEM:
                return [f"WR32({self.addr(i, ops[0])}, {self.xmm(i, ops[1])}.u[0]);"]
            if ops[1].type == x86.X86_OP_MEM:
                d = self.xmm(i, ops[0])
                return [f"{d}.u[0] = RD32({self.addr(i, ops[1])}); {d}.u[1] = {d}.u[2] = {d}.u[3] = 0;"]
            return [f"{self.xmm(i, ops[0])}.u[0] = {self.xmm(i, ops[1])}.u[0];"]
        if m in ("movaps", "movups", "movntps"):
            if ops[0].type == x86.X86_OP_MEM:
                return [f"WRX({self.addr(i, ops[0])}, {self.xmm(i, ops[1])});"]
            return [f"{self.xmm(i, ops[0])} = {self.xsrc(i, ops[1])};"]
        if m in ("movlps", "movhps"):
            k = 0 if m == "movlps" else 2
            if ops[0].type == x86.X86_OP_MEM:
                x, ad = self.xmm(i, ops[1]), self.addr(i, ops[0])
                return [f"WR32({ad}, {x}.u[{k}]); WR32({ad} + 4, {x}.u[{k + 1}]);"]
            x, ad = self.xmm(i, ops[0]), self.addr(i, ops[1])
            return [f"{x}.u[{k}] = RD32({ad}); {x}.u[{k + 1}] = RD32({ad} + 4);"]
        if m in ("movlhps", "movhlps"):
            d, s2 = self.xmm(i, ops[0]), self.xmm(i, ops[1])
            if m == "movlhps":
                return [f"X = {s2}; {d}.u[2] = X.u[0]; {d}.u[3] = X.u[1];"]
            return [f"X = {s2}; {d}.u[0] = X.u[2]; {d}.u[1] = X.u[3];"]
        if m in SSE_SCALAR or m in ("minss", "maxss", "sqrtss", "rcpss", "rsqrtss"):
            d = self.xmm(i, ops[0])
            sv = f"{self.xmm(i, ops[1])}.f[0]" if ops[1].type == x86.X86_OP_REG else f"RDF32({self.addr(i, ops[1])})"
            e = {"minss": f"({d}.f[0] < fs ? {d}.f[0] : fs)", "maxss": f"({d}.f[0] > fs ? {d}.f[0] : fs)",
                 "sqrtss": "sqrtf(fs)", "rcpss": "1.0f / fs", "rsqrtss": "1.0f / sqrtf(fs)"}.get(m)
            e = e or f"{d}.f[0] {SSE_SCALAR[m]} fs"
            return [f"{{ float fs = {sv}; {d}.f[0] = {e}; }}"]
        if m in SSE_PACKED or m in ("minps", "maxps", "sqrtps", "xorps", "andps", "andnps", "orps"):
            d = self.xmm(i, ops[0])
            out = [f"X = {self.xsrc(i, ops[1])};"]
            for k in range(4):
                e = {"minps": f"({d}.f[{k}] < X.f[{k}] ? {d}.f[{k}] : X.f[{k}])",
                     "maxps": f"({d}.f[{k}] > X.f[{k}] ? {d}.f[{k}] : X.f[{k}])", "sqrtps": f"sqrtf(X.f[{k}])"}.get(m)
                if m in ("xorps", "andps", "andnps", "orps"):
                    op = {"xorps": "^", "andps": "&", "andnps": "&", "orps": "|"}[m]
                    lhs = f"~{d}.u[{k}]" if m == "andnps" else f"{d}.u[{k}]"
                    out.append(f"{d}.u[{k}] = {lhs} {op} X.u[{k}];")
                else:
                    out.append(f"{d}.f[{k}] = {e or f'{d}.f[{k}] {SSE_PACKED[m]} X.f[{k}]'};")
            return out
        if m == "shufps":
            d, imm = self.xmm(i, ops[0]), ops[2].imm
            return [f"X = {self.xsrc(i, ops[1])}; Y = {d};",
                    f"{d}.u[0] = Y.u[{imm & 3}]; {d}.u[1] = Y.u[{(imm >> 2) & 3}]; {d}.u[2] = X.u[{(imm >> 4) & 3}]; {d}.u[3] = X.u[{(imm >> 6) & 3}];"]
        if m in ("unpcklps", "unpckhps"):
            d, k = self.xmm(i, ops[0]), (0 if m == "unpcklps" else 2)
            return [f"X = {self.xsrc(i, ops[1])}; Y = {d};",
                    f"{d}.u[0] = Y.u[{k}]; {d}.u[1] = X.u[{k}]; {d}.u[2] = Y.u[{k + 1}]; {d}.u[3] = X.u[{k + 1}];"]
        if m in ("comiss", "ucomiss"):
            sv = f"{self.xmm(i, ops[1])}.f[0]" if ops[1].type == x86.X86_OP_REG else f"RDF32({self.addr(i, ops[1])})"
            return [f"d = {self.xmm(i, ops[0])}.f[0]; d2 = {sv};",
                    "pf = d != d || d2 != d2; zf = d == d2 || pf; cf = d < d2 || pf; sf = of = 0;"]
        if m == "cvtsi2ss":
            return [f"{self.xmm(i, ops[0])}.f[0] = (float)(int32_t){g(1)};"]
        if m in ("cvtss2si", "cvttss2si"):
            sv = f"{self.xmm(i, ops[1])}.f[0]" if ops[1].type == x86.X86_OP_REG else f"RDF32({self.addr(i, ops[1])})"
            return [p(0, f"cvt_f2i({sv}, {int(m == 'cvttss2si')})")]
        if m == "cvtpi2ps":
            d = self.xmm(i, ops[0])
            return [f"w = {self.mmsrc(i, ops[1])}; {d}.f[0] = (float)(int32_t)(uint32_t)w; {d}.f[1] = (float)(int32_t)(uint32_t)(w >> 32);"]

        # ---- MMX ----
        if m in ("movq", "movntq"):
            if ops[0].type == x86.X86_OP_MEM:
                return [f"WR64({self.addr(i, ops[0])}, {self.mm(i, ops[1])});"]
            return [f"{self.mm(i, ops[0])} = {self.mmsrc(i, ops[1])};"]
        if m == "movd":
            if ops[0].type == x86.X86_OP_REG and i.reg_name(ops[0].reg).startswith("mm"):
                return [f"{self.mm(i, ops[0])} = (uint32_t){self.mmsrc(i, ops[1])};"]
            return [p(0, f"(uint32_t){self.mm(i, ops[1])}")]
        if m in MMX:
            return [f"{self.mm(i, ops[0])} = mmx_{m}({self.mm(i, ops[0])}, {self.mmsrc(i, ops[1])});"]
        if m == "pshufw":
            return [f"{self.mm(i, ops[0])} = mmx_pshufw({self.mmsrc(i, ops[1])}, 0x{ops[2].imm & 0xff:x}u);"]
        raise Unsupported(f"{m} {i.op_str}")

    def emit(self):
        self.liveness()
        addrs = sorted(self.ins)
        body = []
        for k, a in enumerate(addrs):
            i = self.ins[a]
            try:
                code = self.emit_ins(i)
            except Unsupported as e:
                self.traps.append((a, str(e), f"{i.mnemonic} {i.op_str}"))
                code = [f'host_trap(c, 0x{a:x}u, "{i.mnemonic} {i.op_str}"); return;']
            m = self.mnem(i)
            ends = m in ("jmp", "ret", "retn") or m in TRAP or bool(code and code[-1].endswith("return;"))
            fall = a + i.size
            if not ends and (k + 1 == len(addrs) or addrs[k + 1] != fall):
                code += self.goto(fall)
            body.append((a, code, f"{a:08x} {i.mnemonic} {i.op_str}".strip()))
        # A direct extended-to-double conversion must round at the store. Converting
        # at FLD loses both the extended exponent and the store's exception flags.
        for k, (a, code, _) in enumerate(body):
            store = self.ins[a]
            if not k or store.mnemonic != "fstp" or a in self.labels:
                continue
            prev, load_code, _ = body[k - 1]
            load = self.ins[prev]
            if load.mnemonic != "fld" or prev + load.size != a:
                continue
            src, dst = load.operands[0], store.operands[0]
            if (src.type == dst.type == x86.X86_OP_MEM and src.size == 10 and dst.size == 8):
                load_code.clear()
                code[:2] = [f"x87_narrow(c, {self.addr(load, src)}, {self.addr(store, dst)});"]
        out = []
        for a, code, comment in body:
            if a in self.labels:
                out.append(f"L_{a:08x}:;")
            out += ["    " + s for s in code if s]
            if out and code:
                out[-1] += f"  /* {comment} */"
            elif not code:
                out.append(f"    /* {comment} */")
        if not addrs:
            out = [f'    host_trap(c, 0x{self.va:x}u, "no code"); return;']
            self.traps.append((self.va, "no code", ""))
        head = [f"void f_{self.va:08x}(struct cpu *c)", "{",
                "    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, r = 0, t = 0, u = 0, v = 0;",
                "    uint64_t w = 0; int zf = 0, sf = 0, cf = 0, of = 0, pf = 0, df = 0; double d = 0, d2 = 0; xmm_t X, Y;",
                "    (void)r; (void)t; (void)u; (void)v; (void)w; (void)zf; (void)sf; (void)cf; (void)of; (void)pf; (void)df;"
                " (void)d; (void)d2; (void)X; (void)Y;",
                "    LOAD();"]
        return head + out + ["}"]


def translate(xbe, starts, only=None):
    """translate `only` (or every start and every target reached), returns {va: Func}"""
    dec = Decoder(xbe)
    known = sorted(starts)

    def end_of(va):
        k = bisect.bisect_right(known, va)
        return known[k] if k < len(known) else va + 0x10000

    funcs, work, rejected = {}, list(only if only is not None else known), set()
    while work:
        while work:
            va = work.pop()
            if va in funcs:
                continue
            f = Func(dec, va, end_of(va), end_of)
            f.lines = f.emit()
            funcs[va] = f
            if only is None:
                work += [t for t in f.ext if t not in funcs]
        if only is None:
            cand = [t for t in address_taken(funcs, dec.xbe) if t not in rejected]
            known = sorted(set(known) | set(cand))
            for t in cand:  # a constant that only looks like a code address decodes to junk with traps
                f = Func(dec, t, end_of(t), end_of)
                f.emit()  # records the traps
                if f.traps or not f.ins:
                    rejected.add(t)
                else:
                    work.append(t)
            known = sorted(set(known) - rejected)
    return funcs


CODE_END = 0x277180  # .text, D3D, XGRPH, DSOUND, XPP end where .rdata starts


def address_taken(funcs, xbe):
    """code addresses a `push imm` / `mov x, imm` uses as a pointer (callbacks, handlers) that lie
    outside every translated function: functions the symbol lists miss. Also aligned dwords in any
    section (driver and dispatch tables inside the library sections) that point just behind a translated
    function, with only int3/nop padding in between, or into code no translated function covers, at a
    16-byte boundary behind padding or behind a jump table (handler tables into gaps of the symbol lists,
    e.g. 0x2c36d0, 0x2c34fc)"""
    spans = sorted((va, max(a + i.size for a, i in f.ins.items())) for va, f in funcs.items() if f.ins)
    firsts = [s for s, _ in spans]
    out = set()
    for va, vs, ra, rs in xbe.secs:
        for o in range(0, min(vs, rs) - 3, 4):
            t = struct.unpack_from("<I", xbe.d, ra + o)[0]
            if not 0x11000 <= t < CODE_END or t in funcs:
                continue
            k = bisect.bisect_right(firsts, t) - 1
            if k >= 0 and t >= spans[k][1] and t - spans[k][1] < 16 and                     all(b in (0xCC, 0x90) for b in xbe.read(spans[k][1], t - spans[k][1])):
                out.add(t)
            elif (k < 0 or t >= spans[k][1]) and t % 16 == 0 and (xbe.read(t - 1, 1)[0] in (0xCC, 0x90) or
                    k >= 0 and spans[k][0] <= struct.unpack("<I", xbe.read(t - 4, 4))[0] < t):
                out.add(t)  # behind padding, or behind the jump table of the code before it (0xc5080)
    for f in funcs.values():
        for i in f.ins.values():
            if f.mnem(i) not in ("push", "mov"):
                continue
            for op in i.operands:
                t = op.imm & 0xffffffff if op.type == x86.X86_OP_IMM else None
                if t is None or not 0x11000 <= t < CODE_END or t in funcs:
                    continue
                k = bisect.bisect_right(firsts, t) - 1
                if k < 0 or t >= spans[k][1]:
                    out.add(t)
    return sorted(out)


def self_contained(f):
    """no traps, kernel imports, FS, TSC or unresolved indirect control flow: safe to run natively in a test"""
    if f.traps or not f.ins:
        return False
    for a, i in f.ins.items():
        m = f.mnem(i)
        if m == "rdtsc" or (m in ("call", "jmp") and i.operands[0].type != x86.X86_OP_IMM and a not in f.tables):
            return False
        for op in i.operands:
            if op.type == x86.X86_OP_MEM and (op.mem.segment == x86.X86_REG_FS or 0x277180 <= op.mem.disp & 0xffffffff < 0x277380):
                return False
    return True


def closure_ok(funcs, ok, va, limit=40):
    seen, work = set(), [va]
    while work:
        v = work.pop()
        if v in seen:
            continue
        if v not in ok or len(seen) >= limit:
            return False
        seen.add(v)
        work += funcs[v].ext
    return True


# guest functions whose body the host runtime provides (src/runtime/kernel.c): they program Xbox
# hardware (GDT, PCI, GPU registers) that has no meaning on a PC
HOST_FUNCS = {
    0x15cbd3: "XAPI init: maps the kernel INIT section into GDT entry 1 (reads the kernel PE header at 0x80010000)",
    0x160cdd: "XAPI FATX format: writes superblock and FAT through the raw volume; partitions are host directories",
}

# statically linked XDK libraries that drive hardware: Direct3D 8 (XBE section "D3D", NV2A GPU), DirectSound
# (section "DSOUND", MCPX audio) and the XAPI input library (section "XPP", its own USB stack). Every function in them becomes a call into the host layer
# (lib_call, src/runtime/d3d.c); the translation stays available as o_XXXXXXXX for the functions that are
# plain CPU code (resource headers, refcounts), the rest the host replaces
HOST_LIBS = ((0x2500C0, 0x263AE0), (0x265EC0, 0x26F2D4), (0x26F2E0, 0x277164))


def routed(va):
    return any(s <= va < e for s, e in HOST_LIBS)


# SHA-256 of the default.xbe the symbol tables and the runtime's addresses belong to (Europe, En/Fr/De)
XBE_SHA256 = "8a67bfb82f8a7b99c957c17803a5626b5f27f93dfff4bc32ea3815941aa220a0"


def main(argv):
    if hashlib.sha256(pathlib.Path(argv[1]).read_bytes()).hexdigest() != XBE_SHA256:
        sys.exit(f"{argv[1]} is not the supported default.xbe (FIFA Street, Xbox, Europe En/Fr/De)")
    xbe = XBE(argv[1])
    if argv[2] == "--all":
        out = pathlib.Path(argv[3])
        out.mkdir(parents=True, exist_ok=True)
        funcs = translate(xbe, func_starts())
        vas = sorted(funcs)
        protos = [f"void f_{va:08x}(struct cpu *c);" for va in vas]
        protos += [f"void o_{va:08x}(struct cpu *c);" for va in vas if routed(va)]
        (out / "gen.h").write_text('#pragma once\n#include "guest.h"\n' + "\n".join(protos) + "\n")
        per = 300
        for n in range(0, len(vas), per):
            lines = ["/* generated by tools/recomp.py from the user's default.xbe - do not commit */", '#include "gen.h"']
            for va in vas[n:n + per]:
                if routed(va):
                    body = funcs[va].lines
                    lines += ["", f"void f_{va:08x}(struct cpu *c) {{ lib_call(c, 0x{va:08x}u); }}",
                              body[0].replace("void f_", "void o_", 1)] + body[1:]
                elif va not in HOST_FUNCS:
                    lines += [""] + funcs[va].lines
            (out / f"gen_{n // per:03d}.c").write_text("\n".join(lines) + "\n")
        table = ['#include "gen.h"', "const struct guest_func g_funcs[] = {"]
        table += [f"    {{0x{va:08x}u, f_{va:08x}}}," for va in vas]
        table += ["};", f"const unsigned g_nfuncs = {len(vas)};"]
        lib = [va for va in vas if routed(va)]
        table += ["const struct guest_func g_lib_orig[] = {"] + [f"    {{0x{va:08x}u, o_{va:08x}}}," for va in lib]
        table += ["};", f"const unsigned g_nlib_orig = {len(lib)};"]
        (out / "table.c").write_text("\n".join(table) + "\n")
        # the image embedded in fifastreet.exe: the XBE with every translated instruction's bytes zeroed (the
        # generated C replaces them); jump tables and other data inside the code sections stay, and so do
        # functions with host_trap sites (mostly data decoded as code: D3D constants at 0x25f134) and, in the
        # XDK library sections, which mix code and writable data, functions known only from a taken address
        # (DSOUND variables at 0x26e9e0/0x26ea60 whose address is passed around)
        img = bytearray(xbe.d)
        keep = {a for f in funcs.values() for t, n in f.table_bytes for a in range(t, t + n)}
        reached, work = set(), list(func_starts())  # reached from listed functions by calls and jumps
        while work:
            va = work.pop()
            if va in funcs and va not in reached:
                reached.add(va)
                work += funcs[va].ext
        for va, f in funcs.items():
            if f.traps or (va >= HOST_LIBS[0][0] and va not in reached):
                continue
            for a, i in f.ins.items():
                for b in range(a, a + i.size):
                    o = xbe.offset(b)
                    if o is not None and b not in keep:
                        img[o] = 0
        (out / "image.xbe").write_bytes(img)
        traps = [(va, a, why, txt) for va in vas for a, why, txt in funcs[va].traps]
        kinds = collections.Counter(why.split()[0] for _, _, why, _ in traps)
        rep = [f"functions: {len(vas)} ({len(vas) - len(func_starts())} found as jump/call targets or taken addresses)",
               f"instructions: {sum(len(f.ins) for f in funcs.values())}",
               f"host_trap sites: {len(traps)} in {len({t[0] for t in traps})} functions", ""]
        rep += [f"{n:6d} {k}" for k, n in kinds.most_common()] + [""]
        rep += [f"{va:08x} {a:08x} {why} | {txt}" for va, a, why, txt in traps]
        (out / "report.txt").write_text("\n".join(rep) + "\n")
        print("\n".join(rep[:4 + len(kinds)]))
        starts = func_starts()  # fragments found only as jump targets are not callable on their own
        ok = {va for va in vas if self_contained(funcs[va]) and not routed(va)}
        closed = [va for va in vas if va in starts and closure_ok(funcs, ok, va)]
        (out / "testable.h").write_text("".join(f"0x{va:08x}u,\n" for va in closed))
        print(f"self-contained for differential testing: {len(closed)}")
        return
    vas = [int(x, 16) for x in argv[3:]]
    funcs = translate(xbe, func_starts(), only=vas)
    lines = ["/* generated by tools/recomp.py from the user's default.xbe - do not commit */", '#include "guest.h"']
    for va in sorted({t for f in funcs.values() for t in f.ext} | set(vas)):
        lines.append(f"void f_{va:08x}(struct cpu *c);")
    for va in vas:
        lines += [""] + funcs[va].lines
    pathlib.Path(argv[2]).write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(sys.argv)
