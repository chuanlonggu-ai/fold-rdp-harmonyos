"""Measure a loopback RDP fixture's post-disconnect click echo in the emulator window."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time
from PIL import Image
from vnc_visible_stall import locate, marker_color


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hdc", required=True)
    parser.add_argument("--emulator-port", required=True, type=int)
    parser.add_argument("--container", required=True, help="local RDP test desktop container")
    parser.add_argument("--display", required=True)
    parser.add_argument("--proxy-log", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=60)
    parser.add_argument("--pause-seconds", type=float, default=0, help="pause only the loopback test proxy instead of closing TCP")
    parser.add_argument("--click-log", help="fixture click log in the container; probe fresh clicks independently of first frame")
    args = parser.parse_args()
    hdc = [args.hdc, "-t", f"127.0.0.1:{args.emulator_port}"]

    def run(argv):
        return subprocess.run(argv, check=True, capture_output=True, timeout=10)

    with tempfile.NamedTemporaryFile(suffix=".jpeg") as local, ThreadPoolExecutor(max_workers=1) as inputs:
        remote = "/data/local/tmp/rdp-visible-recovery.jpeg"
        def capture():
            run(hdc+["shell","snapshot_display","-f",remote])
            run(hdc+["file","recv",remote,local.name])
            with Image.open(local.name) as im: return im.convert("RGB")
        ready_by = time.monotonic() + 12
        while True:
            try:
                position, _ = locate(capture())
                break
            except ValueError:
                if time.monotonic() > ready_by:
                    raise RuntimeError("test desktop did not produce its first marker")
                time.sleep(.1)
        def color():
            return marker_color(capture().getpixel(position))
        def click():
            # The whole test canvas accepts the click. Keep the simulated
            # pointer away from the pixel that acknowledges it.
            x, y = position[0]-45, position[1]
            run(hdc+["shell",f"uinput -M -m {x} {y} -i 100 -d 0 -i 70 -u 0"])
        initial = color()
        assert initial, "test desktop not visible"
        click()
        for _ in range(20):
            before = color()
            if before and before != initial: break
        assert before and before != initial, "pre-fault click did not reach the display"
        def server_clicks():
            data = run(["docker","exec",args.container,"cat",args.click_log]).stdout.decode()
            return sum(l.startswith("click ") for l in data.splitlines())
        baseline_count = server_clicks() if args.click_log else None
        with args.proxy_log.open() as log:
            header = log.readline().strip()
            assert header.startswith("listening on 127.0.0.1:") and ", pid=" in header
            pid = int(header.rsplit("pid=",1)[1])
            log.seek(0,2)
            start = time.monotonic()
            command = run(["ps","-p",str(pid),"-o","command="]).stdout.decode()
            if "rdp_drop_fixture.py" not in command:
                raise RuntimeError("stale log or unexpected proxy process")
            resumed = None
            def change_source():
                run(["docker","exec","-e","DISPLAY="+args.display,args.container,"xdotool","click","1"])
            if args.pause_seconds > 0:
                os.kill(pid, signal.SIGSTOP)
                try:
                    if not args.click_log: change_source()
                    time.sleep(max(0,args.pause_seconds-(time.monotonic()-start)))
                finally:
                    os.kill(pid, signal.SIGCONT)
                resumed = time.monotonic()-start
            else:
                os.kill(pid, signal.SIGUSR1)
                for _ in range(300):
                    line = log.readline()
                    if line.startswith("drop "): break
                    time.sleep(.005)
                assert line.strip().endswith("connections=1"), "fault did not cut one active session"
                if not args.click_log: change_source()
        first = echo = None
        samples = []
        sent = []
        worker = None
        while time.monotonic()-start < args.timeout:
            visible = color()
            elapsed = time.monotonic()-start
            samples.append([round(elapsed,4),visible])
            if args.click_log:
                if visible == initial and sent:
                    echo = elapsed
                    break
                if visible is not None and (not sent or elapsed - sent[-1] >= .5):
                    if worker: worker.result()
                    sent.append(time.monotonic()-start)
                    worker = inputs.submit(click)
                continue
            if first is None and visible == initial:
                first = elapsed
                time.sleep(.55)
                click()
            elif first is not None and visible == before:
                echo = elapsed
                break
        if worker: worker.result()
        received = server_clicks()-baseline_count if args.click_log else None
        if args.click_log and echo is not None and received <= 0:
            raise RuntimeError("visible colour changed without a new server-side click")
        result = dict(newFrameSeconds=first,clickEchoSeconds=echo,
                      observationSeconds=time.monotonic()-start,samples=samples,
                      clickDelayAfterFirstFrameSeconds=None if args.click_log else .55,pointer=position,
                      freshClickDispatchSeconds=sent,sourceClicksAfterFault=received,
                      proxyResumedSeconds=resumed,
                      resumeToClickEchoSeconds=echo-resumed if echo is not None and resumed is not None else None)
        args.output.write_text(json.dumps(result,indent=2)+"\n")
        print("first new picture",first,"click echo",echo,"seconds")

if __name__ == "__main__":
    main()
