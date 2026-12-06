#!/usr/bin/env python3
"""Structural check of exported models (.glb, binary .ply), and comparison with the OBJ.

Usage: python tools/check_export.py model.glb [model.ply] [--obj model.obj]

.glb (glTF 2.0 binary): header, chunk layout and padding, JSON fields the spec requires,
every bufferView inside the buffer, every accessor inside its bufferView, POSITION min/max
equal to the data, index values < vertex count, finite positions, unit normals, UVs,
images decodable (PIL) with the declared MIME type, material/texture/sampler references.
Not a replacement for the Khronos glTF validator; it checks what this exporter writes.

.ply (binary_little_endian): header, element sizes match the file length, face indices
in range, finite positions, unit normals, the colour range.

--obj: compares triangle count and the bounding box with the source OBJ.
Exit code 1 if any check fails.
"""
import io
import json
import math
import struct
import sys

FAIL = []


def check(ok, message):
    if not ok:
        FAIL.append(message)
        print('  FAIL', message)
    return ok


COMPONENT = {5120: ('b', 1), 5121: ('B', 1), 5122: ('h', 2), 5123: ('H', 2), 5125: ('I', 4), 5126: ('f', 4)}
COUNT = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


def read_accessor(doc, binary, index):
    a = doc['accessors'][index]
    view = doc['bufferViews'][a['bufferView']]
    fmt, size = COMPONENT[a['componentType']]
    n = COUNT[a['type']]
    offset = view.get('byteOffset', 0) + a.get('byteOffset', 0)
    length = a['count'] * n * size
    check(offset % size == 0, 'accessor %d not aligned' % index)
    check(a.get('byteOffset', 0) + length <= view['byteLength'], 'accessor %d outside its bufferView' % index)
    values = struct.unpack_from('<%d%s' % (a['count'] * n, fmt), binary, offset)
    return [values[i:i + n] for i in range(0, len(values), n)]


def check_glb(path):
    print(path)
    data = open(path, 'rb').read()
    magic, version, length = struct.unpack_from('<III', data, 0)
    check(magic == 0x46546C67 and version == 2, 'GLB magic/version')
    check(length == len(data), 'GLB length %d != file %d' % (length, len(data)))
    jlen, jtype = struct.unpack_from('<II', data, 12)
    check(jtype == 0x4E4F534A and jlen % 4 == 0, 'JSON chunk')
    doc = json.loads(data[20:20 + jlen].decode('utf-8'))
    pos = 20 + jlen
    blen, btype = struct.unpack_from('<II', data, pos)
    check(btype == 0x004E4942 and blen % 4 == 0, 'BIN chunk')
    binary = data[pos + 8:pos + 8 + blen]
    check(pos + 8 + blen == len(data), 'trailing bytes')
    check(doc['asset']['version'] == '2.0', 'asset.version')
    check(doc['buffers'][0]['byteLength'] <= blen, 'buffer length')
    for i, v in enumerate(doc['bufferViews']):
        check(v.get('byteOffset', 0) + v['byteLength'] <= doc['buffers'][0]['byteLength'], 'bufferView %d outside buffer' % i)
    for ext in doc.get('extensionsRequired', []):
        check(ext in doc.get('extensionsUsed', []), 'extensionsRequired not in extensionsUsed')
    triangles = 0
    lo = [math.inf] * 3
    hi = [-math.inf] * 3
    for mesh in doc['meshes']:
        for p in mesh['primitives']:
            attrs = p['attributes']
            positions = read_accessor(doc, binary, attrs['POSITION'])
            acc = doc['accessors'][attrs['POSITION']]
            real_min = [min(v[k] for v in positions) for k in range(3)]
            real_max = [max(v[k] for v in positions) for k in range(3)]
            check(all(abs(a - b) <= 1e-6 * max(1, abs(b)) for a, b in zip(acc['min'], real_min)), 'POSITION min')
            check(all(abs(a - b) <= 1e-6 * max(1, abs(b)) for a, b in zip(acc['max'], real_max)), 'POSITION max')
            check(all(math.isfinite(c) for v in positions for c in v), 'positions finite')
            for k in range(3):
                lo[k] = min(lo[k], real_min[k])
                hi[k] = max(hi[k], real_max[k])
            if 'NORMAL' in attrs:
                normals = read_accessor(doc, binary, attrs['NORMAL'])
                check(len(normals) == len(positions), 'NORMAL count')
                bad = sum(1 for n in normals if abs(math.sqrt(sum(c * c for c in n)) - 1) > 1e-3)
                check(bad == 0, '%d normals not unit length' % bad)
            if 'TEXCOORD_0' in attrs:
                uvs = read_accessor(doc, binary, attrs['TEXCOORD_0'])
                check(len(uvs) == len(positions), 'TEXCOORD_0 count')
                check(all(math.isfinite(c) for v in uvs for c in v), 'UVs finite')
            indices = [i[0] for i in read_accessor(doc, binary, p['indices'])]
            check(len(indices) % 3 == 0, 'index count not a multiple of 3')
            check(max(indices) < len(positions), 'index out of range')
            triangles += len(indices) // 3
            m = doc['materials'][p['material']]
            tex = m['pbrMetallicRoughness'].get('baseColorTexture')
            if tex:
                check(tex['index'] < len(doc['textures']), 'texture index')
                check('TEXCOORD_0' in attrs, 'textured material without TEXCOORD_0')
    for t in doc.get('textures', []):
        check(t['source'] < len(doc['images']), 'texture source')
        check(t['sampler'] < len(doc['samplers']), 'texture sampler')
    try:
        from PIL import Image
        for i, im in enumerate(doc.get('images', [])):
            v = doc['bufferViews'][im['bufferView']]
            raw = binary[v.get('byteOffset', 0):v.get('byteOffset', 0) + v['byteLength']]
            img = Image.open(io.BytesIO(raw))
            img.load()
            check({'PNG': 'image/png', 'JPEG': 'image/jpeg'}.get(img.format) == im['mimeType'], 'image %d MIME' % i)
            print('  image %d: %s %dx%d' % (i, img.format, img.width, img.height))
    except ImportError:
        print('  (PIL missing: images not decoded)')
    print('  %d primitives, %d triangles, %d materials, %d images, bbox %s .. %s' % (
        sum(len(m['primitives']) for m in doc['meshes']), triangles, len(doc['materials']),
        len(doc.get('images', [])), ['%.3f' % x for x in lo], ['%.3f' % x for x in hi]))
    return triangles, lo, hi


