"""Serial four-way comparison. Run from Binaries/Release on an LSS+CLAS GPU."""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

from perf_treegen_omm import measure

MODES = {"triangles": ("0", "0"), "lss": ("1", "0"),
         "clas": ("0", "1"), "both": ("1", "1")}


def parse_log(path, mode):
    lines = path.read_text(encoding="utf8", errors="replace")
    backends = re.findall(r"RTGeometry .*? kind=(\w+) backend=(\w+) triangles=(\d+) units=(\d+)", lines)
    builds = re.findall(r"RTBuild .*? kind=(\w+) gpu_us=([\d.]+) as_bytes=(\d+)", lines)
    stats = {}
    for kind, feature, switch in zip(("tree", "terrain"), ("LSS", "CLAS"), MODES[mode]):
        items = [x for x in backends if x[0] == kind]
        timings = [x for x in builds if x[0] == kind]
        expected = feature if switch == "1" else "triangles"
        if not items or {x[1] for x in items} != {expected} or len(timings) != len(items):
            raise RuntimeError(f"Expected {kind} on {expected} with GPU timers. See {path}")
        stats[kind] = dict(backend=expected, prototypes=len(items),
                           triangles=sum(int(x[2]) for x in items),
                           units=sum(int(x[3]) for x in items),
                           gpu_us=sum(float(x[1]) for x in timings),
                           as_bytes=sum(int(x[2]) for x in timings))
    stats["batch_ms"] = json.loads(next(line[9:] for line in lines.splitlines()
                                       if line.startswith("BATCH_MS ")))
    return stats


def report(out, summary):
    """Offline A/B wipe. Both panes use the same seed, SPP and resolution."""
    names = {"triangles": "三角网格", "lss": "LSS", "clas": "CLAS", "both": "LSS + CLAS"}
    rows = []
    for mode, group in summary["runs"].items():
        def total(item, scale):
            return statistics.mean(sum(run[asset][item] for asset in ("tree", "terrain"))
                                   for run in group) / scale
        rows.append(f'<tr><th>{names[mode]}</th>'
                    f'<td>{summary["ms_per_sample"][mode]:.2f}</td>'
                    f'<td>{total("gpu_us", 1000):.3f}</td>'
                    f'<td>{total("as_bytes", 1024**2):.2f}</td></tr>')
    controls = "".join(f'<option value="{key}">{value}</option>' for key,value in names.items())
    template = """<!doctype html><html lang="zh-Hans"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Ruzino · DXR 几何对比</title>
<style>
body{background:#10171c;color:#d5e1e6;font:16px/1.65 system-ui;margin:5vh auto;width:min(92%,900px)}
small,a{color:#7bc9bd;letter-spacing:.07em}h1{margin:.2em 0;font-size:1.9em;color:white}
p{color:#aec1cb}header{display:flex;justify-content:space-between;margin-bottom:.6rem}
select{color:white;padding:8px 14px;background:#1a2d39;border:1px solid #577680;border-radius:4px}
figure{margin:0;position:relative}img{display:block;width:100%}
#right{position:absolute;inset:0;clip-path:inset(0 0 0 50%)}
#rule{position:absolute;top:0;bottom:0;left:50%;border-left:1px solid white}
input{width:100%;accent-color:#87dbcc;cursor:ew-resize}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}
td,th{text-align:right;padding:.52em;border-bottom:1px solid #30434e}
th:first-child{text-align:left}tbody tr:last-child{color:#87dbcc}
</style>
<small>RUZINO　/　DXR</small><h1>枝叶与地形</h1>
<p>同一镜头 · WIDTH 像素宽 · SAMPLES SPP　选择两种模式，拖动滑块查看分界。</p>
<header><select id="a" aria-label="左侧模式">OPTIONS</select>
<select id="b" aria-label="右侧模式">OPTIONS</select></header>
<figure><img id="left" alt="左侧渲染"><img id="right" alt="右侧渲染"><div id="rule"></div></figure>
<input id="wipe" type="range" aria-label="画面对比分界" value="50">
<table><thead><tr><th>模式</th><th>ms / SPP</th><th>GPU 构建 ms</th><th>结构 MiB</th></tr></thead>
<tbody>ROWS</tbody></table>
<p>采样时间含同步读回。构建和分配仅统计标记的树木原型与地形，不含顶层结构、输入网格和临时缓存。
LSS 会改变枝叶轮廓，同样的采样数也可能产生不同噪点。<a href="results.json">逐批数据</a></p>
<script>
const get=id=>document.getElementById(id);
get('b').value='both';
for (const [s,im] of [['a','left'],['b','right']]) {
 const update=()=>get(im).src='0_'+get(s).value+'.png';
 get(s).onchange=update; update();
}
get('wipe').oninput=e=>{
 get('rule').style.left=e.target.value+'%';
 get('right').style.clipPath='inset(0 0 0 '+e.target.value+'%)';
};
</script></html>"""
    text = (template.replace("WIDTH", str(summary["width"]))
            .replace("SAMPLES", str(summary["warmup"]+4*summary["batch"]))
            .replace("OPTIONS", controls).replace("ROWS", "".join(rows)))
    # Pair optional high-SPP macro captures from this same asset directory.
    files = [out.parent / d / "tip_dxr_0000.png" for d in ("triangles", "final")]
    if all(f.is_file() for f in files):
        text = text.replace('<small>RUZINO', '<a style="float:right" href="macro.html">查看针叶特写 →</a><small>RUZINO')
        macro = template.replace("枝叶与地形", "针叶特写").replace("OPTIONS", "")
        macro = macro[:macro.index("<p>")] + """<p>同一相机与材质，地形均启用 CLAS。</p>
<header><span>三角网格</span><span>硬件 LSS</span></header>""" + macro[macro.index("<figure>"):]
        macro = macro.replace('id="left"', 'id="left" src="../triangles/tip_dxr_0000.png"')
        macro = macro.replace('id="right"', 'id="right" src="../final/tip_dxr_0000.png"')
        macro = (macro[:macro.index("<table>")] + '<p><a href="index.html">← 返回性能对比</a></p>'
                 + macro[macro.index("<script>"):macro.index("get('b').value")]
                 + macro[macro.index("get('wipe').oninput"):])
        (out / "macro.html").write_text(macro, encoding="utf8")
    (out / "index.html").write_text(text, encoding="utf8")


