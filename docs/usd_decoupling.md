# USD 解耦总纲：ECS 引擎场景 + 独立渲染内核 + Hydra 可插拔

> 状态：**设计 + 实施总纲**（未整体实施；前置工作部分完成）。2026-09-26。
> 本文由四份文档融合而成（原文件已删除，避免多份口径漂移）：
> `engine_architecture.md`（引擎侧提案）、`renderer_hydra_decoupling.md`
> （渲染器侧可行性分析与 Phase 0–5）、`ECS_Architecture.md`（ECS 骨架现状，
> 其中过时/夸大部分已按代码修正）、`hydra2_migration.md`（Hydra 2.0 摄取
> 直读迁移日志，持久结论收进附录 B）。
>
> 单一任务：**引擎拥有自己的场景系统（ECS）与运行时热路径；渲染内核独立
> 于 Hydra；USD 降级为可插拔的文档/交换格式与离线前端。**

## 0. TL;DR

- **引擎侧**：现状 Stage = USD 包装器、每帧两次全场景 Traverse、仿真/玩法
  每帧写 USD session layer。目标：ECS 是运行时唯一权威，USD 只在
  load/save 边界出现（import 全组合语义求解、export 无损）。
- **渲染器侧**：解耦可行性远高于典型 Hydra 渲染器——**约 70% 代码（渲染
  内核）今天就不依赖 Hydra**，GPU 数据面（SceneArray/DeviceMemoryPool/
  slang 共享结构）完全无 pxr。解耦的本质不是重写渲染器，而是**把"Hydra 是
  唯一场景来源"改成"Hydra 是来源之一"**，再补一个自有帧驱动循环。
- **不建议彻底抛弃 USD**：产品形态（Stage、geometry nodes、USD 互操作）
  建立在 USD 数据模型上。收益在于：引擎/内核可作为独立库复用，甩掉
  `UsdImagingGLEngine + HgiGL` 驱动链（离线路径诸多 workaround 的来源）。
- **两个方案是同一件事的两面**：引擎提案的 P0/P2（SceneStore、Render
  Bridge）就是渲染器方案的 Phase 2；渲染器方案的 Phase 1/3/4/5 是引擎
  提案未覆盖的渲染器内部工作。本文以统一阶段 U0–U8 编排（§5）。

## 1. 目标与非目标

**目标**

1. **引擎核心简洁干净**：自有内部场景系统（ECS），运行时热路径（仿真、
   玩法、渲染同步）零 USD 依赖、零每帧 Traverse。
2. **USD 一等公民 I/O**：加载 = 全组合语义（reference/payload/variant/
   inherit）求解后导入；导出 = 无损（delta）与自包含（flatten）两种
   profile，覆盖全系 USD 数据。
3. **渲染双模**：交互式 = 引擎与渲染器直连（不经 Hydra、不经 USD 序列化）；
   离线 headless = 渲染器直读 USD 文件（Hydra 适配器）。
4. **渲染内核独立**：终态 0 pxr 链接，Hydra 适配器降级为可插拔 USD 前端。

**非目标（v1）**

- 不重写编辑器的 USD 非破坏编辑流（modifier/session layer 仍是文档模型）。
- 不在引擎内实现 USD 组合引擎——组合求解交给 OpenUSD，import 时完成。
- 不做多进程/跨机渲染——接口按可分离设计，v1 同进程。

## 2. 现状诊断

### 2.1 引擎侧

