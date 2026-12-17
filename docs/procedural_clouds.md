# 程序化体积云

## 动态天气

首次加入节点后，用现有配置重新生成工程并构建 Release。节点清单从
`nodes/` 下的源文件生成。检查 `render_nodes.json` 里有 `weather_composite`。
需要 Python 3.13、NumPy、Pillow，录制视频还需要 PATH 上的 FFmpeg 和 libx264。
从仓库根目录运行以下命令。

```powershell
pwsh -File scripts/build_devshell.ps1
$env:PXR_WORK_THREAD_LIMIT = '16'
Push-Location Binaries/Release
try {
    python313 ../../source/tests/render_weather.py cumulus --frames 1
    python313 ../../source/tests/render_weather.py sunset --width 960 --frames 144 --fps 24 --steps 144 --samples 8 --speed 6
} finally {
    Pop-Location
}
```

在 `Binaries/Release/test_output/weather_demo/` 查看 USDA、首帧、中间帧、
末帧和 MP4。文件按场景名覆盖，另存一版可指定 `--out`。示例中一个 USD
时间码对应一秒，`--speed 6` 让六秒镜头展示 36 秒天气。`--locked` 固定相机。
`--samples` 是每个时间点重复执行预览的次数。输出帧率与渲染性能无关。
场景文件保存光源、相机和云参数，渲染图单独配置。

在 `Binaries/Release` 下重开修改过的场景可运行
`python313 ../../source/tests/render_weather.py --scene test_output/weather_demo/sunset.usda --layer /CloudLayer`。
脚本读取第一个相机、Stage 起止时间和每秒时间码，默认渲染整个区间，
静态场景只出一帧。加 `--raster` 绘制不透明物体。结果文件名追加
`_preview`，保留源 USD。此模式直接使用文件中的天气时钟和相机，
`--speed` 和 `--locked` 只在生成示例场景时使用。Windows 上的 CUDA
宿主编译器问题见 [Windows CUDA 构建](windows_cuda.md)。

### 雨、体积雾和 DXR 对照

从同一个场景渲染预览动画和路径追踪首帧。以下命令从仓库根目录运行。

```powershell
$env:PXR_WORK_THREAD_LIMIT = '16'
Push-Location Binaries/Release
try {
    python313 ../../source/tests/render_weather.py rain --width 960 --frames 120 --samples 1 --steps 80
    python313 ../../source/tests/render_weather.py --trace --scene test_output/weather_demo/rain.usdc --width 768 --samples 256
    python313 ../../source/tests/render_weather.py --trace --scene test_output/weather_demo/sunset.usda --width 640 --samples 64
    python313 ../../source/tests/render_weather.py --trace --stochastic-clouds --scene test_output/weather_demo/sunset.usda --width 384 --samples 384
} finally {
    Pop-Location
}
```

最后两条使用上面动态天气示例生成的日落场景。雨林预设自带相机、树林、栈桥、
灯具和天气，输出 `rain.usdc`、`rain.mp4` 和关键帧。重开雨林做预览时加
`--raster`。用 `--trace` 时自动包含几何体和可见云层，默认只渲染一帧，
结果为 `rain_dxr_0000.png`。指定 `--frames` 可追踪动画，每个时刻清空
累积后重新采样。`--samples` 此时表示每像素路径数，`--steps` 只控制预览。

单个普通云层且没有雾时，`--trace` 保留快速的云内步进和多次散射近似。
只要开启雾、存在多个可见天气层或指定 `cloud_unbiased`，路径追踪器
就自动对所有可见的云和雾使用统一的随机介质积分器。
`--stochastic-clouds` 在内存中把普通云切到 `cloud_unbiased`，
输出名包含 `_dxr_scatter`。读取既有 USD 时不会保存到输入文件。

给已设置好类型的云层添加天气，可以调用以下接口。时间和风速由下节的
`animate_cloud` 设置。旧场景默认关闭雨雾。

```python
from ruzino_weather import set_precipitation

set_precipitation(stage.GetPrimAtPath("/CloudLayer"),
                  rain=0.87, fog_density=0.047, fog_height=12, fog_base=0,
                  fog_albedo=0.94, fog_g=0.45, fog_variation=1.0)
```

