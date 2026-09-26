# Git Worktree 工作流：大改动的隔离开发

> **结论先行**：会波及多文件/多模块的大改动（如 ECS 化、渲染管线重构）应开独立
> git worktree 进行，编译、测试全部在 worktree 内完成。`build/`、`Binaries/`、
> 源码工作区三重隔离，天然满足 `docs/multi_agent_collaboration.md` 的构建互斥
> 规则，主仓库工作区保持干净、其他 agent 不受影响。

## 为什么大改动要开 worktree

1. **构建互斥的根治**：协作规则要求"重编译前确认没有其他 agent 在跑 ninja"，
   因为并发构建互踩 `build/` 与 `Binaries/`。worktree 的构建目录和产物目录
   完全独立，两个 worktree 可以并行编译（只剩 CPU/内存竞争，不是正确性问题）。
2. **改动可整体废弃**：大改动中途发现方向不对，直接
   `git worktree remove` 一走了之，主仓库毫无痕迹。
3. **基线与改动的清晰边界**：worktree 先跑一次全量基线编译（绿），再动代码。
   之后任何编译错误都100%是自己的代码问题，不浪费排查时间。
4. **长命分支不怕主仓库漂移**：主仓库继续合入其他 agent 的提交，worktree
   里的分支按自己的节奏走，定期 `git merge main` 跟进。

## 标准开设流程（本仓库）

```bash
# 1. 创建 worktree + 分支（路径放主仓库旁边，同级目录）
git worktree add -b feature/<name> "C:/Users/Jerry/WorkSpace/Ruzino-<name>" main

# 2. SDK 联接（见下文"SDK 复用"，免管理员权限，零复制）
pwsh -NoProfile -Command "New-Item -ItemType Junction \
  -Path 'C:/Users/Jerry/WorkSpace/Ruzino-<name>/SDK' \
  -Target 'C:/Users/Jerry/WorkSpace/Ruzino/SDK'"

# 3. 子模块初始化（含嵌套子模块；可能需要第 4 步补救）
cd "C:/Users/Jerry/WorkSpace/Ruzino-<name>"
git submodule update --init --recursive

# 4. 校验：任何带 + / - 前缀的行都是问题
git submodule status | grep -E "^\+|^-"   # 无输出 = 全部就位

# 5. 全量基线编译（自动配置 + 构建，约 ?? 分钟）
pwsh -NoProfile -File scripts/build_devshell.ps1 -MachineReadable \
  -LogFile build/_baseline_build.log
# 成功标志：日志尾部 BUILDEXIT=0，且 Binaries/Release/ 出现 *_test.exe

# 6. 日常增量编译（同主仓库）
pwsh -NoProfile -File scripts/build_devshell.ps1
```

### SDK 复用：目录联接（junction），不要复制

`SDK/`（约 98GB：OpenUSD、Python 3.13、slang、d3d12 Agility、embree）不入库，
根 `CMakeLists.txt` 全部用 `${CMAKE_CURRENT_SOURCE_DIR}/SDK/...` 相对路径引用。
所以 worktree 里只需让 `SDK` 路径存在：

- **Windows 目录联接**（`New-Item -ItemType Junction`）免管理员权限、零复制、
  主仓库 SDK 更新（如换 `SDK/OpenUSD/Release` 内容）对所有 worktree 立即生效。
- CMake 缓存里的 `Python3_ROOT_DIR` 等会解析成 worktree 自己的路径
  （`Ruzino-<name>/SDK/python`），穿过联接指向同一份真实文件。
- **不要**复制 SDK（98GB），**不要**用 `mklink /D` 符号链接（需要管理员或
  开发者模式，junction 不需要）。
- Linux（如适用）用软链接 `ln -s` 即可，同类思路。

### 子模块的"本地提交陷阱"（本次踩过的坑）

**症状**：`git submodule update --init --recursive` exit 0，但 configure 报
`Cannot find rznode/AddLibrary.cmake`；`git submodule status` 出现 `+` 前缀
（签出提交 ≠ 记录提交），日志里有
`fatal: remote error: upload-pack: not our ref <sha>`。

**原因**：主仓库的嵌套子模块（`source/Core/rznode`、`source/Editor/geometry`、
`source/Editor/rzpython/ext/asio`）停留在**只存在于本地的提交**上——通常是
游离 HEAD（`git submodule status` 描述如 `heads/main-2-gd21151c`）或未推送的
分支。worktree 里初始化子模块时会**从远端重新克隆**，远端没有这些提交，于是
签出到了远端默认分支（更糟：比记录提交新，静默不匹配）。

**修复**：从主仓库的本地子模块仓库显式 fetch 记录提交（含游离 HEAD）：

```bash
WT="C:/Users/Jerry/WorkSpace/Ruzino-<name>"; MAIN="C:/Users/Jerry/WorkSpace/Ruzino"
for p in source/Core/rznode source/Editor/geometry source/Editor/rzpython/ext/asio; do
  sha=$(git -C "$MAIN" ls-tree HEAD "$p" | awk '{print $3}')
  git -C "$WT/$p" fetch "$MAIN/$p" HEAD
  git -C "$WT/$p" fetch "$MAIN/$p" "$sha"
  git -C "$WT/$p" checkout -q "$sha"
done
# 回到 worktree 根补齐嵌套子模块，再校验
cd "$WT" && git submodule update --init --recursive
git submodule status | grep -E "^\+|^-"   # 无输出 = 修复完成
```

