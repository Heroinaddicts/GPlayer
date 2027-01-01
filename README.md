# GPlayer 宿主与项目接入

GPlayer 负责加载启动包、启动和停止执行会话，管理游戏连接与窗口。项目可以使用 Framework 的玩家服务，也可以提供自己的宿主入口。

## 在工程里找到宿主 ABI

在已有的 GameLogic CMake 工程中引入 [HostApi.cmake](HostApi.cmake)。下面的 `GAMESPROUT_SOURCE_DIR` 指向仓库中的 `GameSprout` 源码目录。

```cmake
include("${GAMESPROUT_SOURCE_DIR}/GPlayer/HostApi.cmake")
target_link_libraries(GameLogic PRIVATE GameSproutHost::Api)
```

Visual Studio 中展开 `GameSproutHostApi` 可查看公开头。`GameSproutHost::Api` 是它的 CMake 别名，传递 `Api` 包含路径和 Runtime 的公开接口依赖。

| 头文件 | 用途 |
| --- | --- |
| [Api/GameSproutHost/ClientHostApi.h](Api/GameSproutHost/ClientHostApi.h) | `#include <GameSproutHost/ClientHostApi.h>`，客户端 `ClientHostAPI` 版本 2、`GetGameSproutClientHost`，以及窗口应用服务 |
| [Api/GameSproutHost/ServerHostApi.h](Api/GameSproutHost/ServerHostApi.h) | `#include <GameSproutHost/ServerHostApi.h>`，服务器 `ServerHostAPI` 版本 1、`GetGameSproutServerHost` |
| [Api/ReplicationWire.h](Api/ReplicationWire.h) | 内置连接线协议版本，供客户端、服务端和 Linux 模板核验使用 |

自定义联机项目按端生成 GameLogic，每份库必须提供本端 Host，可以同时提供对端入口。项目负责自己的协议和连接状态。宿主检查版本和 `Start`、`Tick`、`Stop`，在 Runtime 所有者线程调用它们。启动视图只在回调中有效，项目保留的数据由项目复制并释放。见[客户端示例](Tests/Multiplayer/README.md)和[服务端示例](Tests/ServerHost/README.md)。

## 目标端和脚本类型

客户端和服务器各自加载一份 GameLogic，要求 Runtime ABI 15、脚本 ABI 25 以及 [FrameworkModuleVersion](../GameSproutFramework/Api/GameSproutFramework/FrameworkApi.h) 7。脚本工具的 `--target client` 为默认目标，产物放入 `Library/ScriptBuild/Build/Output`。`--target server` 使用 `Library/ScriptBuildServer/Build/Output`。编译器在各自的 `Sources/GameLogic.target` 写入小写端名和 LF。两端分别装包。

宿主在调用脚本和 Host 入口前核验 `GetGameSproutFrameworkVersion()` 与 `GetGameSproutFrameworkTarget()`。客户端目标为 2，只导出 `GetGameSproutClientTarget` 端标识。服务器目标为 1，只导出 `GetGameSproutServerTarget` 端标识。缺标、双标或错端均拒绝，纯组件与自定义 Host 库同样需要标识。无脚本的客户端包可以省略动态库。

四种脚本都由 `#include <GameSproutFramework/Scripts.h>` 引入。

- 场景只挂接 `GFramework::ComponentScript`，用 `GAMESPROUT_COMPONENT_SCRIPT(Type)` 声明，目标恒为 `Any`。
- [项目脚本](../GameSproutFramework/Api/GameSproutFramework/Scripts.h) 继承 `GFramework::ClientScript`、`ServerScript` 或 `CommonScript`，分别用 `GAMESPROUT_CLIENT_SCRIPT(Type)`、`GAMESPROUT_SERVER_SCRIPT(Type)` 或 `GAMESPROUT_COMMON_SCRIPT(Type)` 声明。每个 Runtime 独立构造自己的项目模块。没有连接时客户端仍执行客户端模块与通用模块。

## 场景与形变资源