| 现状 | 问题 |
|---|---|
| `Stage` 本质是 USD 包装器：持有 `UsdStageRefPtr`，entt registry 只是影子 | 引擎没有自己的场景数据；"对象系统"=USD prim |
| `Stage::tick` 每帧全场景 `Traverse()` 发现 Animatable/character | O(N) 每帧，两套平行的 entity 映射 |
| 仿真/玩法每帧写 USD session/modifier layer，靠 USD change processing 传播 | 热路径付 USD authoring + notice 全价 |
| ECS 骨架已落地但名存实亡：组件清单（UsdPrim/Animation/Geometry/Material/Physics桩/Dirty + tags）与 StageListener 回调链可用；`AnimationComponent` 生产从未填充，Physics/SceneQuerySystem 是空桩 | 框架在、数据主权不在 |
| 已在 `feature/ecs-object-system` 分支落地（已提交，见 §9）：notice 驱动发现（`DynamicLogicComponent`）+ 决策层节点族（FSM/门控/输入桥，`decision_layer.md`） | 待合并回 main |

### 2.2 渲染器侧（耦合三层分布）

度量：`source/Runtime/renderer/` 约 105 个非 shader C++ 文件；"数据模型
引用"= pxr USD/Hydra 类型（VtValue/SdfPath/Hd*），"数学引用"= Gf*。

| 层 | 占比 | 内容 |
|---|---|---|
| **Tier 0 渲染内核（pxr 为零）** | ~70% | 节点图执行器（`node_exec_eager_render`）、GPU 场景表（`SceneTypes.slang` + `DeviceMemoryPool`/`SceneArray`）、TLAS、bindless 描述符、MaterialX→Slang 生成器全家（29 文件）、天空/灯光结构、RHI（pxr 仅 3 处且全有边界）。30+ 渲染节点无一调用 Hd* 执行 API；`test_render_nodes_registry.py` 证明这层独立可运行 |
| **Tier 1 浅耦合** | ~10% | 仅 Gf 数学类型 + 个别 token：17/32 节点的 pxr include 全是 Gf 作值类型；结构性 token 仅 2 处；`USING_PXR_MATH_TYPES` 宏把 Gf 传进所有节点（自有 `Ruzino::math` 已存在） |
| **Tier 2 深耦合** | ~20%（~30 文件） | Hydra 插件骨架、摄取直读（`hydra2Ingest` 1371 行，31 pxr include，最深）、rprim/sprim `Sync()` 双路拉值（直读→delegate 回退）、网格料理（`HdMeshTopology/HdMeshUtil` + OpenSubdiv）、材质翻译（`hdMtlxFast` = pxr HdMtlx fork）、Python 驱动（`UsdImagingGLEngine`） |

**帧流程（现状）**：仓库没有自定义 HdEngine/HdTask——整个循环借用 stock
`UsdImagingGLEngine`：`Render → HdRenderIndex::SyncAll（Sync 写 GPU 池 +
递增版本号）→ Hdx task → RenderPass(67 行逻辑) → HdRenderThread →
Hd_RUZINO_Renderer::Render（轮询版本号 → 跑节点图 → 提取 AOV）`。

### 2.3 对解耦有利的五个关键事实（渲染器侧）

1. **GPU 数据面完全无 USD**：渲染节点消费的一切定义在 pxr-free 的 slang
   共享结构里；Gf 矩阵只在跨界处 memcpy（位兼容）。
2. **执行阶段已与 Hydra 脏位机制平行**：`renderer.cpp` 靠轮询自己的整数
   版本号 + `RenderGlobalPayload::SceneDirtyBits` 工作，从不读 Hydra dirty
   bits、渲染时从不遍历 HdRenderIndex——**独立渲染器需要的同步协议雏形
   已在运转**。
3. **执行驱动薄**：RenderPass 全部职责 ≈ 67 行；`Hd_RUZINO_Renderer` 是
   无 Hydra 基类的普通类。
4. **越狱通道已存在**：`GetRendererSetting` 直接以 VtValue 外带 nvrhi
   纹理/指针，widget 和 Python 直接消费；AOV/输出管道事实上已大半绕开
   Hydra。
5. **非 Hydra 数据源喂渲染器不是理论**：几何节点的 zero-copy grid-field
   通道已在跑。