前四个参数依次写入常量 float 属性 `primvars:rainIntensity`（0 到 1）、
`primvars:fogDensity`（基准消光系数，单位为每米）、`primvars:fogHeight`
（密度降至 1/e 的高度差，单位为米）、`primvars:fogBase`（基准海拔，米）。
雾在基准海拔以下保持基准密度，以上指数衰减，叠加随风移动的三维噪声。
雨雾作用于场景近地空间，云包围盒只限制云。多层时预览使用所选层，
DXR 累加所有层的消光，雨丝使用雨量最大的可见层，同雨量时按路径排序取首层。

| DXR 雾参数 | USD Primvar | 含义 |
| --- | --- | --- |
| fog_albedo | fogAlbedo | 单次散射反照率，0 为纯吸收，1 为纯散射 |
| fog_g | fogPhaseG | Henyey–Greenstein 各向异性系数，范围 −0.99 到 0.99，正值为前向散射 |
| fog_variation | fogVariation | 0 到 1，0 关闭噪声，保留指数高度分布 |

雨丝沿相机光线遍历世界空间网格，在最近表面截断，22 米处淡出。风速决定
倾角，快门时间为 18 毫秒。雨滴没有单独的几何体，不参与反射、碰撞或积水。
DXR 用雨丝覆盖率加权的深度采样光源并追踪遮挡。计算着色器预览仍使用
分段单次散射近似。湿木板的光泽由场景材质控制。

### 统一介质传输

路径追踪节点从场景目录收集可见层的 GPU 槽位和雾参数。目录只在场景
发生变化时上传。每次沿相机光线或反弹光线追踪最近表面，得到介质积分终点。
[`pt_medium.slang`](../source/Runtime/renderer/nodes/shaders/pt_medium.slang)
为每个云层和高度雾独立采样自由程，最近的真实碰撞决定散射位置、反照率和相函数。
云只在包围盒内采样。雾沿指数高度分布的上界反解光学厚度，再根据噪声拒绝
空碰撞。重叠介质的总消光等于各层消光之和。路径存活概率已经包含透射率。

体内散射点使用完整球面的光源采样，和表面共享发光网格 BVH、阴影遮挡及
比率跟踪。对可命中的发光体，用相函数采样与直接光采样的概率密度做多重
重要性采样。天空由继续追踪的光线拾取。体内散射和表面反弹共享 20 次
迭代上限，浓雾和光学厚度大的云可能偏暗。画笔的体素表面仍使用独立命中组。

### 高采样雨夜

在 `Binaries/Release` 运行，保持 `PXR_WORK_THREAD_LIMIT=16`。宽镜头和低机位
分别输出自己的 USDC 和 PNG。`--checkpoints` 在首帧额外保存 16、32、64 等
采样数的中间结果，沿用同一条累积序列。没有时空降噪。

```powershell
python313 ../../source/tests/render_weather.py boardwalk --trace --width 960 --samples 4096 --checkpoints --out test_output/boardwalk/wide
python313 ../../source/tests/render_weather.py boardwalk_low --trace --width 832 --samples 2048 --checkpoints --out test_output/boardwalk/low
```

[`weather_boardwalk.py`](../source/tests/weather_boardwalk.py) 生成针叶林、带倒角的
木板、栏杆和发光灯罩。没有外部模型依赖。湿木材调用
[`wet_timber.slang`](../source/Runtime/renderer/nodes/shaders/callables/wet_timber.slang)，
木纹沿世界 X 轴，板宽 0.2 米，介质薄膜粗糙度和微表面法线随位置变化。
木板上的倒影来自 GGX 可见法线采样。其他渲染器打开 USD 时可使用普通
Preview Surface 回退材质。宽镜头用 32 mm、f/2，对焦距离为 4.73 米。
低机位用 42 mm、f/1.6，对焦距离为 2.85 米。脚本从首帧 USD 相机读取
光圈与对焦距离，暂不支持逐帧拉焦。

