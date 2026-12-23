"""Turns explorer/icons/*.svg into .ico files. Needs Chrome or Edge, and Pillow."""
import pathlib, subprocess, tempfile
from PIL import Image

root = pathlib.Path(__file__).resolve().parent.parent / "explorer" / "icons"
names = ["photos", "videos", "audio", "documents", "archives", "apps", "new", "recent"]
sizes = [16, 20, 24, 32, 40, 48, 64, 96, 256]
browser = next(p for p in map(pathlib.Path, (
    r"C:\Program Files\Google\Chrome\Application\chrome.exe",
    r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe")) if p.exists())
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    t = pathlib.Path(t)
    # Every size is drawn on its own, so the small ones stay sharp.
    page = "<body style='margin:0;background:transparent'>" + "".join(
        f"<img src='{(root / (n + '.svg')).as_uri()}' style='position:absolute;left:{sum(sizes[:j])}px;top:{i * 256}px;width:{s}px;height:{s}px'>"
        for i, n in enumerate(names) for j, s in enumerate(sizes))
    (t / "p.html").write_text(page, encoding="utf-8")
    subprocess.run([browser, "--headless=new", "--disable-gpu", f"--user-data-dir={t / 'profile'}", "--hide-scrollbars", "--default-background-color=00000000",
                    f"--window-size={sum(sizes)},{256 * len(names)}", f"--screenshot={t / 'p.png'}", (t / "p.html").as_uri()], check=True, capture_output=True, timeout=60)
    sheet = Image.open(t / "p.png").convert("RGBA")
    for i, n in enumerate(names):
        cut = [sheet.crop((sum(sizes[:j]), i * 256, sum(sizes[:j]) + s, i * 256 + s)) for j, s in enumerate(sizes)]
        cut[-1].save(root / f"{n}.ico", sizes=[(s, s) for s in sizes], append_images=cut[:-1])
        print(n, (root / f"{n}.ico").stat().st_size)
