#!/usr/bin/env python3
"""A function's modem register reads and writes with the values, from llvm-objdump -d -r text, straight-line:
constants through lui/li/addi/ori/andi/slli/srli/or/and, a read named [addr], a write told as addr <- value.
Branches are not followed: each instruction is taken in order, and a label clears nothing, so read with care.
Usage: tools/symexec.py OBJ FUNCTION..., on the objects tools/fetch-blelib.sh unpacks."""
import re, subprocess, sys
obj, fns = sys.argv[1], set(sys.argv[2:])
out = subprocess.run(["llvm-objdump", "-d", "-r", "--mattr=+m,+a,+c", "--no-show-raw-insn", obj],
                     capture_output=True, text=True).stdout
def show(v): return hex(v) if isinstance(v, int) else v
def imm(x): return int(x, 0)
fn = None; R = {}; reloc = None
for line in out.splitlines():
    m = re.match(r'^[0-9a-f]+ <([A-Za-z_][\w.]*)>:', line)
    if m:
        if not m.group(1).startswith('.L'):
            fn = m.group(1); R = {'zero': 0}
            if fn in fns: print(f"== {fn}")
        elif fn in fns:
            print(f"  {m.group(1)}:")
        continue
    if fn not in fns: continue
    m = re.match(r'^\s*[0-9a-f]+:\s+R_RISCV_(\w+)\s+(\S+)', line)
    if m:
        print(f"      reloc {m.group(1)} {m.group(2)}"); continue
    m = re.match(r'^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$', line)
    if not m: continue
    pc, op, rest = m.group(1), m.group(2).replace('c.', ''), m.group(3)
    a = [x.strip() for x in rest.split(',')] if rest else []
    def g(r): return R.get(r, r)
    note = ''
    try:
        if op == 'lui': R[a[0]] = (imm(a[1]) << 12) & 0xffffffff
        elif op == 'li': R[a[0]] = imm(a[1]) & 0xffffffff
        elif op == 'mv': R[a[0]] = g(a[1])
        elif op in ('addi', 'ori', 'andi', 'xori', 'slli', 'srli', 'add', 'or', 'and', 'sub', 'sll', 'srl', 'xor'):
            x = g(a[1]) if len(a) == 3 else g(a[0]); y = (imm(a[2]) if op.endswith('i') else g(a[2])) if len(a) == 3 else (imm(a[1]) if op.endswith('i') else g(a[1]))
            if isinstance(x, int) and isinstance(y, int):
                f = {'add': lambda p, q: p + q, 'or': lambda p, q: p | q, 'and': lambda p, q: p & q, 'xor': lambda p, q: p ^ q,
                     'sub': lambda p, q: p - q, 'sll': lambda p, q: p << (q & 31), 'srl': lambda p, q: p >> (q & 31)}[op.rstrip('i') if op not in ('slli', 'srli') else op[:3]]
                R[a[0]] = f(x, y) & 0xffffffff
            else:
                R[a[0]] = f"({show(x)} {op} {show(y)})"
        elif op in ('lw', 'lbu', 'lhu', 'lb', 'lh', 'lwsp'):
            mm = re.match(r'(-?\w+)\((\w+)\)', a[1]); base = g(mm.group(2))
            if isinstance(base, int):
                addr = (base + imm(mm.group(1))) & 0xffffffff; R[a[0]] = f"[{addr:#x}]"
                if 0x60000000 <= addr < 0x61000000: note = f"READ {addr:#x}"
            else: R[a[0]] = f"[{show(base)}+{mm.group(1)}]"
        elif op in ('sw', 'sb', 'sh', 'swsp'):
            mm = re.match(r'(-?\w+)\((\w+)\)', a[1]); base = g(mm.group(2))
            if isinstance(base, int):
                addr = (base + imm(mm.group(1))) & 0xffffffff
                note = f"WRITE{'' if op=='sw' else op[1]} {addr:#x} <- {show(g(a[0]))}"
            else: note = f"store [{show(base)}+{mm.group(1)}] <- {show(g(a[0]))}"
        elif op in ('jal', 'jalr', 'call', 'tail', 'j', 'jr', 'ret') or op.startswith('b'):
            note = f"{op} {rest}"
            if op in ('jal', 'jalr', 'call'):
                for r in ('a0','a1','a2','a3','a4','a5','t0','t1','t2','t3','t4','t5','t6','ra'): R.pop(r, None)
        else:
            if a: R.pop(a[0], None)
    except Exception as e:
        R.pop(a[0] if a else '', None); note = f"?? {op} {rest}"
    if note: print(f"    {pc}: {note}")
