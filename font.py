#!/usr/bin/env python3
"""Build the pixel font. Run by hand after a glyph change."""
import os
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

# Own drawings, seven rows per glyph.
GLYPHS = """
A #####|#...#|#...#|#####|#...#|#...#|#...#
B ####.|#...#|#...#|####.|#...#|#...#|####.
C #####|#....|#....|#....|#....|#....|#####
D ####.|#...#|#...#|#...#|#...#|#...#|####.
E ####|#...|#...|###.|#...|#...|####
F ####|#...|#...|###.|#...|#...|#...
G #####|#....|#....|#.###|#...#|#...#|#####
H #...#|#...#|#...#|#####|#...#|#...#|#...#
I ###|.#.|.#.|.#.|.#.|.#.|###
J ...#|...#|...#|...#|...#|#..#|####
K #...#|#..#.|#.#..|##...|#.#..|#..#.|#...#
L #...|#...|#...|#...|#...|#...|####
M #...#|##.##|#.#.#|#.#.#|#...#|#...#|#...#
N #...#|##..#|#.#.#|#..##|#...#|#...#|#...#
O #####|#...#|#...#|#...#|#...#|#...#|#####
P #####|#...#|#...#|#####|#....|#....|#....
Q #####|#...#|#...#|#...#|#.#.#|#..##|#####
R #####|#...#|#...#|####.|#.#..|#..#.|#...#
S #####|#....|#....|#####|....#|....#|#####
T #####|..#..|..#..|..#..|..#..|..#..|..#..
U #...#|#...#|#...#|#...#|#...#|#...#|#####
V #...#|#...#|#...#|#...#|#...#|.#.#.|..#..
W #...#|#...#|#...#|#.#.#|#.#.#|##.##|#...#
X #...#|#...#|.#.#.|..#..|.#.#.|#...#|#...#
Y #...#|#...#|.#.#.|..#..|..#..|..#..|..#..
Z #####|....#|...#.|..#..|.#...|#....|#####
0 .###.|#...#|#..##|#.#.#|##..#|#...#|.###.
1 ..#..|.##..|..#..|..#..|..#..|..#..|.###.
2 ####.|....#|....#|.###.|#....|#....|#####
3 ####.|....#|....#|.###.|....#|....#|####.
4 #..#.|#..#.|#..#.|#####|...#.|...#.|...#.
5 #####|#....|####.|....#|....#|....#|####.
6 .###.|#....|#....|####.|#...#|#...#|.###.
7 #####|....#|...#.|...#.|..#..|..#..|..#..
8 .###.|#...#|#...#|.###.|#...#|#...#|.###.
9 .###.|#...#|#...#|.####|....#|....#|.###.
. .|.|.|.|.|.|#
, ..|..|..|..|..|.#|#.
: .|.|#|.|.|#|.
/ ....#|....#|...#.|..#..|.#...|#....|#....
- ....|....|....|####|....|....|....
+ .....|..#..|..#..|#####|..#..|..#..|.....
% ##..#|##..#|...#.|..#..|.#...|#..##|#..##
! #|#|#|#|#|.|#
? ####.|....#|....#|..##.|..#..|.....|..#..
( .#|#.|#.|#.|#.|#.|.#
) #.|.#|.#|.#|.#|.#|#.
' #|#|.|.|.|.|.
& .##..|#..#.|#..#.|.##..|#..##|#..#.|.##.#
"""
UNIT = 100


def draw(rows):
    """Trace runs both ways to avoid seams."""
    pen, width = TTGlyphPen(None), len(rows[0])

    def box(x, y, w, h):
        left, top = x * UNIT, (7 - y) * UNIT
        pen.moveTo((left, top))
        pen.lineTo((left + w * UNIT, top))
        pen.lineTo((left + w * UNIT, top - h * UNIT))
        pen.lineTo((left, top - h * UNIT))
        pen.closePath()

    for y in range(7):
        for x in range(width):
            if rows[y][x] != "#":
                continue
            if x == 0 or rows[y][x - 1] != "#":
                box(x, y, len(rows[y][x:]) - len(rows[y][x:].lstrip("#")), 1)
            if y == 0 or rows[y - 1][x] != "#":
                column = "".join(row[x] for row in rows)[y:]
                box(x, y, 1, len(column) - len(column.lstrip("#")))
    return pen.glyph(), (width + 1) * UNIT


def main():
    glyphs, metrics, codes = {}, {}, {}
    empty = TTGlyphPen(None).glyph()
    glyphs[".notdef"], metrics[".notdef"] = empty, (4 * UNIT, 0)
    glyphs["space"], metrics["space"] = empty, (4 * UNIT, 0)
    codes[32] = codes[0xA0] = "space"
    for line in GLYPHS.strip().splitlines():
        char, rows = line[0], line[2:].split("|")
        if len(rows) != 7 or len({len(row) for row in rows}) != 1:
            sys.exit(f"Glyph {char} has a bad shape.")
        name = f"u{ord(char):04X}"
        glyphs[name], advance = draw(rows)
        metrics[name] = (advance, 0)
        codes[ord(char)] = codes[ord(char.lower())] = name
    font = FontBuilder(8 * UNIT, isTTF=True)
    font.setupGlyphOrder(list(glyphs))
    font.setupCharacterMap(codes)
    font.setupGlyf(glyphs)
    font.setupHorizontalMetrics(metrics)
    font.setupHorizontalHeader(ascent=8 * UNIT, descent=-UNIT)
    font.setupNameTable({"familyName": "Command Pixel", "styleName": "Regular"})
    font.setupOS2(sTypoAscender=8 * UNIT, sTypoDescender=-UNIT, usWinAscent=8 * UNIT, usWinDescent=UNIT)
    font.setupPost()
    font.font.flavor = "woff"
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "src", "pixel.woff")
    font.font.save(path)
    print(path, os.path.getsize(path), "bytes")


if __name__ == "__main__":
    main()
