"""Builds every FeliDesk icon from the two SVG drawings in resources/logo.

    python scripts/make_icon.py            writes the PNG set, the .ico and the C++ paths
    python scripts/make_icon.py --check    verifies that the files on disk are current and crisp

Each size is rasterised directly from the vector paths (never by resizing a bitmap):
  * the outline is fitted to the pixel grid, so the straight sides have hard edges;
  * anti-aliasing is exact area coverage (no resampling filter, hence no halos);
  * 16-30 px use the optical variant with a larger pointer.

Requires Pillow."""
import io
import math
import re
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
LOGO = ROOT / "resources" / "logo"
SMALL_UP_TO = 30
# Windows asks for these at 100-300 % scaling (title bar, tray, taskbar, shell, toasts).
ICO_SIZES = [16, 20, 24, 28, 30, 32, 36, 40, 48, 56, 60, 64, 72, 80, 96, 128, 256]
PNG_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512, 1024]
SUBSAMPLES = 32  # scan lines per pixel row


def parse_path(data):
    """SVG path (absolute M L V C Q Z) -> polygon."""
    tokens = re.findall(r"[A-Za-z]|-?\d*\.?\d+", data)
    points, i, command = [], 0, None
    x = y = 0.0

    def number():
        nonlocal i
        value = float(tokens[i])
        i += 1
        return value

    while i < len(tokens):
        if tokens[i].isalpha():
            command = tokens[i]
            i += 1
            if command == "Z":
                continue
        if command in ("M", "L"):
            x, y = number(), number()
            points.append((x, y))
        elif command == "V":
            y = number()
            points.append((x, y))
        elif command in ("C", "Q"):
            p0 = (x, y)
            controls = [(number(), number()) for _ in range(3 if command == "C" else 2)]
            if command == "Q":
                q, end = controls
                controls = [
                    tuple(p0[k] + 2 / 3 * (q[k] - p0[k]) for k in range(2)),
                    tuple(end[k] + 2 / 3 * (q[k] - end[k]) for k in range(2)),
                    end,
                ]
            c1, c2, end = controls
            for step in range(1, 97):
                t = step / 96
                u = 1 - t
                points.append(tuple(
                    u ** 3 * p0[k] + 3 * u * u * t * c1[k] + 3 * u * t * t * c2[k] + t ** 3 * end[k]
                    for k in range(2)))
            x, y = end
        else:
            raise ValueError(f"unsupported path command {command!r}")
    return points


def load(name):
    tree = ET.parse(LOGO / name)
    shapes = {}
    for element in tree.getroot():
        if element.tag.endswith("path"):
            colour = element.attrib["fill"].lstrip("#")
            shapes[element.attrib["id"]] = {
                "d": element.attrib["d"],
                "points": parse_path(element.attrib["d"]),
                "rgb": tuple(int(colour[i:i + 2], 16) for i in (0, 2, 4)),
            }
    return shapes


def fit(shapes, size):
    """Maps the 24-unit drawing to `size` pixels with the outline on whole pixels."""
    xs = [p[0] for p in shapes["head"]["points"]]
    ys = [p[1] for p in shapes["head"]["points"]]
    scale = size / 24
    left = max(0, math.floor(min(xs) * scale + 0.5))
    right = size - left  # keeps the head exactly symmetrical
    top = max(0, math.floor(min(ys) * scale + 0.5))
    bottom = min(size, math.floor(max(ys) * scale + 0.5))
    kx = (right - left) / (max(xs) - min(xs))
    ky = (bottom - top) / (max(ys) - min(ys))

    def place(points):
        return [(left + (x - min(xs)) * kx, top + (y - min(ys)) * ky) for x, y in points]

    placed = {name: place(shape["points"]) for name, shape in shapes.items()}
    if size <= SMALL_UP_TO:
        # put the tip of the pointer on a pixel corner, where it stays sharp
        tip_x, tip_y = placed["cursor"][0]
        dx, dy = math.floor(tip_x + 0.5) - tip_x, math.floor(tip_y + 0.5) - tip_y
        placed["cursor"] = [(x + dx, y + dy) for x, y in placed["cursor"]]
    return placed, (left, top, right, bottom)


def coverage(polygon, size):
    """Fraction of every pixel covered by the polygon (even-odd rule)."""
    edges = []
    for i, (x0, y0) in enumerate(polygon):
        x1, y1 = polygon[(i + 1) % len(polygon)]
        if y0 != y1:
            edges.append((x0, y0, x1, y1) if y0 < y1 else (x1, y1, x0, y0))
    result = []
    weight = 1 / SUBSAMPLES
    for row in range(size):
        full = [0.0] * (size + 1)  # difference array of completely covered pixels
        part = [0.0] * size
        near = [e for e in edges if e[3] > row and e[1] < row + 1]
        for sub in range(SUBSAMPLES):
            y = row + (sub + 0.5) * weight
            crossings = sorted(x0 + (y - y0) * (x1 - x0) / (y1 - y0)
                               for x0, y0, x1, y1 in near if y0 <= y < y1)
            for a, b in zip(crossings[::2], crossings[1::2]):
                a, b = max(0.0, a), min(float(size), b)
                if b - a <= 1e-9:
                    continue
                ia, ib = int(a), int(b)
                if ia == ib:
                    part[ia] += (b - a) * weight
                    continue
                part[ia] += (ia + 1 - a) * weight
                if ib < size:
                    part[ib] += (b - ib) * weight
                full[ia + 1] += weight
                full[ib] -= weight
        running, line = 0.0, []
        for x in range(size):
            running += full[x]
            line.append(min(1.0, max(0.0, running + part[x])))
        result.append(line)
    return result