另有死耦合可直接删：从不递增的 `_sceneVersion` 门、恒 false 的
`nodetree_modified()`、被忽略的 renderTags、3 个死 include。

### 2.4 Hydra 实际提供了什么（= 解耦需要补齐的清单）

| Hydra 职责 | 现状 | 替代难度 |
|---|---|---|
| 场景数据源 + 变化通知 | 集中在 `hydra2Ingest` 单文件——相当于一份完整的"渲染器需要什么数据"规格书 | **中**（U2） |
| 帧调度（SyncAll→Hdx→RenderThread） | 零自定义；RenderPass 67 行 | **小**（U5） |
| 网格料理（三角化/邻接/平滑法线/细分） | OpenSubdiv 独立可用，pxr 封装是薄壳 | **中**（U7） |
| 材质网络翻译（HdMaterialNetwork2→MaterialX） | 生成器本体 pxr-free；`UsdPreviewSurface.slang` 求值器已存在 | **中**（U7；与引擎侧材质决策 C 对齐） |
| 纹理/资产 IO（HioImage/ArResolver/SdfAssetPath） | ~6 处调用点 | **小**（U7） |
| 数学库 Gf | 自有 `Ruzino::math` 已存在 | **小**（U1） |
| AOV/输出（HdRenderBuffer） | 已大半绕开 | **小**（U5） |
| 插件发现（plugInfo/HdRendererPluginRegistry） | 仅入口 | **小**（U8） |

## 3. 目标架构：三个数据平面

```
┌─────────────────────── 文档平面（冷路径） ──────────────────────────┐
│   .usd 文件 ⇄ [USD I/O] ⇄ (import: 组合求解→ECS)                   │
│                     ⇄ (export: ECS→author, delta/flatten/bake)     │
└───────────────────────────────┬─────────────────────────────────────┘
                                │ 仅在 load/save 边界
┌─────────────────────── 运行时平面（热路径，交互） ──────────────────▼─────┐
│  input ──▶ Engine Core ──▶ FrameDirtySet ──▶ Render Bridge ──▶ Renderer │
│            ECS 场景(entt)                   ECS→RzSceneSink   内核      │
│            systems pipeline                 （U2 契约）      + render   │
│            (仿真图/玩法/变换)                                 graph     │
└──────────────────────────────────────────────────────────┬──────────────┘
                                                           │ 同一场景表
┌─────────────────────── 离线平面（headless） ──────────────▼───────────────┐
│  .usd ──▶ Hydra Adapter（renderDelegate/Sync/hydra2Ingest，可插拔）──▶内核│
│           （引擎不链接；时间轴来自 USD time samples / baked 数据）        │
└────────────────────────────────────────────────────────────────────────────┘
```

一句话：**ECS 是运行时唯一权威，USD 是文档与交换格式；渲染内核自有场景表
（SceneStore），拥有两个对等的摄取前端——ECS Bridge（交互）与 Hydra
Adapter（离线）。**

## 4. 关键设计决策

### D1 数据主权倒置：ECS 为运行时唯一真相，USD 为文档

- **运行时只写 ECS**：play/sim 期间禁止 author USD。
- **USD 只在边界出现**：import（打开/进入 play）与 export（保存/发布）。
- **编辑态不变**：modifier stack 非破坏编辑仍是 USD 文档流；「进入
  play/sim = import 到 ECS」「退出 = 丢弃或显式导出」。

### D2 引擎原生域 + 对称翻译器注册表

引擎不在 ECS 里重造 USD 全部语义；定义原生域，其余走 passthrough：

- **原生域组件（v1）**：`Xform`（local matrix + parent entity，world 级联）、
  `Geometry`（复用 GCore `Geometry`：Mesh/Points/Curve/Instancer，与节点
  socket 同源零翻译）、`MaterialBinding` / `Light` / `Camera`、
  `DynamicLogic`（节点图驱动器，决策层节点族已落地）、
  `CharacterController`、`DirtyFlags`（按域分位）+ tags、entity↔稳定路径。
  行为输入通道沿用 GeomPayload 输入快照模式（move_axis/run_held）。
