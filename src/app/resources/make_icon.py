"""Builds roomtone.ico (16-256 px) from the Split take SVGs.

Each size is rendered by headless Chrome (exact SVG rasterization, no
resampling) and packed with Pillow. Sizes <= 24 px use the simplified
roomtone-small.svg cut, 32-48 px the heavier-stroke medium cut.

    python src/app/resources/make_icon.py <chrome.exe> <work_dir>
"""
import pathlib
import subprocess
import sys

from PIL import Image

HERE = pathlib.Path(__file__).resolve().parent
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]


def svg_for(size):
    if size <= 24:
        return HERE / "roomtone-small.svg"
    if size <= 48:
        return HERE / "roomtone-medium.svg"
    return HERE / "roomtone.svg"


def main():
    chrome, work = sys.argv[1], pathlib.Path(sys.argv[2])
    work.mkdir(parents=True, exist_ok=True)
    frames = []
    for size in SIZES:
        svg = svg_for(size).read_text(encoding="utf-8")
        svg = svg.replace('width="64" height="64"', f'width="{size}" height="{size}"', 1)
        page = work / f"icon_{size}.html"
        page.write_text(
            "<!doctype html><html><body style='margin:0;background:transparent'>" + svg + "</body></html>",
            encoding="utf-8")
        shot = work / f"icon_{size}_raw.png"
        subprocess.run([chrome, "--headless=new", "--disable-gpu", "--hide-scrollbars",
                        "--force-device-scale-factor=1", "--default-background-color=00000000",
                        f"--user-data-dir={work / 'profile'}", "--window-size=320,320",
                        f"--screenshot={shot}", page.as_uri()], check=True, capture_output=True)
        img = Image.open(shot).convert("RGBA").crop((0, 0, size, size))
        img.save(work / f"icon_{size}.png")
        frames.append(img)
    big = frames[-1]
    big.save(HERE / "roomtone.ico", format="ICO", sizes=[(s, s) for s in SIZES], append_images=frames[:-1])
    big.save(HERE / "roomtone-256.png")
    print("wrote", HERE / "roomtone.ico")


if __name__ == "__main__":
    main()
