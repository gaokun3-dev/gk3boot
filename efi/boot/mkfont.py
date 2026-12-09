#!/usr/bin/env python3
"""从 GNU Unifont 的 .hex 里挑出菜单要用的字形，生成 C 头文件（Makefile 调用）。

  mkfont.py <unifont.hex> <源文件…> > font_gen.h

要的字 = 可打印 ASCII + 源文件里双引号字符串中出现的所有非 ASCII 字符。菜单文字改了，重新 make 就跟着变，
不用另外维护字表。Unifont 每个字形 16 行，半角 8 点宽（每行 1 字节）、全角 16 点宽（每行 2 字节）。
"""
import re
import sys

hexfile, *srcs = sys.argv[1:]
want = {chr(c) for c in range(0x20, 0x7F)}
for p in srcs:
    for lit in re.findall(r'"((?:[^"\\\n]|\\.)*)"', open(p, encoding="utf-8").read()):
        want.update(ch for ch in lit if ord(ch) > 0x7E)

font = {}
for line in open(hexfile, encoding="ascii"):
    cp, bits = line.strip().split(":")
    if chr(int(cp, 16)) in want:
        font[int(cp, 16)] = bytes.fromhex(bits)

missing = sorted(want - {chr(c) for c in font})
if missing:
    sys.exit("mkfont.py: Unifont 里没有：" + "".join(missing))

print("/* 由 efi/boot/mkfont.py 生成，别手改 */")
print("static const gk3_glyph gk3_font[] = {")
for cp in sorted(font):
    b = font[cp]
    print("    {0x%04x, %d, {%s}}," % (cp, len(b) == 32, ",".join("0x%02x" % x for x in b)))
print("};")