两个宿主按 [CurrentDataVersion](../PreparedResources/PreparedAssetType.h) 校验包内每个工件。清单的 `Type`、`DataVersion` 和 `Size` 必须是非负整数。换用新 SDK 后需要重新导入和打包。当前 Mesh 为 6，AnimationClip、Scene、Prefab、Model 和 Shader 为 4，AvatarMask 为 3。Mesh 的每个形变通道必须声明 `Mode`，取值为 `Clamped` 或 `LinearExtrapolation`。宿主不转换资源。

编辑器和 Player 共用场景文档与工件解码。客户端入场按首场景依赖表读取本地工件。资源可共享，每个实例的权重和实时修改由 Runtime 组件分别持有。无窗服务端按需读取逻辑骨架、动画和碰撞数据，装配作者默认值时允许包中省略纯显示资源。参与形变绑定、表面跟随或驱动求值的网格仍须保留。场景恢复后，跟随源和驱动引用的动画组件指向本次装配的实例，参数覆盖不写回场景。

独立配置 [Tests](Tests/CMakeLists.txt) 后运行 `ctest -R "^Player\.(ArtifactVersions|DeformationAssets|PackageDeformation|PackageServerLogic)$" --output-on-failure`。前两项验证清单、工件与外推区间，后两项通过同版 Runtime 验证两端场景重载、表面绑定和驱动参数。均不创建图形视口。

## 内置玩家连接

游戏包、GameLogic 与宿主一起重建。内置协议为 `GS.REPL.9`。服务端和客户端各从自己的 `Game/Player.json` 读取首场景。客户端收到 `ASSIGNED` 后准备本地资源、绑定本次票据、启动脚本，随后发送 `CLIENT_READY`。服务端校验票据、排队 `READY` 并提交入席。客户端收到完整首份玩家名册并核对本地身份后报告连接成功。

两端独立加载本地场景，节点、角色、输入和玩法均由项目维护。GPlayer 负责启动、装载、驱动与释放。内置握手、名册传输、顺序字节流和 RTT 由 [Framework 连接适配](../GameSproutFramework/Transport/ServiceLink.cpp) 处理。

## 从脚本获取服务

引入 [GFrameworkApi.h](../GameSproutFramework/Api/GFrameworkApi.h)，在 Runtime 所有者线程调用 `GFramework::GetServices(runtime)`。服务按 Runtime 注册。无连接客户端提供 `IClientService`、日志、名册及上下文，`GetLocalPlayer()` 返回空。服务器提供 `IServerService`、日志及数据访问服务。数据库和 Redis 尚无 Hosting 提供方，可执行请求经异步回调返回不可用。游戏自行处理失败，不保存连接凭据。

内置连接由连接适配层驱动服务。无连接客户端与自定义 Host 由 GPlayer 创建本端会话，逻辑更新前在所有者线程调用 `Pump`。两端的 `ILogService` 通过 Runtime 向标准错误输出项目日志。自定义 Host 仍自管网络。宿主在卸载 GameLogic 前清除服务回调。

- 通过 `GetPlayers()` 取得 `IPlayers`，启动时用 `RegistPlayerEvent` 注册 `Connected` 和 `Disconnected`。`SetContext` 存放不接管所有权的分层指针。不要在回调中捕获生命周期短于服务的对象。
- `IPlayer*` 仅在本次在线期间借用。保存 `Guid()` 的值，需要时用 `QueryPlayer` 重新查找。顶号时旧玩家先离线，新玩家在准入完成后上线。断线后立即销毁玩家，项目按 GUID 决定是否保留玩法状态。
- 服务端用 `GetServerService()` 的 `SendToPlayer` 或 `BroadcastToPlayers`，客户端用 `GetClientService()` 的 `SendToServer`。在入场前给对应服务注册一次 `RegistReceiver`，按项目自定格式解析连续字节，返回本次消费的前缀长度。返回 0 表示等待更多数据。缓冲区只在回调内有效，发送边界不能用作消息边界。

[握手字段与后台联调](Tests/Hosting/README.md#启动时选择物理后端) · [可靠 UDP 测试](Tests/ReliableUdp/README.md) · [窗口与帧计时](FramePacing.md) · [Linux 模板](Platforms/Linux/README.md)
