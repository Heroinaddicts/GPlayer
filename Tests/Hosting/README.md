# Windows、macOS 与 Linux 无头 Server 与 Hosting 联调

`GameSproutServer --hosted`（Windows 程序名为 `GameSproutServer.exe`）是独立服务器入口，使用 [Hosting v1 宿主协议](https://github.com/Heroinaddicts/GameSproutHosting/blob/main/docs/api.md)。进程不创建窗口、渲染视口或输入设备。普通 `GPlayer` 保留单机入口，不编译 Hosting 控制通道，不需要调度服务。服务器进程只能由知道本次分配身份和租约的启动方拉起。

## Linux x64 构建与后台回归

先按[Linux 托管服务器模板](../../Platforms/Linux/README.md)准备同版 SDK。下面从仓库根目录运行，`sdk` 设为含 `libGRuntime.so` 的模板目录，`work` 为独占的临时构建目录。脚本需要 Bash 和 Python 3。在 ARM64 Linux 上使用 x64 交叉编译器和 QEMU，在 x64 Linux 上直接运行。

```bash
args=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DGRUNTIME_BINARY_DIRECTORY="$sdk")
if [[ "$(uname -m)" != x86_64 ]]; then
    args+=(-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64
        -DCMAKE_CXX_COMPILER=x86_64-linux-gnu-g++
        "-DCMAKE_CROSSCOMPILING_EMULATOR=$(command -v qemu-x86_64-static);-L;/usr/x86_64-linux-gnu")
fi
cmake -S GameSprout/GPlayer/Tests/ServerHost -B "$work/project" "${args[@]}"
cmake --build "$work/project" --target PlayerServerHostFixture
cmake -S GameSprout/GPlayer -B "$work/server" "${args[@]}" \
    -DGAMESPROUT_SERVER_ONLY=ON -DGAMESPROUT_TEST_SERVER=ON \
    -DGAMESPROUT_SERVER_TEST_GAMELOGIC="$work/project/Fixture/Release/libGameLogic.so"
cmake --build "$work/server" --target ServerHostingPackage
ctest --test-dir "$work/server" --no-tests=error --output-on-failure
cmake -S GameSprout/GPlayer/Tests/ReplicationAdmission -B "$work/link" "${args[@]}"
cmake --build "$work/link"
ctest --test-dir "$work/link" --no-tests=error --output-on-failure
```

`Server.Hosting` 启动实际服务端和回环 HTTP 测试控制器，检查启动、失败回报、超时、重试、租约和排空。Linux 使用 HTTP/1.0 短连接，按 Content-Length 或连接关闭读取响应。另三项检查复制准入、管道和 ELF 入口归属。完整的 Windows 编辑器和远程 Hosting 联调需要单独验证。复测结束后清理本次独占构建目录，保留正式 SDK。

## macOS 构建与后台回归

Darwin 动态 Runtime 构建生成裸 Mach-O `GameSproutServer`，以 `--hosted` 启动。编辑器在 `GameSproutEditor.app/Contents/MacOS/ServerTemplate/macOS/` 下放置该程序、`libGRuntime.dylib`、`libGRHI.dylib`、`libSDL3.0.dylib` 及相应 SDK 依赖。发布时在同层加入 `libGameLogic.dylib` 和下表的 `Game/` 数据。项目动态库必须自行提供所需入口。服务器从实际可执行文件定位资源，客户端继续从 `GPlayer.app/Contents/Resources/Game/` 读取资源，从 `Contents/MacOS/` 加载动态库。

勾选托管选项的 MacOSServer 使用上述布局。未勾选时继续生成原有无窗口 Player 应用包。控制通道只访问授权的 IPv4 回环地址，使用系统 libcurl，禁用代理和重定向。以下测试启动真实服务器和无窗口客户端，由独立 Python 控制器发送协议回执。外部 Hosting 服务联调仍需要匹配的 SDK，当前真实服务测试仅提供 Windows 入口。

从仓库根目录执行，预先将 `sdk` 设为匹配架构的 Runtime 和 GRHI 动态库目录，`sdl` 设为 SDL3Config.cmake 所在目录，`work` 设为本次测试专用的空目录。需要 CMake、Ninja 和 Python 3。

```sh
for sample in ServerHost Multiplayer; do
    cmake -S "GameSprout/GPlayer/Tests/$sample" -B "$work/$sample" -G Ninja \
        -DGRUNTIME_BINARY_DIRECTORY="$sdk"
    cmake --build "$work/$sample" --target "Player${sample}Fixture"
done
cmake -S GameSprout/GPlayer -B "$work/check" -G Ninja \
    -DSDL3_DIR="$sdl" -DGAMESPROUT_SDK_DIRECTORY="$sdk" -DGAMESPROUT_TEST_SERVER=ON \
    -DGAMESPROUT_SERVER_TEST_GAMELOGIC="$work/ServerHost/Fixture/libGameLogic.dylib" \
    -DGAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC="$work/Multiplayer/Fixture/libGameLogic.dylib"
cmake --build "$work/check" --target ServerHostingPackage
ctest --test-dir "$work/check" --output-on-failure --no-tests=error
```

仅构建服务器时可省略三个测试选项，构建目标改为 `GameSproutServer`。复测完毕后清理专用目录，保留 SDK。

## Windows 生成与发布

在 GameSprout 根目录用 PowerShell 运行。下面以 Windows ARM64 Release 和已有的匹配 SDK 为例。Windows x64 本机复测请将本节及后续命令中的 `Windows_arm64` 和 `-A ARM64` 一起改为 `Windows_x64` 和 `-A x64`，使用独立构建目录。指定 `GAMESPROUT_SDK_DIRECTORY` 时，直接传入目标 SDK 所在的完整目录。

```powershell
$work = Join-Path $env:TEMP ("gs-server-" + [guid]::NewGuid().ToString("N"))
$sdk = (Resolve-Path "Bin/Windows_arm64/PlayerTemplate/Windows").Path
cmake -S GameSprout/GPlayer -B "$work/host" -A ARM64 `
    "-DGRUNTIME_BINARY_DIRECTORY=$sdk" "-DGAMESPROUT_GRHI_BINARY_DIRECTORY=$sdk"
cmake --build "$work/host" --config Release --target GameSproutServer
```

输出 `$work/host/Release/GameSproutServer.exe` 及其 Runtime 依赖。实际部署使用编辑器的服务器打包流程，构建目录里的裸 EXE 缺少游戏世界和项目 DLL，不能单独注册。

| 包内相对路径 | 义务 |
| --- | --- |
| `GameSproutServer.exe` | 以 `--hosted` 启动。Framework 服务端可追加 `--direct-ipv4=A.B.C.D` 指定监听地址。从 EXE 路径定位包，不依赖当前目录。 |
| `GRuntime.dll` 及 SDK 运行依赖 | 匹配架构、配置和 Runtime ABI。 |
| `GameLogic.dll` | 必需 `GetGameSproutGameLogic`。内置复制由脚本工具另行导出 `GetGameSproutFrameworkReplicationVersion`，返回 [ReplicationModuleVersion](../../../GameSproutFramework/Api/GameSproutFramework/ReplicationApi.h) 的当前值 3。编辑器的自定义 Host 构建要求同一 DLL 同时提供服务端和客户端入口。 |
| `Game/Server.json` | 仅含 `{"buildId":"b102","hostProtocol":1}` 这两个字段。按项目替换构建 ID，应与 Hosting 注册值一致。 |
| `Game/Player.json` | 当前版本的场景和产物清单，`Headless` 与 `GameLogic` 均须为布尔值 true。Prefab 主产物的 `SourcePath` 为区分大小写的 Assets 相对路径，例如 `Prefabs/Character.prefab`。 |
| `Game/ProjectSettings.json` 和 `Game/Artifact/` | 项目设置版本 4，`SimulationHz` 必须为 15 至 120 的整数，新项目默认为 60。顶层 `PhysicsBackend` 必填，取值为 `Jolt` 或 `PhysX`。启动时必须能解析并加载首个启用场景。 |

工程用 Runtime ABI 13、脚本 ABI 23 的同版 SDK 一起重建 GameLogic、GPlayer 和 GameSproutServer。内置复制模块标记不匹配时，客户端在入场前报 `GameLogic Framework replication version mismatch`，服务器在加载阶段报 `REPLICATION_VERSION_MISMATCH`。同时提供两端 Host 的项目继续走自定义 Host。带复制标记但只给出一端 Host 的混合导出会被拒绝。[Player.ReplicationModuleVersion](../ReplicationAdmission/AdmissionChecks.cpp) 用两个独立动态库覆盖当前和无效标记。

## 启动时选择物理后端

新建项目时，macOS 默认使用 Jolt，其他平台默认使用 NVIDIA PhysX CPU。GPlayer 和 GameSproutServer 启动时读取包内项目设置。跨平台打包保留明确选择，例如在 macOS 上保存为 Jolt 的项目导出 Linux 服务器后仍使用 Jolt。

两端都可追加一次 `--physics-backend Jolt` 或 `--physics-backend=PhysX`，两种写法均支持两个后端，大小写必须一致。服务器仍以 `--hosted` 开头。覆盖只对本进程有效，不修改文件。两端先完整校验项目设置，参数非法、重复、项目字段缺失或所选后端不可用都会导致启动失败，不会改选另一后端。

Runtime 接受设置后，宿主向标准输出分两行写入物理后端（`PhysicsBackend=Jolt` 或 `PhysicsBackend=PhysX`）和模拟频率（如 `SimulationHz=30`）。客户端入场回执仍须匹配完整的 `GS_CLIENT_CONNECTED` 行。服务器仍通过原 HTTP 控制面上报就绪、心跳和错误，启动参数和报告不携带额外的 Hosting 字段。

内置复制由启动方提供 `--player-id` 和 `--login-attempt`，均为无前导零的非零十进制 64 位无符号整数。玩家 ID 跨重连稳定，每次启动的尝试号都要重新生成。`--client-index` 只标识本次启动的进程。自定义 Host 继续使用自己的入场协议，`ClientHostLaunch` 布局不变。

内置客户端和服务器使用同版握手协议。升级时请用同版源码重建两端宿主、Linux 服务器模板和两端游戏包。宿主协议版本与 GameLogic 复制模块 ABI 4 独立管理。Framework 在 `GSR6` 场景页中传递动画状态与显式播放操作。`GSM2` 自定义消息和 `GSE3` 事件使用同一条可靠有序连接，应用层按收到的记录逐次分派。首次入场、重连或重新可见只恢复当前动作。

1. 内置客户端通过可靠有序 UDP 发送 `GS.REPL.7 <实例 ID> <场景 GUID> <场景 LocalID> <选定物理后端> <SimulationHz> <玩家 ID> <尝试号>`。服务器在分配席位前断开版本不匹配的连接。版本一致时核对实例、场景、物理后端、十进制模拟频率及格式。后端不同会回复 `GS.REPL.7 PHYSICS_BACKEND_MISMATCH`，模拟频率不同会回复 `GS.REPL.7 SIMULATION_HZ_MISMATCH`。两种拒绝均发生在分配或替换席位前，原连接不受影响。当前没有账号鉴权，仅在可信调试网络使用。
2. 服务器按接收顺序受理登录。按需分配席位，在线人数可超过启动器本次创建的进程数。同 ID 新尝试受理成功后，立即撤销旧连接并关闭，回复新端 `GS.REPL.7 ASSIGNED <玩家 ID> <尝试号> <席位>`。新端核对身份和尝试号后才使用这个席位开始同步。替换中的旧代次输入、回执和消息全部作废。
3. 旧客户端收到匹配自身连接的断线通知后，丢弃尚未处理的旧场景页和消息，用独立短连接向原实例查询 `CHECK_REPLACEMENT`。查询携带同一实例、场景、玩家 ID 和旧尝试号，不能占席或触发登录。服务器在本世界内保留最近两分钟、至多 65536 条替换凭据，这个预算只影响退出归因。当前尝试和记录中已替换的尝试不得重复登录。仅在两秒内收到匹配的 `REPLACED` 回执，旧进程才打印 `GS_CLIENT_REPLACED <ClientIndex> <InstanceID> <PlayerId> <LoginAttempt>` 并正常退出。缺少证据时保留原连接错误。两秒只约束断线后的原因查询，入场等待仍按下文处理。

单机、自定义 Host 客户端和服务器照常加载首场景。内置复制客户端只解析配置，从包清单取场景标识，使用空场景连接。服务器在分配席位后发送 `START`，再按页发送可见场景树。客户端只暂存值并逐页确认。服务器收到有效末页确认后发送 `COMPLETE`。客户端暂停本连接的逻辑收包，通过本地资源任务读取所需依赖，随后应用项目设置，分帧装配场景并启动物理。成功后调用 `Resume` 恢复接收回调，再将 `CLIENT_SCENE_READY` 入队。已有消息在后续更新中按预算派发。服务器交付暂停期间的变化，客户端成功应用后确认追平。服务器将 `READY` 入队后提交入席，计入在线人数。这四种场景控制帧使用 `GS.REPL.7` 前缀，控制名后跟一个空格和四个大端 UInt64，依次是世界、连接、轮次和页序号。

等待期间底层网络接收、发送、可靠 UDP 确认、心跳和断线检测继续工作。资源准备和入场期间，复制宿主按阶段限制游戏输入、命令和请求。客户端收到 `READY` 后继续等待首份完整玩家名册，校验本机玩家 ID 后才恢复正常帧循环并报告 `GS_CLIENT_CONNECTED`。此时允许本机尚无角色。仅本机角色和控制权均有效时开放输入。断线会结束本次会话，重连使用新的连接标识重新申请席位。

客户端在准入前通过标准输出发送 `GS_CLIENT_SYNC_PROGRESS <ClientIndex> <InstanceID> <序号>`。序号是单调递增的十进制无符号 64 位整数，记录首次收页、本地资源读取、场景装配、启动、追平和首次名册分批接收等有效进展。首批立即报告 1，后续最多每秒一条，序号可跳增。重复包、空闲等待和入场后更新都不产生进度。启动器收到 `GS_CLIENT_CONNECTED <ClientIndex> <InstanceID>` 才确认入场。

场景树包含本地资源引用。宿主在开包时校验 Prefab 路径并建立内存索引。路径缺失、重复或包含绝对路径、反斜线、空段、`.`、`..` 时开包失败。运行中查询路径只读取索引，产物从本机包内按 GUID 与 LocalID 加载。缺失时报告错误，无网络下载。

同一连接最多有一批场景树等待确认。等待时长只用于提醒，用户未选择退出时继续同步，不因入场耗时断开连接。重复回执不能推进下一页。待确认期间该连接保留自己的基线，其余连接独立前进。单连接每次分发最多 24 条消息，已处理字节达到 512 KiB 后留到下次继续，单条合法大消息可完整处理。业务请求及客户端事件、回复仍有每次 8 次的回调上限。

`Player.FrameworkReplication` 在隔离副本中让 30 Hz 客户端登录 30 Hz 服务器，再由 60 Hz 客户端用同一玩家 ID 尝试替换。后者必须报 `SIMULATION_HZ_MISMATCH` 并以退出码 1 结束，原玩家仍在线。夹具还会在两端脚本首次 `FixedUpdate` 时核实实际步长，分别覆盖 30 Hz 与默认 60 Hz。

双后端构建在 [check_replication.py](check_replication.py) 的常规参数后加 `--physics-backends` 单独复测。脚本检查平台默认值，再用临时包验证两种项目设置和双向启动覆盖。后端不同的客户端在握手时即被拒绝，须报告 `PHYSICS_BACKEND_MISMATCH` 并以退出码 1 结束。此时服务器人数仍为零，客户端尚未应用项目设置，不能出现 `PhysicsBackend=`、场景同步进度、连接成功或脚本执行记录。随后用同一玩家身份和匹配的后端重试，再加入第二个客户端，核对两端的物理后端、入场、人数和项目文件内容。

### 自定义协议和玩家事件

客户端收到 Live 场景页后立即尝试装配一次。资源已在内存且本轮完成提交时，继续按序读取后面的记录，共用原有的收包字节数、消息数和回调次数上限。尚待资源或分片装配的页继续暂停逻辑收包，恢复时先完成该页。自定义消息由 Framework 排队，每连接每轮派发一次。如果提交的页之前有已排队的自定义消息，本轮先交付脚本，页后的事件和回执下一轮再处理。

`Player.ReplicationAdmission` 在 17 个回执的第 11 个后面插入改名页，核对页前和页后的脚本观察值、单轮上限及回调重入保护。另一次中转依次交付自定义消息、改名页和 22 个完整事件，检查第一个事件读取到新名字且之前的自定义消息已经执行。Windows 的 `Player.ReplicationFrameTiming` 还验证[计时事件](../../FramePacing.md#复制客户端计时)、有效回显和重复或过期回显的区别。

`READY` 入队且服务器提交入席后，指定的服务器脚本收到本世界的首次连接或重连事件。成功顶号只通知重连。替换尝试最终失败时，原本在线的身份只收到一次离线事件。断线时撤销旧句柄，正常排空在释放世界前通知。服务器按批发送名册，客户端完成首批并确认本机身份后可接收自定义消息，无需等到角色授权。上下行身份取自当前连接，单播和广播按接收者有序交付。脚本事务拒绝时取消该次暂存的消息。

[入场测试](../ReplicationAdmission/CMakeLists.txt) 的 `Player.ReplicationLifecycle` 覆盖真实 UDP 和双端脚本，检查大包与小包回显、替换、加载中断和排空。旧端停泵积压首批、追平或实时场景页后再恢复时，分别核对替换回执与普通断开的区别。`Player.ReplicationPopulation` 在同一监听下使用独立的可靠 UDP 客户端、Framework 会话和空场景，不启动客户端物理或渲染，在 33、256、513 人仍同时在线时分别替换一个身份。另一个中继客户端作为第 514 人加入，核对首份玩家名册的分批接收、重复页进度和完整准入。真实进程的退出回执另见 [SceneSync](../../../Tests/SceneSynchronization/README.md)。各项分别记录结果。

## 服务器固定步调度

内置复制和自定义 Host 共用 [服务端模拟循环](../../Server/ServerMain.cpp)。每步推进 `1 / SimulationHz` 秒。模拟频率在执行期锁定，服务器按实际完成的固定步计数。宿主按单调时钟从上一个截止点累加步长。若模拟、收发或调度延迟已经用完本步预算，立即开始下一步，并从当前时刻重新计时，丢弃积压的追帧时间。

Windows 服务器为每个模拟循环复用一个[高精度等待定时器](../../Server/ServerStepWait.h)，每次只设置剩余等待时间。定时器不可用、等待失败或提前唤醒时，使用 `sleep_until` 等到原截止点。整个过程不忙等，也不改变系统计时精度。实际步频仍受每步工作量和系统调度影响。

Windows 开启 `GAMESPROUT_TEST_SERVER` 后，构建 `ServerHostingPackage` 并运行 `ctest -C Release -R '^Server\.StepWait$' --output-on-failure`。测试用可控时钟覆盖逾期、相对时间取整、提前唤醒和故障回退，再复用真实定时器检查截止时间下界。复测真实步频时，用 `--frame-timing=<绝对路径前缀>` 采集稳态的 `simulation/frame`，以相邻起点间隔计算步频。模拟结束到下一步开始的间隔还包含收发和宿主开销。

## 自定义 Host 接入

独立构建 GameLogic 时，先引入 [HostApi.cmake](../../HostApi.cmake)，再调用 `target_link_libraries(GameLogic PRIVATE GameSproutHost::Api)`。这个仅含头文件的目标同时提供 Runtime 公共头。服务端包含 `<GameSproutHost/ServerHostApi.h>`，客户端包含 `<GameSproutHost/ClientHostApi.h>`。两个入口仍以 C 链接导出 `GetGameSproutServerHost` 和 `GetGameSproutClientHost`，版本分别为 1 和 2。

实现 [GameSproutHost::ServerHostAPI](../../Api/GameSproutHost/ServerHostApi.h)。项目只接收实例身份、构建、监听约束和经验证的业务上下文。凭据与控制面 URL 留在 Server 进程的宿主代码里。项目对每次回调提供的视图只读，跨回调保存所需值时自行复制。

1. Hosting 通过标准输入管道发送单行 UTF-8 JSON 后关闭写端。Server 在加载项目前验证回环控制地址、启动期限、代次、构建、协议和预留端点。凭据不得经由命令行或日志传递。
2. 宿主加载场景并调用 `BeginExecution`，随后在同一线程调用一次项目 `Start`。项目自行绑定分配的 TCP 或 UDP 端口，准备资源并返回 `Starting` 或 `Ready`。不能更换端口。端口冲突用 `Failed`、`bind`、`PORT_IN_USE` 报告。
3. 宿主按项目的 `SimulationHz` 固定步推进世界，`EndFrame` 成功后调用项目 `Tick`。项目就绪且至少完成一步仿真后才上报 `ready`。控制面确认前始终传入 `Starting`，项目不得接入玩家。仅在 `Serving` 回调中允许接入。回调不得阻塞主循环，不能跨线程使用 Runtime。
4. 主线程在每个成功固定步后采集累计步数和当前连接人数。人数稳定时，控制器确认上一条报告后约 5 秒再发心跳。服务期间人数变化会提前触发心跳，具体时序见下节。授权失效、过期、旧代次被拒或收到 `stop` 时，宿主停止推进世界并执行关闭。
5. 收到 `drain` 后永不恢复接入。项目在 `Draining` 中完成已有连接的交接与退出，全部完成且当前人数为零时返回 `Drained`。任何阶段的 `Failed` 都会结束该进程。每次进入 `Start` 都配对一次 `Stop`，包括启动失败及空项目状态。项目负责释放监听和后台任务。宿主再执行 `EndExecution`、销毁 Runtime、卸载 DLL，最后才报告 `drained`。Hosting 还须核实进程已退出才能归还资源。

## 托管人数与回收时序

控制器只从游戏服的 `heartbeat` 得知实际人数。原先玩家已经入场或全部离开，实例列表仍可能等到下一个 5 秒周期才更新。重复开局时，这段等待与运行包是否复用无关。

- 仅在 `Serving` 阶段提前上报。非零人数发生变化后合并 100 ms 内的连续变化，窗口内多次加入沿用同一个截止点。人数归零时改用 250 ms 窗口，让最后一名玩家离开和同时发起的实例释放有机会在一次请求与回执中完成。提前上报与原 5 秒周期取较早者，实际发送发生在到期后的第一个成功固定步。
- 窗口内恢复到上次确认的人数就取消提前上报。控制器确认 `ready` 时人数为零。报告中的人数始终取自实际连接，固定步累计数取自发送时已经完成的模拟。空场启动、初始化心跳和排空期间均沿用原有节奏，收到 `drain` 后的 `drained` 不等待人数窗口。
- 一次只允许一条在途请求。HTTP 临时故障按 200 ms 间隔重试同一序号和完整原文。确认后，用该请求携带的人数与当前人数重新比较。确认旧报告不会吞掉在途期间发生的变更。HTTP 工作线程不采集人数，也不能独自推进模拟或续租。
- 控制器通过心跳回执下发 `drain` 或 `stop`。若释放请求晚于零人心跳且人数不再变化，游戏服仍可能等待下一轮常规心跳。此机制不会在空闲时持续提高请求频率。

## 独立后台自测

测试使用 [Player 的独立服务端示例](../ServerHost)。其中的回环 UDP 报文、单客户端加入、退出和故障注入都由测试 DLL 实现。产品宿主不解析游戏协议。本测试依赖 Python 3，使用独立 HTTP 测试控制器，不需要已运行的 Hosting 服务。

```powershell
cmake -S GameSprout/GPlayer/Tests/ServerHost -B "$work/project" -A ARM64
cmake --build "$work/project" --config Release --target PlayerServerHostFixture
cmake -S GameSprout/GPlayer -B "$work/check" -A ARM64 `
    "-DGRUNTIME_BINARY_DIRECTORY=$sdk" "-DGAMESPROUT_GRHI_BINARY_DIRECTORY=$sdk" `
    -DGAMESPROUT_TEST_SERVER=ON `
    "-DGAMESPROUT_SERVER_TEST_GAMELOGIC=$work/project/Fixture/Release/GameLogic.dll"
cmake --build "$work/check" --config Release --target ServerHostingPackage
ctest --test-dir "$work/check" -C Release --no-tests=error -V
```

测试包位于 `$work/check/ServerPackage/Release`。测试覆盖场景启动、错误清单、DLL 缺失与导出错误、绑定失败、主循环进度、慢启动、控制回执重试、拒绝旧代次、接入、排空、租约失效和端口重用。`Server.Hosting` 在首条一人心跳收到 HTTP 503 后让玩家离开，校验重试保留原人数、随后独立上报零人、重新入场后恢复 5 秒周期。`Player.Multiplayer` 分别核对两个客户端的入场、逐个退出和席位复用。真正的 Hosting 服务联调还需要独立验证进程归属和回收。完成后确认进程已退出，仅清理本次独占的 `$work`。

## Framework 游戏连接与时序

Framework 本机联调使用回环可靠 UDP。远程游戏只使用明文可靠 UDP 直连，限受信调试网络。SSH 仅用于部署与控制。服务端监听地址和客户端连接目标分别指定，游戏端口使用本局分配值。以下示例中，服务端在网卡地址 `10.0.0.5` 监听，客户端经网络地址转换访问 `192.0.2.5` 的同一端口。两端仍需启动器分别提供 Hosting 上下文和客户端控制管道。

```text
GameSproutServer --hosted --direct-ipv4=10.0.0.5
GPlayer.exe --multiplayer --host=192.0.2.5 --port=18103 --transport=udp --instance=inst-1 --client-index=2 --player-id=10002 --login-attempt=4051
```

- `--direct-ipv4` 只用于服务端。远程调试默认显式传 `--direct-ipv4=0.0.0.0`，监听所有 IPv4 网卡。指定单网卡时只绑定该地址。本机调试省略参数，仍监听 `127.0.0.1`。Hosting 控制通道始终使用回环地址。Windows 三进程测试分别让两名客户端连接 `127.0.0.1` 和 `127.0.0.2`，核对同一个通配监听的服务端报告两人入场。
- 内置复制在默认回环地址或指定 IPv4 上绑定失败时，统一上报 `stage=bind`、`code=REPLICATION_BIND_FAILED`，然后退出。该错误码只表示绑定失败。Hosting 仅在实例尚未就绪、且复核本次实际监听地址和端口仍被占用时，才可在允许范围内另选端口重新启动。游戏服进程不会自行换号或换地址。
- 多人客户端要求一个 `--host`，它就是实际连接目标。本机使用 `--host=127.0.0.1`。地址需为四段十进制 IPv4，不带前导零或端口。第一段范围为 1 到 223，最后一段不能是 255。环境变量不改变地址。
- 参数缺失、重复、格式非法、远程使用 TCP 或自定义 Host 时均报错。绑定失败、连接失败或真实连接中断均终止本次启动，禁止改连回环或切换到 SSH。客户端的 UDP 错误包含目标地址、端口和失败原因。单机拒绝多人参数。

仅有窗口的多人 Player 可指定一个 `--server-name=<名称>`。它只影响 HUD，不能用来指定连接地址。Windows 入口从宽字符参数转成 UTF-8，保留中文、空格和补充平面字符。参数通过独立参数项传递，无需拼装 shell 命令。更新此契约时同步部署 Editor、Player、Server 与远程调试启动器。

有窗口的多人客户端捕获鼠标时，可用 Esc 释放并取消当前操作。点击游戏窗口恢复输入，首次点击不会触发游戏动作。此行为与服务器名称和启动来源无关，具体见[窗口焦点与帧调度](../../FramePacing.md#行为与测量)。

客户端在帧开始处理完窗口事件后、`AdvanceFrame` 前分发已到达的快照、动作和请求结果。完成模拟及输入结算后先提交输入、请求和回执，再渲染、调用 `EndFrame`。应用挂起时继续收发并取消输入，不推进脚本。服务器进入 `Serving` 后在每个固定步前处理输入、请求和回执，在该步 `EndFrame` 完成后生成世界、玩家状态与业务结果。后一阶段写入时收到的新消息留到下次模拟前处理。自定义 Host 保持每个正常帧结束后一次 `Tick`。

窗口右上角的 RTT 由本机单调时钟计时，从客户端探测进入发送队列起，到该客户端分发匹配回显为止，包含游戏连接、排队、服务端与客户端帧调度等待。这个数值无法直接推算角色的显示延迟，后者还受输入采样、服务器实际消费的步次、远端插值及渲染影响。发起间隔至少 500 ms，最多一条在途。超过 3 秒的样本失效。

## Framework 三进程复制测试

续用上节的 `$work/check`，选择与当前 Runtime 头文件配套的 `GameSproutScriptBuild.exe`。这里的 `$compiler` 为该程序的绝对路径。独立构建脚本工具可用 [NativeScripts](../../../Tests/NativeScripts/README.md) 的配置，目标为 `GameSproutScriptBuild`。编译器和宿主使用同一架构、同一套 SDK 和相同的构建配置。命令在仓库根目录运行。

```powershell
cmake -S GameSprout/GPlayer -B "$work/check" `
    "-DGAMESPROUT_TEST_REPLICATION_COMPILER=$compiler"
cmake --build "$work/check" --config Release --target ServerHostingPackage
ctest --test-dir "$work/check" -C Release -R '^Player\.FrameworkReplication$' --no-tests=error -V
```

指定工具才会注册 `Player.FrameworkReplication`。无需构建自定义多人客户端示例。测试控制器模拟 Hosting 的本机分配、就绪、心跳和停止，仅控制进程生命周期。测试中使用正式 Server、两个无窗口 Player、实际回环可靠 UDP 与脚本编译器生成的同一份项目 DLL。各进程在独立目录内启动。脚本分别见 [Rules](Replication/Rules.h) 和 [Display](Replication/Display.h)。

Windows 分别占用默认回环地址 `127.0.0.1` 和指定地址 `127.0.0.2` 的游戏端口，核对两次 Server 都在就绪前上报 `bind/REPLICATION_BIND_FAILED` 并以退出码 1 结束。随后在同一游戏端口上区分两个回环地址。`127.0.0.1` 持续监听以检测误连，`127.0.0.2` 先拒绝连接，再启动真实 Server。首次失败须报告目标和套接字错误，第二次须收到首帧和准入确认，停服后连接中断并退出，全程没有连接到 `127.0.0.1` 的该端口。该用例不访问外网。

`ServerFixture --replication` 在运行前生成场景，含相机、Hero、129 个分批传输的子节点，以及服务器初始化时会删除的作者子节点 StartupOnly。`check_replication.py` 仅在服务器工作目录写操作序号，移除客户端包的首场景文件并保留清单。未入场即停止时不执行首场景逻辑，两次成功入场都必须在首个回调看不到 StartupOnly，首次更新时已收到头尾子节点。客户端首次收到的生命值分别是 100 和 90，之后两个客户端都要收到 80、70、60。验证每个进程的完整读数序列及退出码，详见[验收记录和故障定位](../../../../Documents/GameSproutFramework/Replication.md)。

首条 `VIEW` 必须是完整的初始状态。之后每一步都要等两个客户端各自到达预期状态才继续。根对象的生命值和对该玩家可见的金币必须成对更新，子树可能在[另一页](../../../../Documents/GameSproutFramework/SceneSynchronization.md#74单棵大场景树的工作预算)到达。两者都变化时，允许先看到其中一项更新一次。例如从 `100 -1 0` 到 `90 17 1` 可经过 `90 17 0` 或 `100 -1 1`，不得出现 `90 -1 0`。逐条检查中间值和最终值，拒绝重复、倒退、遗漏或私有属性泄露。`Display` 仍逐帧检查树结构和标记节点的双精度位置。

用于迭代时可向 [check_replication.py](check_replication.py) 传 `--logic` 指向由本夹具生成的 DLL，以替代 `--compiler`。正式验收应使用编译器路径，覆盖脚本生成、运行和传输。单独跑本测试时保留 `--no-tests=error`，以免遗漏编译器参数后空跑。

双后端构建可复用这组宿主单独验证[物理后端准入](#启动时选择物理后端)。

```powershell
python -B -u GameSprout/GPlayer/Tests/Hosting/check_replication.py --physics-backends `
    --server "$work/check/ServerPackage/Release/GameSproutServer.exe" `
    --player "$work/check/Release/GPlayer.exe" `
    --fixture "$work/check/Tests/Hosting/Release/ServerFixture.exe" `
    --compiler "$compiler"
```

### 真实 Hosting 分配与释放

补充的 [Player.HostingReplication](check_replication_hosting.py) 会启动独立的 GFoundation，向本机 Hosting 申请服务器，再按分配结果启动两个无窗口 Player。两人都读到 100 且 Hosting 心跳报告两人在线后，服务器才开始扣血。服务端测试脚本只读步骤号，下一次固定更新把 `ReadState()` 的提交结果写入该实例的工作目录。客户端从网络复制后的 `State` 取值，没有服务端工作目录的路径。测试逐条比对两端输出和服务端提交记录，最后请求释放并确认 `Released`。

沿用上一节编译器、工程和 SDK。`$hosting` 指向已初始化 GoEngine-Services 子模块的 GameSproutHosting 绝对目录，`$work` 是当前测试专用的绝对目录。使用同架构的 Go 和 CGO 工具链，在 GameSprout 根目录执行以下命令。

```powershell
$bundle = Join-Path $work "HostingTest"
New-Item -ItemType Directory -Path $bundle
go -C "$hosting/Deps/GoEngine-Services/GFoundation" build -mod=readonly -buildvcs=false -o "$bundle/GFoundation.exe" .
go -C "$hosting" build -mod=readonly -buildvcs=false -buildmode=c-shared -o "$bundle/Hosting.dll" ./cmd/hosting
go -C "$hosting" build -mod=readonly -buildvcs=false -o "$bundle/package-digest.exe" ./cmd/package-digest
cmake -S GameSprout/GPlayer -B "$work/check" `
    "-DGAMESPROUT_TEST_REPLICATION_COMPILER=$compiler" `
    "-DGAMESPROUT_TEST_HOSTING_SOURCE=$hosting" "-DGAMESPROUT_TEST_HOSTING_BUNDLE=$bundle"
cmake --build "$work/check" --config Release --target ServerHostingPackage
ctest --test-dir "$work/check" -C Release -R '^Player\.(Hosting|Framework)Replication$' --no-tests=error -V
```

不指定两个 Hosting 参数时，普通构建无需检出 Hosting。测试使用外部仓库的 `tests/server_bundle.py` 管理独立进程，控制端口与游戏端口均限定在回环地址。若等待两人超时，先对照两个 `GS_CLIENT_CONNECTED`、同一实例 ID 和 Hosting 心跳，再检查 `RULE` 与 `VIEW`。验收后清理本次专用的构建目录和服务副本。

## 本机多人客户端

两个宿主都在注册 GameLogic、加载场景和调用 `BeginExecution` 之前设置当前 Runtime 的脚本执行域。普通 Player 使用 `Standalone`，同一世界执行规则和表现。Windows 和 macOS Player 的 `--multiplayer` 参数通过检查后使用 `Client`。专用 GameSproutServer 固定使用 `Server`。`--headless` 与发布清单中的 Headless 只决定窗口行为。设置失败立即停止启动。

普通 Player 无需客户端导出。采用自定义 Host 时，项目的 GameLogic 动态库另行实现 [GameSproutHost::ClientHostAPI](../../Api/GameSproutHost/ClientHostApi.h)。编辑器等服务器就绪后，向每个独立 Player 进程传入完整启动参数。例如第 2 名玩家使用以下参数。

```text
GPlayer.exe --multiplayer --host=127.0.0.1 --port=18103 --transport=udp --instance=inst-1 --client-index=2 --headless
```

- 调用方使用独立的标准输入、输出管道。省略 `--headless` 时普通客户端包会创建带编号的游戏窗口。自定义 Host 仅允许 `127.0.0.1`，端口为 1 到 65535，传输协议为小写 udp 或 tcp，编号为从 1 开始的正整数。客户端不接收调度器凭据。
- Player 启动场景和执行会话后进入项目 Start，每帧结束调用 Tick。由项目核验目标实例并完成连接。首次收到 Connected 才写入并刷新一行 `GS_CLIENT_CONNECTED 2 inst-1`。父进程应持续读取输出，按整行核对编号与实例 ID。进程存在或创建了窗口都不足以说明已经连接。
- 向标准输入写入 `stop\n` 或关闭管道即可停止。关闭游戏窗口也会退出。项目报告 Failed 时退出码为 1，标准错误包含故障代码。每次进入 Start 后都在 EndExecution 前调用一次 Stop，包括启动失败或状态为空的情况。项目在 Stop 中释放客户端连接。EndExecution 失败时，客户端输出 `Cannot stop gameplay`，继续释放 Runtime 和 GameLogic，退出码为 1。此前的启动错误也会保留。

续用上节的 `$work` 与 `$sdk`。两个测试的 GameLogic 分开构建，`Player.Multiplayer` 使用自己的临时发布目录，服务器与两个客户端使用同一份[多人示例 DLL](../Multiplayer)。

```powershell
cmake -S GameSprout/GPlayer/Tests/Multiplayer -B "$work/multi" -A ARM64 `
    "-DGRUNTIME_BINARY_DIRECTORY=$sdk"
cmake --build "$work/multi" --config Release --target PlayerMultiplayerFixture
cmake -S GameSprout/GPlayer -B "$work/check" -A ARM64 `
    "-DGAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC=$work/multi/Fixture/Release/GameLogic.dll"
cmake --build "$work/check" --config Release --target ServerHostingPackage
ctest --test-dir "$work/check" -C Release --output-on-failure -V
```

复测包括单机启动、非法参数、缺失入口、项目初始化失败和进程内 SDL 关闭事件。双客户端阶段检查错误实例、重复席位、服务器上报人数、分段停止指令和管道 EOF。离场后核对人数从 2 变为 1 再归零，随后复用席位并验证服务器失联时项目通知客户端退出。结束后核对测试进程已退出，清理独占构建目录。

`Player.Multiplayer` 还用[执行域夹具](ScriptDomainFixture.cpp)在同一个对象上挂两种脚本，逐进程核对构造、初始化和释放次数。单机两种各一次，联机客户端只有 Client，专用服务器只有 Server。测试中专用服务器在脚本初始化后主动返回 `DOMAIN_PROBE_DONE` 并退出，以验证启动失败路径的释放。随后另一份多人示例 DLL 独立验证实际连接和心跳。

## 验证可靠 UDP 上的输入、时钟和事件

[LocalReplication](../../Replication/LocalReplication.cpp) 在现有游戏连接上调度全部消息。客户端只在准入后发普通移动输入、项目命令、请求和测时帧。服务端先发对象复制和玩家名册，接着发项目命令状态，再发事件、请求回执和测时帧。每次发送按连接最多取一批项目命令或一份命令状态，事件和请求回执各最多取 8 条。客户端单轮最多处理 8 条事件与回执，超出的留在原有序队列。关键帧入队失败会明确终止该连接，不能跳过后继续发送。测时拥塞时允许跳过一次，读数独立于 HUD。时间值与时效见 [玩家时间与远端姿态](../../../../Documents/GameSproutFramework/PlayerTime.md)。

在打开服务器测试并配置 `GAMESPROUT_TEST_REPLICATION_COMPILER` 后，构建同版 Server、Player 和 ServerFixture。可以运行以下测试。

```powershell
ctest --test-dir "$work/check" -C Release -R '^Player\.ReliableTimeline$' --output-on-failure --no-tests=error -V
```

已有三件程序和脚本编译器时也可直接运行 [check_timeline.py](check_timeline.py)。Windows ARM64 示例沿用上述隔离构建路径。

```powershell
python -B -u GameSprout/GPlayer/Tests/Hosting/check_timeline.py `
    --server "$work/check/ServerPackage/Release/GameSproutServer.exe" `
    --player "$work/check/Release/GPlayer.exe" `
    --fixture "$work/check/Tests/Hosting/Release/ServerFixture.exe" `
    --compiler "$compiler"
```

该用例在临时目录编译 [Timeline](Timeline)，检查三个工作目录的 Runtime 与 GameLogic 摘要一致。控制器只管理进程。游戏链路使用同一条可靠 UDP 连接，测试代理只按时间排队和转发原始数据报，不解析或重建游戏内容。客户端的本地触发文件只决定测试何时按下和松开，无权写入状态或事件。

| 进程 | 每方向数据报循环附加延时，单位毫秒 | 成功判据 |
|---|---|---|
| 客户端 1 | 8、17、11、23 | 读取服务器时钟和远端指定步姿态，按下松开顺序为 12，依次收到一次本席私有事件、两次同一步同内容广播、一次对象事件 |
| 客户端 2 | 32、55、41、37 | 依次收到第二席私有事件、两次同内容广播和对象事件，未收到第一席私有事件 |
| 第二席重连 | 21、39、28、40 | 入席代次改变，重新取样和执行输入，只收到一次新私有事件 |

每次完成入场、时钟和远端姿态就绪后，代理在每个方向各丢弃一个数据报，再复制一个数据报并延迟 3 毫秒转发副本。共验证 6 个实际丢包和 6 个额外副本。具体丢失的数据报可能是传输确认、测时或业务数据。输出为每个连接的丢失、复制及转发计数，以及服务器在处理该席输入时最近一次独立测得的 RTT，不能当作纯网络耗时。[Player.ReplicationAdmission](../ReplicationAdmission/AdmissionChecks.cpp) 在可靠连接上将 11 条完整事件各发送两次，接收方必须按顺序回调 22 次。传输层处理重复数据报，Framework 按完整事件逐条交付，不按内容去重。

## 验证单机和联机业务请求

沿用上面的 `$work/check`、`ServerHostingPackage` 和配套 Runtime。`$hosting` 指向含子模块的独立仓库。先准备支持 cgo 的 Go 工具链。`$bundle` 是本次独占的临时目录。已备好同版的三个 Hosting 产物时可跳过对应的构建。

```powershell
$hosting = (Resolve-Path "../GameSproutHosting").Path
$bundle = (New-Item -ItemType Directory -Path "$work/service").FullName
go -C "$hosting" build -mod=readonly -o "$bundle/package-digest.exe" ./cmd/package-digest
go -C "$hosting/Deps/GoEngine-Services/GFoundation" build -mod=readonly -o "$bundle/GFoundation.exe" .
go -C "$hosting" build -mod=readonly -buildmode=c-shared -o "$bundle/Hosting.dll" ./cmd/hosting
$compiler = (Resolve-Path "Bin/Windows_arm64/Tools/GameSproutScriptBuild.exe").Path
cmake -S GameSprout/GPlayer -B "$work/check" -A ARM64 `
    "-DGAMESPROUT_TEST_REPLICATION_COMPILER=$compiler" `
    "-DGAMESPROUT_TEST_HOSTING_SOURCE=$hosting" "-DGAMESPROUT_TEST_HOSTING_BUNDLE=$bundle"
cmake --build "$work/check" --config Release --target ServerHostingPackage
ctest --test-dir "$work/check" -C Release -R 'Player\.(StandaloneRequests|LocalRequests|HostingRequests)$' --no-tests=error --output-on-failure -V
```

测试单机和本地回环时，在独立的测试构建中只配置 `GAMESPROUT_TEST_REPLICATION_COMPILER`，不设置 Hosting 相关两项。编译器需要同版本的脚本模块和随 Editor 部署的 Clang。三个测试都使用正式编译器创建临时脚本工程，不改用户项目。

- [Player.StandaloneRequests](StandaloneRequests/check_standalone.py) 仅运行一个无窗口 Player，逐行检查 120 帧内的 22 条脚本记录，包含三种回滚、抛异常后合法开门、同一票据重试、无处理器和停止时取消投递。
- [Player.LocalRequests](check_requests.py) 使用回环 HTTP 测试控制器启动真实 Server 和三个无窗口 Player，共用下述开门断言。按真实心跳核对人数 2 → 3 → 2 → 3，验证席位复用。此项不覆盖外部 Hosting 的分配和释放。
- [Player.HostingRequests](check_requests.py) 通过独立 Hosting 分配一个真实 Server，先连接两名玩家。测试驱动只投递客户端点击和服务端移动信号，客户端展示值只从属性读取。测试接受任意一端先开门，核对一次提交、两端各一次变化、第三人首值、2 号离开再加入及新连接复用请求序号。最终由 Hosting 报告 `Released`。
- 立即 `Retry` 测试队列内合并。要检查请求到服后重放、等待对象确认时的 17 项往返、旧回执和每轮预算，另跑 [Player.ReplicationAdmission](../ReplicationAdmission/AdmissionChecks.cpp) 与 [Framework.RequestSession](../../../GameSproutFramework/Tests/RequestSessionChecks.cpp)。
- `Player.ReplicationAdmission` 还通过回环连接核对服务端和客户端看到的复制目标、控制代次和角色。先让当前控制者成功调用一次，再暂扣第二个请求。服务器撤权并将同一对象重新授予同一玩家后再投递，预期返回 `Control required`，原处理器调用次数仍为一次。

测试结束后检查各子进程退出。保留测试摘要，清理本次创建的临时工程、构建和服务产物。
