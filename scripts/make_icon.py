"""Builds every FeliDesk icon from the drawing in resources/logo.

    python scripts/make_icon.py            writes the PNG set, the .ico and the C++ paths
    python scripts/make_icon.py --check    verifies that the files on disk are current

Each size is rasterised directly from the vector paths (never by resizing the finished icon):
  * the shape is made fuller for the small sizes, where its thin parts would fade away;
  * the flat bottom of the head is placed on a pixel boundary, so it stays sharp;
  * anti-aliasing is area coverage of a much larger rendering (no halos).

Requires Pillow."""
import io
import re
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
LOGO = ROOT / "resources" / "logo"
# Windows asks for these at 100-300 % scaling (title bar, tray, taskbar, shell, toasts).
ICO_SIZES = [16, 20, 24, 28, 30, 32, 36, 40, 48, 56, 60, 64, 72, 80, 96, 128, 256]
PNG_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512, 1024]
# outline width, in drawing units, up to each size; larger icons use the drawn width
OPTICAL = [(20, 92), (32, 74), (48, 60), (64, 52)]


def parse_path(data):
    """SVG path (absolute M L H V C Q Z) -> polygon."""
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
        elif command == "H":
            x = number()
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


def load():
    tree = ET.parse(LOGO / "felidesk.svg")
    shapes = {}
    for element in tree.getroot():
        if element.tag.endswith("path"):
            a = element.attrib
            shapes[a["id"]] = {
                "d": a["d"],
                "points": parse_path(a["d"]),
                "fill": None if a["fill"].startswith("url") else rgb(a["fill"]),
                "width": float(a.get("stroke-width", 0)),
            }
    return shapes


def gradient():
    """The two colours of the head and the line they shade along, in drawing units."""
    for element in ET.parse(LOGO / "felidesk.svg").getroot().iter():
        if element.tag.endswith("linearGradient"):
            start, end = [rgb(stop.attrib["stop-color"]) for stop in element]
            return start, end, [float(element.attrib[k]) for k in ("x1", "y1", "x2", "y2")]
    raise ValueError("the drawing has no gradient")


def shaded(side, scale, dx, dy):
    """The gradient over a square of `side` pixels, for a drawing placed with scale and offset."""
    start, end, (x1, y1, x2, y2) = gradient()
    grid = min(side, 160)  # smooth enough to be enlarged
    image = Image.new("RGB", (grid, grid))
    pixels = image.load()
    length = (x2 - x1) ** 2 + (y2 - y1) ** 2
    for row in range(grid):
        for column in range(grid):
            x = ((column + 0.5) * side / grid - dx) / scale
            y = ((row + 0.5) * side / grid - dy) / scale
            t = min(1.0, max(0.0, ((x - x1) * (x2 - x1) + (y - y1) * (y2 - y1)) / length))
            pixels[column, row] = tuple(round(start[c] + (end[c] - start[c]) * t) for c in range(3))
    return image.resize((side, side), Image.Resampling.BICUBIC)


def rgb(colour):
    colour = colour.lstrip("#")
    return tuple(int(colour[i:i + 2], 16) for i in (0, 2, 4))


def bounds(points, width):
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    half = width / 2
    return min(xs) - half, min(ys) - half, max(xs) + half, max(ys) + half


