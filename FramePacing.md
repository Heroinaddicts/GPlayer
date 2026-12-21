# Player 窗口与帧率

窗口策略由每个有窗口的 Player 持有。脚本可以在所属 Runtime 的回调中更改本窗口的设置。编辑器、无窗口运行和专用服务器没有注册该服务时，查询返回空指针。

```cpp
#include <GameSproutHost/ClientHostApi.h>

bool ConfigureDisplay(GRuntime::IGRuntime* runtime) {
    auto* app = GameSproutHost::Application::Find(runtime);
    if (!app) return false;
    const bool target = app->SetTargetFrameRate(60);
    const bool background = app->SetBackgroundFrameRate(-1);
    const bool run = app->SetRunInBackground(true);
    const bool timing = app->SetVSyncCount(0);
    return target && background && run && timing;
}
```

只在当前回调中借用 `app`。各设置独立生效，帧与帧之间采用新策略。设置越界或启动器显式传入同一项时，对应 setter 返回 `false`，该项保持原值。通过 `app->GetSettings()` 可读取当前请求值。实际帧率还受显示器、窗口系统和渲染耗时影响。

| 命令行参数 | 设置字段 | 默认值 | 含义 |
| --- | --- | --- | --- |
| `--run-in-background` | RunInBackground | 1 | 1 允许窗口失焦后继续模拟，0 暂停游戏帧，恢复焦点后继续 |
| `--target-fps` | TargetFrameRate | 60 | 1 至 360，关闭垂直同步时作为前台目标 |
| `--background-fps` | BackgroundFrameRate | -1 | -1 跟随前台策略，1 至 360 单独限制可见失焦窗口的画面提交频率 |
| `--vsync` | VSyncCount | 1 | 1 由交换链控制显示节奏，0 由 Player 按目标帧率调度 |

例如，`--target-fps=60 --background-fps=-1 --run-in-background=1 --vsync=0` 让所有可见窗口以 60 FPS 为目标。每个选项只允许指定一次。无窗口运行继续使用固定步调度。

## 行为与测量

- 窗口失焦释放按键、鼠标、手柄输入并取消待发移动。恢复焦点的窗口事件先于游戏帧调度处理。暂停期间仍处理退出和游戏连接。
- 带窗口的 `--multiplayer` 客户端中，项目已锁定或限制鼠标且 SDL 仍在捕获时，按一次 Esc 会显示并释放鼠标，清空游戏输入并取消待发操作。窗口仍在前台就继续按前台帧率运行。单机、无头和未捕获鼠标的情况保留原有 Esc 行为，单纯隐藏光标不算捕获。
- 手动释放后，切回窗口、重新显示或恢复应用均不会自动恢复游戏输入。用鼠标点击该游戏窗口即可恢复输入焦点。用于恢复的按下和松开都由宿主接收，避免触发攻击。项目仍按自己的条件决定何时重新锁定鼠标。
- 隐藏、最小化时跳过渲染，按后台运行设置决定是否继续模拟。操作系统发出的应用挂起事件优先于普通窗口设置。
- Player 按自身 SDL 窗口的隐藏和最小化标志判断可见性。重新显示窗口后，只有实际获得键盘焦点时才恢复输入。
- Windows 编辑器多人调试显式给定四项设置，且开启后台继续运行时，后台选择跟随前台或手动填写与前台相同的数值（例如 60 和 60），所有可见且运行中的客户端都会按 [Windows QoS](https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service) 申请高性能执行。切换焦点不改变进程执行策略。最小化、隐藏、挂起或退出时归还，恢复显示并继续运行时重新申请。Player 尊重已有的显式进程策略，只接管自己的执行速度标志，不修改进程优先级、系统电源方案或计时器分辨率。
- 开启垂直同步时，前台和跟随前台的窗口由交换链控制节奏。手动填写的后台数值是上限。在 59.94 或 60 Hz 的显示器上，后台上限 60 无需另加软件等待；切换至 120 Hz 显示器后，同样的后台上限仍为 60。读取不到刷新率时保留明确填写的上限。切换显示器或显示模式后重新计算。计时中的 `player/target_fps` 为 0 表示仅使用交换链节奏。
- 关闭垂直同步时依次尝试 Mailbox、Immediate、VSync。Immediate 允许撕裂。Player 按单调时钟计算下一次呈现时间，只等待扣除本轮工作后的剩余时间。目标低于 60 FPS 时，在两次呈现之间继续泵送事件和执行固定步。HUD 按实际提交的非空画面统计 FPS。
- 在 Windows 启动待采样的 Player 时追加 `"--frame-timing=D:\Traces\trial"`。只允许指定一次，前缀必须为绝对路径，父目录需已存在且可写。每个进程独立启用，默认不写文件。正常退出后，`<前缀>-<PID>-Player.csv` 中的 `player/frame` 包括跳过渲染的轮次。分别检查 `player/update`、`player/render`、`player/wait`，按 `player/width` 和 `player/height` 均为正数的画面统计渲染频率。`player/present_mode` 的 0、1、2 分别代表 VSync、Mailbox、Immediate。时间戳与 Runtime 和 GRHI 流共享同一进程的单调时钟，单位为纳秒。等待和提交耗时均为 CPU 侧测量。
- `player/high_qos` 只在策略变更时记录。1 表示成功申请，0 表示归还，2 和 3 表示已有显式 High 或 Eco 设置，4 表示系统接口失败，5 表示外部已修改设置，Player 放弃写回。

