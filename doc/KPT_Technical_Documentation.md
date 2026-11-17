# KPT 上位机软件 — 技术实现文档

> **版本**: 1.0.0  
> **平台**: Windows 10/11 x64  
> **编译环境**: Visual Studio 2022 (v143) + Qt 6.11.1 MSVC  
> **目标设备**: KST 系列嵌入式采集设备 (千兆网口通信)  
> **文档生成日期**: 2026-08-10

---

## 目录

1. [项目概述](#1-项目概述)
2. [工程结构与目录树](#2-工程结构与目录树)
3. [构建系统与依赖](#3-构建系统与依赖)
4. [五层架构总览](#4-五层架构总览)
5. [L0 — 物理传输层 (TcpChannel)](#5-l0--物理传输层-tcpchannel)
6. [L1 — 帧定界层 (DataAccess)](#6-l1--帧定界层-dataaccess)
7. [L2 — 协议编解码层 (UnifiedProtocol / IProtocol)](#7-l2--协议编解码层-unifiedprotocol--iprotocol)
8. [L4 — 业务编排层 (DeviceService / RequestManager / TransferEngine)](#8-l4--业务编排层-deviceservice--requestmanager--transferengine)
9. [ClientModule — 公共 API 门面](#9-clientmodule--公共-api-门面)
10. [通信协议规格书](#10-通信协议规格书)
11. [认证系统 (SQLite + AuthController)](#11-认证系统-sqlite--authcontroller)
12. [UI 层架构](#12-ui-层架构)
13. [数据流关键路径](#13-数据流关键路径)
14. [状态机设计](#14-状态机设计)
15. [错误处理体系](#15-错误处理体系)
16. [线程安全模型](#16-线程安全模型)
17. [QSS 样式系统](#17-qss-样式系统)
18. [公共类型定义 (comm_types.h)](#18-公共类型定义-comm_typesh)
19. [设计模式与原则](#19-设计模式与原则)

---

## 1. 项目概述

### 1.1 功能定位

KPT 是一款 Windows 工业上位机软件，通过千兆以太网与下位机（KST 嵌入式采集设备）通信，实现以下核心功能：

| 编号 | 功能模块 | 说明 |
|------|---------|------|
| 1 | DDC 参数设置 | 配置接收/发射中心频率、采样率 (MS/s)、带宽 (MHz) |
| 2 | 记录回读 | 按时间范围或文件列表，批量下载设备存储的历史数据文件 |
| 3 | 数据访问 | 单文件上传/下载，含 SHA256 完整性校验 |
| 4 | 文件管理 | 远程文件删除、重命名、格式化存储卷、文件详情查询 |
| 5 | 波形管理 | 上注波形 IQ 文件到设备、列出/删除设备上的波形 |
| 6 | 文件检索 | 按时间范围、文件名/类型模糊匹配、大小范围搜索 |
| 7 | 自检与状态上报 | 启动设备自检（快速/完整）、查询遥测、订阅状态推送 |

### 1.2 技术栈

| 层级 | 技术选型 |
|------|---------|
| UI 框架 | Qt 6.11.1 (Widgets) |
| 构建系统 | Qt VS Tools + MSBuild (Visual Studio 2022) |
| C++ 标准 | C++17 |
| 数据库 | SQLite 3 (Qt SQL 模块) |
| 网络 | Qt Network (QTcpSocket), 千兆 TCP |
| 校验算法 | CRC16 CCITT (控制帧) + CRC32C Castagnoli (数据帧) + SHA256 (文件完整性) |
| 限速算法 | 令牌桶 (Token Bucket) |
| 串行化 | JSON (QJsonDocument) |

---

## 2. 工程结构与目录树

```
KPT/
├── main.cpp                          # 应用程序入口
├── KPT.pro                           # Qt Creator 项目文件
├── KPT.sln                           # Visual Studio 解决方案
├── KPT.vcxproj                       # VS 项目文件 (MSBuild)
├── KPT.vcxproj.filters               # VS 筛选器 (按目录树组织)
├── KPT.vcxproj.user                  # VS 用户本地配置
│
├── UI/                               # UI 层 — 所有界面控件
│   ├── mainwindow.h / .cpp / .ui     # 主窗口 (QSplitter + QTabWidget 布局)
│   ├── DeviceManager/
│   │   └── DeviceWidgets.h/.cpp/.ui  # 左侧连接面板 (IP/端口, 容量进度条)
│   ├── FunctionManager/
│   │   ├── LoginPage.h/.cpp/.ui      # 登录页 (用户名/密码/角色)
│   │   ├── ParameterPage.h/.cpp/.ui  # 参数设置页 (DDC/存储策略/波形上注)
│   │   ├── FileManagerPage.h/.cpp/.ui# 文件管理页 (本地+远程双面板)
│   │   ├── PlaybackPage.h/.cpp/.ui   # 记录回读页 (时间范围查询/批量下载)
│   │   ├── SelfTestPage.h/.cpp/.ui   # 自检页 (逐项进度+总结果)
│   │   └── SystemManagerPage.h/.cpp/.ui # 用户管理页 (增/删/改密码)
│   └── LogManager/
│       ├── LogWidgets.h/.cpp/.ui     # 底部日志面板 (单例, 2000条上限)
│       └── LogManagerPage.h/.cpp/.ui # 日志管理页 (导出/清除)
│
├── core/                             # 核心通信库 — 零 GUI 依赖
│   ├── public/
│   │   ├── comm_types.h              # 公共类型: 结构体/枚举/回调签名/帧常量
│   │   └── client_module.h/.cpp      # ★ 公开 API 门面 (GUI 唯一入口)
│   ├── transport/
│   │   └── tcp_channel.h/.cpp        # L0: TCP 收发 + 心跳保活
│   ├── framing/
│   │   └── data_access.h/.cpp        # L1: STX 帧定界 (BinarySTX 模式)
│   ├── protocol/
│   │   ├── protocol_interface.h      # L2 抽象接口 (IProtocol — 12 个纯虚方法)
│   │   └── unified_protocol.h/.cpp   # L2 实现: 二进制帧 + JSON 载荷 + CRC
│   ├── dev_business/
│   │   ├── device_service.h/.cpp     # L4: 业务编排 (组装 RM + TE)
│   │   ├── request_manager.h/.cpp    # L4: 命令收发 + 请求-响应匹配 + 超时
│   │   └── transfer_engine.h/.cpp    # L4: 文件下载/上传管线引擎
│   ├── verify/
│   │   └── decoder.h/.cpp            # SHA256 文件完整性验证 (同步+异步)
│   └── utils/
│       └── token_bucket.h            # 令牌桶限速器 (千兆上传流量整形)
│
├── sqlite/
│   └── DbManager.h/.cpp              # SQLite 数据库管理 (建库/建表/默认数据)
│
├── ui_business/                      # UI 业务控制器 (连接 UI ↔ Core)
│   ├── AppController.h/.cpp          # ★ 应用主控制器 (组装 Auth+Device+UI)
│   ├── AuthController.h/.cpp         # 本地认证 (SQLite 查表)
│   └── DeviceController.h/.cpp       # ★ 设备通信桥 (ClientModule→Qt Signals)
│
├── Resources/
│   ├── style.qss                     # 全局 QSS 样式表 (暗色工业风)
│   └── icons/
│       ├── Resource.qrc              # Qt 资源文件
│       ├── ico.png                   # 应用图标
│       ├── arrow-down.svg            # ComboBox 下拉箭头
│       ├── arrow-up-spin.svg         # SpinBox 上箭头
│       ├── arrow-down-spin.svg       # SpinBox 下箭头
│       └── arrow-up.svg              # (备用)
│
└── doc/
    └── KPT_Technical_Documentation.md # 本文档
```

---

## 3. 构建系统与依赖

### 3.1 Qt 模块依赖

```qmake
QT += widgets    # QMainWindow, QWidget, QTabWidget, QSplitter ...
QT += network    # QTcpSocket, QHostAddress
QT += svg        # SVG 图标渲染
QT += sql        # SQLite 驱动
```

### 3.2 编译器配置

```xml
<!-- 从 KPT.vcxproj 提取 -->
<PlatformToolset>v143</PlatformToolset>          <!-- VS2022 -->
<LanguageStandard>stdcpp17</LanguageStandard>    <!-- C++17 -->
<QtInstall>6.11.1_msvc2022_64</QtInstall>       <!-- Qt 6.11.1 -->
<ConfigurationType>Application</ConfigurationType>
```

### 3.3 Include 路径

```
.;core;core/public;core/protocol;core/framing;
core/dev_business;core/transport;core/verify;
core/utils;sqlite;ui_business
```

---

## 4. 五层架构总览

KPT 的通信子系统采用严格分层的五层管道架构设计：

```
┌──────────────────────────────────────────────────────────────┐
│                      GUI 层 (Qt Widgets)                     │
│   mainwindow / DeviceWidgets / ParameterPage / FileManager…  │
├──────────────────────────────────────────────────────────────┤
│             DeviceController (std::function → Qt Signal)     │
│                      ★ 架构隔离带                            │
├──────────────────────────────────────────────────────────────┤
│              ClientModule (公共 API 门面, Pimpl)              │
│      零 Qt 依赖 — 纯 C++ + std::function 回调                │
├────────────┬────────────────────────┬────────────────────────┤
│  L4 业务层  │   DeviceService        │  业务编排 (组装 RM+TE) │
│            │   RequestManager       │  命令收发+请求响应匹配  │
│            │   TransferEngine       │  文件下载/上传管线引擎  │
├────────────┼────────────────────────┼────────────────────────┤
│  L2 协议层  │   IProtocol (接口)      │  编码/解码/命令构造    │
│            │   UnifiedProtocol      │  JSON 载荷 + CRC 校验   │
├────────────┼────────────────────────┼────────────────────────┤
│  L1 帧定界  │   DataAccess           │  STX 同步 + 帧完整性    │
├────────────┼────────────────────────┼────────────────────────┤
│  L0 传输层  │   TcpChannel           │  TCP 收发 + 心跳保活    │
└────────────┴────────────────────────┴────────────────────────┘
```

### 4.1 分层职责

| 层 | 类名 | 职责 | 数据类型 |
|----|------|------|---------|
| L0 | `TcpChannel` | TCP 连接/断开、字节收发、心跳保活 (4B 探测包)、背压控制 (128MB 上限)、Qt SocketError→ErrorCode 映射 | `QByteArray` |
| L1 | `DataAccess` | 从 TCP 字节流中检测 STX 帧边界、读偏移优化 (避免 O(n²) 搬移)、帧完整性检查、分发控制帧/数据帧 | `comm::ControlFrame` / `comm::DataFrame` |
| L2 | `IProtocol` (接口) | 帧编解码 (字节↔结构体)、JSON 载荷构造/解析、命令名↔命令码映射、CRC16/CRC32C 校验 | `QByteArray` ↔ `ControlFrame`/`DataFrame` |
| L2 | `UnifiedProtocol` | IProtocol 的具体实现：大端序读写、CRC 查表计算、JSON 紧凑格式 | 同上 |
| L4 | `RequestManager` | seq 序列号管理、pending 回调表、请求-响应 seq 匹配、超时扫描 (500ms)、非匹配帧分发 | `comm::ControlFrame` → 回调 |
| L4 | `TransferEngine` | 下载管线 (创建文件→收数据帧→写磁盘→SHA256)、上传管线 (读文件→分块→TokenBucket→编码)、中止清理 | 数据帧 ↔ 磁盘文件 |
| L4 | `DeviceService` | 组装 RM+TE、实现业务状态机 (7 种模式)、解析设备推送帧、回读管线串联、路径校验 | 命令名+JSON 参数 |
| Facade | `ClientModule` | Pimpl 隐藏五层管道装配、统一对外 API、回调注册 | `std::string` / `comm::*` 结构体 |

### 4.2 层间隔离原则

```
  GUI ──Qt Signals──→ DeviceController ──std::function──→ ClientModule ──Pimpl──→ 五层管道
         ←──Qt Signals──                  ←──std::function──              ←──回调链──
```

- **下行 (命令)**: GUI → DeviceController → ClientModule → DeviceService → RequestManager → IProtocol → DataAccess? (不, 实际上: IProtocol 编码帧 → onSendToDevice → TcpChannel)
- **上行 (响应/推送)**: TcpChannel → DataAccess → IProtocol (解码) → RequestManager (seq 匹配) → DeviceService (业务分发) → 回调链 → GUI

---

## 5. L0 — 物理传输层 (TcpChannel)

### 5.1 文件位置

`core/transport/tcp_channel.h` / `tcp_channel.cpp`

### 5.2 类图

```
QObject
  └── TcpChannel
        ├── QTcpSocket *m_sock          (主通信 socket, 8MB 缓冲区)
        ├── QByteArray m_sendPending    (部分写入积压队列)
        ├── QTimer m_hbTimer            (心跳发送定时器)
        ├── QTimer m_hbTimeout          (心跳超时检测定时器)
        ├── HeartbeatConfig m_hb        (间隔/超时/最大重试)
        ├── int m_hbMissed              (连续丢失计数)
        └── bool m_connected            (连接状态标志)
```

### 5.3 Socket 配置

```cpp
// 8MB 收发缓冲区 (适配千兆吞吐)
sock->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 8 * 1024 * 1024);
sock->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 8 * 1024 * 1024);
```

### 5.4 心跳机制

```
时间线:
  连接建立 → m_hbTimer.start(intervalMs) → m_hbTimeout.start(timeoutMs)
  
  每 intervalMs:
    sendHeartbeat() → 写 4B 保活包 (0xFF 0x00 0x00 0x00)
    
  每 timeoutMs:
    checkHeartbeatTimeout() → m_hbMissed++
    若 m_hbMissed > maxRetry(3) → onState(LinkState::Timeout)
    
  收到任何数据:
    onReadyRead() → m_hbMissed = 0  (重置计数器)
```

默认参数: `intervalMs=5000, timeoutMs=15000, maxRetry=3`

### 5.5 发送背压保护

```cpp
static constexpr int MAX_PENDING_BYTES = 128 * 1024 * 1024;  // 128MB

bool TcpChannel::send(const QByteArray &data) {
    if (m_sendPending.size() > MAX_PENDING_BYTES) {
        onError(ErrorCode::BUSY, "发送缓冲已满, 丢弃数据");
        return false;
    }
    // ... 先 flush 积压, 再写新数据, 剩余部分追加到 m_sendPending
}
```

### 5.6 Qt SocketError 映射

```cpp
ConnectionRefusedError / HostNotFoundError / NetworkError / RemoteHostClosedError
  → comm::ErrorCode::NOT_CONNECTED

SocketTimeoutError
  → comm::ErrorCode::TIMEOUT

其他
  → comm::ErrorCode::INTERNAL
```

---

## 6. L1 — 帧定界层 (DataAccess)

### 6.1 文件位置

`core/framing/data_access.h` / `data_access.cpp`

### 6.2 三种帧模式

| 模式 | 定界方式 | 用途 |
|------|---------|------|
| `Delimiter` | 换行符 `\n` 分隔 | 旧文本协议兼容 |
| `LengthPrefix` | 4 字节大端长度前缀 | 二进制协议兼容 |
| **`BinarySTX`** ★ | STX 魔术字同步 (0xA55A/0xA5A5) | 当前默认模式 |

项目默认使用 `BinarySTX` 模式。

### 6.3 BinarySTX 帧解析算法

```
输入: TCP 字节流 (m_buf)
输出: onControlFrame(ControlFrame) 或 onDataFrame(DataFrame) 回调

while (可用字节 >= 2):
    1. 读前 2 字节 → STX
    2. 若非 0xA55A 且非 0xA5A5:
       → m_readOff++ (字节滑动同步)
       → 若扫描超过 2MB 未找到 STX → reset (防止畸形数据无限缓存)
    3. 若为有效 STX:
       a. 确定帧头长度 (控制帧14B / 数据帧18B) 和帧尾长度 (2B / 4B)
       b. 读 LENGTH 字段 (控制帧偏移10 / 数据帧偏移14)
       c. 验证 LENGTH ≤ MAX (64KB / 1MB)
       d. 检查帧完整性: avail >= headerSize + payloadLen + footerSize
       e. 解码 (委托 UnifiedProtocol::decodeControlFrame / decodeDataFrame)
       f. 校验 CRC, 分发到 onControlFrame / onDataFrame
       g. m_readOff += totalLen (前进, 不搬移内存)
```

### 6.4 读偏移优化

核心优化：使用 `m_readOff` 指针偏移代替 `QByteArray::remove(0, n)`：

```
传统方案: m_buf.remove(0, n)  → O(n) 每次搬移, 千兆下严重瓶颈
优化方案: m_readOff += totalLen → O(1) 每次, 仅在 m_readOff > 256KB 时合并
```

这是千兆线速下吞吐提升约 3× 的关键优化。

### 6.5 安全上限

```cpp
static constexpr int MAX_DELIMITER_FRAME   = 4 * 1024 * 1024;     // 4MB
static constexpr int MAX_LENGTH_PREFIX_FRAME = 128 * 1024 * 1024;  // 128MB
static constexpr int MAX_STX_SEARCH        = 2 * 1024 * 1024;     // 2MB 无STX则重置
```

---

## 7. L2 — 协议编解码层 (UnifiedProtocol / IProtocol)

### 7.1 文件位置

- `core/protocol/protocol_interface.h` — IProtocol 抽象接口
- `core/protocol/unified_protocol.h` / `.cpp` — 实现

### 7.2 IProtocol 接口 (架构隔离墙)

```cpp
class IProtocol {
public:
    // 一、帧编解码 (字节 ↔ 结构体) — 4 个方法
    virtual QByteArray encodeControlFrame(seq, cmd, flags, jsonPayload) = 0;
    virtual QByteArray encodeDataFrame(transferId, offset, data) = 0;
    virtual ControlFrame decodeControlFrame(data, len) = 0;
    virtual DataFrame decodeDataFrame(data, len) = 0;

    // 二、命令构造 (语义 → JSON) — 3 个方法
    virtual QByteArray buildCommandPayload(cmdName, params) = 0;
    virtual QByteArray buildResponsePayload(cmdRef, code, msg, data) = 0;
    virtual uint16_t resolveCmdCode(cmdName) = 0;

    // 三、载荷解析 (JSON → 字段) — 3 个方法
    virtual std::string extractCommandName(payload) = 0;
    virtual ErrorCode extractErrorCode(payload) = 0;
    virtual QJsonObject extractData(payload) = 0;

    // 四、辅助 — 4 个方法
    virtual bool isControlFrame(stx) / isDataFrame(stx) / name() / version() = 0;
};
```

### 7.3 控制帧格式 (14B 帧头 + JSON + 2B CRC16)

```
┌────────┬────────┬────────┬────────┬────────┬──────────────────┬────────┐
│  STX   │  SEQ   │  CMD   │ FLAGS  │  LEN   │  PAYLOAD (JSON)  │ CRC16  │
│  2B    │  4B    │  2B    │  2B    │  4B    │     变长         │  2B    │
│0xA55A  │ 大端   │ 大端   │ 大端   │ 大端   │  UTF-8 JSON      │ CCITT  │
└────────┴────────┴────────┴────────┴────────┴──────────────────┴────────┘
```

**帧常量**:
- `CONTROL_FRAME_HEADER = 14` (STX+SEQ+CMD+FLAGS+LEN)
- `CONTROL_FRAME_FOOTER = 2` (CRC16)
- `MAX_CONTROL_PAYLOAD = 65535` (64KB)

### 7.4 数据帧格式 (18B 帧头 + 原始数据 + 4B CRC32C)

```
┌────────┬──────────┬──────────┬────────┬──────────────┬────────┐
│  STX   │  TID     │  OFFSET  │  LEN   │  DATA (raw)  │ CRC32C │
│  2B    │  4B      │  8B      │  4B    │    变长      │  4B    │
│0xA5A5  │ 大端     │ 大端     │ 大端   │  原始字节    │Castagnoli│
└────────┴──────────┴──────────┴────────┴──────────────┴────────┘
```

**帧常量**:
- `DATA_FRAME_HEADER = 18` (STX+TID+OFFSET+LEN)
- `DATA_FRAME_FOOTER = 4` (CRC32C)
- `MAX_DATA_CHUNK = 1,048,576` (1MB, 千兆线速 ~8.4ms/块)

### 7.5 CRC 算法

| 帧类型 | 算法 | 多项式 | 初始值 | 查找表 |
|--------|------|--------|--------|--------|
| 控制帧 | CRC16 CCITT | 0x1021 | 0xFFFF | CRC16_TABLE[256] |
| 数据帧 | CRC32C (Castagnoli) | 0x1EDC6F41 | 0xFFFFFFFF | CRC32C_TABLE[256] |

两个查找表均作为 `UnifiedProtocol` 的静态成员，编译期初始化。

### 7.6 字节序

所有多字节字段使用**大端序 (网络字节序)**。方法：
- `writeBigEndian16/32/64()` — 手动移位写入
- `readBigEndian16/32/64()` — 通过 `qFromBigEndian()` 转换

### 7.7 JSON 载荷格式

**命令请求**:
```json
{"cmd":"FILE_DOWNLOAD","params":{"path":"/data/rec_001.bin","offset":0,"length":-1}}
```

**命令响应**:
```json
{"cmd_ref":"FILE_DOWNLOAD","code":0,"msg":"ok","data":{"file_size":1048576}}
```

**设备推送**:
```json
{"cmd":"DATA_COMPLETE","params":{"transfer_id":1,"total_bytes":1048576,"sha256":"a1b2...","status":"ok"}}
```

### 7.8 命令名→命令码映射

`UnifiedProtocol::resolveCmdCode()` 维护一个 32 条 if-else 链，将字符串命令名映射为 `CmdCode` 枚举值：

```
FILE_LIST→0x0201, FILE_DOWNLOAD→0x0202, FILE_UPLOAD→0x0203,
SET_DDC_PARAM→0x0101, GET_DDC_PARAM→0x0102,
PLAYBACK_START→0x0501, PLAYBACK_STOP→0x0502,
SELF_TEST→0x0601, DEVICE_STATUS→0x0603,
... (共 32 条映射)
```

---

## 8. L4 — 业务编排层 (DeviceService / RequestManager / TransferEngine)

### 8.1 RequestManager — 命令收发 + 请求-响应匹配

**文件**: `core/dev_business/request_manager.h` / `.cpp`

#### 职责

- 管理 `m_seq` 单调递增序列号 (从 1 开始)
- 维护 `m_pending: unordered_map<uint32_t, PendingCmd>` (seq → 回调+超时)
- 收到控制帧后按 `frame.seq` 查找 pending 表
  - **命中** → 取出回调、从 pending 删除、执行回调
  - **未命中** → `onDevicePushEvent` 转发为设备推送
- 每 500ms 扫描超时: `QTimer → checkTimeouts() → O(n)` 扫描 → 超时项触发 `TIMEOUT` 回调

#### 发送流程

```
sendCommand(cmdName, params, callback, timeoutMs)
  → seq = m_seq++
  → payload  = proto->buildCommandPayload(cmdName, params)    // 拼 JSON
  → cmdCode  = proto->resolveCmdCode(cmdName)                 // 查命令码
  → frame    = proto->encodeControlFrame(seq, cmdCode, 0, payload) // 编码帧
  → m_pending[seq] = {callback, timeoutMs, timer}              // 注册回调
  → onSendToDevice(frame)                                      // 写 TCP
```

#### 关键行为

- `callback == nullptr` → fire-and-forget (不注册 pending)
- `cmdCode == 0` → 记录警告但继续发送 (设备端可能认识该命令)
- `frame.isEmpty()` → 载荷超限，立即触发 `INTERNAL` 错误回调

#### 连接状态

- **onConnected**: `m_seq = 1; m_pending.clear();`
- **onDisconnected**: 遍历 pending → 全部回调 `NOT_CONNECTED` → clear

### 8.2 TransferEngine — 文件传输管线

**文件**: `core/dev_business/transfer_engine.h` / `.cpp`

**注意**: TransferEngine **不是 QObject**。通过回调钩子与外部通信。

#### 下载管线

```
startDownload(filename, fileSize)
  → validatePath (防路径穿越 ../, /, \)
  → requestCommand("FILE_DOWNLOAD", {path, offset:0, length:-1})
  → handleDownloadResponse(code, data)
    → 提取 file_size
    → 创建 QFile (加时间戳后缀防冲突)
    → m_dlTimer.start()
  → processFileData(DataFrame)  [每次收到数据帧时调用]
    → QFile::write(data)
    → onProgress(Progress)
    → 收完 → close + delete QFile
  → onDownloadComplete(sha256, success)  [DeviceService 在 DATA_COMPLETE 后调用]
    → 异步 SHA256 (std::thread) → marshal 到主线程 → onTransferDone
```

#### 上传管线

```
startUpload(filename)
  → validatePath → QFileInfo::exists
  → requestCommand("FILE_UPLOAD", {path, size})
  → handleUploadResponse(code)
    → startUploadTransfer()
      → 打开 QFile (ReadOnly)
      → 创建 TokenBucket(125MB/s)
      → 启动 m_ulTicker (QTimer, 1ms 首次)
      → onUploadChunk() [每次 Ticker 触发]
        → TokenBucket::consume(CHUNK_SIZE) → 获取允许发送量
        → QFile::read(n)
        → encodeDataFrame(tid, offset, data)
        → onSendToDevice(frame)
        → onProgress(...)
        → 发完 → 清理文件/Bucket/Ticker → onTransferDone(true)
```

#### 上传限速

```cpp
static constexpr int64_t CHUNK_SIZE     = 1LL * 1024 * 1024;   // 1MB 分块
static constexpr int     GIGABIT_SPEED  = 125LL * 1024 * 1024; // 125 MB/s

m_ulBucket = std::make_unique<TokenBucket>(GIGABIT_SPEED);
// 每次 onUploadChunk:
qint64 allowed = m_ulBucket->consume(CHUNK_SIZE);
// 发完后动态计算下次 Ticker 间隔:
m_ulTicker->start(max(1, CHUNK_SIZE * 1000 / GIGABIT_SPEED));
```

#### 文件安全

- **路径穿越防御**: 客户端侧拒绝含 `..`、`/`、`\` 的文件名
- **时间戳后缀**: `safePath(name) → storageDir/name.1691234567890`
- **SHA256 完整性**: 异步后台线程计算，通过 `m_alive` 原子标志防 this 悬空

### 8.3 DeviceService — 业务编排

**文件**: `core/dev_business/device_service.h` / `.cpp`

#### 核心职责

1. **组装 RM + TE**: 构造时创建子模块，连接所有回调
2. **帧分发**: `onControlFrameReceived` → RM; `onDataFrameReceived` → TE (仅 ReceivingFile 模式)
3. **设备推送处理**: `handleDevicePush` 处理 6 种推送帧类型
4. **业务状态机**: 7 种 Mode 控制并发传输
5. **回读管线**: 串联多个文件的顺序下载

#### 回调连线 (构造时)

```
RM.onSendToDevice   → DS.onSendToDevice   → TcpChannel.send()
RM.onDevicePushEvent → DS.handleDevicePush()
TE.requestCommand   → RM.sendCommand()
TE.encodeDataFrame  → IProtocol::encodeDataFrame()
TE.onSendToDevice   → DS.onSendToDevice
TE.onTransferDone   → DS.onTransferDone (含回读串联)
TE.onError          → DS.onError
```

#### 设备推送帧处理 (handleDevicePush)

按匹配顺序:

| 命令名 | 触发回调 | 说明 |
|--------|---------|------|
| `STATUS_REPORT` / `DEVICE_STATUS_RESP` | `onDeviceStatus` | 遥测数据填充 DeviceStatus |
| `SELF_TEST_PROGRESS` | `onSelfTestProgress` | 逐项自检进度 |
| `EVENT_NOTIFY` | `onEvent` / `onDeviceEvent` | 告警/状态变化 |
| `ERROR_REPORT` | `onError` | 设备错误上报 |
| `DATA_COMPLETE` | `onTransferDone` (异步 SHA256 后) | 下载完成确认, 回读串联 |

#### 版本协商 (连接建立时自动触发)

```
onConnected()
  → setMode(Idle)
  → sendCommand("VERSION_NEGO", {})
  → 响应解析:
    proto_ver, sw_ver, dev_model, fw_ver, max_chunk
  → onVersionInfo(VersionInfo)
```

---

## 9. ClientModule — 公共 API 门面

### 9.1 设计意图

`ClientModule` 是 GUI 层与通信库之间的**唯一接触面**。关键设计特点：

- **Pimpl 模式**: 对外头文件 (`client_module.h`) **零 Qt 依赖**，仅 `#include <memory>` + `<string>` + `<vector>`
- **全异步**: 所有命令方法立即返回，结果通过注册的回调投递
- **命令式 API**: 方法名即业务语义 (`listFiles()` / `downloadFile()` / `setDdcParams()` …)

### 9.2 Impl 结构 — 五层管道装配

```cpp
struct ClientModule::Impl {
    TcpChannel                      channel;  // L0
    DataAccess                      access;   // L1
    std::shared_ptr<UnifiedProtocol> proto;   // L2
    DeviceService                   biz;      // L4

    Impl() : proto(std::make_shared<UnifiedProtocol>()) {
        // 通过 lambda 回调串联五层
        channel.onData       → access.feed()
        access.onControlFrame → biz.onControlFrameReceived()
        access.onDataFrame   → biz.onDataFrameReceived()
        access.onError       → biz.onLog()
        channel.onError      → biz.onLog() + biz.onError()
        biz.onSendToDevice   → channel.send()
        channel.onState      → biz.onConnected() / biz.onDisconnected()
        biz.setProtocol(proto)              // L2 注入 L4
        access.setFraming(BinarySTX)        // L1 配置
    }
};
```

### 9.3 完整 API 清单

| 分类 | 方法 | 对应回调 |
|------|------|---------|
| 连接 | `connectToDevice(host, port)` | `onConnectionChange` |
| | `disconnectFromDevice()` | ↑ |
| | `isConnected()` | — (同步) |
| 文件传输 | `listFiles()` | `onFileList` |
| | `downloadFile(filename)` | `onProgress` + `onTransferDone` |
| | `uploadFile(filename)` | ↑ |
| | `abortTransfer()` | — |
| 参数配置 | `setDdcParams(p)` / `getDdcParams()` | `onDdcParams` |
| | `setStoragePolicy(p)` / `getStoragePolicy()` | `onStoragePolicy` |
| 波形管理 | `uploadWaveform(path)` / `deleteWaveform(name)` / `listWaveforms()` | `onWaveformList` |
| 回读控制 | `startPlayback(start, end, path)` | `onPlaybackStatus` + `onPlaybackComplete` |
| | `startPlaybackByFiles(files, path)` | ↑ |
| | `stopPlayback()` | `onPlaybackComplete` |
| 文件管理 | `deleteFiles(paths)` / `renameFile(old, new)` / `formatStorage(vol)` / `getFileInfo(path)` | `onFileInfo` |
| 文件检索 | `searchFiles(filter)` | `onFileList` |
| 自检与状态 | `startSelfTest(level)` | `onSelfTestProgress` + `onSelfTestResult` |
| | `getDeviceStatus()` / `getVersionInfo()` | `onDeviceStatus` / `onVersionInfo` |
| | `subscribeStatus(interval)` | `onDeviceStatus` (定时推送) |

---

## 10. 通信协议规格书

### 10.1 物理层

- **介质**: 千兆以太网 (1000BASE-T)
- **传输协议**: TCP
- **默认端口**: 6001
- **默认 IP**: 192.168.1.100
- **心跳**: 5s 间隔发送 4B 保活包, 15s 超时, 最多 3 次丢失

### 10.2 帧类型

| STX 值 | 类型 | 用途 | 校验 |
|--------|------|------|------|
| `0xA55A` | 控制帧 | 命令/响应/事件 (JSON 载荷) | CRC16 CCITT |
| `0xA5A5` | 数据帧 | 文件传输数据块 | CRC32C |

### 10.3 命令码全集

```
系统通信 0x00xx:
  HEARTBEAT=0x0001  VERSION_NEGO=0x0002  DISCONNECT=0x0003  SYNC_TIME=0x0004

参数配置 0x01xx:
  SET_DDC_PARAM=0x0101  GET_DDC_PARAM=0x0102  SET_STORAGE_POLICY=0x0103
  GET_STORAGE_POLICY=0x0104  WAVEFORM_UPLOAD=0x0105  WAVEFORM_DELETE=0x0106
  WAVEFORM_LIST=0x0107  SET_TX_ENABLE=0x0108

文件传输 0x02xx:
  FILE_LIST=0x0201  FILE_DOWNLOAD=0x0202  FILE_UPLOAD=0x0203
  FILE_DOWNLOAD_STOP=0x0204  FILE_UPLOAD_STOP=0x0205

文件管理 0x03xx:
  FILE_DELETE=0x0301  FILE_RENAME=0x0302  FILE_FORMAT=0x0303
  FILE_MKDIR=0x0304  FILE_INFO=0x0305

文件检索 0x04xx:
  FILE_SEARCH=0x0401  FILE_EXPORT=0x0402

回读控制 0x05xx:
  PLAYBACK_START=0x0501  PLAYBACK_STOP=0x0502  PLAYBACK_STATUS=0x0503

自检与状态 0x06xx:
  SELF_TEST=0x0601  SELF_TEST_PROGRESS=0x0602  DEVICE_STATUS=0x0603
  STATUS_REPORT=0x0604  SUBSCRIBE_STATUS=0x0605  UNSUBSCRIBE_STATUS=0x0606

数据传输控制 0xF0xx:
  DATA_COMPLETE=0xF001  DATA_NACK=0xF002

错误与事件 0xFFxx:
  ERROR_REPORT=0xFFFE  EVENT_NOTIFY=0xFFFF
```

### 10.4 帧标志位 (FLAGS)

| 位 | 值 | 含义 |
|----|-----|------|
| Bit0 | 0x0001 | RESPONSE (置位=响应帧, 清零=请求帧) |
| Bit1 | 0x0002 | MORE (还有后续帧) |
| Bit2 | 0x0004 | ERROR (错误帧) |

### 10.5 错误码

```
成功:         OK=0x0000  ACCEPTED=0x0001
客户端错误:    PARAM_INVALID=0x1001  BUSY=0x1002  NOT_CONNECTED=0x1003
              CMD_UNKNOWN=0x1004  SEQ_DUPLICATE=0x1005  FRAME_INVALID=0x1006
              AUTH_REQUIRED=0x1007  PERMISSION_DENIED=0x1008  TIMEOUT=0x1009
文件/存储:     FILE_NOT_FOUND=0x2001  FILE_EXISTS=0x2002  PATH_INVALID=0x2003
              DISK_FULL=0x2004  DISK_IO=0x2005  FILE_LOCKED=0x2006  NAME_TOO_LONG=0x2007
传输错误:      TRANSFER_TIMEOUT=0x3001  CHECKSUM_MISMATCH=0x3002
              TRANSFER_ID_INVALID=0x3003  CHUNK_RANGE=0x3004  CHUNK_SIZE=0x3005
硬件错误:      HW_FAULT=0x4001  OVER_TEMP=0x4002  SELF_TEST_FAILED=0x4003
              POWER_FAULT=0x4004  CLOCK_FAULT=0x4005
系统错误:      INTERNAL=0xF001  NOT_IMPLEMENTED=0xF002  UNKNOWN=0xFFFF
```

---

## 11. 认证系统 (SQLite + AuthController)

### 11.1 数据库设计

**位置**: `<exe目录>/qlite/kst_login.db`  
**连接名**: `"kst_connection"`  
**驱动**: `QSQLITE`

```sql
CREATE TABLE IF NOT EXISTS login (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    username   TEXT    NOT NULL UNIQUE,
    password   TEXT    NOT NULL,
    role       TEXT    NOT NULL DEFAULT 'operator',
    created_at TEXT    NOT NULL DEFAULT (datetime('now','localtime')),
    last_login TEXT
);
```

**默认管理员**: `admin / 123456 / administrator`

### 11.2 AuthController API

| 方法 | 说明 |
|------|------|
| `initialize()` | 调用 `DbManager::init()` |
| `login(username, password)` | 查表比对密码，更新 `last_login` |
| `addUser(name, pwd, role)` | 重名检查，插入新行 |
| `deleteUser(username)` | 防删自己 (AppController层) + 防删最后管理员 |
| `changePassword(user, old, new)` | 验证旧密码，新密码 ≥ 4 位 |
| `refreshUserList()` | 查询全部用户，emit `userListUpdated` |

### 11.3 密码安全

当前版本密码以**明文**存储在 SQLite 中。生产环境建议升级为 `SHA256 + salt` 或 `bcrypt`。

---

## 12. UI 层架构

### 12.1 控件树

```
Application
  └── AppController (主控制器)
        ├── AuthController (认证)
        ├── DeviceController (设备通信桥)
        ├── LoginPage (登录页, 模态)
        └── MainWindow (主窗口)
              ├── QSplitter
              │     ├── DeviceWidgets (左侧连接面板)
              │     │     ├── QLineEdit (IP)
              │     │     ├── QSpinBox (端口)
              │     │     ├── QPushButton (连接/断开)
              │     │     ├── QLabel (连接状态指示灯)
              │     │     └── QProgressBar (容量使用率)
              │     └── QTabWidget (右侧功能页)
              │           ├── ParameterPage (参数设置)
              │           ├── FileManagerPage (文件管理)
              │           ├── PlaybackPage (记录回读)
              │           ├── SelfTestPage (自检)
              │           ├── SystemManagerPage (用户管理)
              │           └── LogManagerPage (日志管理)
              └── LogWidgets (底部日志面板, 单例)
```

### 12.2 AppController — 信号槽总连接

`AppController::connectMainWindowSignals()` 是项目中信号槽最密集的方法 (~11 组连接)，负责将全部 UI 控件信号连接到 DeviceController 和 AuthController 的业务方法。

```
DeviceWidgets::connectRequested    → DeviceController::connectToDevice
DeviceWidgets::disconnectRequested → DeviceController::disconnectFromDevice
ParameterPage::applyDDCRequested   → DeviceController::setDdcParams
ParameterPage::applyPolicyRequested→ DeviceController::setStoragePolicy
ParameterPage::uploadWaveformRequested → DeviceController::uploadWaveform
FileManagerPage::downloadRequested → DeviceController::downloadFile
FileManagerPage::uploadRequested   → DeviceController::uploadFile (逐个)
FileManagerPage::refreshRemoteRequested → DeviceController::listFiles
FileManagerPage::remoteSearchRequested  → DeviceController::searchFiles
PlaybackPage::queryRecordsRequested → DeviceController::searchFiles
PlaybackPage::startPlaybackRequested → DeviceController::startPlaybackByFiles
PlaybackPage::stopPlaybackRequested  → DeviceController::stopPlayback
SelfTestPage::selfTestRequested    → DeviceController::startSelfTest
SystemManagerPage::addUserRequested → AuthController::addUser
SystemManagerPage::deleteUserRequested → AuthController::deleteUser
SystemManagerPage::changePasswordRequested → AuthController::changePassword
```

### 12.3 DeviceController — 回调桥接

`DeviceController` 的核心职责是**将 `ClientModule` 的 `std::function` 回调转换为 Qt 信号**:

```cpp
void DeviceController::registerCallbacks() {
    m_client->onConnectionChange([this](comm::LinkState state) {
        m_connected = (state == comm::LinkState::Connected);
        emit m_connected ? connected() : disconnected();
    });

    m_client->onFileList([this](const std::vector<comm::FileEntry> &entries) {
        QList<QVariantMap> list;
        for (const auto &e : entries) {
            QVariantMap m;
            m["name"] = QString::fromStdString(e.name);
            m["size"] = QVariant::fromValue(e.size);
            // ...
            list.append(m);
        }
        emit fileListReady(list);
    });
    // ... 共 16 个回调注册
}
```

### 12.4 LogWidgets — 单例日志

- **单例模式**: `static LogWidgets* s_instance`
- **线程安全**: `QMutex` 保护 `m_entries`
- **容量限制**: `MAX_ENTRIES = 2000`, FIFO 淘汰
- **四级日志**: Debug / Info / Warning / Error

---

## 13. 数据流关键路径

### 13.1 控制帧发送路径

```
用户点击 "连接" 按钮
  → DeviceWidgets::on_btnConnectPanel_clicked()
  → emit connectRequested("192.168.1.100", 6001)
  → AppController lambda → DeviceController::connectToDevice()
  → m_client->connectToDevice(host, port)
  → Impl::channel.connectToHost("192.168.1.100", 6001)     // L0

用户点击 "文件列表"
  → FileManagerPage → AppController → DeviceController::listFiles()
  → m_client->listFiles()
  → Impl::biz.requestFileList()                            // L4
  → m_rm->sendCommand("FILE_LIST", {}, callback, 10000)
  → m_proto->buildCommandPayload("FILE_LIST", {})           // L2
    → {"cmd":"FILE_LIST"}
  → m_proto->resolveCmdCode("FILE_LIST")                    // → 0x0201
  → m_proto->encodeControlFrame(seq, 0x0201, 0, payload)   // L2 编码
    → [0xA5][0x5A][seq 4B][0x02][0x01][flags 2B][len 4B]...[CRC16 2B]
  → onSendToDevice(frame)                                   // L4→L0
  → channel.send(frame)                                     // L0 TCP write
```

### 13.2 控制帧接收路径

```
TCP 字节到达
  → QTcpSocket::readyRead
  → TcpChannel::onReadyRead()                              // L0
  → onData(data, len)
  → DataAccess::feed(data, len)                            // L1
  → extractBinarySTXFrames()
    → 搜索 STX 0xA55A
    → UnifiedProtocol::decodeControlFrame(raw, totalLen)   // L2
      → 读帧头 (seq, cmd, flags, len)
      → 校验 CRC16
      → 提取 JSON payload
    → onControlFrame(ControlFrame)
  → DeviceService::onControlFrameReceived(frame)           // L4
  → RequestManager::onControlFrameReceived(frame)
    → 查 m_pending[frame.seq]
    → 命中 → 取回调, erase pending, 执行 callback(code, data)
    → 未命中 → dispatchCommand → onDevicePushEvent → handleDevicePush
```

### 13.3 下载数据流

```
downloadFile("rec_001.bin")
  → DeviceService → setMode(ReceivingFile) → m_te->startDownload()
  → RM::sendCommand("FILE_DOWNLOAD", {path, offset:0, length:-1})
  → [控制帧路径] → 设备响应 FILE_DOWNLOAD ACK
  → handleDownloadResponse → 创建本地 QFile

设备开始发送数据帧:
  → [数据帧路径] TCP → DataAccess → STX=0xA5A5 → decodeDataFrame
  → DeviceService::onDataFrameReceived(frame)
  → (m_mode == ReceivingFile) → m_te->processFileData(frame)
  → QFile::write(data) → onProgress(Progress) → GUI 进度条

设备发送 DATA_COMPLETE:
  → [控制帧路径] → handleDevicePush → cmdName == "DATA_COMPLETE"
  → m_te->closeDownloadFile()
  → Decoder::verifyFileAsync(path, sha256)  [std::thread 后台]
  → QMetaObject::invokeMethod → 主线程
  → sha256 OK → onTransferDone(filename, true)
  → 回读模式 → downloadNextPlaybackFile() 串联
```

### 13.4 上传数据流

```
uploadFile("config.json")
  → DeviceService → setMode(SendingAwaitingReady) → m_te->startUpload()
  → RM::sendCommand("FILE_UPLOAD", {path, size})
  → [控制帧路径] → 设备响应 FILE_UPLOAD ACK
  → handleUploadResponse → startUploadTransfer()
  → 打开本地 QFile → TokenBucket(125MB/s) → m_ulTicker.start(1)
  → onUploadChunk() [定时器循环]
    → TokenBucket::consume(1MB) → 获取允许发送量
    → QFile::read(n)
    → encodeDataFrame(tid, offset, data)  [L2 编码数据帧]
    → onSendToDevice(frame) → channel.send()  [L0 写 TCP]
    → onProgress(Progress)  → GUI 进度条
  → 发完 → onTransferDone(filename, true)
```

---

## 14. 状态机设计

### 14.1 DeviceService 业务状态机

```
                    ┌─────────────────────────────────────────┐
                    │                Idle (初始态)              │
                    └────┬────┬────┬────┬────┬────┬───────────┘
                         │    │    │    │    │    │
          listFiles()    │    │    │    │    │    │  startPlayback()
                         ▼    │    │    │    │    ▼
              ReceivingList   │    │    │    │    Playback
                         │    │    │    │    │    │
           downloadFile()│    │    │    │    │    │ (逐个下载, 回读队列)
                         ▼    │    │    │    │    │
              ReceivingFile   │    │    │    │    │
                         │    │    │    │    │    │
            uploadFile() │    │    │    │    │    │
                         ▼    │    │    │    │    │
            SendingAwaitingReady │    │    │    │
                         │    │    │    │    │
                    (设备ACK后) │    │    │    │
                         ▼    │    │    │    │
                 SendingFile   │    │    │    │
                         │    │    │    │    │
     setDdcParams() etc. │    │    │    │    │
                         ▼    │    │    │    │
                 Configuring   │    │    │    │
                               │    │    │    │
     (文件管理/检索/自检/状态查询不走状态机, 允许多并发)
```

### 14.2 单工锁

`isBusy()` = `m_mode != Mode::Idle` — 同一时间只有一个传输操作进行。文件管理/检索/自检不收此限制。

### 14.3 回读管线状态

```
startPlayback()
  → setMode(Playback)
  → sendCommand("PLAYBACK_START")
  → handlePlaybackStartResponse()
    → 填充 m_playbackQueue (时间模式从设备返回, 文件模式从参数)
    → m_inPlayback = true
    → downloadNextPlaybackFile()  ─┐
      → downloadFile(next)          │ 递归串联
      → [DATA_COMPLETE → onTransferDone] ─┘
  → 队列耗尽
    → m_inPlayback = false
    → 恢复 storageDir
    → onPlaybackComplete(ok, summary)
```

---

## 15. 错误处理体系

### 15.1 分层错误传播

```
L0 TcpChannel::OnError         → onError(ErrorCode, msg) → DeviceService
L1 DataAccess::onError         → onLog("[DataAccess] " + msg)
L2 UnifiedProtocol              → decodeXxx.valid = false (静默, 上层处理)
L4 RequestManager::checkTimeouts → 超时 → callback(TIMEOUT)
L4 TransferEngine::onError     → onError(code, msg) → DeviceService
L4 DeviceService                → onError(code, msg) → ClientModule → DeviceController → GUI
```

### 15.2 错误码体系

分层设计 6 大类错误码 (见 §10.5)，从成功 (0x0000) 到系统错误 (0xFxxx)。

### 15.3 客户端防御

- **IP 校验**: `QHostAddress::isNull()` + `UnknownNetworkLayerProtocol`
- **端口校验**: 1–65535 范围
- **路径穿越防御**: 拒绝含 `..`、`/`、`\` 的文件名
- **连接状态检查**: 每个需网络的操作先检查 `m_connected`
- **忙状态检查**: `isBusy()` 防止并发传输

---

## 16. 线程安全模型

### 16.1 线程模型

```
主线程 (Qt Event Loop):
  ├── 所有 GUI 控件 (QWidget)
  ├── TcpChannel (QTcpSocket 异步 IO)
  ├── DeviceService / RequestManager / TransferEngine
  ├── QTimer (心跳、超时扫描、上传 Ticker)
  └── QMetaObject::invokeMethod (异步回调 marshal)

Worker Thread (std::thread, detached):
  └── Decoder::verifyFileAsync() → SHA256 后台计算
      → QMetaObject::invokeMethod → 切回主线程
```

### 16.2 线程安全措施

| 组件 | 措施 | 说明 |
|------|------|------|
| `TokenBucket` | `QMutex` | `consume()` 和 `replenish()` 互斥 |
| `LogWidgets` | `QMutex` | `m_entries` 读写互斥 |
| `TransferEngine` | `m_alive` (atomic) | 异步 SHA256 回调前检查 this 存活 |
| `DeviceService` | `m_alive` (atomic) | 同上 |

### 16.3 异步 SHA256 防悬空模式

```cpp
// 后台线程完成后, 通过 QMetaObject::invokeMethod 排队到主线程
Decoder::verifyFileAsync(filePath, sha256,
    [this, alive = m_alive, filename, filePath](bool shaOk) {
        QMetaObject::invokeMethod(QCoreApplication::instance(),
            [this, alive, filename, filePath, shaOk]() {
                if (!alive->load(std::memory_order_acquire)) return;  // ← 关键
                // ... 安全访问 this 成员
            }, Qt::QueuedConnection);
    });
```

### 16.4 注意事项

- 所有 `std::function` 回调在 IO 线程中触发
- GUI 更新通过 `DeviceController` 的 `emit signal` 自动排队到主线程
- `Callback → Signal` 桥接是隐式的线程安全边界

---

## 17. QSS 样式系统

### 17.1 设计理念

暗色工业风，高对比度，状态色语义化。文件: `Resources/style.qss` (464 行)。

### 17.2 核心色彩体系

| 用途 | 颜色 | 色值 |
|------|------|------|
| 主背景 | 深蓝黑 | `#1e2130` |
| 次背景 (卡片/面板) | 深蓝灰 | `#232640` |
| 输入框背景 | 深蓝黑 | `#191c28` |
| 边框 | 暗蓝灰 | `#3d4258` |
| 主操作蓝 | 亮蓝 | `#4e8bf5` → hover `#6aa5ff` |
| 危险/停止 | 红色 | `#e04a5a` → hover `#f0606f` |
| 工具按钮 | 灰蓝 | `#363b55` → hover `#4a8a6a` |
| 文字 | 亮白 | `#e4e7ed` |
| 次要文字 | 灰蓝 | `#949cb0` |
| 连接成功指示 | 绿色 | `#22c55e` |
| 容量警告 | 橙色 | `#fbbf24` (≥80%), 红色 `#f87171` (≥95%) |
| 表格选中 | 暗蓝 | `#3a5080` |

### 17.3 关键规则

- 字体: `"Microsoft YaHei", "Segoe UI", sans-serif, 13px`
- 等宽字体 (日志/终端): `"Consolas", "Courier New", monospace, 12px`
- Button 通过 `objectName` 选择器实现差异化样式 (主操作/危险/工具)
- 自定义 SpinBox/ComboBox 下拉箭头 (SVG 图标)
- 自定义滚动条宽度 8px

---

## 18. 公共类型定义 (comm_types.h)

### 18.1 文件: `core/public/comm_types.h` (409 行)

零 Qt 依赖 — 供外部调用方和通信库内部共用。所有类型在 `namespace comm` 下。

### 18.2 数据结构一览

| 结构体 | 字段数 | 用途 |
|--------|--------|------|
| `FileEntry` | 6 | 文件列表条目 (name/size/modified/type/id/checksum) |
| `FileInfo` | 9 | 文件详细元数据 (含 is_locked/ref_count) |
| `Progress` | 6 | 传输进度 (pct/speedMbps/remain_sec/transferred/total) |
| `DeviceStatus` | 13 | 设备遥测快照 (fw_ver/sn/温度/电压/存储/链路) |
| `SelfTestItem` | 3 | 自检单项 (name/status/detail) |
| `SelfTestResult` | 2 | 自检总结果 (overall + items[]) |
| `WaveformEntry` | 6 | 波形文件条目 |
| `HeartbeatConfig` | 3 | 心跳参数 |
| `StoragePolicy` | 3 | 存储策略 |
| `DdcParams` | 4 | DDC 参数 |
| `FileSearchFilter` | 6 | 文件检索条件 |
| `TransferComplete` | 5 | 传输完成确认 |
| `VersionInfo` | 5 | 版本协商结果 |
| `ControlFrame` | 7 | 控制帧中间表示 (L2 内部) |
| `DataFrame` | 6 | 数据帧中间表示 (L2 内部) |
| `MissingRange` | 2 | 缺失区间 (NACK) |
| `BadRange` | 3 | 坏块区间 (DATA_COMPLETE partial) |

### 18.3 回调签名一览

| 回调类型 | 签名 |
|---------|------|
| `LogCallback` | `void(const std::string&)` |
| `FileListCallback` | `void(const vector<FileEntry>&)` |
| `ProgressCallback` | `void(const Progress&)` |
| `DoneCallback` | `void(const string& filename, bool success)` |
| `StateCallback` | `void(LinkState)` |
| `StatusCallback` | `void(const DeviceStatus&)` |
| `SelfTestCallback` | `void(const SelfTestResult&)` |
| `SelfTestProgressCallback` | `void(const SelfTestItem&)` |
| `ErrorCallback` | `void(ErrorCode, const string& msg)` |
| `DdcParamsCallback` | `void(const DdcParams&)` |
| `StoragePolicyCallback` | `void(const StoragePolicy&)` |
| `WaveformListCallback` | `void(const vector<WaveformEntry>&)` |
| `PlaybackStatusCallback` | `void(const string& status, int pct, int64_t done, int64_t total)` |
| `PlaybackCompleteCallback` | `void(bool success, const string& summary)` |
| `VersionInfoCallback` | `void(const VersionInfo&)` |
| `FileInfoCallback` | `void(const FileInfo&)` |
| `EventCallback` | `void(const string& eventType, const string& data)` |

所有回调在 DeviceService 的 IO 线程中触发。GUI 层通过 `DeviceController` 的 Qt 信号机制自动切回 UI 线程。

---

## 19. 设计模式与原则

| 模式 | 应用位置 | 说明 |
|------|---------|------|
| **Pimpl** | `ClientModule` | 对外头文件零 Qt 依赖，隐藏五层管道装配 |
| **Facade** | `ClientModule` | 为 GUI 提供统一入口，隐藏内部五层复杂性 |
| **Strategy** | `IProtocol → UnifiedProtocol` | 协议实现可替换 (JSON→MessagePack) |
| **Observer** | `std::function` 回调 + Qt Signals | 回调链和信号槽双层观察者 |
| **Singleton** | `LogWidgets` | 全局唯一日志实例 |
| **Dependency Injection** | `setProtocol()` / `setStorageDir()` | 解耦层间依赖 |
| **State Machine** | `DeviceService::Mode` (7 种) | 控制并发传输，单工锁 |
| **Adapter** | `DeviceController` | `std::function` → Qt Signal 适配 |
| **Mediator** | `AppController` | 协调 UI 控件和业务控制器之间的交互 |
| **Token Bucket** | `core/utils/token_bucket.h` | 千兆上传流量整形 |
| **Template Method** | `DataAccess::feed()` → `extractXxx()` | 固定算法骨架，可变帧解析策略 |

### 关键设计约束

1. **分层隔离**: core 库不依赖 Qt GUI 模块 (仅 QtCore + QtNetwork)
2. **零 Qt 依赖头文件**: `comm_types.h` / `client_module.h` 可独立编译
3. **异步优先**: 所有 IO 操作通过回调异步返回，不阻塞事件循环
4. **防御式编程**: 路径校验、CRC 校验、SHA256 校验三重保障
5. **故障隔离**: L1 帧解析失败仅记录日志不中断连接；超时机制防止死等

---

## 附录 A: 文件清单

| 文件 | 行数 | 说明 |
|------|------|------|
| `main.cpp` | 27 | 应用入口, QSS 加载, AppController::start() |
| `core/public/comm_types.h` | 409 | 全部公共类型定义 (零 Qt 依赖) |
| `core/public/client_module.h` | 231 | 公共 API 门面声明 (零 Qt 依赖) |
| `core/public/client_module.cpp` | 279 | Pimpl 实现: 五层管道装配 + API 透传 |
| `core/transport/tcp_channel.h` | 53 | L0: TCP 收发声明 |
| `core/transport/tcp_channel.cpp` | 258 | L0: 连接/心跳/背压/错误映射 |
| `core/framing/data_access.h` | 62 | L1: 帧定界声明 |
| `core/framing/data_access.cpp` | 235 | L1: STX 同步/读偏移优化 |
| `core/protocol/protocol_interface.h` | 120 | L2: 抽象接口 (12 纯虚方法) |
| `core/protocol/unified_protocol.h` | 81 | L2: 实现声明 |
| `core/protocol/unified_protocol.cpp` | 541 | L2: 帧编解码/CRC/JSON/命令映射 |
| `core/dev_business/device_service.h` | 209 | L4: 业务编排声明 |
| `core/dev_business/device_service.cpp` | 1298 | L4: 状态机/回读/全部命令实现 |
| `core/dev_business/request_manager.h` | 105 | L4: 请求管理声明 |
| `core/dev_business/request_manager.cpp` | 263 | L4: seq匹配/超时扫描 |
| `core/dev_business/transfer_engine.h` | 151 | L4: 传输引擎声明 |
| `core/dev_business/transfer_engine.cpp` | 496 | L4: 下载/上传/TokenBucket 管线 |
| `core/verify/decoder.h` | 25 | SHA256 验证声明 |
| `core/verify/decoder.cpp` | 43 | SHA256 同步+异步 (std::thread) |
| `core/utils/token_bucket.h` | 82 | Token Bucket 限速器 (header-only) |
| `sqlite/DbManager.h` | 26 | SQLite 管理声明 |
| `sqlite/DbManager.cpp` | 86 | 建库/建表/默认管理员 |
| `ui_business/AppController.h` | 61 | 主控制器声明 |
| `ui_business/AppController.cpp` | 564 | 全部信号槽连接 (11 组) |
| `ui_business/AuthController.h` | 57 | 认证控制器声明 |
| `ui_business/AuthController.cpp` | 311 | 登录/增删用户/改密码 |
| `ui_business/DeviceController.h` | 159 | 设备通信桥声明 |
| `ui_business/DeviceController.cpp` | 484 | 16 个 std::function→Signal 回调桥接 |
| `UI/mainwindow.h` | 28 | 主窗口声明 |
| `UI/mainwindow.cpp` | 37 | 主窗口: setupUi + 日志初始化 |
| `UI/mainwindow.ui` | 275 | 主窗口布局 (Splitter + TabWidget) |
| `UI/DeviceManager/DeviceWidgets.cpp` | 86 | 连接面板: IP校验 + 指示灯 + 容量 |
| `UI/FunctionManager/LoginPage.cpp` | 64 | 登录页: 用户名/密码/退出 |
| `Resources/style.qss` | 464 | 全局 QSS 暗色工业风样式 |

---

## 附录 B: 术语表

| 缩写/术语 | 全称 | 说明 |
|-----------|------|------|
| KPT | — | 上位机软件名称 |
| KST | — | 下位机/嵌入式设备品牌 |
| DDC | Digital Down Converter | 数字下变频器 |
| STX | Start of Text | 帧同步头 (0xA55A/0xA5A5) |
| CRC | Cyclic Redundancy Check | 循环冗余校验 |
| Pimpl | Pointer to Implementation | 编译防火墙模式 |
| RM | RequestManager | 命令收发管理 |
| TE | TransferEngine | 文件传输管线引擎 |
| DS | DeviceService | 设备业务编排层 |
| Token Bucket | 令牌桶 | 流量整形算法 |
| QSS | Qt Style Sheets | Qt 样式表 |
| TID | Transfer ID | 传输会话标识符 |
| NACK | Negative Acknowledgment | 否定确认 (请求重发) |

---

> **文档结束** — 本文档基于 KPT 源代码 (提交于 2026-08-10) 自动分析生成，覆盖全部 40+ 源文件、5 层架构、32 条命令码、6 大类 30+ 错误码、7 种业务状态模式、17 种回调签名。