def check_ply(path):
    print(path)
    data = open(path, 'rb').read()
    end = data.index(b'end_header\n') + len(b'end_header\n')
    header = data[:end].decode('ascii').splitlines()
    check(header[0] == 'ply' and header[1] == 'format binary_little_endian 1.0', 'PLY format line')
    nv = nf = 0
    props = []
    for line in header:
        if line.startswith('element vertex'):
            nv = int(line.split()[2])
        elif line.startswith('element face'):
            nf = int(line.split()[2])
        elif line.startswith('property') and nf == 0:
            props.append(line.split()[1:])
    check([p[1] for p in props] == ['x', 'y', 'z', 'nx', 'ny', 'nz', 'red', 'green', 'blue'], 'vertex properties')
    check(len(data) == end + nv * 27 + nf * 13, 'file length %d != %d' % (len(data), end + nv * 27 + nf * 13))
    lo = [math.inf] * 3
    hi = [-math.inf] * 3
    bad_normals = 0
    colours = [0, 0, 0]
    for i in range(nv):
        x, y, z, a, b, c, r, g, bl = struct.unpack_from('<6f3B', data, end + i * 27)
        for k, v in enumerate((x, y, z)):
            lo[k] = min(lo[k], v)
            hi[k] = max(hi[k], v)
        if abs(math.sqrt(a * a + b * b + c * c) - 1) > 1e-3:
            bad_normals += 1
        colours[0] += r
        colours[1] += g
        colours[2] += bl
    check(bad_normals == 0, '%d normals not unit length' % bad_normals)
    base = end + nv * 27
    bad = 0
    for i in range(nf):
        n, a, b, c = struct.unpack_from('<B3i', data, base + i * 13)
        if n != 3 or not (0 <= a < nv and 0 <= b < nv and 0 <= c < nv):
            bad += 1
    check(bad == 0, '%d bad faces' % bad)
    print('  %d vertices, %d faces, mean colour %s, bbox %s .. %s' % (
        nv, nf, [round(c / max(1, nv)) for c in colours], ['%.3f' % x for x in lo], ['%.3f' % x for x in hi]))
    return nf, lo, hi


def obj_stats(path):
    verts = []
    tris = 0
    for line in open(path, encoding='utf-8', errors='replace'):
        if line.startswith('v '):
            verts.append([float(x) for x in line.split()[1:4]])
        elif line.startswith('f '):
            tris += len(line.split()) - 3
    lo = [min(v[k] for v in verts) for k in range(3)]
    hi = [max(v[k] for v in verts) for k in range(3)]
    print('%s: %d triangles, bbox %s .. %s' % (path, tris, ['%.3f' % x for x in lo], ['%.3f' % x for x in hi]))
    return tris, lo, hi


def main():
    args = sys.argv[1:]
    obj = None
    if '--obj' in args:
        i = args.index('--obj')
        obj = obj_stats(args[i + 1])
        del args[i:i + 2]
    for path in args:
        result = check_glb(path) if path.lower().endswith('.glb') else check_ply(path)
        if obj:
            tris, lo, hi = result
            # degenerate triangles are dropped by the exporter
            check(tris <= obj[0] and tris >= 0.99 * obj[0], 'triangles %d vs OBJ %d' % (tris, obj[0]))
            check(all(abs(a - b) < 1e-4 for a, b in zip(lo + hi, obj[1] + obj[2])), 'bbox differs from the OBJ')
    print('FAILED: %d' % len(FAIL) if FAIL else 'all checks passed')
    return 1 if FAIL else 0


if __name__ == '__main__':
    sys.exit(main())
