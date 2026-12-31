# 本机多人游戏联调

将本目录的 [Multiplayer.cpp](Multiplayer.cpp) 单独导入测试工程的 Assets。服务器和客户端共用源码，按目标端分别生成动态库。由[项目脚本工具](../../../Module/ScriptCompiler/Tools/README.md)生成脚本目录入口，避免同时导入[单人夹具](../ServerHost/README.md)的 `ServerHost.cpp` 或 `EmptyGameLogic.cpp`。示例仅用于 Windows 和 macOS 本机回环联调，未实现身份认证。MSVC 自动链接 `ws2_32.lib`，macOS 使用系统 UDP 套接字。

## 启动与状态

使用 Runtime ABI 13、脚本 ABI 23 的同版 SDK 构建两端。[物理后端](../Hosting/README.md#启动时选择物理后端)默认取自项目设置，测试时应给服务器和各客户端选择相同后端。这个示例使用自定义 Host，其 UDP 协议不包含内置连接的 `GS.REPL.9` 握手。自定义协议可从 `GetProjectSettings().SimulationHz` 读取本端模拟频率，由项目自行在准入时核对两端频率。

Player 的[服务器入口](../../Api/GameSproutHost/ServerHostApi.h)使用 ABI 1，[客户端入口](../../Api/GameSproutHost/ClientHostApi.h)使用 ABI 2。两者都在 `GameSproutHost` 命名空间中。包含 `<GameSproutHost/ServerHostApi.h>` 和 `<GameSproutHost/ClientHostApi.h>`，用同一版 SDK 重建 GameLogic 和 Player。独立 CMake 项目可引入 [HostApi.cmake](../../HostApi.cmake) 并链接 `GameSproutHost::Api`。

普通 Player 启动无需提供这两个入口。多人客户端从 GameLogic 获取 `GetGameSproutClientHost`，检查版本及三个回调。加载场景并完成 `BeginExecution` 后调用一次 `Start`。传入 `127.0.0.1`、分配的 UDP 端口、`udp`、同一个实例 ID 和各自从 1 起的编号。实例 ID 限 1 至 96 个 ASCII 字母、数字、下划线、点或连字符。启动字符串只在本次调用内有效。

每帧在 Runtime 所属线程串行调用 `Tick`，用新状态接收 `Connecting`、`Connected` 或终态 `Failed`。失败时在下次回调前复制错误码和消息。每次进入 `Start` 均配对一次 `Stop`，包括启动失败且状态为空的情况。先通知离开并释放项目状态，再结束执行会话、卸载动态库。

## 回环协议

每条消息占一个无换行的 UTF-8 数据报。服务器绑定成功后报告 Ready，等到 Serving 才开放。首次授权时丢弃排队的旧消息，待队列为空再接收新请求。探测端应允许重试。

| 发送 | 响应 | 含义 |
| --- | --- | --- |
| `join <instanceId> <clientIndex> <sequence>` | `joined <instanceId> <clientIndex> <sequence>` | 校验实例、编号和源端口，原样回显本次请求序号。客户端只用匹配的确认报告 Connected |
| `leave <instanceId> <clientIndex>` | `left` | 已加入的客户端从原端口释放席位 |
| `ping` | `pong` | 授权后的连通性检查 |
| `instance` | 原始实例 ID | 检查当前连接目标 |
| `players` | 十进制人数 | 查询测试服务器的实时人数 |

连接时每 150 毫秒重试 `join`，收到与实例和编号完全匹配的确认后，每 500 毫秒用同一消息续期。相同来源端口和编号重复加入只算一人。实例错配返回 `wrong-instance`，编号或端口冲突返回 `in-use`，64 个席位全部占用返回 `full`。客户端分别报告 `INSTANCE_MISMATCH` 或 `JOIN_REJECTED`。连续 5 秒无有效确认时，初次连接报 `CONNECT_TIMEOUT`，已连接后报 `CONNECTION_LOST`。

服务器每次 Tick 把人数写入 `ServerHostStatus.Players`。退出消息丢失或客户端进程异常结束时，5 秒没有续期的席位自动释放。排空期间仅处理已有席位的离开消息，停止接收新玩家和续期。人数归零后报告 Drained。

## 在多人测试窗口显示游戏延时

客户端每次成功发送入场、重试或心跳时，携带从 1 递增的无符号 64 位十进制序号。客户端用单调时钟记录发送时间，收到 `joined` 后用同一序号的发送时间计算 RTT。该值包含应用处理和轮询等待。延迟送达的确认仍按它自己的发送时刻计算。未发送过、格式错误、已确认或比最近确认更旧的序号，以及发送后已满 5 秒的应答，都不会生成样本或续期。

自定义客户端可在 `Connected` 回调中把新测得的毫秒值写入 `ClientHostStatus::RoundTripMilliseconds`。只接受有限非负值。没有新样本时使用默认值 `-1.0`，由 Player 维护显示时间。调试窗口在首个样本到达前和连续 3 秒无新样本时显示延时未知。示例复用已有的入场和心跳应答，无需额外探测。多人脚本使用 Framework 内置连接时无需实现这套 UDP 协议。

## 后台复测

macOS 使用[服务器夹具的回环验收命令](../ServerHost/README.md#macos-回环验收)构建两个独立的 GameLogic 动态库并复测。项目脚本工具生成多人动态库后，也可执行 `"$work/tests/Multiplayer/PlayerMultiplayerChecks" "$sdk" /绝对路径/libGameLogic.dylib`。macOS 的已连接 UDP 在对端退出后可能返回 `ECONNREFUSED`，示例继续按心跳截止时间区分初次连接超时和已连接后失联。

### Windows

在仓库根目录使用与 SDK 匹配的 Visual Studio 2026 ARM64 Release 工具链。以下命令把运行库复制到独立临时目录，运行[宿主 SDK 检查](../HostSdkBoundaryChecks.cpp)、[多人测试](MultiplayerChecks.cpp)和单人测试。

```powershell
$work = Join-Path $env:TEMP ("GS-Multiplayer-" + [guid]::NewGuid().ToString("N"))
$sdk = (New-Item -ItemType Directory -Path "$work/sdk").FullName
foreach ($file in 'GRuntime.dll', 'GRHI.dll', 'SDL3.dll') {
    Copy-Item -LiteralPath "Bin/Windows_arm64/PlayerTemplate/Windows/$file" -Destination $sdk
}
cmake -S GameSprout/GPlayer/Tests -B "$work/tests" -G "Visual Studio 18 2026" -A ARM64 "-DGRUNTIME_BINARY_DIRECTORY=$sdk"
cmake --build "$work/tests" --config Release --target PlayerHostSdkBoundaryChecks PlayerMultiplayerChecks PlayerServerHostChecks
ctest --test-dir "$work/tests" -C Release -R '^Player\.HostContract\.' --no-tests=error --output-on-failure
```

只需多人契约时，直接用 `GameSprout/GPlayer/Tests/Multiplayer` 作为 `-S` 目录，构建 `PlayerMultiplayerChecks` 并运行 `Player.HostContract.Multiplayer`。此时可执行文件位于构建目录下的 `Release`，夹具位于 `Fixture/Release`。另一个 `Player.Multiplayer` 测试由 [Hosting](../Hosting/README.md) 单独配置，用于真实进程联调。

另用只导入该示例、无脚本类型及游戏模块的测试工程复测，先将 `$project` 设为该工程绝对路径。项目和源文件需要有效的工程程序集身份及脚本元数据。

```powershell
foreach ($target in 'client', 'server') {
    & ./Bin/Windows_arm64/Tools/GameSproutScriptBuild.exe "--ProjectRoot=$project" --target $target
    if ($LASTEXITCODE) { throw "$target GameLogic 构建失败" }
}
& "$work/tests/Multiplayer/Release/PlayerMultiplayerChecks.exe" $sdk "$project/Library/ScriptBuild/Build/Output/GameLogic.dll" "$project/Library/ScriptBuildServer/Build/Output/GameLogic.dll"
if ($LASTEXITCODE) { throw "多人联调失败" }
```

测试在单个进程内加载真实动态库，使用独立 Runtime 世界和回环 UDP。预期人数依次为 `0 → 2 → 3 → 2 → 1 → 0`，第三名由不发离开消息的探测端模拟。用例还检查错实例、重复编号、越权离开、排空、端口重绑和两种超时。

RTT 用例将第一条确认延迟至第二次发送后，检查计时仍从第一次发送开始。后续检查畸形、重复、乱序、超出已发范围以及超时到达的应答。未收到新样本的回调必须返回负值。Editor 拉起多个真实 Player 进程及窗口显示需单独验收。结束后核对临时目录的路径、归属、占用和链接情况，清理本次创建的构建与工程副本。
