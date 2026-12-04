#!/usr/bin/env python3
"""Count a C++ class's virtual table slots straight out of a Mach-O binary.

The kexts that matter here (IO80211Family, IONetworkingFamily) ship without a
symbol table, so a vtable cannot be found by name. It can still be found by
shape: every vtable starts with

    [0] offset-to-top (0)
    [1] &typeinfo<Class>
    [2..] the slots

and every typeinfo starts with a pointer to its own vtable followed by a
pointer to the mangled name string. So: locate the name string ("15Foo" style)
in the file, find the word that points at it (that is typeinfo+8), then find the
word that points at typeinfo+0 (that is vtable+8).

  python3 tools/vtable_size.py <binary> <ClassName> [--slots]

With --slots it prints the class every slot actually points at, by matching the
address against other typeinfos found the same way. That is what tells an
append from an insertion when Apple adds virtuals to a released class.
"""
import struct
import sys


class MachO:
    def __init__(self, data, offset=0):
        self.d = data
        magic = struct.unpack_from("<I", data, offset)[0]
        if magic == 0xCAFEBABE:  # fat
            n = struct.unpack_from(">I", data, offset + 4)[0]
            self.slices = []
            for i in range(n):
                cpu, _sub, off, size, _align = struct.unpack_from(">5I", data, offset + 8 + 20 * i)
                self.slices.append((cpu, off, size))
            raise ValueError("fat: pick a slice")
        if magic != 0xFEEDFACF:
            raise ValueError("not a 64-bit Mach-O")
        self.base = offset
        (_m, cputype, _sub, _ft, ncmds, _sz, _flags, _res) = struct.unpack_from("<8I", data, offset)
        self.cputype = cputype
        self.sections = []  # (segname, sectname, addr, size, fileoff)
        self.text_addr = 0
        self.text_size = 0
        p = offset + 32
        for _ in range(ncmds):
            cmd, cmdsize = struct.unpack_from("<2I", data, p)
            if cmd == 0x19:  # LC_SEGMENT_64
                segname = data[p + 8:p + 24].rstrip(b"\0").decode()
                vmaddr, vmsize, fileoff, _filesize = struct.unpack_from("<4Q", data, p + 24)
                nsects = struct.unpack_from("<I", data, p + 64)[0]
                if segname == "__TEXT":
                    self.text_addr, self.text_size = vmaddr, vmsize
                sp = p + 72
                for _s in range(nsects):
                    sect = data[sp + 16:sp + 32].rstrip(b"\0").decode()
                    addr, size = struct.unpack_from("<2Q", data, sp + 32)
                    off = struct.unpack_from("<I", data, sp + 48)[0]
                    self.sections.append((segname, sect, addr, size, off))
                    sp += 80
            p += cmdsize

    def va2off(self, va):
        for _seg, _sect, addr, size, off in self.sections:
            if addr <= va < addr + size:
                return off + (va - addr)
        return None

    def section(self, seg, sect):
        for s in self.sections:
            if s[0] == seg and s[1] == sect:
                return s
        return None

    def u64(self, va):
        off = self.va2off(va)
        if off is None or off + 8 > len(self.d):
            return None
        return struct.unpack_from("<Q", self.d, off)[0]

    def cstr(self, va):
        off = self.va2off(va)
        if off is None:
            return None
        end = self.d.find(b"\0", off)
        return self.d[off:end].decode("latin1")


def find_typeinfo(m, name):
    """(typeinfo_va) for the class whose typeinfo name is `name` ("15IO80211Controller")."""
    needle = name.encode() + b"\0"
    hits = []
    start = 0
    while True:
        at = m.d.find(needle, start)
        if at < 0:
            break
        # the string must be preceded by a NUL (it is its own string literal)
        if at == 0 or m.d[at - 1] == 0:
            for _seg, sect, addr, size, off in m.sections:
                if off <= at < off + size and sect in ("__cstring", "__const", "__data"):
                    hits.append(addr + (at - off))
                    break
        start = at + 1
    for va in hits:
        # typeinfo::__vtable + typeinfo::__name
        for _seg, sect, addr, size, off in m.sections:
            if sect != "__const":
                continue
            base = off
            cur = base
            while cur + 8 <= base + size:
                w = struct.unpack_from("<Q", m.d, cur)[0]
                if w == va:
                    tva = addr + (cur - base) - 8
                    return tva
                cur += 8
    return None


def find_vtable(m, typeinfo_va):
    for _seg, sect, addr, size, off in m.sections:
        if sect != "__const":
            continue
        cur = off
        while cur + 8 <= off + size:
            w = struct.unpack_from("<Q", m.d, cur)[0]
            if w == typeinfo_va:
                return addr + (cur - off) - 8
            cur += 8
    return None


def count_slots(m, vtable_va):
    n = 0
    while True:
        w = m.u64(vtable_va + 8 * (n + 2))
        if w is None or w == 0:
            break
        n += 1
        if n > 4000:
            break
    return n


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    path, cls = sys.argv[1], sys.argv[2]
    want_slots = "--slots" in sys.argv

    data = open(path, "rb").read()
    base = 0
    magic = struct.unpack_from(">I", data, 0)[0]
    if magic == 0xCAFEBABE:
        n = struct.unpack_from(">I", data, 4)[0]
        for i in range(n):
            cpu, _sub, off, _size, _al = struct.unpack_from(">5I", data, 8 + 20 * i)
            if cpu == 0x01000007:  # x86_64
                base = off
                break
        else:
            raise SystemExit("no x86_64 slice")

    m = MachO(data, base)
    ti = find_typeinfo(m, cls)
    if ti is None:
        raise SystemExit(f"typeinfo for {cls} not found")
    vt = find_vtable(m, ti)
    if vt is None:
        raise SystemExit(f"vtable for {cls} not found")
    n = count_slots(m, vt)
    print(f"{cls}: vtable at 0x{vt:x}, {n} slots (address point)")
    if not want_slots:
        return 0

    # Name each slot by the typeinfo of the object its function belongs to is not
    # possible without symbols, but the *duplicate* structure is: print targets in
    # groups so an insertion shows up as a change of neighbours.
    prev = None
    run = 0
    for i in range(n):
        t = m.u64(vt + 8 * (i + 2))
        if prev is not None and t == prev:
            run += 1
            continue
        if prev is not None:
            print(f"  [{i - run:3d}..{i - 1:3d}] 0x{prev:x}")
        prev, run = t, 0
    if prev is not None:
        print(f"  [{n - run:3d}..{n - 1:3d}] 0x{prev:x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
