#!/usr/bin/env python3
"""Render the dashboard over a recorded telemetry log into a GIF (README media).

Each frame is drawn at an exact time of the recording, so the GIF plays at the
speed of the run (1x) whatever the speed of this machine. The page is the real
index.html, fed through the same Model as `dashboard.py --replay`.

Times are seconds since the supervisor started, as shown in the event list.
Nothing is drawn over the dashboard: every note goes in the page's caption strip,
fixed at the bottom. Each time the caption changes (a step of the story: the New AI
tested, promoted, the push, the rescue, the Current AI back), that frame, at its exact tick,
is held as long as the caption takes to read (at least --freeze seconds) and
marked "paused to read": the hold is for reading, the run itself is not slowed
down. The first frame after skipped time says how much was skipped, and the last
one, with a closing card over the page, that the GIF starts again. The strip
carries one note at a time. The pushes of the whole log are handed to the
page first, as the live page knows them from its fixed delay, so a push is drawn
coming before it lands. --slow FROM:TO:FACTOR plays a stretch FACTOR times slower,
about one frame per 1/fps on screen (at least a telemetry state, 20 ms), marked "slow motion" in
the strip. A line the page marks not to hold (the push still coming) is shown but not held: it is
held when the push lands.

Usage: host/dashboard/make_gif.py LOG OUT.gif --window 3.0:5.0 --window 12.4:14.8 ...
         [--fps 10] [--width 980] [--hold 3] [--freeze 2] [--viewport 1400x1040] [--crop PX]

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

from PIL import Image
from playwright.sync_api import sync_playwright

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("dashboard", HERE / "dashboard.py")
dash = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dash)


def read_s(caption: str, minimum: float) -> float:
    """Seconds a caption stays: its reading time (about four words a second, plus a moment), at least minimum."""
    return max(minimum, 0.25 * len(caption.split("|")[1 if "|" in caption else 0].split()) + 0.6)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log")
    ap.add_argument("out")
    ap.add_argument("--window", action="append", required=True, help="FROM:TO in supervisor seconds")
    ap.add_argument("--fps", type=float, default=10.0)
    ap.add_argument("--width", type=int, default=980)
    ap.add_argument("--hold", type=float, default=3.0, help="seconds the last frame stays")
    ap.add_argument("--viewport", default="1400x1040")
    ap.add_argument("--twin", help="twin traces (default: the log's .twin.json if present)")
    ap.add_argument("--target-label", default="QNX 8.0", help='as in dashboard.py, e.g. "QNX 8.0 in a virtual machine (QEMU/KVM)"')
    ap.add_argument("--slow", action="append", default=[], help="FROM:TO:FACTOR, a stretch played FACTOR times slower")
    ap.add_argument("--freeze", type=float, default=2.0, help="least seconds a new caption is held (0: no holds)")
    ap.add_argument("--crop", type=int, help="keep only the top N pixels of the page (viewport pixels)")
    ap.add_argument("--frames-dir", help="also save every frame as PNG here")
    args = ap.parse_args()

    windows = sorted(tuple(float(v) for v in w.split(":")) for w in args.window)
    slows = [tuple(float(v) for v in w.split(":")) for w in args.slow]
    def slow_at(ts):
        return next((f for a, b, f in slows if a <= ts <= b + 1e-9), None)

    def slow_step(ts):   # target time between slow frames: about 1/fps on screen, at least one telemetry state (20 ms)
        return max(0.02, 1.0 / args.fps / slow_at(ts))
    params = dash.load_params()
    params["target"] = args.target_label
    twin_path = Path(args.twin) if args.twin else Path(args.log).with_suffix(".twin.json")
    twin = json.loads(twin_path.read_text()) if twin_path.exists() else {"traces": []}
    params["src_note"] = "recorded run"
    period = params["period_s"]
    model = dash.Model("replay", period)
    lines = [ln.strip() for ln in open(args.log) if ln.startswith(("CNRY1", "CNRY2", "CNRY3", "CNRYE"))]
    vw, vh = (int(v) for v in args.viewport.split("x"))
    step = 1.0 / args.fps
    frames = []   # (image, milliseconds)
    kinds = []    # (target time, "hold" | "slow" | "normal", PNG path or None), one per frame

    def save(img, ms, name, ts=0.0, kind="normal"):
        frames.append((img, ms))
        png = None
        if args.frames_dir:
            Path(args.frames_dir).mkdir(parents=True, exist_ok=True)
            png = Path(f"{args.frames_dir}/f_{len(frames):03d}_{name}.png")
            img.save(png)
        kinds.append((ts, kind, png))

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
        page.evaluate("document.body.classList.add('gif')")   # no player controls; notes in the caption strip

        # the pushes, known before they land (the live page knows them from its 0.6 s delay):
        # a first pass with a model of its own, whose event ids are the same as the one below
        pre = dash.Model("replay", period)
        for ln in lines:
            dash.feed(pre, ln)
        kicks = [e for e in pre.events if e["kind"] == "KICK"]
        page.evaluate("ks => ks.forEach(k => AHEAD.set(k.id, k))", kicks)

        batch = []

        def feed():
            # the states since the last call, then the caption they leave on the page
            cap, hold = page.evaluate("list => { list.forEach(onState); const c = document.getElementById('caption').dataset; return [c.key, c.hold !== '0']; }", batch)
            batch.clear()
            return cap, hold

        def shot(note=""):
            page.evaluate("n => { gifNote(n); drawPlant(); drawAside(); drawChart(); }", note)
            page.evaluate("() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)))")
            img = Image.open(io.BytesIO(page.screenshot())).convert("RGB")
            if args.crop:
                img = img.crop((0, 0, img.width, min(args.crop, img.height)))
            return img.resize((args.width, round(args.width * img.height / img.width)), Image.LANCZOS)

        FROZEN = "\u23f8 paused to read"
        SETTLE = 0.035  # a caption that changes again within this (target time) is not held: the event behind a
                        # change of state reaches the page a state or two after it (PROMOTE after the mode)
        NORMAL = "\u25b6 normal speed"
        shown, skipped, pend, lastshot = None, None, None, -1e9   # caption of the last frame saved; the skip note; the hold waiting
        after_slow = False   # the frames after a slow stretch say that the speed is back to normal, up to the next hold
        li, wi, nxt = 0, 0, windows[0][0]

        def flush():
            nonlocal pend, skipped
            nonlocal after_slow
            if pend:
                img, cap, ts = pend
                # a lone frame just before this hold, right after another one (the state moved a step
                # before the event that changes the caption): it would show for one frame without the
                # note, between two held ones
                if len(kinds) >= 2 and kinds[-1][1] == "normal" and kinds[-2][1] == "hold" and ts - kinds[-1][0] <= 0.05:
                    frames.pop()
                    _, _, png = kinds.pop()
                    if png:
                        png.unlink()
                save(img, round(1000 * read_s(cap, args.freeze)), f"{ts:07.2f}_hold", ts, "hold")
                pend, skipped, after_slow = None, None, False

        while li < len(lines) and wi < len(windows):
            d = dash.parse(lines[li])
            if d is None or dash.feed(model, lines[li]) is None:
                li += 1
                continue
            li += 1
            if d["proto"] == "CNRYE":
                continue   # an event reaches the page with the next state
            batch.append(json.loads(model.snapshot()))
            ts = d["stick"] * period
            a, b = windows[wi]
            if a <= ts <= b + 1e-9:
                cap, hold = feed()
                if pend and ts - pend[2] > SETTLE:
                    flush()
                if args.freeze > 0 and (cap != shown or skipped) and hold:
                    # a new caption (or the first frame after a skip): this exact state, held to be read,
                    # unless the caption changes again within SETTLE; the skip note stays on the one held
                    note = skipped or FROZEN   # one note at a time
                    if not pend or cap != pend[1]:
                        pend = (shot(note), cap, ts)
                    shown, nxt = cap, ts + (slow_step(ts) if slow_at(ts) else step)
                elif ts >= (min(nxt, lastshot + slow_step(ts)) if slow_at(ts) else nxt) - 1e-9 and not pend:
                    f = slow_at(ts)
                    lastshot = ts
                    if f:
                        save(shot(skipped or f"slow motion {f:g}\u00d7"), round(1000 * slow_step(ts) * f), f"{ts:07.2f}_slow", ts, "slow")
                        shown, nxt, after_slow = cap, ts + slow_step(ts) - 1e-6, True
                    else:   # a frame after skipped time that is not held still says how much was skipped
                        save(shot(skipped or (NORMAL if after_slow else "")), round(1000 * step), f"{ts:07.2f}", ts)
                        shown, nxt = cap, nxt + step
                    skipped = None
            if ts > b + 1e-9:
                flush()
                after_slow = False
                wi += 1
                if wi < len(windows):
                    na = windows[wi][0]
                    gap = na - b
                    skipped, nxt = f"\u25b6\u25b6 skipped {gap:.0f} s" if gap >= 1.5 else f"\u25b6\u25b6 skipped {gap:.1f} s", na
        flush()
        # the last frame stays --hold seconds, with the closing card, saying that the GIF starts again
        frames.pop()
        kinds.pop()
        page.evaluate("gifSummary(true)")
        save(shot("\u21bb the GIF starts again"), round(1000 * max(args.hold, args.freeze)), "end")
        browser.close()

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
