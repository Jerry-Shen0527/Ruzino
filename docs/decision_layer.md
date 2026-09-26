# 决策层（决策节点族）：对象挂上"大脑"的第一个切片

> 这是"对象系统 ECS 化"路线的第三步切片（前两步：发现机制 notice 驱动化见
> `usd_decoupling.md` 与 `feature/ecs-object-system` 分支；系统调度列表化
> 暂缓——现有 tick 只有三个系统，调度器抽象暂无收益，等系统数量增长再引入）。
> 目标：让 prim 挂上一张节点图就能"按逻辑工作"——UE 行为树/蓝图的节点图版本。

## 组成

### 1. 玩法输入桥（GeomPayload 扩展）

`GeomPayload` 新增两个 POD 字段（`source/Editor/geometry/include/GCore/geom_payload.hpp`）：

- `glm::vec2 move_axis` — WASD 移动轴（x = 平移，D 为正；y = 前进，W 为正）
- `bool run_held`

填充点在 `animation.cpp` 的 `fill_input_snapshot()`（两处 payload 构造点共用）：
从 `Stage::get_input_state()` 读取快照，同一帧内所有 prim 图看到的值一致。
节点插件因此不需要依赖 input 模块。headless 驱动走
`stage_py.Stage.set_move_input()`（axis override，不被 `begin_frame` 清除）。

### 2. 决策节点族（`source/Editor/geometry_nodes/node_logic.cpp`）

| 节点 | 语义 |
|---|---|
| `fsm_state_machine` | 有限状态机。输入：`Next State`（目标状态名）、`Advance After (s)`（该状态最长停留，-1 = 永不自动切换）、`Jump`（立即切换）。输出：`State`（当前状态字符串）、`State Time`（当前状态内已过时间）、`Changed`（本帧是否发生切换/初始化）。初始状态固定 `idle`。 |
| `logic_switch_float` | 布尔门控：`Condition ? If True : If False`（float）。 |
| `input_move_axis` | 读 payload 输入快照：`Move X` / `Move Y` / `Run Held`。 |
| `output_move_intent` | 写图意图：把 `Move X/Y/Run` 写成 prim 上的 `character:intentMoveX/Y/Run` over-spec（modifier 层，每帧幂等重写）。**REQUIRED**——纯脑图没有几何输出，executor 的 compile 只执行 REQUIRED 分区（`node_exec_eager.cpp` 的 stable_partition），这是让无 zone 脑图跑起来的关键声明。 |

配套小改动：`value_string` 常量节点（`node_value.cpp`，与 int/float/bool 同款）；
`equal` 节点补 `std::string` 显式比较分支（`node_equal.cpp`，不依赖 meta_any
的隐式相等语义）。

## 跨帧状态的持久化语义（关键机制）

`fsm_state_machine` 的状态存在**per-node storage**（`Node::storage`，即
`params.get_storage<FSMStorage&>()`）：

- executor 与 Node 对象随 `WithDynamicLogicPrim` 跨帧存活 → 状态天然跨帧持久；
- 与仿真区反馈闭环用的同一通道（`node_exec_eager.cpp` 的 storage 搬运）；
- `has_storage = true` 要求结构体实现 `serialize()/deserialize()`
  （编译期检查），已实现——跨进程持久化目前仍受
  `Node::serialize` 不写 `storage_info` 的已知断链限制（见
  `docs/simulation_mechanism.md`），修复后 FSM 状态即可随图 JSON 落盘；
- `fsm_state_machine` 声明 `ALWAYS_DIRTY`：输入（常量）虽不变，每帧必须重算。

**注意**：`node_storage.cpp` 的 `storage_in/out` 命名存储是**进程级全局静态**
（所有 prim 共享），不要用作 per-prim 状态；per-prim 状态一律走 per-node
storage 或仿真区反馈。

## 典型接法（"大脑"图）

```
fsm_state_machine ──State──> equal.A     string("patrol") ──> equal.B
equal.Equal ──> logic_switch_float.Condition
float(0.1) ──> If True        float(0.0) ──> If False
logic_switch_float.Value ──> transform_geom."Translate X"（进仿真区累积）
```

决策（fsm + 比较 + 门控）输出一个"意图"标量/向量，接进普通几何节点；
跨帧累积仍由仿真区负责——决策与积分解耦，正是"行为树决定 MoveTo、
MovementComponent 负责执行"的分层。

## 角色"大脑"接入（brain-driven character）

