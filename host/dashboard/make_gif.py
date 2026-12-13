#!/usr/bin/env python3
"""Render the dashboard over a recorded telemetry log into a GIF (README media).

Each frame is drawn at an exact time of the recording, so the GIF plays at the
speed of the run (1x) whatever the speed of this machine. The page is the real
index.html, fed through the same Model as `dashboard.py --replay`.

Times are seconds since the supervisor started, as shown in the event list.
Windows are joined with a short "N s later" note on the frames after a cut.

Usage: host/dashboard/make_gif.py LOG OUT.gif --window 3.0:5.0 --window 12.4:14.8 ...
         [--fps 10] [--width 980] [--hold 2.5] [--viewport 1400x1010] [--crop PX]

Needs Playwright (with Chromium) and Pillow; the dashboard itself does not.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import argparse
import importlib.util
import io
import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont
from playwright.sync_api import sync_playwright

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("dashboard", HERE / "dashboard.py")
dash = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dash)


def font(size: int):
    for name in ("DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "Arial Bold.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log")
    ap.add_argument("out")
    ap.add_argument("--window", action="append", required=True, help="FROM:TO in supervisor seconds")
    ap.add_argument("--fps", type=float, default=10.0)
    ap.add_argument("--width", type=int, default=980)
    ap.add_argument("--hold", type=float, default=2.5, help="seconds the last frame stays")
    ap.add_argument("--viewport", default="1400x1010")
    ap.add_argument("--crop", type=int, help="keep only the top N pixels of the page (viewport pixels)")
    ap.add_argument("--frames-dir", help="also save every frame as PNG here")
    args = ap.parse_args()

    windows = sorted(tuple(float(v) for v in w.split(":")) for w in args.window)
    params = dash.load_params()
    period = params["period_s"]
    model = dash.Model("replay", period)
    lines = [ln.strip() for ln in open(args.log) if ln.startswith(("CNRY1", "CNRY2", "CNRY3", "CNRYE"))]
    vw, vh = (int(v) for v in args.viewport.split("x"))
    step = 1.0 / args.fps
    times = []   # (supervisor time, seconds since the previous window ended or None)
    for i, (a, b) in enumerate(windows):
        n = int(round((b - a) * args.fps))
        times += [(a + k * step, (a - windows[i - 1][1]) if i and k < int(0.9 * args.fps) else None) for k in range(n + 1)]

    frames = []
    with sync_playwright() as p:
        browser = p.chromium.launch()
        page = browser.new_page(viewport={"width": vw, "height": vh}, device_scale_factor=1)

        def route(r):
            path = r.request.url.split("/", 3)[3] if r.request.url.count("/") >= 3 else ""
            if path in ("", "index.html"):
                r.fulfill(body=(HERE / "index.html").read_bytes(), content_type="text/html; charset=utf-8")
            elif path == "params":
                r.fulfill(body=json.dumps(params), content_type="application/json")
            else:
                r.fulfill(status=204, body="")   # /stream: no live data; the states come from here
        page.route("http://canary.dashboard/**", route)
        page.goto("http://canary.dashboard/")
        page.wait_for_function("typeof onState === 'function' && P.period_s !== undefined")

        li, batch = 0, []
        for t, gap in times:
            while li < len(lines):
                d = dash.parse(lines[li])
                if d and d["proto"] != "CNRYE" and d.get("stick", 0) * period > t:
                    break
                if dash.feed(model, lines[li]) is not None and d["proto"] != "CNRYE":
                    batch.append(json.loads(model.snapshot()))
                li += 1
            if not batch:
                continue
            page.evaluate("list => { list.forEach(onState); drawPlant(); drawChart(); }", batch)
            page.evaluate("() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)))")
            batch = []
            img = Image.open(io.BytesIO(page.screenshot())).convert("RGB")
            if args.crop:
                img = img.crop((0, 0, img.width, min(args.crop, img.height)))
            img = img.resize((args.width, round(args.width * img.height / img.width)), Image.LANCZOS)
            if gap is not None:
                g = ImageDraw.Draw(img)
                msg = f"▶▶ {gap:.0f} s later"
                f = font(22)
                w = g.textlength(msg, font=f)
                x0, y0 = 0.3 * img.width - w / 2 - 14, 0.27 * img.width   # over the empty top of the plant view
                g.rounded_rectangle((x0, y0, x0 + w + 28, y0 + 38), 10, fill=(29, 35, 43))
                g.text((x0 + 14, y0 + 7), msg, font=f, fill=(255, 255, 255))
            frames.append(img)
            if args.frames_dir:
                Path(args.frames_dir).mkdir(parents=True, exist_ok=True)
                img.save(f"{args.frames_dir}/f_{t:07.2f}.png")
        browser.close()

    # one palette for every frame, from a sample of them, so unchanged pixels stay unchanged
    sample = frames[:: max(1, len(frames) // 24)] + [frames[-1]]
    strip = Image.new("RGB", (args.width, sum(f.height for f in sample)))
    y = 0
    for f in sample:
        strip.paste(f, (0, y))
        y += f.height
    pal = strip.quantize(colors=255, method=Image.Quantize.MEDIANCUT)
    q = [f.quantize(palette=pal, dither=Image.Dither.NONE) for f in frames]
    durs = [round(1000 * step)] * len(q)
    durs[-1] = round(1000 * args.hold)
    q[0].save(args.out, save_all=True, append_images=q[1:], duration=durs, loop=0, optimize=True, disposal=1)
    print(f"{args.out}: {len(q)} frames, {sum(durs) / 1000:.1f} s, {Path(args.out).stat().st_size // 1024} KiB")


if __name__ == "__main__":
    sys.exit(main())
