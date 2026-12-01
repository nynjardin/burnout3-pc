"""RARC archive (and Yaz0): list or read files."""
import struct, sys
def yaz0(d):
    if d[:4] != b'Yaz0': return d
    size = struct.unpack_from('>I', d, 4)[0]; out = bytearray(); i = 16
    while len(out) < size:
        code = d[i]; i += 1
        for bit in range(8):
            if len(out) >= size: break
            if code & 0x80: out.append(d[i]); i += 1
            else:
                b1, b2 = d[i], d[i + 1]; i += 2
                dist = ((b1 & 0xF) << 8 | b2) + 1; n = b1 >> 4
                if n == 0: n = d[i] + 0x12; i += 1
                else: n += 2
                for _ in range(n): out.append(out[-dist])
            code <<= 1
    return bytes(out)
def files(d):
    d = yaz0(d); assert d[:4] == b'RARC', d[:4]
    hdr = 0x20
    data_off = struct.unpack_from('>I', d, 0x0C)[0] + 0x20
    nn, noff, ne, eoff, ssize, soff = struct.unpack_from('>6I', d, hdr)
    noff += hdr; eoff += hdr; soff += hdr
    def s(o): return d[soff + o:d.index(b'\0', soff + o)].decode('latin-1')
    out = {}
    def walk(node, path):
        typ, no, h, cnt, first = struct.unpack_from('>4sIHHI', d, noff + node * 16)
        for e in range(first, first + cnt):
            fid, h2, attr, o, size = struct.unpack_from('>HHIII', d, eoff + e * 20)
            name = s(attr & 0xFFFFFF)
            if (attr >> 24) & 2:
                if name not in ('.', '..'): walk(o, path + name + '/')
            else:
                out[path + name] = d[data_off + o:data_off + o + size]
    walk(0, '')
    return out
if __name__ == '__main__':
    fs = files(open(sys.argv[1], 'rb').read())
    for k, v in sorted(fs.items()): print('%8d %s' % (len(v), k))
