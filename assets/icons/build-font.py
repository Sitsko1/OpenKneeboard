"""Builds the app's icon font from the SVGs in this folder.

Usage: python -m pip install fonttools && python build-font.py

Each SVG is 20x20, with one filled path. The metrics are those of Segoe Fluent
Icons, as the glyphs are shown next to those. The code points are used in C++
and XAML: only add new ones.
"""

import pathlib
import re

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.svgLib.path import parse_path

HERE = pathlib.Path(__file__).parent
EM = 2048
SCALE = EM / 20

# After the last glyph of Segoe Fluent Icons
CODE_POINTS = {
    "kneeboard": 0xF8E0,
    "apps": 0xF8E1,
    "assign": 0xF8E2,
    "layout": 0xF8E3,
    "recenter": 0xF8E4,
    "next": 0xF8E5,
    "previous": 0xF8E6,
    "text": 0xF8E7,
    "pdf": 0xF8E8,
    "image": 0xF8E9,
    "html": 0xF8EA,
    "web": 0xF8EB,
    "folder": 0xF8EC,
    "notebook": 0xF8ED,
    "capture": 0xF8EE,
    "aircraft": 0xF8EF,
    "mission": 0xF8F0,
    "briefing": 0xF8F1,
    "theater": 0xF8F2,
    "radio": 0xF8F3,
}


def draw(name: str):
    svg = (HERE / f"{name}.svg").read_text()
    x, y = map(float, re.search(r"translate\((\S+) (\S+)\)", svg).groups())
    glyph = TTGlyphPen(None)
    pen = TransformPen(
        Cu2QuPen(glyph, max_err=1, reverse_direction=True),
        (SCALE, 0, 0, -SCALE, x * SCALE, EM - (y * SCALE)),
    )
    parse_path(re.search(r' d="([^"]+)"', svg).group(1), pen)
    return glyph.glyph()


font = FontBuilder(EM, isTTF=True)
glyphs = {".notdef": TTGlyphPen(None).glyph()}
glyphs |= {name: draw(name) for name in CODE_POINTS}
font.setupGlyphOrder(list(glyphs))
font.setupCharacterMap({code: name for name, code in CODE_POINTS.items()})
font.setupGlyf(glyphs)
font.setupHorizontalMetrics(
    {name: (EM, font.font["glyf"][name].xMin if name != ".notdef" else 0)
     for name in glyphs}
)
font.setupHorizontalHeader(ascent=EM, descent=0)
font.setupNameTable({"familyName": "OpenKneeboard Icons", "styleName": "Regular"})
font.setupOS2(
    sTypoAscender=EM, sTypoDescender=0, usWinAscent=EM, usWinDescent=0
)
font.setupPost()
# The same file from the same icons
font.font["head"].created = font.font["head"].modified = 0
font.font.recalcTimestamp = False
font.save(HERE / "OpenKneeboardIcons.ttf")
