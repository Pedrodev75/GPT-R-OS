"""Bake the desktop illustration and two optical sizes of the system icons into ROM."""
from itertools import groupby
from math import sin
from pathlib import Path
from random import Random

from PIL import Image, ImageDraw

OUT = Path(__file__).resolve().parents[1] / "kernel/desktop"


def array(name, values, ctype):
    rows = [", ".join(map(str, values[i:i + 16])) for i in range(0, len(values), 16)]
    return "static const " + ctype + " " + name + "[] = {\n    " + ",\n    ".join(rows) + "\n};\n"


def landscape():
    # Indexed materials take their daylight / nocturnal gradients from the renderer.
    sky = Image.new("L", (1024, 716))
    d = ImageDraw.Draw(sky)
    d.ellipse((613, 135, 807, 329), fill=1)
    def ridge(points, material):
        d.polygon([*points, (1024, 716), (0, 716)], fill=material)
    ridge([(0,365),(87,327),(134,339),(253,280),(282,289),(315,274),(406,324),
           (487,303),(582,342),(666,289),(707,305),(817,255),(859,263),(945,213),(1024,235)], 2)
    ridge([(0,388),(99,373),(186,351),(265,362),(391,308),(417,315),(451,292),
           (575,358),(641,344),(803,365),(914,312),(1024,294)], 3)
    ridge([(0,366),(89,315),(143,332),(234,284),(252,285),(320,229),(346,239),
           (371,225),(430,265),(455,268),(583,373),(636,390),(734,412),(1024,391)], 4)
    d.polygon([(320,229),(292,277),(310,267),(286,325),(344,290),(330,322),
               (371,271),(382,289),(371,225),(346,239)], fill=5)
    ridge([(0,423),(105,394),(193,406),(280,367),(347,382),(406,359),(502,402),
           (643,416),(726,409),(848,357),(939,319),(980,322),(1024,299)], 6)
    d.rectangle((0,427,1023,715),fill=7)
    rng = Random(73)
    for i in range(75):
        y = 430 + i * 2
        x = int(704 + 22 * sin(i / 8) + rng.uniform(-55, 55))
        d.line((x, y, x + rng.randint(5, max(6,100-i)), y), fill=8)
    # Peninsulas taper into the lake and leave an open channel in the foreground.
    d.polygon([(0,438),(132,448),(244,455),(291,464),(237,467),(380,485),
               (300,490),(452,501),(574,524),(602,532),(393,538),(225,558),(0,584)],fill=9)
    d.polygon([(1024,371),(948,396),(899,409),(843,419),(795,433),(826,436),
               (758,444),(906,445),(994,457),(1024,457)], fill=10)
    ridge([(0,494),(130,515),(238,558),(325,572),(392,603),(488,629),(561,666),
           (692,701),(751,716),(1024,716)],10)
    ridge([(0,594),(144,613),(240,645),(335,659),(463,704),(552,716),
           (645,716),(740,685),(835,650),(891,610),(952,588),(1024,548)],11)
    def pine(x, y, h, material):
        d.line((x,y-h,x,y),fill=material,width=max(1,h//22))
        for n in range(3):
            top=y-h+h*n//5
            half=max(1,h*(n+2)//23)
            d.polygon([(x,top),(x-half,top+h//2),(x+half,top+h//2)],fill=material)
    for i in range(102):
        x=rng.randrange(770,1024)
        y=int(438-(x-770)*.21)
        pine(x,y,rng.randint(4,15),10)
    for i in range(49):
        x=rng.randrange(0,221)
        pine(x,int(499+x*.25),rng.randint(8,42),10)
    runs, offsets = [], [0]
    for y in range(sky.height):
        x=0
        for material, group in groupby(sky.crop((0,y,1024,y+1)).tobytes()):
            runs.append((material << 10) | x)
            x+=sum(1 for _ in group)
        offsets.append(len(runs))
    assert len(runs)<65536
    (OUT/"landscape.inc").write_text(array("horizon_rows",offsets,"unsigned short") +
                                     array("horizon_runs",runs,"unsigned short"))


def icons():
    # Each shape is a silhouette, a lit facet or an engraved white glyph.
    pixels = []
    # Order matches enum desktop_symbol in style.h.
    symbols = ("terminal", "editor", "folder", "tasks", "settings", "trash", "center",
               "document", "directory", "assembler", "executable", "text", "package")
    for size in (20, 42):
        for symbol in symbols:
            image = Image.new("RGBA", (96, 96))
            draw = ImageDraw.Draw(image)

            def polygon(points, color):
                draw.polygon([(4*x, 4*y) for x, y in points], fill=color)

            def box(rect, color, radius=0):
                draw.rounded_rectangle(tuple(4*x for x in rect), 4*radius, fill=color)

            def line(points, color, width=1.5):
                draw.line([(4*x, 4*y) for x, y in points], fill=color,
                          width=int(4*width), joint="curve")

            base = (0, 0, 0, 255)
            facet = (80, 80, 80, 255)
            ink = (255, 255, 255, 255)
            if symbol in ("folder", "directory"):
                box((1,4,12,15),base,2)
                box((1,7,22,20),base,2)
                box((4,8,20,15),ink,1)
                polygon([(1,11),(9,11),(11,9),(23,9),(21,20),(2,20)],facet)
            elif symbol in ("editor", "document", "assembler", "text"):
                polygon([(5,1),(14,1),(20,7),(20,22),(5,22)],base)
                polygon([(14,1),(20,7),(14,7)],facet)
                if symbol == "assembler":
                    line([(10,11),(8,14),(10,17)],ink)
                    line([(14,11),(16,14),(14,17)],ink)
                else:
                    for n, w in enumerate([8, 7, 5]):
                        line([(8,10+n*3),(8+w,10+n*3)],ink)
            elif symbol in ("center", "package"):
                polygon([(1,7),(12,1),(23,7),(23,18),(12,24),(1,18)],base)
                polygon([(1,7),(12,1),(23,7),(12,13)],facet)
                line([(6,4),(17,10),(17,15)],ink)
                line([(12,14),(12,21)],ink,1)
            elif symbol == "trash":
                polygon([(4,7),(20,7),(18,22),(6,22)],base)
                box((3,4,21,6),facet,1)
                box((9,1,15,3),base,1)
                line([(9,10),(10,18)],ink)
                line([(15,10),(14,18)],ink)
            else:
                box((1,3,23,21),base,3)
                if symbol in ("terminal", "executable"):
                    polygon([(1,6),(22,6),(22,8),(1,8)],facet)
                    line([(5,10),(9,13),(5,16)],ink)
                    line([(12,16),(17,16)],ink)
                elif symbol == "tasks":
                    line([(4,15),(8,15),(10,9),(13,17),(16,11),(20,11)],ink)
                else:
                    for n,x in enumerate([14,8,13]):
                        y=8+n*4
                        line([(5,y),(19,y)],facet)
                        box((x-1,y-1,x+2,y+1),ink,1)
            image = image.resize((size,size),Image.Resampling.LANCZOS)
            for r, a in zip(image.getchannel("R").tobytes(), image.getchannel("A").tobytes()):
                pixels.append(((a+8)//17<<4) | ((r+8)//17))
    (OUT/"icons.inc").write_text(array("icon_pixels",pixels,"unsigned char"))


if __name__ == "__main__":
    landscape()
    icons()