def main():
    os.environ.update(PXR_WORK_THREAD_LIMIT="16", RZ_DXR_PREWARM="0", RZ_RT_BUILD_STATS="1",
                      RZ_FOLIAGE_OMM="1")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path)
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--batch", type=int, default=24)
    parser.add_argument("--rounds", type=int, default=2)
    parser.add_argument("--run", help=argparse.SUPPRESS)
    parser.add_argument("--out", type=Path, default=Path("test_output/mega/perf"))
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    if min(args.batch, args.rounds) < 1 or args.width < 32:
        parser.error("positive batch and round counts and width >= 32 required")
    if args.run:
        measure(args)
        return

    import numpy as np
    from PIL import Image

    runs = {key: [] for key in MODES}
    for r in range(args.rounds):
        for mode in list(MODES)[::(-1 if r % 2 else 1)]:
            tag = f"{r}_{mode}"
            path = args.out / (tag + ".log")
            lss, clas = MODES[mode]
            env = dict(os.environ, RZ_TREE_LSS=lss, RZ_TERRAIN_CLAS=clas)
            with path.open("wb") as log:
                subprocess.run([sys.executable, "-u", *sys.argv, "--run", tag],
                               check=True, stdout=log, stderr=subprocess.STDOUT, env=env)
            data = parse_log(path, mode)
            print(tag, round(statistics.mean(data["batch_ms"]), 3), data["tree"],
                  data["terrain"], flush=True)
            runs[mode].append(data)

    def image(tag):
        return np.asarray(Image.open(args.out / (tag + ".png")), dtype=np.float32)

    def error(a, b):
        diff = np.abs(image(a) - image(b))
        return dict(mean=float(diff.mean()), maximum=int(diff.max()),
                    changed_pixels=int(np.count_nonzero(diff.max(axis=2))))

    ms = {key: statistics.mean(t for run in seq for t in run["batch_ms"])
          for key, seq in runs.items()}
    summary = dict(scene=str(args.scene), width=args.width, warmup=16, batch=args.batch,
                   ms_per_sample=ms, saved_percent={k: 100*(1-v/ms["triangles"]) for k,v in ms.items()},
                   terrain_error_8bit=error("0_triangles", "0_clas"),
                   terrain_lss_error_8bit=error("0_lss", "0_both"),
                   lss_error_8bit=error("0_triangles", "0_lss"),
                   repeat_error_8bit={k: error("0_"+k, f"{args.rounds-1}_{k}") for k in MODES},
                   runs=runs)
    (args.out / "results.json").write_text(json.dumps(summary, indent=2), encoding="utf8")
    report(args.out, summary)
    print({k:v for k,v in summary.items() if k != "runs"})
    if max(summary["terrain_error_8bit"]["mean"],
           summary["terrain_lss_error_8bit"]["mean"]) > .5:
        raise RuntimeError("CLAS and source geometry disagree")


if __name__ == "__main__":
    main()
