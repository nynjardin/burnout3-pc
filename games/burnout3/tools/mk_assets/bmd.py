"""J3D BMD: triangles (position, normal, uv, colour, material) and textures (RGBA)."""
import struct
def u8(d,o): return d[o]
def u16(d,o): return struct.unpack_from('>H',d,o)[0]
def s16(d,o): return struct.unpack_from('>h',d,o)[0]
def u32(d,o): return struct.unpack_from('>I',d,o)[0]
def f32(d,o): return struct.unpack_from('>f',d,o)[0]

def sections(d):
    assert d[:8] in (b'J3D2bmd3', b'J3D2bdl4'), d[:8]
    out = {}; o = 0x20
    for _ in range(u32(d, 0x0C)):
        tag = d[o:o+4].decode(); size = u32(d, o+4); out[tag] = o; o += size
    return out

def rgb565(v): return ((v>>11)*255//31, ((v>>5)&63)*255//63, (v&31)*255//31, 255)
def rgb5a3(v):
    if v & 0x8000: return (((v>>10)&31)*255//31, ((v>>5)&31)*255//31, (v&31)*255//31, 255)
    return (((v>>8)&15)*17, ((v>>4)&15)*17, (v&15)*17, ((v>>12)&7)*255//7)

def decode_texture(d, h):
    fmt = d[h]; w = u16(d,h+2); ht = u16(d,h+4); pal_fmt = d[h+9]; pal_n = u16(d,h+0xA); pal_o = u32(d,h+0xC); data = h + u32(d,h+0x1C)
    px = [(255,0,255,255)] * (w*ht)
    pal = []
    for i in range(pal_n):
        v = u16(d, h+pal_o+2*i)
        pal.append(rgb565(v) if pal_fmt == 1 else rgb5a3(v) if pal_fmt == 2 else ((v&255,)*3 + (v>>8,)))
    bw, bh = {0:(8,8),1:(8,4),2:(8,4),3:(4,4),4:(4,4),5:(4,4),6:(4,4),8:(8,8),9:(8,4),10:(4,4),14:(8,8)}[fmt]
    o = data
    def put(x,y,c):
        if x < w and y < ht: px[y*w+x] = c
    for by in range(0, ht, bh):
        for bx in range(0, w, bw):
            if fmt == 0:
                for y in range(8):
                    for x in range(0,8,2):
                        b = d[o]; o += 1
                        for k,v in enumerate((b>>4, b&15)): put(bx+x+k, by+y, (v*17,)*3+(255,))
            elif fmt == 1:
                for y in range(4):
                    for x in range(8): v = d[o]; o += 1; put(bx+x,by+y,(v,v,v,255))
            elif fmt == 2:
                for y in range(4):
                    for x in range(8): v = d[o]; o += 1; put(bx+x,by+y,((v&15)*17,)*3+((v>>4)*17,))
            elif fmt == 3:
                for y in range(4):
                    for x in range(4): a = d[o]; i = d[o+1]; o += 2; put(bx+x,by+y,(i,i,i,a))
            elif fmt in (4,5):
                for y in range(4):
                    for x in range(4): v = u16(d,o); o += 2; put(bx+x,by+y, rgb565(v) if fmt == 4 else rgb5a3(v))
            elif fmt == 6:
                ar = d[o:o+32]; gb = d[o+32:o+64]; o += 64
                for y in range(4):
                    for x in range(4): i = (y*4+x)*2; put(bx+x,by+y,(ar[i+1],gb[i],gb[i+1],ar[i]))
            elif fmt == 8:
                for y in range(8):
                    for x in range(0,8,2):
                        b = d[o]; o += 1
                        for k,v in enumerate((b>>4, b&15)): put(bx+x+k, by+y, pal[v] if v < len(pal) else (0,0,0,255))
            elif fmt == 9:
                for y in range(4):
                    for x in range(8): v = d[o]; o += 1; put(bx+x,by+y, pal[v] if v < len(pal) else (0,0,0,255))
            elif fmt == 10:
                for y in range(4):
                    for x in range(4): v = u16(d,o) & 0x3FFF; o += 2; put(bx+x,by+y, pal[v] if v < len(pal) else (0,0,0,255))
            elif fmt == 14:
                for sy in (0,4):
                    for sx in (0,4):
                        c0 = u16(d,o); c1 = u16(d,o+2); bits = u32(d,o+4); o += 8
                        p0 = rgb565(c0); p1 = rgb565(c1)
                        if c0 > c1:
                            p2 = tuple((2*a+b)//3 for a,b in zip(p0,p1)); p3 = tuple((a+2*b)//3 for a,b in zip(p0,p1))
                        else:
                            p2 = tuple((a+b)//2 for a,b in zip(p0,p1)); p3 = (p2[0],p2[1],p2[2],0)
                        cs = (p0,p1,p2,p3)
                        for y in range(4):
                            for x in range(4):
                                put(bx+sx+x, by+sy+y, cs[(bits >> (30 - 2*(y*4+x))) & 3])
    return w, ht, px

def joints(d, S):
    """Each joint's place in the model, as the model's file poses it (3 x 4, rows), and the
    joint (or None: several, weighted - left where they are) of each of DRW1's entries."""
    import math
    inf = S['INF1']; e = inf + u32(d, inf+0x14); parent = {}; stack = []; last = None
    while True:
        t, i = u16(d,e), u16(d,e+2); e += 4
        if t == 0: break
        if t == 0x10: parent[i] = stack[-1] if stack else None; last = i
        elif t == 0x01: stack.append(last)
        elif t == 0x02: last = stack.pop()
    j = S['JNT1']; n = u16(d, j+8); data = j + u32(d, j+0xC)
    def mul(a, b):
        return [[sum(a[r][k]*b[k][c] for k in range(3)) + (a[r][3] if c == 3 else 0.0) for c in range(4)] for r in range(3)]
    local = []
    for i in range(n):
        o = data + 0x40*i
        sx, sy, sz = (f32(d, o+4+4*k) for k in range(3))
        rx, ry, rz = (s16(d, o+0x10+2*k) * math.pi / 32768.0 for k in range(3))
        tx, ty, tz = (f32(d, o+0x18+4*k) for k in range(3))
        cx, sxn, cy, syn, cz, szn = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
        # Rz Ry Rx, scaled, then moved
        r = [[cy*cz, sxn*syn*cz - cx*szn, cx*syn*cz + sxn*szn],
             [cy*szn, sxn*syn*szn + cx*cz, cx*syn*szn - sxn*cz],
             [-syn, sxn*cy, cx*cy]]
        local.append([[r[0][0]*sx, r[0][1]*sy, r[0][2]*sz, tx], [r[1][0]*sx, r[1][1]*sy, r[1][2]*sz, ty],
                      [r[2][0]*sx, r[2][1]*sy, r[2][2]*sz, tz]])
    world = {}
    def place(i):
        if i not in world:
            world[i] = local[i] if parent.get(i) is None else mul(place(parent[i]), local[i])
        return world[i]
    w = S['DRW1']; cnt = u16(d, w+8); weighted = w + u32(d, w+0xC); index = w + u32(d, w+0x10)
    draw = [None if d[weighted+i] else place(u16(d, index+2*i)) for i in range(cnt)]
    return draw

def load(d, posed=False):
    S = sections(d)
    draw = joints(d, S) if posed else None
    # VTX1
    v = S['VTX1']; fo = v + u32(d, v+8); fmts = {}
    while True:
        a = u32(d, fo)
        if a == 0xFF: break
        fmts[a] = (u32(d,fo+4), u32(d,fo+8), d[fo+12]); fo += 16
    offs = [u32(d, v+0xC+4*i) for i in range(13)]
    slot = {9:0, 10:1, 11:3, 12:4}; slot.update({13+i:5+i for i in range(8)})
    def reader(attr):
        if attr not in fmts or not offs[slot[attr]]: return None
        base = v + offs[slot[attr]]; cnt, typ, frac = fmts[attr]
        if attr in (11,12):
            def col(i):
                if typ == 0: return rgb565(u16(d,base+2*i))
                if typ == 1: return tuple(d[base+3*i:base+3*i+3]) + (255,)
                if typ == 2: return tuple(d[base+4*i:base+4*i+3]) + (255,)
                if typ == 3: x = u16(d,base+2*i); return ((x>>12)*17,((x>>8)&15)*17,((x>>4)&15)*17,(x&15)*17)
                if typ == 5: return tuple(d[base+4*i:base+4*i+4])
                return (255,255,255,255)
            return col
        n = 3 if attr in (9,10) else (2 if cnt == 1 else 1)
        if attr == 9 and cnt == 0: n = 2
        def val(i):
            if typ == 4: return tuple(f32(d, base+4*(i*n+k)) for k in range(n))
            if typ == 3: return tuple(s16(d, base+2*(i*n+k)) / (1<<frac) for k in range(n))
            if typ == 2: return tuple(u16(d, base+2*(i*n+k)) / (1<<frac) for k in range(n))
            if typ == 1: return tuple(struct.unpack_from('>b',d,base+i*n+k)[0] / (1<<frac) for k in range(n))
            return tuple(d[base+i*n+k] / (1<<frac) for k in range(n))
        return val
    pos, nrm, col, tex = reader(9), reader(10), reader(11), reader(13)
    # INF1: the material of each shape
    inf = S['INF1']; e = inf + u32(d, inf+0x14); mat_of = {}; mat = 0
    while True:
        t, i = u16(d,e), u16(d,e+2); e += 4
        if t == 0: break
        if t == 0x11: mat = i
        if t == 0x12: mat_of[i] = mat
    # MAT3: each material's first texture and colour
    m = S['MAT3']; mo = [u32(d, m+0xC+4*i) for i in range(30)]
    nmat = u16(d, m+8)
    mats = []
    for i in range(nmat):
        init = m + mo[0] + 0x14C * u16(d, m+mo[1]+2*i)
        ti = u16(d, init+0x84)
        texno = u16(d, m+mo[15]+2*ti) if ti != 0xFFFF else -1
        ci = u16(d, init+0x08)
        colour = tuple(d[m+mo[5]+4*ci:m+mo[5]+4*ci+4]) if ci != 0xFFFF else (255,255,255,255)
        mats.append({'texture': texno, 'colour': colour})
    # TEX1
    textures = []
    if 'TEX1' in S:
        t = S['TEX1']
        for i in range(u16(d, t+8)):
            h = t + u32(d, t+0xC) + 0x20*i
            textures.append(decode_texture(d, h) + (d[h+6], d[h+7], d[h]))
    # SHP1
    s = S['SHP1']; nshape = u16(d, s+8)
    shape_o = s + u32(d, s+0xC); attr_o = s + u32(d, s+0x18); prim_o = s + u32(d, s+0x20); pkt_o = s + u32(d, s+0x28)
    mtab_o = s + u32(d, s+0x1C); mdat_o = s + u32(d, s+0x24); table = []
    tris = []
    for si in range(nshape):
        sh = shape_o + 0x28*si
        npk = u16(d, sh+2); ao = attr_o + u16(d, sh+4); first = u16(d, sh+8); first_m = u16(d, sh+6)
        attrs = []
        while u32(d, ao) != 0xFF: attrs.append((u32(d,ao), u32(d,ao+4))); ao += 8
        for p in range(first, first+npk):
            size, off = u32(d, pkt_o+8*p), u32(d, pkt_o+8*p+4)
            o = prim_o + off; end = o + size
            # the packet's matrices (DRW1's entries; 0xFFFF: the packet before's)
            md = mdat_o + 8 * (first_m + p - first); mc, mf = u16(d, md+2), u32(d, md+4)
            new = [u16(d, mtab_o + 2*(mf+k)) for k in range(mc)]
            table = [x if x != 0xFFFF else (table[k] if k < len(table) else 0) for k, x in enumerate(new)]
            while o < end:
                pt = d[o]
                if pt == 0: break
                n = u16(d, o+1); o += 3; verts = []
                for _ in range(n):
                    idx = {}
                    for a, typ in attrs:
                        if typ == 3: idx[a] = u16(d,o); o += 2
                        else: idx[a] = d[o]; o += 1
                    vp, vn = pos(idx[9]), nrm(idx[10]) if nrm and 10 in idx else (0,1,0)
                    if draw and table:
                        m = draw[table[idx[0] // 3 if 0 in idx else 0]]
                        if m:
                            vp = tuple(m[r][0]*vp[0] + m[r][1]*vp[1] + m[r][2]*vp[2] + m[r][3] for r in range(3))
                            vn = tuple(m[r][0]*vn[0] + m[r][1]*vn[1] + m[r][2]*vn[2] for r in range(3))
                    verts.append((vp, vn,
                                  tex(idx[13]) if tex and 13 in idx else (0,0), col(idx[11]) if col and 11 in idx else (255,255,255,255)))
                if pt == 0x90: t3 = [verts[i:i+3] for i in range(0, n-2, 3)]
                elif pt == 0x98: t3 = [[verts[i], verts[i+1], verts[i+2]] if i % 2 == 0 else [verts[i+1], verts[i], verts[i+2]] for i in range(n-2)]
                elif pt == 0xA0: t3 = [[verts[0], verts[i], verts[i+1]] for i in range(1, n-1)]
                else: t3 = []
                for t in t3: tris.append((mat_of.get(si, 0), t))
    return {'tris': tris, 'materials': mats, 'textures': textures}
