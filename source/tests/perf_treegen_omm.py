"""Serial DXR OMM vs any-hit comparison. Run from Binaries/Release."""
import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time


def measure(args):
    import numpy as np
    from render_weather import Usd, UsdGeom, hd, _build_render_graph, Image

    scene = Usd.Stage.Open(str(args.scene.resolve()))
    w = args.width
    h = 2 * round(w * 9 / 32)
    first = scene.GetStartTimeCode()
    camera = next(UsdGeom.Camera(p) for p in scene.Traverse() if p.IsA(UsdGeom.Camera))
    stop = camera.GetFStopAttr().Get(first)
    focus = camera.GetFocusDistanceAttr().Get(first)
    aperture = .1 * camera.GetFocalLengthAttr().Get(first) / stop if stop and focus else 0.
    r = hd.HydraRenderer(scene.GetRootLayer().identifier, w, h)
    batches = [16] + [args.batch] * 4
    _build_render_graph(r, sum(batches), aperture=aperture, focus_distance=focus or 2.)
    r.reset_accumulation()
    timing = []
    for count in batches:
        start = time.perf_counter()
        for _ in range(count):
            r.render(first)
        frame = np.asarray(r.get_output_texture()).reshape(h, w, 4)
        timing.append((time.perf_counter() - start) * 1000 / count)
        if not np.isfinite(frame).all():
            raise ArithmeticError("Non-finite pixels")
    pixels = np.rint(np.clip(frame[::-1, :, :3], 0, 1) * 255).astype("uint8")
    Image.fromarray(pixels).save(args.out / (args.run + ".png"))
    print("BATCH_MS", json.dumps(timing[1:]), flush=True)


def main():
    os.environ["PXR_WORK_THREAD_LIMIT"] = "16"
    os.environ["RZ_DXR_PREWARM"] = "0"
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("scene", type=Path)
    p.add_argument("--width", type=int, default=640)
    p.add_argument("--batch", type=int, default=24)
    p.add_argument("--run", help=argparse.SUPPRESS)
    p.add_argument("--out", type=Path, default=Path("test_output/treegen_omm"))
    args = p.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    if args.run:
        measure(args)
        return
    if args.batch < 1 or args.width < 32:
        p.error("expected positive batch size and width >= 32")
    import numpy as np
    from PIL import Image

    records = {"OMM": [], "any-hit": []}
    for idx, mode in enumerate(("OMM", "any-hit", "any-hit", "OMM")):
        tag = f"{idx}_{mode}"
        path = args.out / (tag + ".log")
        env = dict(os.environ, RZ_FOLIAGE_OMM=str(int(mode == "OMM")))
        with path.open("wb") as log:
            subprocess.run([sys.executable, "-u", *sys.argv, "--run", tag],
                           check=True, stdout=log, stderr=subprocess.STDOUT, env=env)
        lines = path.read_text(encoding="utf8", errors="replace").splitlines()
        coverage = [line.split("coverage=")[1] for line in lines
                    if "TreeGen " in line and "coverage=" in line]
        if not coverage or set(coverage) != {mode}:
            raise RuntimeError(f"Expected {mode}, observed {coverage}. Check {path}")
        batch = json.loads(next(line[9:] for line in lines if line.startswith("BATCH_MS ")))
        records[mode].extend(batch)
        print(tag, round(statistics.mean(batch), 3), "ms / sample", flush=True)
    images = [np.asarray(Image.open(args.out / file), dtype=float)
              for file in ("0_OMM.png", "1_any-hit.png", "2_any-hit.png", "3_OMM.png")]
    error = np.abs(images[0] - images[1])
    repeats = [float(np.abs(images[i] - images[3-i]).mean()) for i in (0, 1)]
    means = {key: statistics.mean(v) for key, v in records.items()}
    report = dict(scene=str(args.scene), width=args.width, ms_per_sample=means,
                  batch_ms=records, repeat_error_8bit=repeats,
                  mean_absolute_error_8bit=float(error.mean()),
                  max_error_8bit=float(error.max()),
                  time_saved_percent=100*(1-means["OMM"]/means["any-hit"]))
    (args.out / "results.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print(report)
    if max(repeats) > .5:
        raise RuntimeError("Repeated runs with identical settings are not stable")
    if error.mean() > .5:
        raise RuntimeError("Coverage paths disagree, inspect the captures")


if __name__ == "__main__":
    main()