- **翻译器注册表**：每域一对 `Reader(UsdPrim→components)` /
  `Author(components→SdfLayer)`；未注册 schema 走 passthrough。
- **include 级边界**：引擎核心只许 `pxr/base/gf`（数学）；`Usd*` 只在
  USD I/O 层；`Hd*` 只在 Hydra Adapter。渲染内核（Tier 0）0 pxr 是同一
  规则的渲染器侧表述。

### D3 无损策略：三层保真 + 两种导出 profile + bake

1. **delta 导出（默认 save）**：原始 layer 栈一字节不动，引擎改动写成新
   opinion layer（现有 modifier/session 机制延伸）。**构造性无损**。
2. **flatten 导出（publish/交换）**：组合求解后自包含单文件；组合结构被
   烘焙（明示的固有损失），全部求值后的值完整。
3. **引擎原生数据**（节点图/仿真状态/决策层 FSM）：按 `node_json` 属性
   模式序列化，两种 profile 都能往返，headless 渲染器自然忽略。
- passthrough：import 时未识别的 prim/属性保留原始 spec，export 原样重发。
- **bake（已决策 B）**：play 态动态结果（姿态/仿真几何）全时间轴烘焙为
  时间采样；离线渲染器回放采样，不需要引擎执行逻辑。缓解项（进度反馈、
  体积预估、帧范围裁剪高级选项）见 §9。

### D4 渲染契约：SceneStore 为汇聚点，两个对等前端

- **前端 1 — ECS Bridge（交互）**：消费 FrameDirtySet，把 ECS 增量写入
  SceneStore population API（即渲染器方案的 `RzSceneSink`，U2 产出）。
  句柄生命周期对齐 SceneArray RAII 语义。
- **前端 2 — Hydra Adapter（离线）**：现有 renderDelegate/Sync/
  hydra2Ingest 路径，定位从"渲染器的脊柱"降级为"离线 USD 文件摄取适配器"。
- **契约四层**：静态资源声明（几何/材质/灯原型）→ 实例级（transform/
  visibility/绑定）→ 帧级（camera/time/参数）→ 生命周期（增删改 + RAII）。
- **变化跟踪语义是唯一需要正经设计的部分**：脏位粒度、嵌套 instancer、
  geomSubset 面级材质路由要在契约里显式表达。`hydra2Ingest` 的 reader
  清单是现成的接口草稿。

### D5 模块边界与落点

| 模块 | 职责 | include 规则 | 落点 |
|---|---|---|---|
| engine core | ECS 场景 + systems 管线 | 只许 `pxr/base/gf` | **`stage` 原地演化**（已决策）：USD I/O 与引擎核心在 stage 内部分层 |
| USD I/O | 翻译器注册表、import/export/passthrough/bake | `Usd*` 许可，`Hd*` 禁止 | stage 内子层（如 `stage/usd_io/`），体量大了再独立 |
| Render Bridge | ECS→SceneStore 增量同步 | engine 头 + RzSceneSink 头 | 新 `source/Runtime/render_bridge`（薄） |
| 渲染内核 | 节点图 + GPU 场景表 + 帧驱动 | **0 pxr**（Tier 0 扩大到全部） | renderer 现有结构（Phase 1 剥离） |
| Hydra Adapter | USD 文件→SceneStore | `Hd*` 许可 | 独立 `hd_RUZINO_bridge` 目标（U8） |
| Editor | 组合根 | 全部许可 | 现有 |

### D6 帧循环与脏同步（交互模式）

```
input.begin_frame()
engine.tick(dt):                    # systems 只写 ECS
    DynamicLogic 图求值 → ECS Geometry/Xform
    CharacterController / (未来 physics)
    world-transform 级联（父脏则子脏）
    FrameDirtySet（entt 信号 + DirtyFlags）
bridge.sync(FrameDirtySet)          # → RzSceneSink（增量、按域分桶）
renderer.render(camera, dt) → present   # 相机属引擎侧，每帧传值
```

