# Net 目录

桌面端的局域网实时协作模块（Android 不编译），基于 `QTcpServer` / `QTcpSocket`。

## CollabSession.h/.cpp

主要接口：

```cpp
void host(quint16 port, const QString& token);
void join(const QString& hostName, quint16 port, const QString& token);
void disconnectSession();
void sendState(const QJsonObject& state);
```

信号：`sceneStateReceived`、`statusChanged`、`peerChanged`。

## 协议要点

- 每行一个 Compact JSON + `\n`：`{"type":"state","token":"...","state":{...}}`
- `processSocket()` 按行拆分，`kMaxBufferedBytes = 8 * 1024 * 1024`，超限清空缓冲
- 主机收到状态后 `broadcast(payload, socket)` 转发给其他成员并排除来源，避免环形广播
- `token` 为空表示不鉴权；不匹配时断开并置状态 `"Collaboration: authentication failed"`

## 构建与现状

`../CMakeLists.txt` 以 `NET_SOURCES`（`GLOB_RECURSE "net/*.cpp" "net/*.h"`）编入桌面目标，链接 `Qt6::Network`；Android 分支不包含本目录。

当前同步策略是每 300 ms 比对全量场景哈希、变化即广播全量 JSON，并按逐对象时间戳做 last-writer-wins 合并。增量同步、断线重连、房间发现与冲突可视化尚未实现（计划 D7）。
