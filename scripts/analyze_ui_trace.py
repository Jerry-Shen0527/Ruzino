"""Summarize Ruzino UI traces or inspect the timeline around a marker or frame."""

import argparse
import csv
from collections import Counter
from pathlib import Path
from statistics import median
from typing import NamedTuple


class Event(NamedTuple):
    end: int
    frame: int
    name: str
    duration: int
    detail: str
    thread: int


def read_events(path):
    with path.open(encoding="utf-8", errors="replace", newline="") as stream:
        rows = csv.reader(stream, delimiter="\t", quoting=csv.QUOTE_NONE)
        if next(rows, None) != "end_us frame event duration_us detail thread".split():
            raise ValueError(f"Unrecognized trace header in {path}")
        for row in rows:
            if len(row) != 6:  # a partial last write when reading a live file
                continue
            end, frame, name, duration, detail, thread = row
            yield Event(int(end), int(frame), name, int(duration), detail, int(thread))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, nargs="?")
    focus = parser.add_mutually_exclusive_group()
    focus.add_argument("--marker", type=int, help="F8 marker, numbered from 1")
    focus.add_argument("--frame", type=int)
    parser.add_argument("--before", type=float, default=2.0, help="seconds before focus")
    parser.add_argument("--after", type=float, default=0.5, help="seconds after focus")
    parser.add_argument("--top", type=int, default=10)
    args = parser.parse_args()
    folder = Path(__file__).resolve().parents[1] / "Binaries/Release/test_output/ui_trace"
    path = args.log or max(folder.glob("ui-*.log"), default=None, key=lambda p: p.stat().st_mtime_ns)
    if not path:
        parser.error(f"No UI trace in {folder}")
    events = list(read_events(path))
    frames = [e for e in events if e.name == "frame"]
    markers = [e for e in events if e.name == "user.marker"]
    print(path)
    if not events or events[-1].name != "session.stop":
        print("Recording still open or ended without a final flush.")
    else:
        print(events[-1].detail)
    if frames:
        times = sorted(f.duration / 1000 for f in frames)
        print(f"{len(times)} frames   median {median(times):.2f} ms   "
              f"p95 {times[int(len(times)*.95)]:.2f} ms   max {times[-1]:.2f} ms")
    for i, marker in enumerate(markers, 1):
        print(f"F8 #{i}  frame {marker.frame}  {marker.end/1e6:.3f} s")

    if args.marker is not None or args.frame is not None:
        if args.marker is not None:
            if not 1 <= args.marker <= len(markers):
                parser.error("No such marker")
            anchor = markers[args.marker - 1]
        else:
            anchor = next((e for e in frames if e.frame == args.frame), None)
            if not anchor:
                parser.error("No such completed frame")
        start = anchor.end - anchor.duration - args.before * 1e6
        stop = anchor.end + args.after * 1e6
        print(" Relative end   Frame   Thread      CPU ms    Event")
        for e in events:
            if start <= e.end <= stop or e.frame == anchor.frame:
                print(f"{(e.end-anchor.end)/1000:10.2f} ms {e.frame:7} {e.thread:8} "
                      f"{e.duration/1000:10.3f}    {e.name} {e.detail}")
        return

    counts = Counter(e.name for e in events)
    for name in sorted(counts):
        if name.startswith(("material.", "sky.", "pt.", "dxr.", "node.failed")):
            print(f"{name:30} {counts[name]}")
    print("Slow frames and preceding actions (inclusive timings overlap)")
    slow = sorted(frames, key=lambda e: e.duration, reverse=True)[:args.top]
    for frame in slow:
        prior = [e for e in events if 0 <= frame.end - e.end <= frame.duration + 2_000_000
                 and e.name.startswith(("input.", "ui.", "timeline.", "material.control"))
                 and not e.duration and e.name != "ui.resize"]
        spans = sorted(
            (e for e in events if e.frame == frame.frame and e.duration
             and e.name not in ("frame", "app.render")),
            key=lambda e: e.duration, reverse=True,
        )
        print(f"Frame {frame.frame}  {frame.duration/1000:.2f} ms  at {frame.end/1e6:.3f} s")
        for e in prior[-3:]:
            print(f"  {(e.end-frame.end)/1000:8.1f} ms  {e.name} {e.detail}")
        for e in spans[:6]:
            print(f"  {e.duration/1000:8.2f} ms  {e.name} {e.detail}")


if __name__ == "__main__":
    main()