回归测试从仓库根目录运行 `python313 scripts/run_all_tests.py test_weather_medium`。
测试在线性辐射值上检查单层、重叠层和穿过雾基准面的光线是否符合
Beer–Lambert 定律，并检查墙体能否遮住雾中的直接照明。

### 给已有云层添加动画

把 `source/Runtime/renderer/python` 加到 Python 搜索路径，或使用已安装的 SDK。
从已有的米制、Y 向上的 Stage 取得云层。下面假定该 Stage 每秒 24 个时间码。

```python
from ruzino_weather import animate_cloud

animate_cloud(stage.GetPrimAtPath("/CloudLayer"), start=0, end=240,
              seconds=10, wind=(18, 0, 4), evolution=0.018)
```

`animate_cloud` 只在指定 prim 上写三个属性，保留 Stage 原有时间范围。
默认 USD 线性插值会在两个端点间连续推进天气。帧循环调用
`renderer.render(time_code)` 即可。已经有其他时刻的时钟关键帧时，助手会
拒绝覆盖，请直接编辑 `primvars:weatherTime`。时间可暂停、回退和跳转。

| 常量插值的 Primvar | USD 类型 | 含义 |
| --- | --- | --- |
| `weatherTime` | float | 天气经过的秒数。没有关键帧时默认为 0 |
| `windVelocity` | float3 | 米/秒，使用世界 X、Z 分量。整层匀速，Y 保留为 0 |
| `evolutionRate` | float | 每秒推进的噪声格数，大轮廓和小尺度细节按不同速率变化 |

GPU 按当前位置减去风速乘天气秒数，回溯二维天气场和三维密度场。
包围盒与边缘衰减固定。风速按常量设计，直接对速度打关键帧会让位移跳变。
旧场景缺少三个属性时保持静止。新增的云顶高度场也影响静态轮廓。

### 接入渲染图

纯天空可以直接连 `weather_composite.Color → lpm → present_color`。
已有延迟渲染图时，在色调映射前插入节点。可用
`ruzino_weather.add_weather_pass(tree, color=..., position=...)`，
传入 `deferred_direct_lighting.Color` 和 `rasterize.Position` 输出插口。
两张纹理必须与视图同尺寸。Position 的 xyz 是世界位置，w 大于 0.01
表示不透明表面。云光程在前景处截断。完整接线参考
[`render_weather.py`](../source/tests/render_weather.py) 的 `preview_graph`。

| 输入 | 默认值 | 调整建议 |
| --- | --- | --- |
| Layer | 空字符串 | 指定完整 prim 路径。留空选按路径排序的第一个可见云层，指定层缺失时只画天空和已有场景 |
| Steps | 64 | 每条视线 8 到 192 步。调试用 48 到 80，细节镜头可用 144 |
| History | 0.88 | 最大历史权重。设为 0 观察单次采样 |
| Air Density | 0.00006 | 每米的空气消光基准。设为 0 关闭空气透视 |
| Empty Space Skipping | 开 | 按云顶高度的最大变化率跳过必空区间，保留后续采样点位置 |

节点只读当前场景的体积描述符和灯光。预览每次选一层，使用第一盏方向光，
支持 Hosek 天空和纯色穹顶。空气透视使用指数高度分布和分通道消光，
云用不透明度加权的平均深度估算空气光程。地表云影和多层交叠请走 DXR。
所有路径共享天气和云密度。预览与单层快速 DXR 还共享太阳散射近似、
Hosek 天顶光和空域跳过逻辑。时间重投影和空气透视在预览路径生效。
不要把预览叠在已含云的 DXR 输出上。

每个节点独立保存两组云辐射、透明度和深度。按风速回溯散射位置后投影到
上一帧，逐个检查双线性采样点的深度和透明度。时间倒退、天气跳跃超过
2 秒、切层、云参数或灯光变化、改变步数或分辨率、显式
`reset_accumulation()` 都会清空历史。硬切镜头时建议显式重置。
复现单帧时固定时间并重置历史，再重复相同次数的采样。

