"""Tests of the desktop app's icons, on the PC: python3 -I test/tools/test_app_icons.py

The SVG must be recognised as SVG from its first bytes (shared-mime-info looks for "<svg" in the first 256), or
GNOME does not load it. Each PNG the Linux packages install must be as large as its icon-theme folder says (NxN, and
NxN@2 at twice that) and smooth at its edges. Loading the SVG with gdk-pixbuf needs PyGObject, so that test is
skipped where it is missing."""
import json
import pathlib
import re
import struct
import unittest
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
APP = ROOT / "app" / "src-tauri"
SVG = ROOT / "app" / "icon.svg"
SNIFF_BYTES = 256  # shared-mime-info: <match value="<svg" type="string" offset="0:256"/>
THEME = "/usr/share/icons/hicolor/"


def png_rgba(path):
    """Width, height and the RGBA rows of an 8-bit RGBA PNG without interlacing, as cargo tauri icon writes it."""
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, header = 8, b"", None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    width, height, depth, colour, _, _, interlace = header
    assert (depth, colour, interlace) == (8, 6, 0), f"{path}: not 8-bit RGBA without interlacing"
    raw, stride, rows, previous = zlib.decompress(idat), width * 4, [], bytearray(width * 4)
    for y in range(height):
        kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            left = line[i - 4] if i >= 4 else 0
            up, corner = previous[i], previous[i - 4] if i >= 4 else 0
            if kind == 1:
                line[i] = (line[i] + left) & 0xFF
            elif kind == 2:
                line[i] = (line[i] + up) & 0xFF
            elif kind == 3:
                line[i] = (line[i] + (left + up) // 2) & 0xFF
            elif kind == 4:
                p = left + up - corner
                best = min((abs(p - left), 0, left), (abs(p - up), 1, up), (abs(p - corner), 2, corner))[2]
                line[i] = (line[i] + best) & 0xFF
        rows.append(bytes(line))
        previous = line
    return width, height, rows


def linux_icons():
    """What the Linux packages install, as {theme path: source}: the PNGs of bundle.icon (the bundler puts each into
    the folder of its size, @2 for a name ending in @2x) and the files of tauri.linux.conf.json."""
    linux = json.loads((APP / "tauri.linux.conf.json").read_text(encoding="utf-8"))["bundle"]
    icons = {}
    for name in linux["icon"]:
        if name.endswith(".png"):
            width, height, _ = png_rgba(APP / name)
            scale = "@2" if name.endswith("@2x.png") else ""
            icons[f"{THEME}{width}x{height}{scale}/apps/gpxcam-card.png"] = APP / name
    for package in ("deb", "rpm"):
        for target, source in linux["linux"][package]["files"].items():
            icons[target] = APP / source
    return icons


class Svg(unittest.TestCase):
    def test_it_is_recognised_as_svg_from_its_first_bytes(self):
        self.assertIn(b"<svg", SVG.read_bytes()[:SNIFF_BYTES])

    def test_gdk_pixbuf_loads_it(self):
        try:
            import gi
            gi.require_version("GdkPixbuf", "2.0")
            from gi.repository import GdkPixbuf
        except (ImportError, ValueError):
            self.skipTest("no PyGObject with GdkPixbuf")
        pixbuf = GdkPixbuf.Pixbuf.new_from_file_at_size(str(SVG), 96, 96)
        self.assertEqual((pixbuf.get_width(), pixbuf.get_height()), (96, 96))


class LinuxIcons(unittest.TestCase):
    def test_each_png_is_as_large_as_its_folder_says(self):
        icons = linux_icons()
        for target, source in icons.items():
            if target.endswith(".svg"):
                continue
            folder = re.fullmatch(re.escape(THEME) + r"(\d+)x(\d+)(@2)?/apps/gpxcam-card\.png", target)
            self.assertIsNotNone(folder, target)
            size = int(folder[1]) * (2 if folder[3] else 1)
            width, height, _ = png_rgba(source)
            self.assertEqual((width, height), (size, size), f"{target} from {source.name}")

    def test_every_size_of_the_theme_is_there(self):
        targets = linux_icons()
        for size in (16, 24, 32, 48, 64, 128, 256, 512):
            for scale in ("", "@2"):
                self.assertIn(f"{THEME}{size}x{size}{scale}/apps/gpxcam-card.png", targets)
        self.assertIn(f"{THEME}scalable/apps/gpxcam-card.svg", targets)

    def test_the_pngs_have_smooth_edges(self):
        for source in set(linux_icons().values()):
            if source.suffix != ".png":
                continue
            _, _, rows = png_rgba(source)
            alphas = [row[i] for row in rows for i in range(3, len(row), 4)]
            partial = sum(0 < a < 255 for a in alphas)
            self.assertGreater(partial, 0, f"{source.name}: no half-transparent pixel, no smoothing")
            self.assertEqual(alphas[0], 0, f"{source.name}: the corner is not transparent")


if __name__ == "__main__":
    unittest.main()
