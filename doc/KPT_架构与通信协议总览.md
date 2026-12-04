# KPT 上位机 — 项目架构与通信协议总览

> **文档版本**：1.0
> **生成日期**：2026-10-19
> **适用工程**：`F:\work\KPT`（Qt 6.11.1 MSVC / C++17）
> **依据**：`core/`、`ui_business/`、`UI/` 源码，以及 `doc/` 下的设备协议文档
> **说明**：本文第 1 章描述项目架构；第 2 章起按“协议标题 + 示例”列出本项目实现或使用的全部通信协议。字段级细节以源码为准。

---

## 目录

1. [项目架构](#1-项目架构)
2. [通信协议总览](#2-通信协议总览)
3. [通用封装协议](#3-通用封装协议)
4. [上行命令协议（PC → 设备）](#4-上行命令协议pc--设备)
5. [下行响应与主动推送协议（设备 → PC）](#5-下行响应与主动推送协议设备--pc)
6. [典型交互示例](#6-典型交互示例)
7. [协议实现索引](#7-协议实现索引)

---

## 1. 项目架构

### 1.1 项目定位与技术栈

KPT 是运行于 Windows 的工业上位机软件，通过千兆以太网与 KST 系列嵌入式设备通信，完成 DDC 参数配置、波形上注、文件上传/下载、记录回读、文件检索、设备自检、射频通道控制、机箱状态监控等功能。

| 项目 | 内容 |
| --- | --- |
| UI 框架 | Qt Widgets（Qt 6.11.1 MSVC 2022 64bit） |
| 语言标准 | C++17 |
| 构建 | `KPT.pro`（qmake）/ `KPT.vcxproj`（MSBuild） |
| 网络 | `QTcpSocket`（设备 TCP 长连接）、`QUdpSocket`（UDP 文件接收） |
| 数据库 | SQLite（Qt SQL），用于本地登录用户管理 |
| 校验 | CRC16-CCITT、CRC32C（Castagnoli）、SHA-256 |
| 限速 | 令牌桶（Token Bucket） |

### 1.2 总体分层

```text
┌──────────────────────────────────────────────────────────────────────┐
│  UI 层  UI/                                                          │
│  MainWindow / LoginPage / ParameterPage / FileManagerPage /          │
│  PlaybackPage / SelfTestPage / SystemManagerPage /                   │
│  RadioFrequencyPage / ChassisControlPage / LogWidgets                │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ Qt 信号槽
┌───────────────────────────────▼──────────────────────────────────────┐
│  UI 业务层  ui_business/                                             │
│  AppController（总装配）  AuthController（登录/用户）                 │
│  DeviceController（ClientModule → Qt Signal 桥）                      │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ 命名方法 + std::function 回调
┌───────────────────────────────▼──────────────────────────────────────┐
│  通信库门面  core/public/ClientModule                                 │
│  Pimpl，头文件零 Qt 依赖，GUI 唯一入口                                │
└───────────────────────────────┬──────────────────────────────────────┘
                                │
┌───────────────────────────────▼──────────────────────────────────────┐
│  L4 业务编排层  core/dev_business/                                    │
│  DeviceService（命令语义/状态机）                                     │
│  ├─ RequestManager（文本命令收发、标签 FIFO 匹配、超时）              │
│  └─ TransferEngine（下载落盘、上传分块、SHA-256 校验、令牌桶）        │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ IProtocol 抽象接口（依赖注入）
┌───────────────────────────────▼──────────────────────────────────────┐
│  L2 协议编解码层  core/protocol/                                      │
│  IProtocol / UnifiedProtocol                                         │
│  文本行「标签 数据」编解码 + 二进制数据帧编解码 + CRC16/CRC32C        │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ 文本行 / 二进制数据帧
┌───────────────────────────────▼──────────────────────────────────────┐
│  L1 帧定界层  core/framing/DataAccess                                │
│  HybridText：首 2 字节 0xA5A5 → 二进制数据帧；否则按 \r\n 取文本行    │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ 原始字节
┌───────────────────────────────▼──────────────────────────────────────┐
│  L0 物理传输层  core/transport/TcpChannel                             │
│  QTcpSocket + 8MB 收发缓冲 + SO_KEEPALIVE + 128MB 发送队列            │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ TCP
                          ┌─────▼─────┐
                          │ KST 设备  │
                          └───────────┘
```

> 架构中编号从 L0、L1、L2 直接跳到 L4，没有 L3；这是现有代码的命名约定。

### 1.3 目录结构

```text
KPT/
├── main.cpp                     # 程序入口：加载 QSS → AppController::start()
├── KPT.pro / KPT.vcxproj        # qmake / MSBuild 工程
│
├── UI/                          # 界面层（.ui + 页面类）
│   ├── mainwindow.*             # 主窗口（设备栏 + 功能 Tab + 日志栏）
│   ├── DeviceManager/           # 左侧设备连接面板、网络配置、UDP 端口
│   ├── FunctionManager/         # 登录、参数、文件、回读、自检、系统、射频、机箱
│   └── LogManager/              # 分类日志面板与日志管理页
│
├── ui_business/                 # UI 业务控制层
│   ├── AppController.*          # 初始化 + 全部信号槽装配
│   ├── AuthController.*         # SQLite 登录认证与用户管理
│   └── DeviceController.*       # ClientModule 封装 + UdpReceiver + Qt 信号
│
├── core/                        # 通信核心库（零 GUI 依赖）
│   ├── public/
│   │   ├── comm_types.h         # 帧常量、命令码、错误码、数据结构、回调签名
│   │   └── client_module.*      # 公共 API 门面（Pimpl）
│   ├── transport/
│   │   ├── tcp_channel.*        # L0：TCP 连接、收发、发送队列
│   │   ├── packet_framing.h     # 8 字节统一包头（命令/波形）
│   │   └── udp_receiver.*       # UDP 文件接收与重组
│   ├── framing/
│   │   └── data_access.*        # L1：文本行 / 0xA5A5 数据帧定界
│   ├── protocol/
│   │   ├── protocol_interface.h # L2：IProtocol 抽象接口
│   │   ├── unified_protocol.*   # L2：KST-Text-v3 实现 + CRC
│   │   └── spi_frame.h          # 收发模块 SPI 写帧组装
│   ├── dev_business/
│   │   ├── device_service.*     # L4：业务编排与状态机
│   │   ├── request_manager.*    # L4：命令发送、响应匹配、超时
│   │   └── transfer_engine.*    # L4：文件传输管线
│   ├── verify/decoder.*         # SHA-256 同步/异步校验
│   └── utils/token_bucket.h     # 令牌桶限速
│
├── sqlite/                      # SQLite 数据库管理与建表脚本
├── Resources/                   # 图标、QSS 样式
└── doc/                         # 设计文档与设备协议原始文档
```

### 1.4 各层职责

| 层 | 类 / 文件 | 职责 |
| --- | --- | --- |
| UI | `UI/**` | 界面展示、用户输入；不接触任何协议字节 |
| UI 业务 | `AppController` | 创建并装配 Auth、Device、MainWindow，连接全部信号槽 |
| UI 业务 | `AuthController` | 登录认证、用户增删改查（SQLite） |
| UI 业务 | `DeviceController` | 将 `ClientModule` 的 std::function 回调转成 Qt 信号；管理 `UdpReceiver` |
| 门面 | `ClientModule` | 对外唯一通信入口；隐藏五层管道装配；全异步 API |
| L4 | `DeviceService` | 业务语义、单工状态机、设备推送分发、波形/文件上注、回读管线、SPI/网络配置 |
| L4 | `RequestManager` | 把 `tag + data` 编码为文本行；按标签 FIFO 匹配响应；500ms 扫描超时 |
| L4 | `TransferEngine` | 下载写盘与进度、上传分块与限速、SHA-256 校验、中止清理 |
| L2 | `IProtocol` / `UnifiedProtocol` | 文本行构造/解析；二进制数据帧编解码；CRC16/CRC32C |
| L1 | `DataAccess` | 从 TCP 字节流中区分文本行与 `0xA5A5` 数据帧，处理粘包/半包 |
| L0 | `TcpChannel` | TCP 连接、状态通知、发送队列与背压、SO_KEEPALIVE |
| 旁路 | `UdpReceiver` | 监听 UDP 端口，按 `file_start` / 数据帧 / `file_end` 重组文件 |
| 工具 | `Decoder` / `TokenBucket` | SHA-256 校验；上传流量整形 |

### 1.5 关键数据流

**发送路径**

```text
UI 操作
  → DeviceController
  → ClientModule
  → DeviceService / RequestManager
  → IProtocol::buildCommandPayload("tag data")
  → pkt::wrap(8 字节命令头)
  → DeviceService::onSendToDevice
  → TcpChannel::send
  → 设备
```

**接收路径**

```text
设备
  → TcpChannel::onData
  → DataAccess::feed
      ├─ 首 2 字节 0xA5A5 → UnifiedProtocol::decodeDataFrame → DeviceService::onDataFrameReceived
      │                                                   └→ TransferEngine 写盘
      └─ 其他 → 按 \r\n 取文本行 → DeviceService::onTextLineReceived
                  ├─ 网络配置 / C 波段回执拦截解析
                  ├─ 上注 success/error 回执拦截
                  ├─ RequestManager 标签 FIFO 命中 → 请求回调
                  └─ 未命中 → handleDevicePush（自检进度/事件/错误/data_complete）
```

**UDP 旁路**

```text
UDP 数据报
  → UdpReceiver::dispatchDatagram            (独立接收线程)
      ├─ 首 2 字节 0xA5A5 且 CRC 通过 → 按 transferId/offset 边收边写
      ├─ 首 2 字节 0xA5A5 但校验失败 → 回落为裸数据 (避免误吞)
      ├─ file_start → 写盘线程创建 <name>.part
      ├─ file_end   → 计算缺块: 完整改名 <name>, 残缺改名 <name>.incomplete
      │              并写 <name>.missing.txt
      └─ 其他       → 固定缓冲池 (默认 2×8 GiB, BufferCount 2~8)
                      满块 / 空闲 200ms / 单块驻留 10s 时整块 move 给写线程
  → UdpSaveWorker (独立写盘线程, 有界队列 + 直写)   ← 不经过 GUI 线程
  → 仅元信息信号 (rawFileReceived / udpFileFinished / udpSaveLog)
    → FileManagerPage (界面提示/文件表刷新)
```

写盘链路要点：接收线程直接把数据交给写盘线程（`UdpSaveWorker::enqueue*`），
GUI 线程只接收元信息；队列按字节数有界（默认 2 GiB），磁盘剩余空间低于阈值
（默认 10 GiB）时暂停落盘并告警，避免磁盘慢于网络时内存无界增长。

**逐包追踪与丢失定位（`UdpCaptureDiag`，DSP40 应用头 version=5）**

```text
ADC:START → beginUdpDiagnostics (接收线程打开 sidecar、清零计数)
  UdpReceiver 每收到一个原始数据报:
    → 解析 64 B 应用头 (magic 0x5A5A, 大端)
    → 校验 payload/fragment_total/fragment_number/frame_offset/packet_count/flags
    → 以 (capture_id, config_seq, frame_number, fragment_number) 去重/判乱序
    → 环形队列写 128 B 逐包记录 (接收线程不做磁盘 IO)
  ADC:STOP 且写盘排空 → endUdpDiagnostics
    → 乱序窗口 (默认 2000ms) 过后仍缺的片生成合成 MISSING_FINAL 行
    → blocks.csv (块号→文件名/字节/包数/queued/written) + summary.txt
```

- 状态：`IN_ORDER / GAP_PENDING / REORDERED / DUPLICATE / MISSING_FINAL /
  INVALID_HEADER / SOURCE_ERROR / TRACE_OVERFLOW`；到达倒退只算乱序，窗口结束才判丢。
- 每秒日志：`ADC TRACE capture=... cfg=... socket=... valid=... buffered=...
  emitted=... queued=... written=... pending_bytes=... gap_pending=...
  missing_final=... duplicate=... reordered=... first_gap=(frame,frag)`。
- sidecar 目录：`<保存目录>/kpt_trace/run_<时间>_capture<id>_cfg<id>/`
  （`packets.bin` + `blocks.csv` + `summary.txt`）；用
  `python tools/udp_trace_to_csv.py <run_dir>` 转成逐包 CSV。
- `trace_overflow>0` 表示追踪队列溢出，该轮逐包追踪不可信（阶段计数仍可用）。
- 启动时会用合成包头自测解析/乱序/缺片/重复/换配置/尾帧/flags，结果写入 UDP 日志
  （`ADC DIAG SELFTEST pass=... fail=...`）。
- 配置（config.ini）：`UDP/TraceEnabled`（默认 1）、`UDP/ReorderWindowMs`
  （默认 2000）、`UDP/TraceRingMb`（默认 64）。

### 1.6 业务状态机（单工锁）

`DeviceService` 保证同一时间只有一个传输类操作：

```text
Idle
 ├─ listFiles() ─────────────→ ReceivingList ──响应──→ Idle
 ├─ downloadFile() ──────────→ ReceivingFile ──data_complete──→ Idle
 ├─ uploadFile() ────────────→ SendingAwaitingReady ──设备接受──→ SendingFile ──success──→ Idle
 ├─ setDdcParams()/setStoragePolicy()/发射命令 ─→ Configuring ──响应──→ Idle
 └─ startPlaybackByFiles() ──→ Playback ──全部完成/中止──→ Idle
```

文件管理、检索、自检等命令不进入单工状态机，可与传输并行。

### 1.7 线程与生命周期

- 所有网络回调与业务回调均在 Qt 事件循环线程触发。
- SHA-256 在后台线程计算，完成后通过 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` 回到主线程。
- `m_alive`（`shared_ptr<atomic<bool>>`）用于防止对象析构后异步回调访问悬空指针。
- `TcpChannel` 未启用主动心跳包；连接存活依赖 TCP `SO_KEEPALIVE` 与服务端断开通知。

---

## 2. 通信协议总览

### 2.1 连接与端口

| 项目 | 值 |
| --- | --- |
| 设备 TCP 端口 | 默认 `6001`（界面可配置） |
| 本地 UDP 监听端口 | 默认 `8080`（界面可配置） |
| TCP 角色 | PC 为客户端，设备为服务端 |
| 字节序 | 所有二进制多字节字段为大端序（网络序）；SPI 寄存器值为小端序 |
| 文本编码 | ASCII 标签 + UTF-8/ASCII 数据；行尾 `\r\n` |

### 2.2 协议清单

| # | 协议标题 | 方向 | 承载 | 用途 |
| --- | --- | --- | --- | --- |
| P1 | TCP 8 字节统一包头 | PC → 设备 | TCP 二进制 | 区分命令包与波形/数据包 |
| P2 | 「标签 数据」文本行协议（KST-Text-v3） | 双向 | TCP 文本 | 控制命令、响应、设备推送 |
| P3 | 二进制数据帧（STX 0xA5A5） | 设备 → PC（下载）；UDP 双向 | TCP/UDP 二进制 | 文件数据块 |
| P4 | UDP 文件传输协议 | 设备 → PC | UDP | 远程设备文件推送与重组 |
| P5 | 收发模块 SPI 写帧协议 | PC → 设备 | TCP（`receive`/`send` 载荷） | 底层寄存器配置 |
| P6 | X 波段 RS-232 控制协议 | PC → 设备 | TCP（文本行） | 射频通道开关/增益/频率 |
| P7 | 波形上注分包协议 | PC → 设备 | TCP 二进制 | 波形文件按 4096 字节分包 + `finish` |
| P8 | 文件上注分包协议 | PC → 设备 | TCP 二进制 | 文件按 4096 字节分包 + `finish` |
| P9 | 机箱控制板指令协议 | PC → 设备 | TCP（文本行） | LED/光耦/温度/风扇/继电器/TTL |
| P10 | C 频段衰减与功放控制协议 | PC → 设备 | TCP（文本行） | 衰减写入/读取、功放开关 |

---

## 3. 通用封装协议

> 本章只给出协议标题、关键结构和示例；完整字段定义见第 4、5 章及源码。

### P1 — TCP 8 字节统一包头

**结构**

```text
┌──────────────┬──────────────┬──────────────────┬─────────────────┐
│ total_length │     type     │     sequence     │     payload     │
│    2 字节    │    2 字节    │      4 字节      │      变长       │
│   大端       │    大端      │      大端        │                 │
└──────────────┴──────────────┴──────────────────┴─────────────────┘
total_length = payload 长度 + 8
type         = 0x0001 命令包 / 0x0000 波形或数据包
sequence     = 命令包固定 0；波形包从 1 递增
```

**示例 1 — `finish` 命令包**

```text
载荷: finish\r\n
整包: 00 10 00 01 00 00 00 00 66 69 6E 69 73 68 0D 0A
      └─┬─┘ └─┬─┘ └─────┬─────┘ └──────── 载荷 ────────┘
      0x0010  0x0001   0x00000000
      长度16  命令包    序号0
```

**示例 2 — 第 1 个波形数据包（4096 字节载荷）**

```text
整包头: 10 08 00 00 00 00 00 01
        总长 0x1008 (=4104)  类型 0x0000  序号 1
后接:   4096 字节波形数据
```

**示例 3 — `file_list` 命令包**

```text
载荷: file_list\r\n
整包头: 00 13 00 01 00 00 00 00
```

### P2 — 「标签 数据」文本行协议（KST-Text-v3）

**请求格式**

```text
<标签> <数据>\r\n
- 标签：首个空格之前的命令名（小写）
- 数据：首个空格之后的部分；多字段用逗号 ',' 顺序分隔，无 key
- 无数据命令：<标签>\r\n
```

**响应格式**

```text
成功: <标签> <数据>\r\n
失败: <标签> error,<消息>\r\n
```

**时间戳格式**

```text
yyyy,MM,dd,HH,mm,ss,zzz
示例: 2026,08,31,09,26,20,532
说明: '-' ':' '.' ' ' '/' 均归一化为 ','；缺毫秒时补 ,000
```

**示例**

```text
请求: single 2026,08,31,09,26,20,532\r\n
响应: single ok\r\n
失败: single error,device busy\r\n
```

> 响应匹配规则：先按标签（大小写不敏感）FIFO 匹配；若设备回显不含标签，则按“最旧 pending 命令”兜底匹配为成功。

### P3 — 二进制数据帧（STX 0xA5A5）

**结构（大端序）**

```text
┌────────┬────────────┬──────────────┬────────┬──────────────┬──────────┐
│  STX   │ transferId │    offset    │ length │     data     │  CRC32C  │
│ 2 字节 │   4 字节   │    8 字节    │ 4 字节 │   length 字节│  4 字节  │
│ 0xA5A5 │            │  文件起始偏移│        │              │          │
└────────┴────────────┴──────────────┴────────┴──────────────┴──────────┘
帧头 18 字节 + 数据 + 帧尾 4 字节；单块上限 1 MiB
CRC32C 覆盖 STX 到 data 末尾，多项式 0x1EDC6F41
```

**示例 — transferId=1、offset=0、数据 `HELLO`**

```text
A5 A5 00 00 00 01 00 00 00 00 00 00 00 00 00 00 00 05
48 45 4C 4C 4F B6 6A F7 10
```

### P4 — UDP 文件传输协议

**结构**

```text
1) 文件开始（文本）: file_start <transferId>,<filename>,<totalSize>\r\n
2) 数据块（二进制）: 与 P3 完全一致的数据帧
3) 文件结束（文本）: file_end <transferId>\r\n
```

**示例**

```text
file_start 7,data_001.bin,1048576\r\n
A5 A5 00 00 00 07 00 00 00 00 00 00 00 00 00 00 10 00 <4096 字节数据> <CRC32C>
      └─┬─┘ └─ tid ─┘ └──── offset=0 ────┘ └─ len=4096 ─┘
file_end 7\r\n
```

**裸数据兼容**：首 2 字节非 `0xA5A5`、首词不是 `file_start`/`file_end` 的数据报按裸数据接收；
若首 2 字节是 `0xA5A5` 但 CRC 校验失败，同样回落为裸数据，避免真实数据以 `A5 A5` 开头时被吞掉。
裸数据按**固定缓冲池**轮转（默认 2 块 × 8 GiB，`BufferCount` 可配 2~8；满块、空闲 200ms 或
单块驻留 10s 时落盘），保存为 `udp_<时间戳>_<序号>.dat`。

缓冲池采用显式所有权（参考 ZeroMQ `dbuffer`、libcubeb triple buffer、HydraSDR buffer pool 的
固定块+指针/所有权交换思路）：

```text
接收线程从池取一块装填 → 整块 move 给写盘线程 (池中少一块)
  → 写线程写完/失败后 move 回池 (onBlockReturned) → 清空复用
池空: 首次等待一小段时间; 仍无空闲则进入"饥饿"状态, 后续报文快速丢弃
      (UDP RX 日志 starv / starv_bytes), 不再逐包等待
```

内存严格 ≤ `BufferCount × BlockSize`（默认 16 GiB），不会再出现"写线程未写完时
写时复制偷偷再分配一块"导致的内存失控。`BufferCount` 与块大小需按目标机内存配置。

### P5 — 收发模块 SPI 写帧协议

**结构**

```text
帧头 | 命令字(寄存器地址) | 长度N | 数据段(N字节) | 累加和 | 00 00 00 00 00
- 帧头：0xAA = 发送变频模块；0xBB = 接收模块
- 命令字：0x01 信号开关 / 0x02 增益 / 0x03 射频频率
- 数据段：数值，小端序（低字节在前）
- 累加和：帧头+命令字+长度+数据段 逐字节累加，取低 8 位
```

**示例 1 — 接收模块开关打开**

```text
BB 01 01 01 BE 00 00 00 00 00
```

**示例 2 — 接收模块增益 60 dB**

```text
BB 02 01 3C FA 00 00 00 00 00
```

**示例 3 — 发送变频模块频率 12.75 GHz**

```text
12.75 GHz = 12,750,000,000 Hz = 0x2F7F58F80
小端 8 字节: 80 8F F5 F7 02 00 00 00
完整帧: AA 03 08 80 8F F5 F7 02 00 00 00 B2 00 00 00 00 00
```

**TCP 下发封装**

```text
receive <大写十六进制，逗号分隔>\r\n     # 接收模块（可连续拼接多个写帧）
send <大写十六进制，逗号分隔>\r\n        # 发送变频模块
示例: receive BB,01,01,01,BE,00,00,00,00,00,BB,02,01,3C,FA,00,00,00,00,00,...\r\n
```

> `spi_frame.h` 当前实现把“命令字”直接填寄存器写地址，数据段只放数值；设备文档中的“命令字=0x01 写/0xA1 读、数据段含寄存器地址”为读帧/旧版描述。

### P6 — X 波段 RS-232 控制协议

**单条命令格式**

```text
RX:CHx:SWITCH:N\r\n      接收通道 x=1~8，N=0/1
RX:CHx:GAIN:N\r\n        接收通道增益 N=20~80
RX:CHx:FRE:value\r\n     接收通道频率，value 为十进制 Hz
TX:CH1:SWITCH:N\r\n      发射通道开关
TX:CH1:FRE:value\r\n     发射通道频率
```

**示例**

```text
RX:CH1:SWITCH:1\r\n
RX:CH2:GAIN:60\r\n
RX:CH3:FRE:12750000000\r\n
TX:CH1:SWITCH:1\r\n
TX:CH1:FRE:12750000000\r\n
```

**合并下发格式（界面“发送/一键下发”使用）**

```text
RS232:RX:CH1:SWITCH:GAIN:FRE 1,50,12750000000\r\n
RS232:TX:CH1:SWITCH:GAIN:FRE 1,0,12750000000\r\n
数据字段依次为：开关值, 增益值, 频率Hz
```

**查询格式（代码实现）**

```text
RX:CH:SWITCH:READ 1\r\n
RX:CH:GAIN:READ 1\r\n
RX:CH:FRE:READ 1\r\n
TX:CH:SWITCH:READ 1\r\n
TX:CH:FRE:READ 1\r\n
```

> 设备文档中的查询形式为 `RX:CH1:SWITCH?`、`RX:CH1:GAIN?`、`RX:CH1:FRE?`；本项目界面当前下发的是 `READ <通道>` 形式。

### P7 — 波形上注分包协议

**流程**

```text
1. 波形数据按 4096 字节分包
2. 每包前加 P1 的 8 字节头（type=0x0000，sequence 从 1 递增）
3. 全部包发送完成后，延时 1 秒
4. 发送 finish 命令包（type=0x0001，sequence=0）
5. 等待设备回执 success / error
   - success → 上注成功
   - error   → 从第 1 包重新发送
   - 10 秒超时 → 判定失败
```

**示例**

```text
包1: 10 08 00 00 00 00 00 01 + 4096B
包2: 10 08 00 00 00 00 00 02 + 4096B
...
finish: 00 10 00 01 00 00 00 00 + "finish\r\n"
设备回执: success
```

### P8 — 文件上注分包协议

**流程**

```text
1. 发送元数据命令: file_upload "<filename>",<size>\r\n
2. 设备接受后，按 4096 字节分包发送（P1 头，type=0x0000，sequence 从 1 递增）
3. 发送 finish 命令包
4. 等待 success / error；error 时从第 1 包重发
```

**示例**

```text
file_upload "data_001.bin",1048576\r\n
数据包: 10 08 00 00 00 00 00 01 + 4096B ...
finish: 00 10 00 01 00 00 00 00 + "finish\r\n"
设备回执: success
```

> `TransferEngine::startUpload()` 中保留了旧版“整文件十六进制作为第三字段”的写法（`file_upload "<name>",<size>,<hex>`），当前 `DeviceService::uploadFile()` 使用的是上述分包流程。

### P9 — 机箱控制板指令协议

**格式**

```text
<标签> [参数...]\r\n
```

**示例**

```text
led 1,1\r\n              # 第 1 路 LED 打开
led 2,0\r\n              # 第 2 路 LED 关闭
opinput\r\n              # 读取全部 8 路光耦输入
opinput 3\r\n            # 读取第 3 路光耦
ds18b20\r\n              # 读取全部 4 路温度
ds18b20 2\r\n            # 读取第 2 路温度
fan 1,1\r\n              # 第 1 路风扇打开
fan 8,0\r\n              # 第 8 路风扇关闭
set_relay 1,1\r\n        # 第 1 路继电器吸合
mes_relay\r\n            # 读取 2 路继电器状态
Voltage_6V\r\n           # 读取 6V 电流
Voltage_28V\r\n          # 读取 28V 电流
output_75V 1\r\n         # 打开 -7.5V 输出
ttl_set 2,1\r\n          # 第 2 路 TTL 输出高电平
ttl_mes 3\r\n            # 读取第 3 路 TTL 输入
```

> 设备文档中部分参数以空格分隔（如 `led 1 1`）；本项目界面按代码实现使用逗号分隔（`led 1,1`）。

### P10 — C 频段衰减与功放控制协议

**示例**

```text
catt 1,63.75,127.50\r\n      # 通道1：射频衰减63.75dB，中频衰减127.50dB
catt_read 1\r\n              # 读取通道1衰减
channel 1 1\r\n              # 通道1功放打开
channel 1 0\r\n              # 通道1功放关闭
```

**回执示例**

```text
C-Band-Read CH1: RF=63.75dB IF=127.50dB
```

---

## 4. 上行命令协议（PC → 设备）

> 除特别说明外，以下命令均为 P2 文本行，且外层套 P1 的 8 字节命令包头。

### 4.1 发射控制

| 命令标题 | 请求示例 |
| --- | --- |
| 单次发射 `single` | `single 2026,08,31,09,26,20,532\r\n` |
| 连续发射 `continuous` | `continuous 2026,08,31,09,26,20,532\r\n` |
| 停止发射 `stop` | `stop 2026,08,31,09,26,20,532\r\n` |

### 4.2 文件列表与传输

| 命令标题 | 请求示例 |
| --- | --- |
| 文件列表 `file_list` | `file_list\r\n` |
| 下载文件 `file_download` | `file_download "data_001.bin",0,-1\r\n` |
| 中止下载 `file_download_stop` | `file_download_stop\r\n` |
| 上传文件元数据 `file_upload` | `file_upload "data_001.bin",1048576\r\n` |
| 中止上传 `file_upload_stop` | `file_upload_stop\r\n` |

### 4.3 参数配置

| 命令标题 | 请求示例 |
| --- | --- |
| 设置 DDC 参数 `set_ddc_param` | `set_ddc_param 20.0,10.0,100.0,900.0,1000.0\r\n` |
| 查询 DDC 参数 `get_ddc_param` | `get_ddc_param\r\n` |
| 设置存储策略 `set_storage_policy` | `set_storage_policy 1,512\r\n` |
| 查询存储策略 `get_storage_policy` | `get_storage_policy\r\n` |

DDC 字段顺序：带宽(MHz)、脉宽(µs)、采样率(MSPS)、载频/中频(MHz)、脉冲重复周期(µs)。
存储策略字段：循环覆盖(0/1)、单文件上限(MiB)。

### 4.4 回读控制

| 命令标题 | 请求示例 |
| --- | --- |
| 启动回读 `playback_start` | `playback_start filelist,2,2,"data_001.bin","data_002.bin"\r\n` |
| 停止回读 `playback_stop` | `playback_stop 2\r\n` |
| 查询回读状态 `playback_status` | `playback_status 2\r\n` |

### 4.5 文件检索

| 命令标题 | 请求示例 |
| --- | --- |
| 按条件检索 `file_search` | `file_search "2026,08,24,11,06,07,000","2026,08,31,11,06,07,000","","",0,0\r\n` |

字段顺序：起始时间、结束时间、名称模糊匹配、类型筛选、最小字节数、最大字节数；空字符串表示不筛选，大小 0 表示不限制。

### 4.6 自检

| 命令标题 | 请求示例 |
| --- | --- |
| 启动自检 `self_test` | `self_test\r\n` |

> 旧接口 `self_test <level>`（`quick`/`full`）已在代码中注释，当前发送空数据。

### 4.7 网络配置

| 命令标题 | 请求示例 |
| --- | --- |
| 查询 MAC `CONFig:MAC?` | `CONFig:MAC?\r\n` |
| 查询 IP `CONFig:IP?` | `CONFig:IP?\r\n` |
| 查询端口 `CONFig:PORT?` | `CONFig:PORT?\r\n` |
| 设置 IP `CONFig:IP` | `CONFig:IP 192,168,1,100\r\n` |
| 设置端口 `CONFig:PORT` | `CONFig:PORT 6001\r\n` |
| 设置 MAC `CONFig:MAC` | `CONFig:MAC 1,2,3,4,5,6\r\n` |

> IP 与 MAC 字段用逗号代替点/冒号；查询与设置命令均套 8 字节命令包头。

### 4.8 X 波段射频通道

| 命令标题 | 请求示例 |
| --- | --- |
| 接收开关 | `RX:CH1:SWITCH:1\r\n` |
| 接收增益 | `RX:CH2:GAIN:60\r\n` |
| 接收频率 | `RX:CH3:FRE:12750000000\r\n` |
| 发射开关 | `TX:CH1:SWITCH:1\r\n` |
| 发射频率 | `TX:CH1:FRE:12750000000\r\n` |
| 合并下发 | `RS232:RX:CH1:SWITCH:GAIN:FRE 1,50,12750000000\r\n` |
| 查询开关 | `RX:CH:SWITCH:READ 1\r\n` |
| 查询增益 | `RX:CH:GAIN:READ 1\r\n` |
| 查询频率 | `RX:CH:FRE:READ 1\r\n` |

### 4.9 收发模块 SPI 配置

| 命令标题 | 请求示例 |
| --- | --- |
| 接收模块参数 `receive` | `receive BB,01,01,01,BE,00,00,00,00,00,BB,02,01,3C,FA,00,00,00,00,00,BB,03,08,80,8F,F5,F7,02,00,00,00,B2,00,00,00,00,00\r\n` |
| 发送变频模块参数 `send` | `send AA,01,01,01,AD,00,00,00,00,00,AA,03,08,80,8F,F5,F7,02,00,00,00,B2,00,00,00,00,00\r\n` |

### 4.10 C 频段与功放

| 命令标题 | 请求示例 |
| --- | --- |
| 写衰减 `catt` | `catt 1,63.75,127.50\r\n` |
| 读衰减 `catt_read` | `catt_read 1\r\n` |
| 功放开关 `channel` | `channel 1 1\r\n` |

### 4.11 射频模块控制

| 命令标题 | 请求示例 |
| --- | --- |
| 风扇 `spi_fan` | `spi_fan 1\r\n` / `spi_fan 0\r\n` |
| LED `spi_led` | `spi_led 1 1\r\n` / `spi_led 2 0\r\n` |
| 温度 `spi_ds18b20` | `spi_ds18b20\r\n` |

### 4.12 机箱控制

| 命令标题 | 请求示例 |
| --- | --- |
| LED `led` | `led 1,1\r\n` |
| 光耦输入 `opinput` | `opinput\r\n` / `opinput 3\r\n` |
| 温度 `ds18b20` | `ds18b20\r\n` / `ds18b20 2\r\n` |
| 风扇 `fan` | `fan 1,1\r\n` |
| 继电器设置 `set_relay` | `set_relay 1,1\r\n` |
| 继电器回读 `mes_relay` | `mes_relay\r\n` |
| 6V 电流 `Voltage_6V` | `Voltage_6V\r\n` |
| 28V 电流 `Voltage_28V` | `Voltage_28V\r\n` |
| -7.5V 输出 `output_75V` | `output_75V 1\r\n` |
| TTL 输出 `ttl_set` | `ttl_set 2,1\r\n` |
| TTL 输入 `ttl_mes` | `ttl_mes 3\r\n` |

---

## 5. 下行响应与主动推送协议（设备 → PC）

> 以下均为 P2 文本行（除 `data_complete` 外通常不套 P1 包头）。设备主动推送没有对应请求。

### 5.1 通用响应与错误

| 标题 | 示例 |
| --- | --- |
| 成功响应 | `file_list 3,...` |
| 空成功响应 | `file_list\r\n` |
| 错误响应 | `file_list error,permission denied` |

### 5.2 文件列表响应

```text
file_list <count>,<name>,<size>,<modified>,<type>,...
示例: file_list 2,data_001.bin,1048576,2026-08-31 09:26:20,data,data_002.bin,2048,2026-08-31 10:00:00,data
```

> `modified` 字段由设备回显；设备若按逗号展开时间戳（`2026,08,31,09,26,20`），需以对应固件版本的字段约定为准。

### 5.3 下载响应

```text
file_download <file_size>
示例: file_download 1048576
说明: 首字段为文件总字节数；随后设备通过 P3 数据帧发送文件内容
```

### 5.4 回读响应

| 标题 | 示例 |
| --- | --- |
| 启动回读响应 | `playback_start 3145728,3,"data_001.bin","data_002.bin","data_003.bin"` |
| 回读状态响应 | `playback_status running,45,1415577,3145728` |

状态字段顺序：状态字符串、进度百分比、已完成字节、总字节。

### 5.5 自检响应与进度

| 标题 | 示例 |
| --- | --- |
| 自检总结果 | `self_test passed,3,内存检测,OK,DDR4 8GB OK,时钟检测,OK,100MHz 锁定,温度检测,WARN,45℃` |
| 自检进度推送 | `self_test_progress 内存检测,running,正在写入测试图案` |

### 5.6 传输完成推送 `data_complete`

```text
data_complete ok,<sha256>
data_complete partial,<sha256>,<bad_offset>,<bad_len>,...
data_complete truncated,<sha256>
data_complete user_abort,<sha256>
```

示例：

```text
data_complete ok,9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08
data_complete partial,9f86...,1048576,4096,2097152,8192
```

状态说明：

| status | 含义 | PC 行为 |
| --- | --- | --- |
| `ok` | 完整接收 | 异步计算 SHA-256，通过则保留文件 |
| `partial` | 含坏块 | 保留有效数据并记录坏块区间，回调失败 |
| `truncated` | 文件被截断 | 删除本地文件，回调失败 |
| `user_abort` | 用户中止 | 删除本地文件，回调失败 |

### 5.7 事件通知 `event_notify`

```text
event_notify <type>,<payload>
示例: event_notify alarm,temperature=85
示例: event_notify record_started,data_20260831_092620.bin
```

### 5.8 错误上报 `error_report`

```text
error_report <code>,<message>
示例: error_report 16402,over temperature
```

### 5.9 网络配置回执

| 类型 | 示例 |
| --- | --- |
| 查询 MAC | `Current:MAC 1,1,1,1,1,1` |
| 查询 IP | `Current IP:192.168.1.100` |
| 查询端口 | `Current Port:8001` |
| 设置成功 | `New ip：192.168.1.100` |
| 设置成功 | `New PORT:8001` |
| 设置成功 | `New MAC:1,1,1,1,1,1` |

### 5.10 C 频段读衰减回执

```text
C-Band-Read CH1: RF=63.75dB IF=127.50dB
```

### 5.11 上注回执

```text
success
error
```

设备在收到 `finish` 后返回；PC 按包含 `success` / `error` 的关键字匹配（不区分大小写，允许不带 `\r\n`）。

---

## 6. 典型交互示例

### 6.1 建立连接

```text
PC → 设备 TCP 6001 三次握手
PC → 00 13 00 01 00 00 00 00 + "file_list\r\n"   （可选：连接后拉取列表）
设备 → file_list 2,...\r\n
```

### 6.2 下载文件

```text
PC  → file_download "data_001.bin",0,-1\r\n
设备 → file_download 1048576\r\n
设备 → A5 A5 ... 数据帧（1MB/块）
设备 → data_complete ok,<sha256>\r\n
PC  → 本地 SHA-256 校验 → 完成
```

### 6.3 上传文件

```text
PC  → file_upload "data_001.bin",1048576\r\n
设备 → file_upload ok\r\n
PC  → 波形/文件数据包（8字节头 + 4096B，seq=1..N）
PC  → finish 命令包
设备 → success
```

### 6.4 波形上注

```text
PC  → 数据包 seq=1..N（4096B/包）
PC  → finish
设备 → success
（若设备返回 error，PC 从第 1 包重发）
```

### 6.5 记录回读

```text
PC  → playback_start filelist,1,2,"f1","f2"\r\n
设备 → playback_start 3145728,2,"f1","f2"\r\n
PC  → 逐个 file_download
设备 → 数据帧 + data_complete
PC  → 队列耗尽 → 回读完成
```

### 6.6 C 频段读衰减

```text
PC  → catt_read 1\r\n
设备 → C-Band-Read CH1: RF=63.75dB IF=127.50dB
```

---

## 7. 协议实现索引

| 协议内容 | 源码位置 |
| --- | --- |
| 8 字节统一包头 | `core/transport/packet_framing.h` |
| 文本行编解码 | `core/protocol/unified_protocol.cpp` |
| 数据帧编解码 / CRC | `core/protocol/unified_protocol.cpp`、`core/public/comm_types.h` |
| 帧定界（文本/二进制分流） | `core/framing/data_access.cpp` |
| 命令发送与响应匹配 | `core/dev_business/request_manager.cpp` |
| 业务命令格式 | `core/dev_business/device_service.cpp` |
| 文件下载/上传管线 | `core/dev_business/transfer_engine.cpp` |
| SPI 写帧 | `core/protocol/spi_frame.h` |
| UDP 文件重组 | `core/transport/udp_receiver.h/.cpp` |
| X 波段 / C 频段 / 模块控制命令 | `UI/FunctionManager/RadioFrequencyPage.cpp` |
| 机箱控制命令 | `UI/FunctionManager/ChassisControlPage.cpp` |
| 原始设备协议文档 | `doc/收发模块控制协议20260521(1).docx`、`doc/X波段发射接收模块RS-232控制协议-1(1).docx`、`doc/机箱控制板指令标准.docx`、`doc/TCP标签数据通信协议.txt`、`doc/自定义协议文档.md` |
