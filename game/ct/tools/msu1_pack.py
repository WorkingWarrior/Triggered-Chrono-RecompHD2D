#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 jerbanpls
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make an audio pack of a folder of MSU-1 music (docs/ASSET-PACKS.md,
"From an MSU-1 set"): writes its pack.toml. The sound files stay as they are.

    msu1_pack.py FOLDER [--set NAME]

FOLDER holds files named NAME-N.pcm, N being the game's song id. With more
than one NAME in it, --set says which. A pack.toml that is already there is
never changed.

A pack of the game's music is for your personal use only. Never share it.
"""
import argparse
import os
import re
import struct
import sys

SONGS = range(1, 84)   # 84 is the MSU-1 patch's attract music, 100 and up films' sound
# The songs that play once, as in the MSU-1 patch's driver (TrackNeedLooping):
# https://github.com/qwertymodo/ChronoTrigger-MSU1 chrono_msu1_music.asm
ONCE = {15, 28, 36, 37, 43, 46, 48, 61, 63, 72}


def fault(path: str) -> str | None:
    """Why the engine can't play this file, or None."""
    with open(path, 'rb') as f:
        head = f.read(8)
        size = f.seek(0, 2)
    if head[:4] != b'MSU1' or len(head) < 8:
        return 'not MSU-1 audio'
    if size < 12:
        return 'no sound in it'
    if struct.unpack('<I', head[4:])[0] >= (size - 8) // 4:
        print(f'{os.path.basename(path)}: its loop point is past its end: '
              'it will loop from the start')
    return None


def find(folder: str) -> dict[str, dict[int, str]]:
    """{set name: {song: file name}}"""
    sets: dict[str, dict[int, str]] = {}
    for name in sorted(os.listdir(folder)):
        m = re.fullmatch(r'(.+)-([0-9]{1,5})\.pcm', name, re.I)
        if not m or not os.path.isfile(os.path.join(folder, name)):
            continue
        songs, song = sets.setdefault(m[1], {}), int(m[2])
        if song in songs:
            sys.exit(f'msu1_pack: {songs[song]} and {name} are both song {song}')
        songs[song] = name
    return sets


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('--set', metavar='NAME', help='the NAME of the files to use')
    a = ap.parse_args()
    if not os.path.isdir(a.folder):
        sys.exit(f'msu1_pack: {a.folder}: not a folder')
    out = os.path.join(a.folder, 'pack.toml')
    if os.path.lexists(out):
        sys.exit(f'msu1_pack: {out} is already there: left as it is')
    sets = find(a.folder)
    if a.set is None and len(sets) > 1:
        sys.exit('msu1_pack: more than one set here, choose with --set: ' + ', '.join(sets))
    name = a.set if a.set is not None else next(iter(sets), None)
    if name not in sets:
        sys.exit(f'msu1_pack: no {name or "NAME"}-N.pcm files in {a.folder}')
    if re.search(r'["\\:\x00-\x1f]', name):
        sys.exit(f'msu1_pack: {name!r}: rename the files: pack.toml cannot hold that name')

    text = f'[pack]\nversion = 1\nname = "{name}"\n'
    n = 0
    for song, file in sorted(sets[name].items()):
        why = fault(os.path.join(a.folder, file)) if song in SONGS else 'not a song of the game'
        if why:
            print(f'{file}: {why}: left out')
            continue
        text += f'\n[[music]]\nsong = {song}\nfile = "{file}"\n'
        text += 'loop = false\n' if song in ONCE else ''
        n += 1
    if not n:
        sys.exit('msu1_pack: no song to put in a pack')
    with open(out, 'x', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print(f'{out}: {n} songs')
    return 0


if __name__ == '__main__':
    sys.exit(main())