def render(size):
    shapes = load("felidesk-small.svg" if size <= SMALL_UP_TO else "felidesk.svg")
    placed, bounds = fit(shapes, size)
    head = coverage(placed["head"], size)
    cursor = coverage(placed["cursor"], size)
    blue, white = shapes["head"]["rgb"], shapes["cursor"]["rgb"]
    pixels = bytearray()
    for y in range(size):
        for x in range(size):
            alpha = head[y][x]
            mix = min(1.0, cursor[y][x] / alpha) if alpha > 0 else 0.0
            # fully transparent pixels keep the brand colour: resamplers then add no dark fringe
            pixels.extend(round(blue[c] + (white[c] - blue[c]) * mix) for c in range(3))
            pixels.append(round(alpha * 255))
    return Image.frombytes("RGBA", (size, size), bytes(pixels)), bounds


def ico_bitmap(image):
    """32-bit DIB with AND mask, the format every Windows icon API reads."""
    w, h = image.size
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    rows = [image.crop((0, y, w, y + 1)).tobytes("raw", "BGRA") for y in range(h)]
    colour = b"".join(reversed(rows))
    stride = ((w + 31) // 32) * 4
    mask = bytearray()
    alpha = image.getchannel("A").load()
    for y in reversed(range(h)):
        line = bytearray(stride)
        for x in range(w):
            if alpha[x, y] == 0:
                line[x // 8] |= 0x80 >> (x % 8)
        mask += line
    return header + colour + bytes(mask)


def build_ico(images):
    blobs = []
    for size in ICO_SIZES:
        if size >= 256:
            buffer = io.BytesIO()
            images[size].save(buffer, "PNG", optimize=True)
            blobs.append(buffer.getvalue())
        else:
            blobs.append(ico_bitmap(images[size]))
    offset = 6 + 16 * len(blobs)
    directory = struct.pack("<HHH", 0, 1, len(blobs))
    for size, blob in zip(ICO_SIZES, blobs):
        directory += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    return directory + b"".join(blobs)


def cpp_header():
    shapes = load("felidesk.svg")
    return (
        "// Generated by scripts/make_icon.py from resources/logo/felidesk.svg. Do not edit.\n"
        "#pragma once\n\n"
        "namespace fd::ui::icon {\n\n"
        "// FeliDesk mark on a 24 x 24 grid: draw the head in blue, then the pointer in white.\n"
        f'inline constexpr const char* kLogo =\n    "{shapes["head"]["d"]}";\n'
        f'inline constexpr const char* kLogoCursor =\n    "{shapes["cursor"]["d"]}";\n\n'
        "}  // namespace fd::ui::icon\n")


def verify_crisp(images):
    """The straight sides must be hard edges and the outline symmetrical at every size."""
    problems = []
    for size in sorted(images):
        image = images[size]
        _, (left, top, right, bottom) = render_cache[size]
        a = image.getchannel("A").load()
        y = (top + bottom) // 2
        if a[left, y] != 255 or a[right - 1, y] != 255:
            problems.append(f"{size}px: side pixels are not opaque")
        if (left > 0 and a[left - 1, y] != 0) or (right < size and a[right, y] != 0):
            problems.append(f"{size}px: side edges bleed outside the pixel grid")
        worst = max(abs(a[x, row] - a[size - 1 - x, row]) for row in range(size) for x in range(size // 2))
        if worst > 2:
            problems.append(f"{size}px: outline asymmetry {worst}")
    return problems


render_cache = {}


def main():
    check = "--check" in sys.argv[1:]
    sizes = sorted(set(ICO_SIZES) | set(PNG_SIZES))
    for size in sizes:
        render_cache[size] = render(size)
    images = {size: render_cache[size][0] for size in sizes}
    problems = verify_crisp(images)

    outputs = {ROOT / "resources" / "felidesk.ico": build_ico(images),
               ROOT / "src" / "ui" / "logo_paths.h": cpp_header().encode()}
    for size in PNG_SIZES:
        buffer = io.BytesIO()
        images[size].save(buffer, "PNG", optimize=True)
        outputs[LOGO / "png" / f"felidesk-{size}.png"] = buffer.getvalue()

    for path, data in outputs.items():
        if check:
            current = path.read_bytes().replace(b"\r\n", b"\n") if path.suffix == ".h" else (
                path.read_bytes() if path.exists() else b"")
            if current != data:
                problems.append(f"{path.relative_to(ROOT)} is out of date")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    for problem in problems:
        print("PROBLEM:", problem)
    print(f"{'checked' if check else 'written'}: {len(ICO_SIZES)} sizes in felidesk.ico, "
          f"{len(PNG_SIZES)} PNG files, logo_paths.h; {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
