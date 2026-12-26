"""Synthetic ROM (no game data) that drives the frontend loop: NMI on, backdrop
colour changes every frame, silent audio. usage: make_probe_rom.py OUT"""
import sys
img=bytearray(0x400000)
img[0xFFC0:0xFFD5]=b'SDL3 E0 PROBE'.ljust(21)
def put(a,h): b=bytes.fromhex(h); img[a:a+len(b)]=b
put(0x8000,'78 18 FB 5C 00 81 C0')          # SEI CLC XCE JML C08100
put(0x8010,'5C 00 82 C0')                   # NMI: JML C08200
put(0x8014,'40')                            # IRQ: RTI
put(0x8100,'A9 0F 8D 00 21 A9 81 8D 00 42 80 FE')   # brightness 15, NMI on, BRA self
# PHA; LDA $4210; STZ $2121; INC $10; LDA $10; STA $2122; LDA #$3C; STA $2122; PLA; RTI
put(0x8200,'48 AD 10 42 9C 21 21 E6 10 A5 10 8D 22 21 A9 3C 8D 22 21 68 40')
img[0xFFFC:0xFFFE]=b'\x00\x80'; img[0xFFEA:0xFFEC]=b'\x10\x80'; img[0xFFEE:0xFFF0]=b'\x14\x80'
open(sys.argv[1],'wb').write(img)
