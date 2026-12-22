# Player 可靠 UDP 帧适配测试

从引擎仓库根目录使用独立构建目录。在 Windows 的 ARM64 开发者 PowerShell 中可运行下列命令。

```powershell
$build = Join-Path $env:TEMP ('PlayerReliableUdp-' + [guid]::NewGuid().ToString('N'))
cmake -S GameSprout/GPlayer/Tests/ReliableUdp -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build $build --parallel 6
ctest --test-dir $build --no-tests=error --output-on-failure -V
```

[独立工程](CMakeLists.txt)注册下表八个 `Player.ReliableUdp.*` 用例，直接链接 `Foundation::StandaloneNet` 和生产版 [ReliableUdpLink.cpp](../../Replication/ReliableUdpLink.cpp)。无需启动游戏、载入场景或连接外部主机。服务端使用系统分配的临时端口，Endpoints 会短暂验证显式 `0.0.0.0` 绑定，所有主动连接都指向本机回环。运行后核对并清理自建构建目录。

本套件验证传输和帧重组。连接建立后还须由[内置复制宿主](../../Replication/LocalReplication.cpp)核对实例、场景、物理后端和席位，完成首帧确认。游戏入场结果见[宿主联调](../Hosting/README.md#启动时选择物理后端)。

## 交接与边界

- 在同一所属线程创建、驱动和销毁连接。先 `Pump()` 再循环 `Poll(event)`，等待 Connected 后发送。客户端握手成功可能早于服务端接受连接，业务准入由上层确认。
- 默认只使用 IPv4 回环。显式监听支持数字单播或精确的 `0.0.0.0`，绑定失败直接报告。主动端只接受数字单播和非零端口。可靠传输不提供加密或应用身份认证。
- 每个有序消息的前 8 字节依次为大端 UInt32 整帧字节数及本分片字节偏移。后续最多 65,528 字节，除最后一片外都要填满。空帧只有两个零值字段。最大 4 MiB 的帧用 65 条消息，最后一条共 520 字节。顺序、重传、去重、确认和心跳由 Foundation 处理。
- 每个连接的待发队列最多 256 帧、8 MiB 有效负载。发送成功代表完整复制进队列。遇到 `send queue full` 时先推进再重试被拒的帧。底层队列暂满时适配层保留队首与偏移，下轮自行重试。
- 每条链路最多发布 512 个事件和 8 MiB 已完成负载，计入待连接与断开通知预留位置。每个连接另保存至多一帧重组数据。空间不足时暂停该连接的交付，消费事件后再次推进即可恢复。
- `Disconnect` 终止当前连接，已发布事件之后仍可读到一次断开通知。异步错误查事件的 Error，启动和入队错误查 LastError。`Close` 同步停止并清空链路，已经取走的事件由调用方持有。
- 正常退出时先释放监听、请求关闭会话，再同步关闭网络。Foundation 在销毁已建立的关联前尝试发送关闭通知。进程崩溃、断网或该通知丢失时，仍可能由超时清理。回环用例的时间上限只用于检测正常退出回退。

## 用例

| 用例 | 实际检查 |
| --- | --- |
| Endpoints | 回环、显式通配、非法地址、端口抢占、失败恢复与空轮询 |
| Framing | 空帧、分片边界、64 KiB 前后、4 MiB 上限、超限拒绝、按序双向逐字节比对 |
| Backpressure | 发送字节与帧数上限，暂停消费后按序恢复 2,048 帧，保留终态事件 |
| Lifetime | 主动与被动断开、重复断开、旧编号失效、重连、待发及握手期间关闭、端口复用 |
| Capacity | 32 路同时在线、拒绝第 33 路、逐席定向发送，由独立 Foundation 接收端检查最大帧的全部分片 |
| Replacement | 满员后先让旧客户端退出，再让新客户端完成握手。服务端一次推进须先收到旧连接断开，再收到新编号接入，旧编号失效且其他席位仍能收发 |
| InvalidFragments | 用 Foundation 接入并注入短头、超限、首片偏移、短片、变更总长和偏移跳跃，检查断开、诊断与连接名额回收 |
| TimelyClose | 客户端、服务端、先断开再关闭、析构四种退出方式。停止方不再推进，另一端须在两秒内收到断开事件 |