- 性能门禁：play 循环 USD API 调用数为零（断言 + profiling），替代现状的
  Traverse + authoring + notice 风暴。
- 离线模式：`UsdStage::Open` → Hydra population → Sync → 逐帧渲染；
  时间轴来自 USD 采样/baked。

### D7 双模一致性（parity 门）

同一场景，交互 Bridge 渲染 vs 导出后 Hydra 渲染，图像在容差内一致——
保证两条路径不漂移的可测试契约。已知例外：instancer 渲染有跨进程不确定性
bug（prototype geometryID 随 Sync 顺序变化，图像互差 ~0.11），该路径修复
前用统计断言（见附录 B 红线）。

## 5. 统一路线图 U0–U8

两份原提案的阶段映射为一条时间线（可并行项标注）：

| 阶段 | 内容 | 量级 | 依赖/并行 | 验收 |
|---|---|---|---|---|
| **U0 死耦合清理** | 删 `_sceneVersion` 门、3 死 include、恒 false 分支 | 半天 | 立即可做 | 现有渲染回归不回归 |
| **U1 渲染内核 0 pxr** | `RenderGlobalPayload` 去类型化（MaterialHandle/CameraData/LightHandle）、`USING_PXR_MATH_TYPES`→`Ruzino::math`、token 比较→本地枚举、`renderTLAS.h` 去传递 include、节点 DLL 不再链 `usd_ms` | 1–2 周 | 与 U2 设计并行；机械替换 | 节点模块不链 usd_ms；registry 测试 + ~25 渲染回归绿 |
| **U2 场景摄入契约** | rprim Sync 切开：Hydra 读值留 adapter，写池/建 BLAS/版本号抽成 pxr-free 的 `RzSceneSink`；**变化跟踪语义显式设计**（脏位粒度/嵌套 instancer/geomSubset 路由） | 2–4 周（核心设计） | 前置 = SceneStore 重构（进行中） | 视口双跑可切数据源 |
| **U3 引擎 ECS 场景** | stage 原地演化：ECS 场景/管线/importer v1（Xform/Geometry/Light/Camera）；并入 feature 分支成果（notice 发现 + 决策层）；character 迁入 | — | 与 U1/U2 并行 | `test_character_walk` 跑 ECS 场景，tick 零 Traverse |
| **U4 Bridge 双跑** | ECS Bridge = RzSceneSink 的第二个 Provider；视口双跑 | — | 需 U2+U3 | parity 测试 + play 循环零 USD 断言 |
| **U5 自有帧驱动** | `RzEngine` 循环替代 UsdImagingGLEngine+Hdx+HdRenderThread；`VulkanColorAov` 越狱通道正式化为 `AovRegistry`；Python 直连绑定（雏形已有） | ~1 周 | 需 U1 | headless 不创建 HgiGL、不加载 UsdImagingGLEngine |
| **U6 USD I/O 强化** | exporter delta/flatten/bake + passthrough 重发 + round-trip 测试套件 | — | 与 U4/U5 并行 | demo 场景全集无损往返 |
| **U7 残留 pxr 工具替换** | 三角化/细分改建在裸数组+OpenSubdiv；纹理 IO 换 stb/DirectXTex；`hdMtlxFast` 内联 3 处帮助函数；PreviewSurface 翻译走自有参数映射；callables 通道（与引擎材质决策 C 对齐） | 按需分摊 | 每项独立可拖 | 各项独立验收 |
| **U8 终态** | Hydra 适配器整体搬进独立 `hd_RUZINO_bridge` 目标（主渲染库 zero-pxr，用 USD 时装桥）；play 期间零 USD 写入，save 时 authoring 回 USD | ~1 周 + P4 工作 | 需 U1–U6 | headless/交互双绿；帧时间不回归 |