一个 prim 同时带 `character:controller = true` 和一张含 `output_move_intent`
的脑图，角色就被脑图接管（`source/tests/test_character_brain.py`）：

```
Stage::tick 顺序（stage.cpp）：
  1. DynamicLogicComponent 循环（脑图 cook）
       fsm → equal → switch → output_move_intent
       → 在 modifier 层写 character:intentMoveX/Y/Run over-spec
  2. CharacterControllerSystem（身体）
       update_character 读 prim 上的 intent 属性（composed read，
       含 session 层 overs）
       → 存在则【完全取代】玩家输入（脑接管；意图是世界系，
         不做相机相对变换）
       → 不存在则回退玩家 move_axis（原有行为）
```

要点：

- **意图走 USD 属性而非内存通道**：脑图与角色系统通过 prim 的
  `character:intent*` 属性（modifier 层 over-spec）解耦——可持久化、可
  在编辑器里检视、和仿真区/角色姿势写法同一条非破坏路径。
- **覆盖语义**：属性存在即接管，玩家输入被完全压制（测试断言了
  idle 阶段玩家轴 (1,1) 不产生移动）。
- **幂等重写**：`SdfAttributeSpec::New` 对已存在 spec 会报
  "already exists"，节点先 `GetPropertyAtPath` + `RemoveProperty` 再建。
- tick 顺序是**先脑后身**（同一帧内意图即写即读，无帧延迟）。
- **玩法图走墙钟，不受时间轴门控**（`animation.cpp` 的
  `cooks_with_wall_clock`）：`should_simulate()`（render_time ≥ 累计时间）
  在交互式 app 里只有按空格播放/拖时间轴才打开——不豁免的话脑图只 cook
  一帧、角色永远站着（2026-09-26 交互首跑就撞了这个）。角色 prim 的图与
  CharacterControllerSystem 同钟（墙钟），时间轴累积类图（gridbox 仿真）
  保持门控不变。回归用例：
  `test_character_brain.py::test_brain_ticks_without_timeline`。

## Demo：多角色各挂不同脑图（`scripts/gen_character_brain_demo.py`）

一张棋盘场景四个 BOT，三种 FSM 脑图 + 一个玩家操控对照组：

| prim | 颜色 | 行为 | 脑图 |
|---|---|---|---|
| `/Player` | 蓝 | WASD 玩家操控（跟随相机目标） | 无——对照组 |
| `/Latecomer` | 橙 | 站 3 秒后以 1 m/s 向北走 | idle 3s → walk |
| `/Eastward` | 绿 | 站 1 秒后以 1.4 m/s 向东走 | idle 1s → go |
| `/Sprinter` | 红 | 站 1.5 秒后以 0.9×1.9 m/s 奔跑 | idle 1.5s → run |

脑图统一是 8 节点形状：`fsm → equal → logic_switch_float×2 + logic_switch_bool → output_move_intent`
（同形不同 socket 参数——"不同行为"就是不同参数的一张图）。生成脚本
`g.serialize()` 后直接把 `node_json` + `Animatable` 写进 prim（等价
`apply_to_stage` 的持久化部分，不需要 stage_py）。

```bash
python scripts/gen_character_brain_demo.py
Binaries/Release/Ruzino.exe Binaries/Release/demo_scenes/character_brain_demo.usda
```

回归测试 `source/tests/test_brain_demo_scene.py`：6 秒 headless tick 后按
`CHARACTERS` 规格表推导每个角色的期望位移（时序 − idle 时长 × 速度），
断言沿意图轴的位移、横向零漂移、玩家角色未动、intent over 已落层。
实测位移与理想值偏差 < 0.15 m（3.00/2.93、7.00/6.91、7.70/7.58）。

## 已知限制 / 下一步

1. FSM 是**单链**：一个节点一条 idle → next 的状态序列（`Next State` 是
   socket，可以动态接线实现分支）。多分支/优先级转移、`state_time` 阈值
   比较节点（`logic_greater`）、按状态选择向量输出的 `switch` 变体按需再补。
2. 初始状态硬编码 `"idle"`；如需自定义初始状态，加一个可选输入 socket。
3. 意图通道目前只有移动三项（Move X/Y/Run）；角色姿势/朝向意图、
   "看向目标"等按同一模式扩属性即可。
4. 端到端用例：`source/tests/test_fsm_nodes.py`（FSM 超时切换 + 输入桥）、
   `source/tests/test_character_brain.py`（脑接管角色 + 覆盖玩家输入）、
   `source/tests/test_brain_demo_scene.py`（多角色多脑图 demo 回归）。
