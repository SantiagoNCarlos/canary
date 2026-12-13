#!/usr/bin/env python3
"""Render the dashboard over a recorded telemetry log into a GIF (README media).

Each frame is drawn at an exact time of the recording, so the GIF plays at the
speed of the run (1x) whatever the speed of this machine. The page is the real
index.html, fed through the same Model as `dashboard.py --replay`.

Times are seconds since the supervisor started, as shown in the event list.
Between windows the GIF shows a card of its own with the time skipped, and
before it loops, a card saying the recording starts again. Each
transition (kick, switch to ctrl_safe, REJECT, PROMOTE, ROLLBACK, RECOVER) is
drawn at its exact tick and held for --freeze seconds, marked "frozen frame":
the hold is for reading, the run itself is not slowed down.

Usage: host/dashboard/make_gif.py LOG OUT.gif --window 3.0:5.0 --window 12.4:14.8 ...
         [--fps 10] [--width 980] [--hold 2.5] [--freeze 1.6] [--viewport 1400x1040] [--crop PX]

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
    ap.add_argument("--viewport", default="1400x1040")
    ap.add_argument("--twin", help="twin traces (default: the log's .twin.json if present)")
    ap.add_argument("--target-label", default="QNX 8.0", help='as in dashboard.py, e.g. "QNX 8.0 (QEMU/KVM)"')
    ap.add_argument("--freeze", type=float, default=1.6, help="seconds each transition is held (0: none)")
    ap.add_argument("--crop", type=int, help="keep only the top N pixels of the page (viewport pixels)")
    ap.add_argument("--frames-dir", help="also save every frame as PNG here")
    args = ap.parse_args()

    windows = sorted(tuple(float(v) for v in w.split(":")) for w in args.window)
    params = dash.load_params()
    params["target"] = args.target_label
    twin_path = Path(args.twin) if args.twin else Path(args.log).with_suffix(".twin.json")
    twin = json.loads(twin_path.read_text()) if twin_path.exists() else {"traces": []}
    params["src_note"] = "recording of a real run at real speed (1×); held frames are marked \"frozen frame\""
    period = params["period_s"]
    model = dash.Model("replay", period)
    lines = [ln.strip() for ln in open(args.log) if ln.startswith(("CNRY1", "CNRY2", "CNRY3", "CNRYE"))]
    vw, vh = (int(v) for v in args.viewport.split("x"))
    step = 1.0 / args.fps
    frames = []   # (image, milliseconds)

    def save(img, ms, name):
        frames.append((img, ms))
        if args.frames_dir:
            Path(args.frames_dir).mkdir(parents=True, exist_ok=True)
            img.save(f"{args.frames_dir}/f_{len(frames):03d}_{name}.png")

    def cut_card(size, gap, a, b):
        # a frame of its own between windows: the skipped time, never drawn over an event
        img = Image.new("RGB", size, (246, 247, 249))
        g = ImageDraw.Draw(img)
        big, small = font(40), font(20)
        for txt, f, y in ((f"▶▶ {gap:.1f} s later", big, size[1] / 2 - 40),
                          (f"the recording skips from {a:.1f} s to {b:.1f} s on the supervisor clock", small, size[1] / 2 + 18)):
            g.text(((size[0] - g.textlength(txt, font=f)) / 2, y), txt, font=f, fill=(29, 35, 43))
        return img

    def restart_card(size, t0):
        # the last frame, before the GIF starts over: the jump back is the loop, not a reset of the run
        img = Image.new("RGB", size, (246, 247, 249))
        g = ImageDraw.Draw(img)
        big, small = font(40), font(20)
        for txt, f, y in (("\u21bb the recording starts again", big, size[1] / 2 - 40),
                          (f"(the GIF loops; it starts again at {t0:.1f} s on the supervisor clock)", small, size[1] / 2 + 18)):
            g.text(((size[0] - g.textlength(txt, font=f)) / 2, y), txt, font=f, fill=(29, 35, 43))
        return img

    def frozen_mark(img, at):
        # a small mark on a held frame: the hold is for reading, the switch itself took microseconds;
        # it goes in the top right corner of the counters card, where nothing else is drawn
        g, f = ImageDraw.Draw(img), font(13)
        txt = "frozen frame"
        w = g.textlength(txt, font=f)
        x0, y0 = at[0] - w - 48, at[1]
        g.rounded_rectangle((x0, y0, x0 + w + 36, y0 + 20), 7, fill=(29, 35, 43))
        for k in (0, 6):
            g.rectangle((x0 + 9 + k, y0 + 5, x0 + 12 + k, y0 + 15), fill=(255, 255, 255))
        g.text((x0 + 26, y0 + 3), txt, font=f, fill=(255, 255, 255))
        return img

    with sync_playwright() as p:
        browser = p.chromium.launch()
        page = browser.new_page(viewport={"width": vw, "height": vh}, device_scale_factor=1)

        def route(r):
            path = r.request.url.split("/", 3)[3] if r.request.url.count("/") >= 3 else ""
            if path in ("", "index.html"):
                r.fulfill(body=(HERE / "index.html").read_bytes(), content_type="text/html; charset=utf-8")
            elif path == "params":
                r.fulfill(body=json.dumps(params), content_type="application/json")
            elif path == "twin":
                r.fulfill(body=json.dumps(twin), content_type="application/json")
            else:
                r.fulfill(status=204, body="")   # /stream: no live data; the states come from here
        page.route("http://canary.dashboard/**", route)
        page.goto("http://canary.dashboard/")
        page.wait_for_function("typeof onState === 'function' && P.period_s !== undefined && TWIN !== null")

        batch = []

        def shot():
            page.evaluate("list => { list.forEach(onState); drawPlant(); drawChart(); }", batch)
            page.evaluate("() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)))")
            batch.clear()
            img = Image.open(io.BytesIO(page.screenshot())).convert("RGB")
            if args.crop:
                img = img.crop((0, 0, img.width, min(args.crop, img.height)))
            return img.resize((args.width, round(args.width * img.height / img.width)), Image.LANCZOS)

        def corner():
            r = page.evaluate("() => { const b = document.getElementById('counters').parentElement.getBoundingClientRect(); return [b.right, b.top]; }")
            k = args.width / vw
            return (r[0] * k - 6, r[1] * k + 6)

        # transitions held for --freeze seconds: the kick (the state where the kick counter grows),
        # the switch to ctrl_safe (mode becomes SAFE), and REJECT, PROMOTE, ROLLBACK, RECOVER (when
        # the event reaches the page, at the next state)
        TRIGGER = {9: "reject", 5: "promote", 7: "rollback", 2: "recover"}
        seen, pending, prev = set(), [], {}
        li, wi, nxt = 0, 0, windows[0][0]
        while li < len(lines) and wi < len(windows):
            d = dash.parse(lines[li])
            if d is None or dash.feed(model, lines[li]) is None:
                li += 1
                continue
            li += 1
            if d["proto"] == "CNRYE":
                for e in model.events:
                    if e.get("kind") == "EV" and e.get("type") in TRIGGER and e["id"] not in seen:
                        seen.add(e["id"])
                        pending.append(TRIGGER[e["type"]])
                continue
            batch.append(json.loads(model.snapshot()))
            ts = d["stick"] * period
            a, b = windows[wi]
            if d.get("kick_n", 0) > prev.get("kick_n", d.get("kick_n", 0)):
                pending.append("kick")
            if d.get("mode") == 1 and prev.get("mode", 1) != 1:
                pending.append("safe")
            prev = d
            if a <= ts <= b + 1e-9:
                if pending and args.freeze > 0:
                    save(frozen_mark(shot(), corner()), round(1000 * args.freeze), f"{ts:07.2f}_{'+'.join(pending)}")
                    nxt = ts + step
                elif ts >= nxt - 1e-9:
                    save(shot(), round(1000 * step), f"{ts:07.2f}")
                    nxt += step
            pending = []
            if ts > b + 1e-9:
                wi += 1
                if wi < len(windows):
                    na = windows[wi][0]
                    save(cut_card(frames[-1][0].size, na - b, b, na), 1000, "cut")
                    nxt = na
        browser.close()

    # the last frame of the run stays --hold seconds, then the restart card
    frames[-1] = (frames[-1][0], max(frames[-1][1], round(1000 * args.hold)))
    save(restart_card(frames[-1][0].size, windows[0][0]), 1200, "restart")
    imgs = [f for f, _ in frames]
    # one palette for every frame, from a sample of them, so unchanged pixels stay unchanged
    sample = imgs[:: max(1, len(imgs) // 24)] + [imgs[-1]]
    strip = Image.new("RGB", (args.width, sum(f.height for f in sample)))
    y = 0
    for f in sample:
        strip.paste(f, (0, y))
        y += f.height
    pal = strip.quantize(colors=255, method=Image.Quantize.MEDIANCUT)
    q = [f.quantize(palette=pal, dither=Image.Dither.NONE) for f in imgs]
    durs = [ms for _, ms in frames]
    q[0].save(args.out, save_all=True, append_images=q[1:], duration=durs, loop=0, optimize=True, disposal=1)
    print(f"{args.out}: {len(q)} frames, {sum(durs) / 1000:.1f} s, {Path(args.out).stat().st_size // 1024} KiB")


if __name__ == "__main__":
    sys.exit(main())