关键判断：**U1 完成即已在架构上独立**（节点层与 Hydra 无类型/无链接
关系）；U2–U5 让它真正脱离 `UsdImagingGLEngine` 运行；U6–U8 是收尾。

## 6. USD 覆盖率表（引擎 import/export v1）

| USD 概念 | 引擎处理 | delta 导出 | flatten 导出 |
|---|---|---|---|
| Xform 层级 | `Xform` 组件（matrix op 约定） | 无损 | 无损 |
| Mesh/Points/Curve/PointInstancer | `Geometry` 组件（GCore） | 无损 | 无损 |
| 组合 arcs（ref/payload/variant/inherit/specializes） | import 时求解 | 无损（原层不动） | 烘焙（结构损失，明示） |
| time samples（非仿真动画） | 采样导入/按时间重读 | 无损 | 无损 |
| UsdShade 材质网络 | 全保真路线（已决策 C）：PreviewSurface 全量 + MaterialX + callables，分步落地；未覆盖期间 passthrough | 无损 | spec 拷贝 |
| 灯光/相机（含 HosekWilkieSky 等自定义） | `Light`/`Camera` + 参数透传 | 无损 | 无损 |
| visibility/purpose | `Renderable` tags + 过滤 | 无损 | 无损 |
| 未识别 primvars/自定义 schema/元数据 | passthrough | 无损 | spec 拷贝 |
| 引擎节点图/仿真状态/FSM | `DynamicLogic`，`node_json` 属性序列化 | 无损 | 无损 |
| play 态动态结果 | bake 全时间轴（已决策 B；帧范围裁剪为高级选项） | bake | bake |

## 7. 测试与质量门

- **round-trip 套件**（U6）：import→export→import 组件级比较，覆盖 demo
  场景全集 + 构造边界场景（深层组合、变体、未识别 schema、时间采样）。
- **parity 渲染**（U4 起常驻）：Bridge vs Hydra 出图容差比较；instancer
  场景统计断言（已知不确定性 bug，修复后升级为像素级）。
- **性能断言**：play 循环 USD 调用计数=0；RZ_NODE_PROFILE 帧时间对比基线。
- **渲染回归红线**：现有 ~25 个渲染测试全程不回归；改哪类 prim 重验哪类
  （历史血泪清单见附录 B）。

## 8. 风险

| 风险 | 评估与缓解 |
|---|---|
| **变化跟踪语义**（U2 唯一需要正经设计的部分） | 脏位粒度、嵌套 instancer、geomSubset 面级材质路由要在 RzSceneSink 契约里重新表达。利好：版本号机制已在运转、simSceneIndex 已在观察 notices、hydra2Ingest reader 清单是现成草稿 |
| **材质双路径** | MaterialX 路径解耦容易（生成器独立）；PreviewSurface 求值器已存在；**callables 通道已决策纳入（C）**，是渲染器侧 U7 与引擎侧 v1 的交汇点，工作量最大，分步落地 + passthrough 兜底 |
| **双表示一致性漂移**（ECS vs USD 文档） | 单向写规则（运行时只写 ECS、文档只经 exporter 写）+ round-trip 门禁 |
| **旧 `Stage` API 面广**（编辑器大量调用） | U3 提供垫片（Stage 外观、内部转发），按调用方逐步迁移 |
| **视口 Hydra-only 能力**（selection/inspect 等） | U4 双跑期盘点，Bridge 需要对应物 |
| **测试迁移** | 现有渲染测试全部经 HydraRenderer 驱动；U5 起逐步双模，parity 保底 |

## 9. 已决策记录

- 2026-09-26：**engine 场景模块落点 = `stage` 原地演化**（不新建
  `source/Runtime/engine`；stage 内部分层，include 边界照旧）。