要点：
- 只 fetch 分支不够——记录提交若是游离 HEAD，不在任何分支尖上，必须显式
  `fetch <path> HEAD`（或直接 fetch 该 SHA）。
- 修复只动 worktree 私有的子模块克隆（`.git/worktrees/<name>/modules/`），
  **不污染**主仓库的 `.git/config`（submodule URL 配置是跨 worktree 共享的，
  别用改 config 的方式修）。
- 修完必须重新 `submodule update --init --recursive` 补嵌套层（如 rznode 的
  `ext/entt`），然后 `git submodule status` 校验。

## 编译与测试注意事项

- **用 `build_devshell.ps1 -MachineReadable -LogFile`**：日志落盘 +
  `BUILDEXIT=<code>` 机器可读行，后台/agent 场景专用（AGENTS.md 已有记载）。
- **exit 0 ≠ 构建成功**：本次实际踩坑——配置阶段失败，但因为外层命令接了
  `| tail`，后台任务仍报 exit 0。验证三件套：日志尾部 `BUILDEXIT=0`、
  `Binaries/Release/` 产物存在、（必要时）跑一个最小 target。
- **基线编译期间不要改任何参与编译的文件**（C++/CMake/shader）：ninja 按调度
  顺序读盘，改早了会把改动混进"基线"，出问题分不清是环境还是代码。文档、
  脚本、`docs/*.md` 随便动。
- **新 worktree 必须先灌运行时依赖再编译**（本次踩坑）：主仓库的
  `Binaries/Release/` 里除了构建产物，还躺着一整套第三方运行时（OpenUSD、
  MaterialX、OpenColorIO、OpenImageIO、slang/dxc/embree/d3d12、pxr Python
  绑定……共 ~800 项），它们是 `configure.py` 从 `SDK/` 拷进去的，**不属于
  构建系统**。缺了它们，构建后期 nanobind 的 `stubgen.py` 生成 `.pyi` 时
  会因 `import` 失败而挂掉（`DLL load failed while importing RHI_py`），
  报错完全看不出是缺依赖。补齐命令（在 worktree 根执行，cwd 决定目标）：
  ```bash
  # 注意必须用 SDK 自带 python：configure.py 顶层 import requests/tqdm，
  # scoop 的 python313 没有这两个包（系统 python 3.12 也没有）
  SDK/python/python.exe configure.py --all --copy-only --build_variant Release
  ```
  然后重跑 `build_devshell.ps1`，ninja 会补完剩余步骤。
- 测试：`python scripts/run_all_tests.py`（用 scoop 的 python313 真解释器跑
  pytest 部分，见 AGENTS.md 三 python 说明）；C++ 测试 exe 在 worktree 自己的
  `Binaries/Release/` 下，运行时依赖穿 SDK 联接解析。
- **`run_all_tests.py` 的过滤是子串匹配**（对 pytest 文件名和 C++ exe 名同时
  生效）。要看单个 gtest 的完整输出，直接从 `Binaries/Release/` 运行 exe 更
  直观；被 run_all_tests 截断的汇总有时看不出到底跑了哪个 exe。
- worktree 内首次跑测试前必须完成上面的 `--copy-only` 依赖灌入，否则 Python
  绑定模块（stage_py 等）导入失败，pytest 用例会以 import error 形式失败。

## 实测记录（2026-09-25，ECS worktree 首次开设）

- 全量基线（Release、CUDA 开、1414 个 ninja 步骤）：首轮在 1358/1414 失败
  （缺运行时依赖，见上），`--copy-only` 灌入后补完剩余步骤即绿。
- ECS 改动后的增量重链（130 步，含 stage/character 库、全部下游节点 DLL、
  测试 exe 与 .pyi 重生成）：**2 分 45 秒**。
- 针对性测试全绿：`stage_test.exe` 1/1、`ecs_api_test.exe` 10/10、
  `test_sim_gridbox.py`（跨帧仿真端到端）、`test_character_walk.py`（角色
  发现）。运行时依赖无需额外处理。

## 收尾

```bash
# 分支合并回 main 后：
git worktree remove "C:/Users/Jerry/WorkSpace/Ruzino-<name>"
git branch -d feature/<name>
# SDK junction 随 worktree 目录一起消失，无需单独清理。
```

如果改动还要继续，worktree 保留即可（增量编译复用，二次进场零成本）。注意
worktree 的分支不要长期落后 main：定期 `git merge main`，冲突在 worktree 里
解决，主仓库不受影响。

## 当前 worktree 清单

| 路径 | 分支 | 用途 | 状态 |
|---|---|---|---|
| `C:/Users/Jerry/WorkSpace/Ruzino-ecs` | `feature/ecs-object-system` | 对象系统 ECS 化：发现机制 notice 驱动化 + 决策层（输入桥/FSM 节点族/角色大脑接入/多角色 demo，见 `decision_layer.md`） | 已实现，测试全绿，待评审提交 |

注意：改动含 `source/Editor/geometry` 子模块（geom_payload.hpp 在其中），
提交时按深度优先先提交子模块再提交根仓库（format_and_commit_manager.py
自动处理）。
