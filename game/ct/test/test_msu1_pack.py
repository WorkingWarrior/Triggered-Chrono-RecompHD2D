#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 jerbanpls
# SPDX-License-Identifier: GPL-3.0-or-later
"""msu1_pack.py on made-up files (silence): which songs its pack.toml has.

usage: test_msu1_pack.py
"""
import os
import struct
import subprocess
import sys
import tempfile
import tomllib

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools', 'msu1_pack.py')


def run(*args: str) -> tuple[int, str]:
    r = subprocess.run([sys.executable, TOOL, *args], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def pcm(folder: str, name: str, loop: int = 0, frames: int = 4, magic: bytes = b'MSU1') -> None:
    with open(os.path.join(folder, name), 'wb') as f:
        f.write(magic + struct.pack('<I', loop) + bytes(4 * frames))


def main() -> int:
    with tempfile.TemporaryDirectory() as d:
        code, text = run(d)
        assert code and 'no NAME-N.pcm' in text, text
        pcm(d, 'my-set-24.pcm', loop=2)
        pcm(d, 'my-set-15.pcm')
        pcm(d, 'my-set-7.PCM', loop=9)       # loops from past its end
        pcm(d, 'my-set-84.pcm')              # the patch's own
        pcm(d, 'my-set-100.pcm')             # a film's
        pcm(d, 'my-set-8.pcm', magic=b'RIFF')
        pcm(d, 'my-set-9.pcm', frames=0)
        pcm(d, 'notes.pcm')
        code, text = run(d)
        assert code == 0 and '3 songs' in text and text.count('left out') == 4, text
        toml = os.path.join(d, 'pack.toml')
        with open(toml, 'rb') as f:
            pack = tomllib.load(f)
        assert pack['pack'] == {'version': 1, 'name': 'my-set'}, pack
        assert pack['music'] == [
            {'song': 7, 'file': 'my-set-7.PCM'},
            {'song': 15, 'file': 'my-set-15.pcm', 'loop': False},
            {'song': 24, 'file': 'my-set-24.pcm'}], pack
        with open(toml, 'w') as f:
            f.write('mine')
        code, text = run(d)
        with open(toml) as f:
            assert code and f.read() == 'mine', 'pack.toml was changed'
        os.remove(toml)
        pcm(d, 'other-1.pcm')
        code, text = run(d)
        assert code and '--set' in text and not os.path.exists(toml), text
        code, text = run(d, '--set', 'other')
        assert code == 0 and '1 songs' in text, text
        os.remove(toml)
        pcm(d, 'other-01.pcm')
        code, text = run(d, '--set', 'other')
        assert code and 'both song 1' in text and not os.path.exists(toml), text
    print('msu1_pack: ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
