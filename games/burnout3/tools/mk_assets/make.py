"""MK ULTRA's optional models, made from the player's own disc image.

    python -I make.py <GameCube disc image> <mk_ultra_assets.bin> [atlas.png]

Reads the three shells, the item box and the banana from the disc's MRAM.arc and writes their
triangles (place, normal, texture coordinates) and their textures, put together in one
256 x 128 picture (the atlas). The output holds the disc's art: it stays on this PC,
beside the game's exe - never committed, never in a release. Without it the mod draws
its own plain balls and boxes.

File: 'MKU2', u32 atlas width, height, then its pixels (RGBA, rows top down; alpha 0
see-through, else solid); u32 models; each: char name[16], u32 parts; each part:
u32 mode (0 solid, cut out where the atlas is see-through; 1 see-through, blended;
2 added light), u32 flags (1 turned to face the camera; 2 its texture scrolls),
u16 region[4] (the part's rectangle of the atlas: min u, max u, min v, max v),
u8 rgba[4] (the part's colour, alpha its blend), u32 triangles; each triangle three
corners of 8 floats (x, y, z in metres, the normal, u, v in the atlas's pixels).
"""
import math, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gcm, rarc, bmd

ATLAS_W, ATLAS_H = 256, 128
SOLID, BLENDED, ADDED = 0, 1, 2
FACING, SCROLLS = 1, 2

def lerp(a, b, t):
    """A corner between two (place, normal, uv, colour)."""
    return tuple(tuple(p + (q - p) * t for p, q in zip(x, y)) for x, y in zip(a, b))

def cut(tri, axis, at):
    """A polygon's two sides of the line uv[axis] = at."""
    low, high = [], []
    for i in range(len(tri)):
        a, b = tri[i], tri[(i + 1) % len(tri)]
        da, db = a[2][axis] - at, b[2][axis] - at
        (low if da <= 0 else high).append(a)
        if (da < 0 < db) or (db < 0 < da):
            m = lerp(a, b, da / (da - db))
            low.append(m); high.append(m)
    return low, high

def cells(tri):
    """A triangle cut along the texture's whole lines: polygons, each inside one repeat of it."""
    out = [list(tri)]
    for axis in (0, 1):
        lo = math.floor(min(p[2][axis] for p in tri) + 1e-6); hi = math.ceil(max(p[2][axis] for p in tri) - 1e-6)
        for line in range(lo + 1, hi):
            cutted = []
            for poly in out:
                a, b = cut(poly, axis, float(line))
                cutted += [p for p in (a, b) if len(p) >= 3]
            out = cutted
    return out

def folded(poly, wrap):
    """The polygon's coordinates inside the texture itself (0-1), by its wrap: clamped, repeated, mirrored."""
    out = []
    for axis in (0, 1):
        mid = sum(p[2][axis] for p in poly) / len(poly); cell = math.floor(mid)
        vals = []
        for p in poly:
            x = p[2][axis]
            if wrap[axis] == 0: x = min(max(x, 0.0), 1.0)
            else:
                x -= cell
                if wrap[axis] == 2 and cell % 2: x = 1.0 - x
                x = min(max(x, 0.0), 1.0)
            vals.append(x)
        out.append(vals)
    return [(p[0], p[1], (out[0][i], out[1][i]), p[3]) for i, p in enumerate(poly)]

class Atlas:
    def __init__(self):
        self.px = [(0, 0, 0, 0)] * (ATLAS_W * ATLAS_H)
    def put(self, x0, y0, tex, pixel=lambda c: c):
        w, h, px = tex[0], tex[1], tex[2]
        for y in range(h):
            for x in range(w): self.px[(y0 + y) * ATLAS_W + x0 + x] = pixel(px[y * w + x])
        return (x0, x0 + w - 1, y0, y0 + h - 1)

def part(m, materials, region, tex, scale, lift, mode, flags=0, rgba=(255, 255, 255, 255), axes=(0, 1, 2)):
    """The triangles of the model's `materials`, their coordinates in the atlas's `region`
    (`axes`: which of the model's axes is the game's x, y - up - and z)."""
    wrap = (tex[3], tex[4]); w, h = tex[0], tex[1]; tris = []
    for mat, tri in m['tris']:
        if mat not in materials: continue
        for poly in cells(tri):
            poly = folded(poly, wrap)
            corners = []
            for p in poly:
                pos = tuple(p[0][a] * scale + (lift if k == 1 else 0.0) for k, a in enumerate(axes))
                nrm = tuple(p[1][a] for a in axes)
                l = math.sqrt(sum(x * x for x in nrm)) or 1.0
                # (a texel's middle: half a texel in from the region's edges)
                uv = (region[0] + 0.5 + p[2][0] * (w - 1), region[2] + 0.5 + p[2][1] * (h - 1))
                corners.append(pos + tuple(x / l for x in nrm) + uv)
            for i in range(1, len(corners) - 1): tris.append((corners[0], corners[i], corners[i + 1]))
    return (mode, flags, region, rgba, tris)

