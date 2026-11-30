"""List the import libraries of a built PSP ELF and flag the things that stop an EBOOT loading.

  python tools/check_imports.py kiyomi.elf [symbol ...]

Prints every .lib.stub entry (library name, flags, function count) and exits 1 if a library
name appears twice: the Makefile records a duplicate import as the fatal case. For each extra
symbol named, prints the two instruction words of its stub as built, so code that tests "was
this stub ever linked?" can be checked against what an unlinked stub really contains.
"""
import struct
import sys


def main(path, symbols):
    data = open(path, "rb").read()
    assert data[:4] == b"\x7fELF" and data[4] == 1 and data[5] == 1, "want a 32-bit little-endian ELF"
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    secs = []
    for i in range(shnum):
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
            "<10I", data, shoff + i * shentsize)
        secs.append(dict(name=name, type=typ, addr=addr, off=off, size=size, link=link, entsize=entsize))
    strtab = secs[shstrndx]

    def cstr(off):
        return data[off:data.index(b"\0", off)].decode("latin-1")

    for s in secs:
        s["sname"] = cstr(strtab["off"] + s["name"])

    def v2o(vaddr):
        for s in secs:
            if s["type"] == 1 and s["addr"] <= vaddr < s["addr"] + s["size"]:
                return s["off"] + vaddr - s["addr"]
        return None

    stub = next((s for s in secs if s["sname"] == ".lib.stub"), None)
    if not stub:
        print("no .lib.stub section")
        return 1
    seen, dup = {}, False
    print(f"{'library':28} {'flags':>6} {'funcs':>5}")
    for pos in range(stub["off"], stub["off"] + stub["size"], 20):
        nameptr, version, flags, entlen, nvars, nfuncs, nidptr, stubptr = struct.unpack_from(
            "<IHHBBHII", data, pos)
        name = cstr(v2o(nameptr))
        kind = "weak" if flags & 0x0008 else "STRONG"
        mark = ""
        if name in seen:
            dup, mark = True, "   <-- DUPLICATE"
        seen[name] = seen.get(name, 0) + 1
        print(f"{name:28} {flags:#06x} {nfuncs:5}  {kind}{mark}")

    if symbols:
        symtab = next((s for s in secs if s["sname"] == ".symtab"), None)
        if not symtab:
            print("no .symtab (stripped ELF): cannot look up symbols")
        else:
            names = secs[symtab["link"]]
            found = {}
            for pos in range(symtab["off"], symtab["off"] + symtab["size"], 16):
                nm, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", data, pos)
                found[cstr(names["off"] + nm)] = value
            for sym in symbols:
                if sym not in found:
                    print(f"{sym}: not in the symbol table")
                    continue
                off = v2o(found[sym])
                w0, w1 = struct.unpack_from("<II", data, off)
                print(f"{sym}: at {found[sym]:#010x}, stub words {w0:08X} {w1:08X}")
    print("DUPLICATE IMPORT LIBRARY: this EBOOT is likely not to load" if dup else "no duplicate import libraries")
    return 1 if dup else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2:]))