- 2026-09-26：**ECS worktree 成果已提交**（`feature/ecs-object-system`：
  根仓 8806ea09 notice 驱动发现、a935f917 决策层；geometry 子模块
  9827ad2）。合并回 main 时机待定。
- 2026-09-26：**材质翻译目标 = 全保真路线（C）**：PreviewSurface 全量 +
  MaterialX + callables/`shader_path` 通道；分步落地，callables 是 v1
  承诺范围。
- 2026-09-26：**离线渲染用途 = 最终出图 + 调试中间帧**（正确性优先的
  出图路径 + 快速调试帧路径并存）。
- 2026-09-26：**bake 默认 = 全时间轴（B）**：play 多久烘多久；缓解项
  （进度反馈、体积预估、帧范围裁剪高级选项）后续按需加。
- 2026-09-26（隐含自渲染器提案，与 Q-C 建议一致）：**终态 Hydra 适配器
  保留为可插拔前端**（U8），不彻底删除。

## 10. 开放问题

1. **Q-C：交互视口 Hydra 路径的最终去留**。U4 双跑期默认 Bridge 后，
   Hydra 交互通道是彻底退役还是保留为 `--viewport-feed=hydra` 调试开关？
   建议：保留（成本低、parity 常驻可用）；U4 双跑拿到对照数据后正式定。
2. **Track B（SimSceneIndex `/RuzinoSim` 注入）的取舍**：Bridge 落地后
   交互路径不再需要它；headless 侧是否保留为 USD-native 场景合成的调试
   通道？与渲染器 agent 共同定夺（原 hydra2_migration 的 Track B 计划与
   渲染器提案 §0 的结论存在口径差，本文以"Bridge 取代交互路径"为准）。
3. **callables 翻译通道的接口设计**（材质决策 C 的落地形式）：与渲染器
   侧着色器入口设计强耦合，U7 前需联合对齐。

## 附录 A — 渲染器逐文件耦合度量（pxr include / 数据模型 dm / 数学 math）

30 个核心文件（`source/Runtime/renderer/source/` 前缀省略）：

| 文件 | pxr include | dm | math | 备注 |
|---|---|---|---|---|
| `hydra2Ingest.cpp` | 31 | 170 | 43 | 全仓最深；单文件集中（= RzSceneSink 接口草稿） |
| `renderDelegate.cpp` | — | 73 | 3 | 接口 + 设置/AOV 描述 |
| `light.cpp` | 8 | 91 | 63 | 最重 math 交叉 |
| `geometries/mesh.cpp` | 5 | 92 | 19 | HdMeshUtil/HdSmoothNormals |
| `material/hdMtlxFast.cpp` | 16 | 67 | 0 | pxr HdMtlx fork |
| `material/materialX.cpp` | 1 | 42 | 16 | |
| `geometries/points.cpp` | 1 | 36 | 5 | |
| `instancer.cpp` | 9 | 39 | 41 | instancer 旋转解码 |
| `material/material.cpp` | 8 | 15 | 0 | 网络格式转换 |
| `renderer.cpp` | 0 | **0** | 2 | 内核本体，唯一 dm=0 的协议层文件 |
| `renderPass.cpp` | — | 1 | 7 | 67 行逻辑 |
| `camera.cpp` | 5 | 2 | 8 | |
| `geometries/volume.cpp` | 1 | 15 | 7 | |
| `renderTLAS.{h,cpp}` | **0** | **0** | **0** | GPU 场景集合，唯一完全干净的缝合点（header 需去传递 include） |
| `material/MaterialX/**`（29 文件） | **0** | **0** | **0** | Slang 生成器全家 |
| `node_exec_eager_render.{hpp,cpp}` | **0** | **0** | **0** | 执行器 |
| `DescriptorTableManager.*`、`internal/memory/**`、`sky/**` | **0** | **0** | **0** | |