`Diagnostics` 是浮点 RGBA，依次给出平均深度（米）、云不透明度、实际历史
权重、跳过步数占设定步数的比例。诊断输出直接接 `present_color`，
跳过 LPM。跳过比例不等同于 GPU 加速比例。

从根目录执行 `python313 scripts/run_all_tests.py test_weather` 检查时钟保存、
风与演化、相机采样、历史失效、跳步一致性、云层生命周期、前景遮挡、
雨雾开关、时间回退、云层内部的物体和发光网格阴影。

## 路径追踪

从仓库根目录运行。需要已构建的 Release 渲染器、路径追踪节点和 Python 3.13。

```powershell
$env:PXR_WORK_THREAD_LIMIT = '16'
$env:CLOUD_RES = '640'
$env:CLOUD_SPP = '24'
Push-Location Binaries/Release
try {
    python313 ../../source/tests/render_clouds.py cumulus --export
    python313 ../../source/tests/render_clouds.py sunset --export
} finally {
    Pop-Location
}
```

输出在 `Binaries/Release/test_output/clouds/`。默认宽高比 16∶9，可用
`CLOUD_HEIGHT` 指定高度。`daylight` 拉近到云底，`closeup` 查看小体积。
无参数时，同一个渲染器依次渲染带地面的 `sunny` 和 `overcast`。
切换到 `render_cloud_unbiased.py` 可检查随机散射路径，输出在
`test_output/cloud_unbiased/`。该路径方差较大，路径追踪器仍有 20 次迭代上限。

## 数据流

`render_clouds.py` 在匿名 USD 根层上创建相机、光源和 `UsdVol.Volume`。
把根层的 `identifier` 传给 `HydraRenderer` 时，C++ 会打开共享这份图层的
Stage。场景变化写在共享根层上，随后调用 `reset_accumulation()` 再采样。
两个 Stage 的 session layer 和相机状态各自独立。只有 `--export` 会导出场景。

云层采用 Y 向上、米制、世界坐标包围盒。保持 Volume 的变换为单位矩阵。
密度在 GPU 上求值，USD 只记录参数。每次 Hydra 通知云参数变化时，
`CloudVolumeImpl` 刷新 `VolumeDesc`。仅调整参数时复用 BLAS 和实例，
变更边界时重新构建 BLAS，切换积分器时更新命中组。

| Primvar | 调整效果 |
| --- | --- |
| `coverage` | 沿用阈值语义，越小云越多。先试 0.08 到 0.23 |
| `densityScale` | 最大消光系数，单位为每米。设为 0 可检查透过的天空 |
| `noiseFreq` | 包围盒各轴上的大轮廓频率。水平频率也影响云团分布 |
| `worleyFreq`、`detailErosion` | 调整小叶团尺度和边缘侵蚀强度 |
| `layerBottom`、`layerTop` | 包围盒内部的归一化高度范围 |
| `phaseG` | 控制相函数的方向性，建议从 0.7 起调 |

默认 `cloud` 用分层采样和三项衰减近似多次散射，用天空天顶方向的辐射
估算环境光。太阳光程只积当前云层的密度。需要检查随机散射时使用
`cloud_unbiased`。回归入口为 `python313 scripts/run_all_tests.py test_cloud_volume`。

## 场景组织的后续改进

视口的 `RuzinoEngine` 直接持有 Stage。几何节点的 `node_write_usd.cpp`
会把结果写入 modifier layer 或 Stage，随后 Hydra 通过场景索引获取变更。
高频变形场景值得先测量数组写入、Hydra 同步和 GPU 上传各自耗时。

建议用动态点集做第一个实验。保留 USD 中的稳定路径、材质关系、可见性和变换，
让运行时按 Stage 和 prim 路径持有带版本号的点缓冲。可以参考
`GridVolumeImpl` 对共享 GPU 缓冲的使用方式。在已有的
`Hd_RUZINO_SimSceneIndex` 上覆盖对应数据源，仅在版本变化时通知相关属性。
切换或删除 Stage 时释放对应缓冲，保存快照时再显式写回。当前场景索引仍透传
上游数据。这个实验应和现有写回路径做同帧图像对照，并检查删除、撤销和重开。