## 回归检查

在独立配置的 [Tests](Tests/CMakeLists.txt) 下运行 `Player.FramePacing`，覆盖参数、覆盖规则、呈现回退、低帧率调度和错过截止时间。Windows 或 macOS 的 Player 独立构建加入 `-DGAMESPROUT_TEST_FRAME_PACING=ON`，构建 `PlayerWindowChecks` 并运行 `Player.WindowFocus`。后者使用 SDL dummy 视频驱动、真实 Runtime 与独立脚本模块，检查焦点事件、按键释放、脚本设置权限和 HUD 统计，无需桌面焦点。多人用例覆盖 Esc 释放、前后台调度、点击恢复、同一轮事件中的取消与恢复，以及关闭窗口时还原 SDL 设置。

### Windows 多窗口验收记录

2026-12-16，在 Windows ARM64 独立桌面启动一台本机游戏服和四个 TrainingField2 窗口，每窗 1280 × 720。保持相同场景、GameLogic、出生机位和画质，四窗都可见且未获得系统前台焦点。待四人入场后预热 7 秒，再连续采样 12 秒。旧版使用原始启动参数，新版采用[多人调试默认设置](../../DeveloperDocs/Build/Multiplayer.md#让多个窗口同时流畅运行)，实际使用 Mailbox。两轮采样都未检出并发编译或其他游戏客户端。

| 每窗指标 | 原版 Player `FB97F327F285` | 共享 Bin Player `15AC2ADC6246` |
| --- | ---: | ---: |
| 窗口 1 至 4 的 FPS | 29.24 / 29.85 / 29.24 / 30.40 | 38.76 / 39.92 / 38.77 / 41.14 |
| 平均 FPS | 29.68 | 39.65 |
| 帧间隔 P95 的四窗均值 | 42.90 ms | 30.60 ms |
| CPU 侧视图渲染平均用时 | 30.52 ms | 23.56 ms |
| 每秒物理固定步数 | 60.00 | 59.97 |
| 每帧绘制调用数 | 411.75 | 411.75 |

为比较两版，取共同的 Runtime 计时项 `render/width_px`，筛选非零画面。逐窗用相邻时间戳之差计算平均间隔和 P95，平均间隔的倒数为该窗 FPS。四窗分别计算后取算术平均。新版本的目标是 60 FPS，单帧预算约 16.67 ms，这台机器四窗同时运行时仍超过预算。该记录未测量屏幕扫描输出或网络延迟。

另用测试客户端在独立桌面向 SDL 注入焦点转移。四窗目标均为 60，焦点切换期间没有交还性能请求。最小化窗口 1 后，该窗 4 秒内提交了 0 帧，其他三窗继续呈现，恢复后窗口 1 重新提交。该项验证事件处理和策略切换，未更改用户桌面的系统焦点。

### 显式后台上限与真实前台复测

2026-12-16 追加复测。此前的基准使用跟随前台、关闭垂直同步。现场四个进程使用 `--target-fps=60 --background-fps=60 --run-in-background=1 --vsync=1`。在 `15AC2ADC6246` 上，显式相同的上限跳过了原来仅在跟随前台时申请的 Windows 执行策略。现场读取四个进程的执行速度控制位均未置位。此次同时修正该条件和同步显示器上冗余的软件等待。原版后台采样的平均软件等待仅 0.01 ms，不能把帧率差归因于休眠。

使用现场版本 `8b9789f620ca` 的 TrainingField2 数据和 Windows GameLogic，在本机游戏服上启动四个 1280 × 720 窗口。保持现场参数和画质。两块显示器由 SDL 分别报告为 144 Hz 和 60 Hz。四窗均在后台时，每组预热 7 秒、采样 10 秒。原版平均 29.78 FPS，修复版 `8BCBFB4436CC` 两轮无并发编译的采样分别为 42.54 和 36.25 FPS。固定模拟步数约 60 次/秒。另一次与其他任务重叠的采样为 32.12 FPS。

在用户授权的单轮前台验收中，用 Windows 前台窗口所属进程和 Player 的焦点事件交叉确认。下表只列整个采样段都确认前台归属的结果。

| 前台窗口 | 时长 | Client 1 | Client 2 | Client 3 | Client 4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Client 2 | 5.21 s | 32.92 | 44.81 | 46.15 | 46.89 |
| Client 4 | 5.29 s | 46.07 | 41.90 | 49.44 | 42.76 |

各窗口数据单位为 FPS。第 1、3 段有采样点的前台窗口不属于测试进程。第 1 段的 Client 1 在切换前已进入一次 3.67 秒的 `surface/sdl_acquire` 等待，跨过了采样起点。该停顿尚未解决。验收仅观察了本机窗口更新和调度，无法据此判断远程服务器的 RTT 或保证四窗恒定 60 FPS。
