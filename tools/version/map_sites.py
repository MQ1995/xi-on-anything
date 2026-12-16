"""Finds the sites host/mapbox.c needs for Map Window.

Records them for this build in recomp/meta/builds.json.

  python3 tools/version/map_sites.py [--dry-run]

Map Window puts the game's map in a box. host/mapbox.c works on the map's
own window (YkWndImage in the PS2 client's names), so it needs these from
generated/FFXiMain.unpacked.dll, each found by its shape:

  map_image       (wraps) the map's picture and markers draw
  map_limits      (wraps) the pan's and the cursor's limits (CalcLimit)
  map_close       (wraps) the map's close, which saves its zoom
  analog_key      (wraps) the keys' tilt read (GetAnalogKey)
  map_draw        (addresses) the zone map's draw, its vtable's slot 4
  map_zoom        (addresses) the map's zoom about its cursor
  map_glide       (addresses) the glide that brings a place under the cursor
  map_set_player  (addresses) your marker from where you are
  key_level       (addresses) the keys' level global that GetAnalogKey reads
  map_pan_key_x   (addresses) the return addresses of the map's two
  map_pan_key_y               scrolling key reads

VanaCore's src/core/mapwin.cpp (github.com/CatsAndBoats/VanaCore) found
these functions; the patterns are its. Each must be found exactly once, and
the map's draw must call the picture's draw. Anything else stops the run and
nothing is written.
"""
import argparse
import json
import os
import re
import struct
import sys

import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))  # tools/: buildinfo
import buildinfo  # noqa: E402  pylint: disable=wrong-import-position

IMAGE = os.path.join(buildinfo.ROOT, 'generated', 'FFXiMain.unpacked.dll')

PATTERNS = {
    'map_limits': '83 EC 08 53 8B 99 8C 00 00 00 85 DB 0F 84',
    'map_draw': '56 8B F1 E8 ? ? ? ? 8B CE E8 ? ? ? ? 8B CE 5E E9',
    'map_image': '51 A1 ? ? ? ? 56 57 6A 02 8B 40 0C 8B F1 6A',
    'map_zoom': '51 D9 44 24 08 56 8B F1 D8 46 58 8B 46 58 89 44 24 04 '
                'D9 56 58 D8 5E 60',
    'map_glide': '51 56 8B F1 0F BF 46 7C 0F BF 4E 7E 89 44 24 04 '
                 'DB 44 24 04',
    'map_close': '8A 44 24 04 56 84 C0 8B F1 74 ? 8B 46 08 66 C7 86 '
                 '04 01 00 00 08 00',
    'pan_keys': '6A 79 6A 26 E8 ? ? ? ? D9 5C 24 ? 6A 7A 6A 26 E8',
    'analog_key': '51 8B 44 24 0C 8B 15',
    'map_set_player': '51 53 8A 5C 24 0C 56 8B F1 84 DB C6 44 24 0B 01 '
                      '0F 84 ? ? ? ? B9 ? ? ? ? E8 ? ? ? ? 85 C0 66 C7 '
                      '86 74 06 00 00 9F 00',
}
WRAPS = ('map_image', 'map_limits', 'map_close', 'analog_key')


def pat(text):
    """A byte pattern from hex: ? any byte."""
    out = b''
    for tok in text.split():
        out += b'.' if tok == '?' else re.escape(bytes.fromhex(tok))
    return re.compile(out, re.S)


def die(msg):
    """Stops the run: nothing is written."""
    sys.exit('map_sites: ' + msg)


def find_sites(img, base, lo, hi):
    """Each pattern's one place in .text, as a virtual address."""
    found = {}
    for name, text in PATTERNS.items():
        hits = [m.start() for m in pat(text).finditer(img, lo, hi)]
        if len(hits) != 1:
            die(f'{name}: {len(hits)} matches, not 1')
        found[name] = base + hits[0]
    return found


def call_target(img, base, at):
    """Where the call (E8) at at goes."""
    return at + 5 + struct.unpack_from('<i', img, at - base + 1)[0]


def check(img, base, found):
    """The sites agree with each other, as one map's code."""
    if call_target(img, base, found['map_draw'] + 3) != found['map_image']:
        die('the map\'s draw does not call the picture\'s draw')
    for off in (4, 0x11):
        if call_target(img, base, found['pan_keys'] + off) != \
                found['analog_key']:
            die('the map\'s key reads do not call GetAnalogKey')


def main():
    """Finds the sites and records them, or prints them with --dry-run."""
    ap = argparse.ArgumentParser(description=__doc__.split('\n', maxsplit=1)[0])
    ap.add_argument('--dry-run', action='store_true',
                    help='print, do not write recomp/meta/builds.json')
    args = ap.parse_args()
    build = buildinfo.current()
    pe = pefile.PE(IMAGE, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    img = pe.get_memory_mapped_image()
    text = next(s for s in pe.sections if s.Name.rstrip(b'\0') == b'.text')
    lo = text.VirtualAddress
    hi = lo + text.Misc_VirtualSize
    found = find_sites(img, base, lo, hi)
    check(img, base, found)
    level = struct.unpack_from('<I', img, found['analog_key'] + 7 - base)[0]
    keys = found.pop('pan_keys')
    out = {
        'wraps': {k: f'0x{found[k]:08x}' for k in WRAPS},
        'addresses': {k: f'0x{v:08x}' for k, v in found.items()
                      if k not in WRAPS},
    }
    out['addresses']['key_level'] = f'0x{level:08x}'
    out['addresses']['map_pan_key_x'] = f'0x{keys + 9:08x}'
    out['addresses']['map_pan_key_y'] = f'0x{keys + 0x16:08x}'
    if args.dry_run:
        print(json.dumps(out, indent=2))
        return
    with open(buildinfo.BUILDS, encoding='utf-8') as f:
        meta = json.load(f)
    b = meta['builds'][build['build']]
    for section, values in out.items():
        b.setdefault(section, {}).update(values)
    with open(buildinfo.BUILDS, 'w', encoding='utf-8') as f:
        json.dump(meta, f, indent=2)
        f.write('\n')
    where = os.path.relpath(buildinfo.BUILDS, buildinfo.ROOT)
    print(f"map_sites: wrote build {build['build']} in {where}")


if __name__ == '__main__':
    main()