def main():
    iso, dest = sys.argv[1], sys.argv[2]
    with open(iso, 'rb') as f:
        entry = [e for e in gcm.fst(f) if e[0] == 'MRAM.arc'][0]
        f.seek(entry[1]); arc = rarc.files(f.read(entry[2]))
    green, red, blue, box = (bmd.load(arc['item/' + n + '.bmd']) for n in
                             ('item_koura_green', 'item_koura_red', 'item_koura_yellow', 'itembox_normal'))
    # (the banana's joints open its peel: without them it is a closed lump)
    banana = bmd.load(arc['item/item_banana.bmd'], posed=True)
    atlas = Atlas()
    solid = lambda c: (c[0], c[1], c[2], 255)
    shell = 0.022           # a 58 cm shell drawn 1.3 m across: seen from a car at speed
    cube = 0.0105
    models = []
    for i, (name, m, tex) in enumerate((('green', green, 0), ('red', red, 0), ('blue', blue, 1))):
        t = m['textures'][tex]
        region = atlas.put(64 * i, 0, t, solid)
        parts = [part(m, {0}, region, t, shell, 0.55, SOLID)]
        if name == 'blue':
            # its wings: grey feathers on white, cut out where the texture is white
            wing = m['textures'][0]
            region = atlas.put(192, 0, wing, lambda c: (0, 0, 0, 0) if c[0] >= 250 else
                               (150 + c[0] * 105 // 255,) * 3 + (255,))
            parts.append(part(m, {1}, region, wing, shell, 0.55, SOLID))
        models.append((name, parts))
    # The box: its mark (a picture turned to the camera), its see-through faces, the light on its glass.
    mark, glass, rainbow = box['textures'][3], box['textures'][0], box['textures'][2]
    r_mark = atlas.put(0, 64, mark, lambda c: (c[0], c[1], c[2], 255) if c[3] >= 128 else (0, 0, 0, 0))
    r_glass = atlas.put(64, 64, glass, lambda c: (c[0] * c[3] // 255,) * 3 + (255,))
    r_rainbow = atlas.put(128, 64, rainbow, solid)
    models.append(('box', [
        part(box, {2}, r_mark, mark, cube, 0.0, SOLID, FACING),
        part(box, {0}, r_rainbow, rainbow, cube, 0.0, BLENDED, SCROLLS, (203, 203, 203, 120)),
        part(box, {1}, r_glass, glass, cube, 0.0, ADDED),
    ]))
    # The banana: its skin, 64 x 128, every other row kept (the atlas's last 64 x 64); the model
    # as its joints pose it: the peel open on the ground, its stem up.
    skin = banana['textures'][0]
    half = (skin[0], skin[1] // 2, [skin[2][y * 2 * skin[0] + x] for y in range(skin[1] // 2) for x in range(skin[0])]) +         tuple(skin[3:])
    r_skin = atlas.put(192, 64, half, solid)
    models.append(('banana', [part(banana, {0}, r_skin, half, 0.019, 0.0, SOLID)]))
    with open(dest, 'wb') as out:
        out.write(b'MKU2' + struct.pack('<II', ATLAS_W, ATLAS_H))
        out.write(bytes(v for p in atlas.px for v in p))
        out.write(struct.pack('<I', len(models)))
        for name, parts in models:
            out.write(name.encode().ljust(16, b'\0') + struct.pack('<I', len(parts)))
            for mode, flags, region, rgba, tris in parts:
                out.write(struct.pack('<II4H4BI', mode, flags, *region, *rgba, len(tris)))
                for tri in tris:
                    for corner in tri: out.write(struct.pack('<8f', *corner))
            print(name, [len(p[4]) for p in parts], 'triangles')
    if len(sys.argv) > 3:
        from PIL import Image
        im = Image.new('RGBA', (ATLAS_W, ATLAS_H)); im.putdata(atlas.px); im.save(sys.argv[3])
    print('wrote', dest)

if __name__ == '__main__':
    main()