def render(size):
    shapes = load()
    head = shapes["head"]
    width = next((w for limit, w in OPTICAL if size <= limit), head["width"])
    left, top, right, bottom = bounds(head["points"], width)
    scale = size / max(right - left, bottom - top)
    dx = (size - (right - left) * scale) / 2 - left * scale
    # centred, with the bottom edge on a whole pixel
    dy = round((size + (bottom - top) * scale) / 2) - bottom * scale
    fine = 8 if size <= 256 else 4

    def place(points):
        return [((x * scale + dx) * fine, (y * scale + dy) * fine) for x, y in points]

    outline = place(head["points"])
    mask = Image.new("L", (size * fine, size * fine), 0)
    cover = ImageDraw.Draw(mask)
    cover.polygon(outline, fill=255)
    radius = width * scale * fine / 2
    previous = outline[-1]
    for point in outline:
        cover.line([previous, point], fill=255, width=max(1, round(radius * 2)))
        cover.ellipse([point[0] - radius, point[1] - radius, point[0] + radius, point[1] + radius], fill=255)
        previous = point
    colours = shaded(size * fine, scale * fine, dx * fine, dy * fine)
    image = colours.convert("RGBA")
    image.putalpha(mask)
    draw = ImageDraw.Draw(image)
    for name in ("eye-left", "eye-right"):
        points = shapes[name]["points"]
        if size <= 32:  # a little larger, so that they do not vanish
            cx = sum(bounds(points, 0)[0::2]) / 2
            cy = sum(bounds(points, 0)[1::2]) / 2
            points = [(cx + (x - cx) * 1.15, cy + (y - cy) * 1.1) for x, y in points]
        draw.polygon(place(points), fill=shapes[name]["fill"] + (255,))
    small = image.resize((size, size), Image.Resampling.BOX)
    # fully transparent pixels keep the colour of the drawing: resamplers then add no dark fringe
    clear = shaded(size, scale, dx, dy).convert("RGBA")
    clear.putalpha(0)
    small = Image.composite(small, clear, small.getchannel("A").point(lambda a: 255 if a else 0))

    def at(x, y):
        return int(x * scale + dx), int(y * scale + dy)

    return small, at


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
    shapes = load()
    head = shapes["head"]
    left, top, right, bottom = bounds(head["points"], head["width"])
    scale = 24 / max(right - left, bottom - top)
    dx = (24 - (right - left) * scale) / 2 - left * scale
    dy = (24 - (bottom - top) * scale) / 2 - top * scale

    def grid(d):
        """The path moved onto the 24 unit grid, using only M L C Q Z."""
        tokens = re.findall(r"[A-Za-z]|-?\d*\.?\d+", d)
        out, i, command, x, y = [], 0, None, 0.0, 0.0
        take = {"M": 1, "L": 1, "C": 3, "Q": 2}
        while i < len(tokens):
            if tokens[i].isalpha():
                command = tokens[i]
                i += 1
                if command == "Z":
                    out.append("Z")
                    continue
            if command in ("H", "V"):
                value = float(tokens[i])
                i += 1
                x, y = (value, y) if command == "H" else (x, value)
                out.append(f"L{x * scale + dx:.3f} {y * scale + dy:.3f}")
                continue
            parts = []
            for _ in range(take[command]):
                x, y = float(tokens[i]), float(tokens[i + 1])
                i += 2
                parts.append(f"{x * scale + dx:.3f} {y * scale + dy:.3f}")
            out.append(command + " ".join(parts))
        return " ".join(out)

    eyes = grid(shapes["eye-left"]["d"]) + " " + grid(shapes["eye-right"]["d"])
    start, end, (x1, y1, x2, y2) = gradient()
    colour = "0x%02X%02X%02X"
    line = f"{x1 * scale + dx:.3f}f, {y1 * scale + dy:.3f}f, {x2 * scale + dx:.3f}f, {y2 * scale + dy:.3f}f"
    return (
        "// Generated by scripts/make_icon.py from resources/logo/felidesk.svg. Do not edit.\n"
        "#pragma once\n\n"
        "namespace fd::ui::icon {\n\n"
        "// FeliDesk mark on a 24 x 24 grid: fill and outline the head with the gradient, then\n"
        "// fill the eyes (Canvas::logo).\n"
        f'inline constexpr const char* kLogo =\n    "{grid(head["d"])}";\n'
        f'inline constexpr const char* kLogoEyes =\n    "{eyes}";\n'
        f"inline constexpr float kLogoOutline = {head['width'] * scale:.3f}f;  // width, in grid units\n"
        f"inline constexpr unsigned kLogoFrom = {colour % start};\n"
        f"inline constexpr unsigned kLogoTo = {colour % end};\n"
        f"inline constexpr unsigned kLogoEyeColour = {colour % shapes['eye-left']['fill']};\n"
        f"inline constexpr float kLogoLine[] = {{{line}}};  // gradient from x1, y1 to x2, y2\n\n"
        "}  // namespace fd::ui::icon\n")


def verify(rendered):
    """Transparent corners, a shaded face, dark eyes and the full width used, at every size."""
    start, end, _ = gradient()
    problems = []
    for size, (image, at) in sorted(rendered.items()):
        pixels = image.load()
        if any(pixels[x, y][3] for x in (0, size - 1) for y in (0, size - 1)):
            problems.append(f"{size}px: corners are not transparent")
        face = pixels[at(560, 640)]
        if face[3] != 255 or any(not min(a, b) - 3 <= v <= max(a, b) + 3 for v, a, b in zip(face, start, end)):
            problems.append(f"{size}px: the face is not shaded as drawn ({face})")
        for x, y in ((367, 647), (751, 625)):
            eye = pixels[at(x, y)]
            if max(eye[:3]) > 110:
                problems.append(f"{size}px: an eye does not read as dark ({eye})")
        box = image.getchannel("A").point(lambda a: 255 if a > 127 else 0).getbbox()
        if box is None or box[2] - box[0] < size - 2:
            problems.append(f"{size}px: the drawing does not fill the icon ({box})")
    return problems


def main():
    check = "--check" in sys.argv[1:]
    sizes = sorted(set(ICO_SIZES) | set(PNG_SIZES))
    rendered = {size: render(size) for size in sizes}
    images = {size: rendered[size][0] for size in sizes}
    problems = verify(rendered)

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
