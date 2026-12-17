# 编辑器交互与帧时记录

在 `Binaries/Release` 工作目录运行 `Ruzino.exe`，按 **F9** 开始或停止录制。
顶部菜单栏出现橙色的 Recording UI 提示时正在录制。按 **F8** 在日志中插入标记。
如需记录启动和第一次显示场景，使用 `./Ruzino.exe --trace-ui`。
可在该参数之后传入场景路径。正常退出也会停止录制。

每次录制在工作目录下的 `test_output/ui_trace/` 新建 `ui-<时间戳>-<进程号>.log`。
后台线程持续写入文件。文件只保存在本机，可能包含场景对象名、面板标题、
资源路径和应用内命令键。录制器不接收字符输入回调，ImGui 请求文本输入时跳过按键记录。

## 回看

从仓库根目录运行以下命令。默认选择 Release 目录最新的录制，也可以显式传入文件名。

```powershell
python313 scripts/analyze_ui_trace.py
python313 scripts/analyze_ui_trace.py --marker 1 --before 3 --after 1
python313 scripts/analyze_ui_trace.py --frame 42
```

标记在 UI 线程处理按键时落盘。如果卡顿期间线程被阻塞，应检查标记之前的帧。
脚本列出相邻操作及耗时，时间上的相邻本身无法证明因果。

每行按制表符分隔，依次为相对录制开始的结束时间（微秒）、记录时的主循环帧号、
事件名、持续时间（微秒）、详情和线程号。跨帧后台任务以结束时间及持续时间定位。
`frame` 包含轮询输入到显示和回收的时间。各层计时相互包含，不可直接相加。
`node.cpu` 是节点调用的 CPU 墙钟时间，`viewport.gpu_wait` 是原有 GPU 等待耗时。
记录器不会为了计时在节点间插入 GPU 同步。一般耗时低于 1 ms 的区间省略，
节点阈值为 0.5 ms，关键等待阈值为 0.25 ms。输入、变化事件和整帧不受此限制。
队列满时丢弃最旧记录，正常结束时 `session.stop` 中的 `dropped` 给出次数。

## 判断更新发生在哪一步

- 材质编辑关注 `material.control`、`material.save`、`material.debounce_reset`、
  `material.debounce_fire` 和 `material.usd_refresh`。比较 USD 通知和
  `material.sync_begin`，再区分 `material.incremental`、`material.regenerate` 和
  `material.upload`。绑定材质还可从 `ui.bind` 和 `ui.unbind` 开始追踪。
- 天空编辑关注 `ui.sun_direction`、`sky.notice`、`sky.tick` 和 `sky.sun_write`。
  子太阳同步与渲染端的环境光更新是两条路径。独立检查 `sky.dome_begin`、
  `sky.parameters`、`sky.cook` 和 `sky.upload`，同时核对 prim 路径。
- 画面更新关注 `scene.materials`、`scene.lights`、`pt.refresh` 和
  `accumulate.reset`。管线重建时区分 `pt.acquire_program`、后台 `dxr.prewarm`
  与渲染线程的 `dxr.prewarm_wait`。交互卡顿也可能发生在视口拾取、面板绘制、
  保存节点图、`viewport.stop_renderer`、`app.acquire` 或 `app.present`。
