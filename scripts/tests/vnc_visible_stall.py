"""Measure the numbered pixels of vnc_scroll_fixture on a loopback HarmonyOS emulator."""
import argparse
import gzip
import json
import math
from pathlib import Path
import statistics
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
import time
from PIL import Image


def marker_color(pixel):
    r, g, b = pixel[:3]
    if min(r, b) > 170 and g < 85:
        return "M"
    if g > 170 and max(r, b) < 85:
        return "G"
    return None


def locate(image):
    # Find the fixture's 128x96 marker by area, then refine its extent at full resolution.
    from collections import deque
    preview = image.resize((image.width // 4, image.height // 4), Image.Resampling.NEAREST)
    points = {(x, y) for y in range(preview.height) for x in range(preview.width)
              if marker_color(preview.getpixel((x, y)))}
    biggest = []
    while points:
        seed = points.pop()
        queue = deque([seed])
        component = [seed]
        while queue:
            x, y = queue.popleft()
            for adjacent in ((x+1,y),(x-1,y),(x,y+1),(x,y-1)):
                if adjacent in points:
                    points.remove(adjacent)
                    queue.append(adjacent)
                    component.append(adjacent)
        if len(component) > len(biggest):
            biggest = component
    if len(biggest) < 8:
        raise ValueError("no visible fixture marker")
    x = 4 * round(statistics.mean(p[0] for p in biggest))
    y = 4 * round(statistics.mean(p[1] for p in biggest))
    left = right = x
    top = bottom = y
    while left > 0 and marker_color(image.getpixel((left-1, y))): left -= 1
    while right+1 < image.width and marker_color(image.getpixel((right+1, y))): right += 1
    while top > 0 and marker_color(image.getpixel((x, top-1))): top -= 1
    while bottom+1 < image.height and marker_color(image.getpixel((x, bottom+1))): bottom += 1
    scale = (right-left+1)/128
    bit_y = round((top+bottom)/2 + (1168-1088)*scale)
    return (x, y), [(round(left+(8+16*i)*scale), bit_y) for i in range(8)]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--hdc", required=True)
    p.add_argument("--emulator-port", type=int, required=True)
    p.add_argument("--duration", type=float, default=1800)
    p.add_argument("--clicks", type=int, default=100)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--require-targets", action="store_true",
                   help="exit nonzero if a 30-minute benchmark misses the planned release targets")
    p.add_argument("--echo-limit-ms", type=float,
                   help="require every scheduled click to have a visible echo within this limit")
    p.add_argument("--timed-injector", help="optional guest timing probe for paired optical observations")
    p.add_argument("--calibration-port", type=int, default=18975)
    p.add_argument("--press-gate", action="store_true", help="use the calibrated guest probe's pre-DOWN barrier")
    args = p.parse_args()
    if args.timed_injector and (not args.timed_injector.startswith("/data/local/tmp/") or
                                not 0 < args.calibration_port <= 65535):
        p.error("use the loopback lab timing probe and a valid port")
    if args.echo_limit_ms is not None and (not math.isfinite(args.echo_limit_ms) or args.echo_limit_ms <= 0):
        p.error("echo limit must be finite and positive")
    if min(args.duration, args.clicks) <= 0:
        p.error("duration and click count must be positive")
    hd = [args.hdc, "-t", f"127.0.0.1:{args.emulator_port}"]
    remote = "/data/local/tmp/vnc-visible-stall.jpeg"
    def run(command):
        subprocess.run(hd+command, check=True, capture_output=True, timeout=10)
    with tempfile.NamedTemporaryFile(suffix=".jpeg") as scratch, ThreadPoolExecutor(max_workers=1) as inputs:
        shot = Path(scratch.name)
        def capture():
            run(["shell","snapshot_display","-f",remote])
            run(["file","recv",remote,str(shot)])
            with Image.open(shot) as im: return im.convert("RGB")
        position, bits = locate(capture())
        events, clicks, echoes, invalid = [], [], [], 0
        late_echoes = 0
        changed_at = 0.0
        maximum = 0.0
        prev_code = None
        sent_at = old_color = None
        worker = None
        wall_start = time.time()
        start = time.monotonic()
        next_click = min(2.0, args.duration/(2*args.clicks))
        # Click beside the marker. The fixture accepts it anywhere; cursor pixels
        # must not cover the colour sampled for the independent visual receipt.
        button_bounds = []
        def click():
            if args.timed_injector:
                cmd = [*hd, "shell", args.timed_injector, str(args.calibration_port),
                       str(position[0]-65), str(position[1])]
                if not args.press_gate:
                    cmd.append("legacy")
                record = subprocess.check_output(cmd, text=True, timeout=12)
                line = next(l for l in record.splitlines() if l.startswith("BOUND "))
                button_bounds.append([int(v) for v in line.split()[1:]])
                return
            run(["shell",f"uinput -M -m {position[0]-65} {position[1]} -i 60 -d 0 -i 55 -u 0"])
        with gzip.open(str(args.output)+".samples.jsonl.gz","wt") as trace:
            while time.monotonic()-start < args.duration:
                image = capture()
                now = time.monotonic()-start
                pixels = [image.getpixel(point) for point in bits]
                valid = all(max(rgb)<80 or min(rgb)>170 for rgb in pixels)
                color = marker_color(image.getpixel(position))
                code = sum((min(rgb)>170) << i for i,rgb in enumerate(pixels)) if valid and color else None
                trace.write(json.dumps([round(now,4),code,color])+"\n")
                if code is not None and code != prev_code:
                    maximum=max(maximum,now-changed_at)
                    changed_at,prev_code=now,code
                if code is None: invalid+=1
                if sent_at is not None and color and color!=old_color:
                    echo_ms = (now - sent_at) * 1000
                    if args.echo_limit_ms is not None and echo_ms > args.echo_limit_ms:
                        late_echoes += 1
                    echoes.append(round(echo_ms, 1))
                    sent_at=None
                if len(clicks)<args.clicks and now>=next_click and color and sent_at is None:
                    if worker: worker.result()
                    sent_at=time.monotonic()-start
                    clicks.append(sent_at)
                    old_color=color
                    worker=inputs.submit(click)
                    next_click+=args.duration/args.clicks
                events.append(now)
                if len(events) % 128 == 0:
                    trace.flush()
        if worker: worker.result()
        maximum=max(maximum,events[-1]-changed_at)
        result=dict(durationSeconds=events[-1],samples=len(events),invalidSamples=invalid,
                    maxObservedStallSeconds=round(maximum,4),
                    maxSampleGapSeconds=round(max(b-a for a,b in zip([0.0]+events,events)),4),
                    clicks=len(clicks),visibleEchoes=len(echoes),clickEchoMs=echoes,
                    startUnixSeconds=wall_start,clickDispatchSeconds=clicks,
                    maxEchoMs=max(echoes) if echoes else None,
                    p95EchoMs=sorted(echoes)[math.ceil(len(echoes)*.95)-1] if echoes else None,
                    marker=position,bitPixels=bits)
        if args.timed_injector:
            result["guestButtonEarliestHostClockBoundsNs"] = button_bounds
        violations = []
        if result["durationSeconds"] < 1800 or len(echoes) < 100 or len(echoes) != len(clicks):
            violations.append("duration or verified click count")
        if invalid or maximum > 2:
            violations.append("missing marker or visible freeze above 2 s")
        if not echoes or result["p95EchoMs"] > 500:
            violations.append("visible click P95 above 500 ms")
        if args.echo_limit_ms is not None:
            result["echoLimitMs"] = args.echo_limit_ms
            result["clicksOverLimit"] = late_echoes
            result["echoLimitPassed"] = (len(echoes) == args.clicks and
                                         result["clicksOverLimit"] == 0 and invalid == 0)
        result["releaseTargetFailures"] = violations
        args.output.write_text(json.dumps(result,indent=2)+"\n")
        print({k:v for k,v in result.items() if k not in ("clickEchoMs","bitPixels")})
        if args.echo_limit_ms is not None and not result["echoLimitPassed"]:
            raise SystemExit("missing, unreadable, or late click echo")
        if args.require_targets and violations:
            raise SystemExit("release targets missed: " + ", ".join(violations))
        if not events or invalid/len(events)>.01 or not echoes:
            raise SystemExit("insufficient valid visual evidence")

if __name__=="__main__":
    main()
