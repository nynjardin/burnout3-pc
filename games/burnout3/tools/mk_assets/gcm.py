"""GameCube disc: list or extract files (the FST)."""
import struct, sys, os
def fst(f):
    f.seek(0x424); fst_off, fst_size = struct.unpack('>II', f.read(8))
    f.seek(fst_off); d = f.read(fst_size)
    n = struct.unpack_from('>I', d, 8)[0]; names = n * 12
    out = []; stack = [(n, '')]; path = ''
    dirs = {0: ''}
    ends = [(n, '')]
    i = 1
    cur = ''
    while i < n:
        while ends and i >= ends[-1][0]: ends.pop()
        cur = ends[-1][1] if ends else ''
        w, a, b = struct.unpack_from('>III', d, i * 12)
        no = w & 0xFFFFFF; name = d[names + no:d.index(b'\0', names + no)].decode('latin-1')
        if w >> 24:
            ends.append((b, cur + name + '/'))
        else:
            out.append((cur + name, a, b))
        i += 1
    return out
if __name__ == '__main__':
    iso = sys.argv[1]
    with open(iso, 'rb') as f:
        files = fst(f)
        if len(sys.argv) == 2:
            for name, off, size in files: print('%10d %s' % (size, name))
        else:
            want, dest = sys.argv[2], sys.argv[3]
            for name, off, size in files:
                if name == want:
                    f.seek(off); open(dest, 'wb').write(f.read(size)); print('wrote', dest, size)
