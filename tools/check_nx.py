#!/usr/bin/env python3
"""Reads the built Switch files back and checks their structure."""
import struct, sys
d = open(sys.argv[1], "rb").read()
assert d[:4] == b"PFS0"
n, strs = struct.unpack_from("<II", d, 4)
base = 16 + 24 * n + strs
names = {}
for i in range(n):
    off, size, so = struct.unpack_from("<QQI", d, 16 + 24 * i)
    s = d[16 + 24 * n + so:]; names[s[:s.index(0)].decode()] = d[base + off:base + off + size]
print("exefs:", {k: len(v) for k, v in names.items()})
m = names["main.npdm"]; assert m[:4] == b"META"
acid_o, acid_s, aci_o, aci_s = struct.unpack_from("<IIII", m, 0x78), 0, 0, 0
aci = m.index(b"ACI0")
print("title id %016X" % struct.unpack_from("<Q", m, aci + 0x10)[0], "prio", m[0xE], "core", m[0xF], "stack 0x%x" % struct.unpack_from("<I", m, 0x1C)[0])
so, ss = struct.unpack_from("<II", m, aci + 0x28)
s = m[aci + so:aci + so + ss]; i = 0; out = []
while i < len(s):
    c = s[i]; l = (c & 7) + 1; out.append(("host " if c & 0x80 else "") + s[i + 1:i + 1 + l].decode()); i += 1 + l
print("services:", out)
x = names["main"]; assert x[:4] == b"NSO0"
t, r, w = (struct.unpack_from("<III", x, o) for o in (0x10, 0x20, 0x30)); bss = struct.unpack_from("<I", x, 0x3C)[0]
print("memory: text %d ro %d data %d bss %d total %.2f MB" % (t[2], r[2], w[2], bss, (w[1] + w[2] + bss) / 1048576))
for f in sys.argv[2:]:
    b = open(f, "rb").read(); assert b[0x10:0x14] == b"NRO0"; sz = struct.unpack_from("<I", b, 0x18)[0]
    a = b[sz:]; assert a[:4] == b"ASET"; no, ns = struct.unpack_from("<QQ", a, 0x18); nacp = a[no:no + ns]
    print(f.split("/")[-1], nacp[:0x200].split(b"\0")[0].decode(), nacp[0x200:0x300].split(b"\0")[0].decode(), nacp[0x3060:0x3070].split(b"\0")[0].decode(), "icon bytes", struct.unpack_from("<Q", a, 16)[0])