其余 rprim 头（mesh/points/volume/instancer/light/camera/material/
renderBuffer .h）均在类接口暴露 pxr 类型——Tier 2 传播源，U1/U2 改造对象。

链接层面：`hd_RUZINO` DLL 链 `usd_ms`；**每个渲染节点 = 独立 MODULE DLL
且 `DEP_LIBS usd_ms RHI hd_RUZINO`**（U1 的 CMake 改动面）；`hd_RUZINO_py`
单独目标；RHI 条件链接 usd_ms（宏守卫）。

## 附录 B — Hydra 2.0 迁移沉淀（持久结论与红线）

来自原 hydra2_migration.md（M1/M2 + SDK 26.08 转正均已完成，22/22 绿）：

**已完成且仍然有效的事实**：
- hd_RUZINO 经 scene index 链挂点参与（`simSceneIndex` passthrough 观察者
  + `sceneIndexPlugin` 自注册）；摄取面全部直读 data source
  （primvar/light/volumeField/xform/材质绑定/拓扑含 GeomSubsets/visibility/
  instanceIndices/材质网络），legacy delegate 仅剩相机兜底。
- A/B 像素级对照通过后 `RZ_HYDRA2_PREFER_LEGACY` 门已移除；geomSubset
  扫描提示集、类型防御日志等复核改进已落地。
- SDK 现为 OpenUSD 26.08（`configure.py` openusd_version）；Debug/Release
  双变体可用。

**渲染回归红线**（改哪类 prim 重验哪类）：MaterialX static document
污染、相机垂直翻转（up 行取反）、shader-path callable、slang `register()`
注解、`RefCountPtr::operator&` 陷阱（见
`docs/nvrhi_refcountptr_pitfall.md`）、`config:*` 属性的 `__ruzino_dirty`
通知 workaround（ruzino_engine.cpp）、三个非标准 GetRenderSetting 逃生口
（`RenderNodeSystem`/`HdRuzinoRenderParam`/`VulkanColorAov[:name]`——U5
正式化为 AovRegistry 时保持行为或明确迁移）。

**SDK/运行时陷阱**（换 SDK 或隔离构建时必读）：
- `usd/` 插件资源目录必须与 usd_ms.dll 同版本，混版产生 schema 冲突/
  "type information incomplete"。
- 26.08 Hybrid 排序策略下，scene index 插件的 C++ 注册与 plugInfo JSON
  声明（`loadWithRenderer`）**缺一不可**，纯 C++ 注册被静默丢弃。
- 换 SDK 前缀必须 `ninja -t clean` 全量重编（mtime 不变导致新旧 obj 混链）。
- 隔离 SDK 构建必须 `-SdkFolder` + `-OutBinaryDir` 配对，防 Binaries ABI
  混态（build_devshell.ps1 已强制）。

**残余未闭环**：pxr Python 绑定在 26.08 布局下 `import pxr` 的 DLL 解析
（不阻塞 nanobind 直链路径）；交互视口（Ruzino.exe）人工冒烟。

**已知渲染 bug**（与本任务相关）：instancer 渲染跨进程不确定——prototype
geometryID 随 rprim Sync 顺序变化，同场景图像互差最大 ~0.11；像素级断言
在该路径修复前不可用。

## 附录 C — 相关机制文档（保持独立，不在本簇内）

- `docs/simulation_mechanism.md` — 仿真区跨帧机制（现状热路径的 USD 耦合
  机制细节；U3/U8 改造的对象）。
- `docs/modifier_architecture.md` — 非破坏 modifier 架构（编辑态文档模型，
  D1 保留）。注意：其部分数据结构命名与代码有偏差，使用时以代码为准。
- `docs/material_pipeline.md` — 材质管线现状（U7 材质工作的基础）。
- `docs/decision_layer.md`（feature/ecs-object-system 分支）— 决策层节点族。
- `docs/character_walk_demo.md` — 玩法层现状用例（session layer 写入模式的
  实例，U3 迁移对象）。
