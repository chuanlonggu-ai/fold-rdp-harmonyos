"""Observe numbered frames through a lost damage notification or a paused private QA relay."""
import argparse
import json
import os
import signal
from pathlib import Path
import subprocess
import tempfile
import threading
import time
from PIL import Image
from vnc_visible_stall import locate, marker_color


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hdc", required=True)
    parser.add_argument("--emulator-port", type=int, required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--pause-container")
    group.add_argument("--downstream-log", type=Path)
    group.add_argument("--repair-trigger", type=Path)
    parser.add_argument("--server-log", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    hdc = [args.hdc, "-t", f"127.0.0.1:{args.emulator_port}"]
    def run(argv):
        return subprocess.run(argv, check=True, capture_output=True, timeout=12)
    if args.pause_container:
        cmd = json.loads(run(["docker","inspect","--format","{{json .Config.Cmd}}",
                              args.pause_container]).stdout)
        if not cmd or cmd[0] != "/routebench":
            raise ValueError("expected the isolated routebench test container")
    with tempfile.NamedTemporaryFile(suffix=".jpeg") as local:
        remote = "/data/local/tmp/vnc-visible-fault.jpeg"
        def capture():
            run(hdc+["shell","snapshot_display","-f",remote])
            run(hdc+["file","recv",remote,local.name])
            with Image.open(local.name) as im: return im.convert("RGB")
        pointer,bits = locate(capture())
        samples, errors = [], []
        stop = threading.Event()
        origin_wall = time.time()
        origin = time.monotonic()
        def observer():
            try:
                while not stop.is_set():
                    im = capture()
                    color = marker_color(im.getpixel(pointer))
                    px = [im.getpixel(p) for p in bits]
                    valid = all(max(v)<80 or min(v)>170 for v in px)
                    code = sum((min(v)>170)<<i for i,v in enumerate(px)) if valid and color else None
                    samples.append([time.monotonic()-origin,code,color])
            except Exception as e:
                errors.append(str(e))
                stop.set()
        def until(predicate,limit):
            deadline = time.monotonic()+limit
            while time.monotonic()<deadline and not errors:
                result = predicate()
                if result: return result
                time.sleep(.025)
            return None
        thread = threading.Thread(target=observer)
        thread.start()
        try:
            if not until(lambda:len({s[1] for s in samples if s[1] is not None})>=4,5):
                raise RuntimeError("missing moving desktop before fault")
            offset = args.server_log.stat().st_size
            def log_tail():
                with args.server_log.open() as f:
                    f.seek(offset)
                    return f.read()
            start = time.monotonic()-origin
            resumed = None
            if args.pause_container:
                run(["docker","pause",args.pause_container])
                try:
                    time.sleep(10)
                finally:
                    run(["docker","unpause",args.pause_container])
                resumed = time.monotonic()-origin
            elif args.downstream_log:
                control_offset = args.downstream_log.stat().st_size
                with args.downstream_log.open() as f:
                    header = f.readline().strip()
                assert header.startswith("loopback downstream fixture pid=")
                pid = int(header.split("pid=")[1])
                assert "vnc_downstream_fixture.py" in run(["ps","-p",str(pid),"-o","command="]).stdout.decode()
                def control():
                    with args.downstream_log.open() as f:
                        f.seek(control_offset)
                        return f.read()
                os.kill(pid, signal.SIGUSR1)
                if not until(lambda:"active=1" in control() and "paused " in control(),2):
                    raise RuntimeError("downstream gate did not close")
            else:
                args.repair_trigger.write_text(str(time.monotonic_ns()))
                if not until(lambda:"FAULT lost-damage start" in log_tail(),3):
                    raise RuntimeError("fixture did not start withholding updates")
            before = next(s[2] for s in reversed(samples) if s[2])
            x,y = pointer
            click = time.monotonic()-origin
            run(hdc+["shell",f"uinput -M -m {x-65} {y} -i 60 -d 0 -i 55 -u 0"])
            ack = until(lambda:next((s for s in samples if s[0]>click and s[1] is not None and
                                     s[2] and s[2]!=before),None),40)
            advancing = bool(ack and until(lambda: any(
                s[1] is not None and s[0] > ack[0] and s[1] != ack[1] for s in samples
            ), 4))
        finally:
            stop.set()
            thread.join()
        if errors: raise RuntimeError(errors[0])
        distinct=[]
        for t,code,_ in samples:
            if code is not None and (not distinct or distinct[-1][1]!=code): distinct.append((t,code))
        gap = max(b[0]-a[0] for a,b in zip(distinct,distinct[1:]))
        gap = max(gap, samples[-1][0] - distinct[-1][0])
        if args.downstream_log:
            if not until(lambda:"resumed " in control(),12):
                raise RuntimeError("downstream gate did not reopen")
            lines = control().splitlines()
            paused_line = next(l for l in lines if l.startswith("paused "))
            resumed_line = next(l for l in lines if l.startswith("resumed "))
            duration = float(resumed_line.split()[1]) - float(paused_line.split()[1])
            # Older Darwin Python interpreters give each process a different
            # monotonic origin. Only subtract timestamps within the proxy.
            wall = next((v for v in resumed_line.split() if v.startswith("wall=")), None)
            resume_wall = float(wall.split("=")[1]) if wall else args.downstream_log.stat().st_mtime
            resumed = resume_wall - origin_wall
            start = resumed - duration
            if not 0 <= start <= click <= resumed <= samples[-1][0]:
                raise RuntimeError("inconsistent directional fault clock alignment")
        fault = "download-read-pause" if args.downstream_log else ("relay-pause" if resumed is not None else "lost-damage")
        outcome=dict(fault=fault,
                     maxObservedStallSeconds=gap, clickToEchoSeconds=ack[0]-click if ack else None,
                     start=start,resumed=resumed,click=click,visibleEcho=ack[0] if ack else None,
                     continuingAfterEcho=advancing,observationAfterClickSeconds=samples[-1][0]-click,
                     samples=samples,invalidSamples=sum(s[1] is None for s in samples),
                     serverEvents=[l for l in log_tail().splitlines() if l.startswith(("FAULT","click "))])
        if resumed is not None:
            first=next((t for t,code in distinct if t>=resumed),None)
            outcome.update(pauseActionSeconds=resumed-start,resumeToFrameSeconds=first-resumed if first is not None else None,
                           resumeToClickEchoSeconds=ack[0]-resumed if ack else None)
        elif ack and not any("selected-screen repair" in line for line in outcome["serverEvents"]):
            raise RuntimeError("missing selected-screen full refresh")
        args.output.write_text(json.dumps(outcome,indent=1)+"\n")
        print({k:v for k,v in outcome.items() if k!="samples"})

if __name__=="__main__":
    main()
