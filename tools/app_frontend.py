"""Makes the desktop app's page, app/dist/index.html, from the card page docs/index.html with two
changes: the content security policy lets the page talk to the app's Rust side over Tauri's IPC
(connect-src ipc: http://ipc.localhost, as Tauri's documentation of security.csp gives it), and
"About this app" shows the app's version from app/src-tauri/Cargo.toml. The files the page loads
from docs/ (its style sheet and scripts) are copied as they are; their "?v=x.y.z" stays, as Tauri ignores
the query of a request (tauri 2.12.5, src/protocol/tauri.rs). Everything else stays as on GitHub Pages. Run by tauri.conf.json before 'cargo tauri dev' and 'cargo tauri build'.
Usage: python3 tools/app_frontend.py (Python 3.11 or newer, for tomllib)"""
import pathlib
import re
import tomllib

ROOT = pathlib.Path(__file__).resolve().parent.parent
PAGE = ROOT / "docs" / "index.html"
CARGO = ROOT / "app" / "src-tauri" / "Cargo.toml"
OUT = ROOT / "app" / "dist" / "index.html"

META = '<meta http-equiv="Content-Security-Policy" content="'
PAGE_POLICY_START = "default-src 'none'; "
APP_POLICY_START = "default-src 'none'; connect-src ipc: http://ipc.localhost; "

VERSION_SLOT = ('<p id="about-version" class="hidden">'
                "<!-- the desktop app's version, written by tools/app_frontend.py --></p>")
VERSION = re.compile(r"\d+\.\d+\.\d+")  # only digits and dots reach the page
# A file of docs/, next to the page, with the release against the browser's cache (test/web/card_page.test.mjs).
SCRIPT = re.compile(r'<script src="([a-z_]+\.js)(?:\?v=\d+\.\d+\.\d+)?"></script>')
STYLE_SHEET = re.compile(r'<link rel="stylesheet" href="([a-z_]+\.css)(?:\?v=\d+\.\d+\.\d+)?">')


def app_version(cargo_toml):
    """The version of Cargo.toml's [package], such as "1.0.0"; ValueError if it is not x.y.z."""
    version = tomllib.loads(cargo_toml)["package"]["version"]
    if not VERSION.fullmatch(version):
        raise ValueError(f"the app's version is not x.y.z: {version!r}")
    return version


def app_page(html, version):
    """The page with the app's policy and version; ValueError if the page is not as expected."""
    if html.count(META) != 1:
        raise ValueError("the page needs exactly one Content-Security-Policy meta element")
    start = html.index(META) + len(META)
    if not html.startswith(PAGE_POLICY_START, start) or "connect-src" in html[start:html.index('"', start)]:
        raise ValueError("the page's policy does not start with default-src 'none' alone")
    if html.count(VERSION_SLOT) != 1:
        raise ValueError("the page needs exactly one place for the app's version")
    html = html[:start] + APP_POLICY_START + html[start + len(PAGE_POLICY_START):]
    return html.replace(VERSION_SLOT, f'<p id="about-version">gpxcam card {version}</p>')


def page_files(html):
    """The files the page loads, its style sheets and scripts; ValueError for one from anywhere else."""
    scripts = SCRIPT.findall(html)
    style_sheets = STYLE_SHEET.findall(html)
    if (len(scripts) != len(re.findall(r"<script\b[^>]*\bsrc=", html))
            or len(style_sheets) != len(re.findall(r"<link\b[^>]*\bstylesheet\b", html))):
        raise ValueError("the page loads a file that is not a plain file next to it")
    return style_sheets + scripts


def main():
    version = app_version(CARGO.read_text(encoding="utf-8"))
    html = PAGE.read_text(encoding="utf-8")
    OUT.parent.mkdir(exist_ok=True)
    OUT.write_text(app_page(html, version), encoding="utf-8")
    files = page_files(html)
    for name in files:
        (OUT.parent / name).write_bytes((PAGE.parent / name).read_bytes())
    print(f"app_frontend: wrote {OUT.relative_to(ROOT)} (gpxcam card {version}) and {', '.join(files)}")


if __name__ == "__main__":
    main()
