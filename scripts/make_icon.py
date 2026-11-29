"""Draws the FeliDesk mark (a screen shaped like a cat's head with a pointer) and writes
resources/felidesk.ico and resources/felidesk.png. Requires Pillow.

The geometry is the same as ui/icons.h (kLogo and kLogoCursor)."""
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
BLUE = (0x33, 0x79, 0xFF, 255)
WHITE = (255, 255, 255, 255)
SIZE = 1024


def bezier(p0, p1, p2, p3, steps=48):
    for i in range(1, steps + 1):
        t = i / steps
        u = 1 - t
        yield tuple(u ** 3 * p0[k] + 3 * u * u * t * p1[k] + 3 * u * t * t * p2[k] + t ** 3 * p3[k] for k in range(2))


def quad(p0, p1, p2):
    c1 = tuple(p0[k] + 2 / 3 * (p1[k] - p0[k]) for k in range(2))
    c2 = tuple(p2[k] + 2 / 3 * (p1[k] - p2[k]) for k in range(2))
    yield from bezier(p0, c1, c2, p2)


def head():
    pts = [(4.2, 3.2), (8.9, 6.4)]
    pts += quad((8.9, 6.4), (12, 5.5), (15.1, 6.4))
    pts.append((19.8, 3.2))
    pts += quad((19.8, 3.2), (20.9, 2.6), (21, 3.9))
    pts.append((21.4, 13.4))
    pts += bezier((21.4, 13.4), (21.4, 18.4), (17.2, 21.4), (12, 21.4))
    pts += bezier((12, 21.4), (6.8, 21.4), (2.6, 18.4), (2.6, 13.4))
    pts.append((3, 3.9))
    pts += quad((3, 3.9), (3.1, 2.6), (4.2, 3.2))
    return pts


CURSOR = [(9, 9.8), (16.8, 13.6), (13.3, 14.5), (12.1, 18)]


def render(size=SIZE):
    image = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    k = size / 24 * 1.08
    off = -size * 0.04

    def place(points):
        return [(x * k + off, y * k + off) for x, y in points]

    draw.polygon(place(head()), fill=BLUE)
    draw.polygon(place(CURSOR), fill=WHITE)
    return image


def main():
    master = render()
    out = ROOT / "resources"
    out.mkdir(exist_ok=True)
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    frames = [master.resize((s, s), Image.LANCZOS) for s in sizes]
    frames[-1].save(out / "felidesk.ico", format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])
    master.resize((512, 512), Image.LANCZOS).save(out / "felidesk.png")
    print("written", out / "felidesk.ico")


if __name__ == "__main__":
    main()
