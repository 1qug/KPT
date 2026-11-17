# KPT 上位机软件 — 功能实现方式与步骤详解

> **说明**: 本文档按功能模块逐一说明具体实现方式、调用步骤、涉及的类和方法、关键代码路径。  
> 配套文档: `KPT_Technical_Documentation.md` (架构总览 / 协议规格 / 类型定义)

---

## 目录

| 编号 | 功能 | 跳转 |
|------|------|------|
| 1 | 应用启动与初始化 | [→](#1-应用启动与初始化) |
| 2 | 用户登录与认证 | [→](#2-用户登录与认证) |
| 3 | TCP 连接与心跳保活 | [→](#3-tcp-连接与心跳保活) |
| 4 | 版本协商 (自动) | [→](#4-版本协商自动) |
| 5 | 文件列表获取 | [→](#5-文件列表获取) |
| 6 | 单文件下载 | [→](#6-单文件下载) |
| 7 | 单文件上传 | [→](#7-单文件上传) |
| 8 | 传输中止 | [→](#8-传输中止) |
| 9 | 记录回读 (批量下载) | [→](#9-记录回读批量下载) |
| 10 | DDC 参数设置与查询 | [→](#10-ddc-参数设置与查询) |
| 11 | 存储策略设置与查询 | [→](#11-存储策略设置与查询) |
| 12 | 波形上注、删除与列表 | [→](#12-波形上注删除与列表) |
| 13 | 文件管理 (删除/重命名/格式化/详情) | [→](#13-文件管理删除重命名格式化详情) |
| 14 | 文件检索 | [→](#14-文件检索) |
| 15 | 自检与进度上报 | [→](#15-自检与进度上报) |
| 16 | 设备状态与遥测 | [→](#16-设备状态与遥测) |
| 17 | 用户管理 (增/删/改密码) | [→](#17-用户管理增删改密码) |
| 18 | 日志系统 | [→](#18-日志系统) |
| 19 | 回调桥接机制 | [→](#19-回调桥接机制) |

---

## 1. 应用启动与初始化

### 1.1 调用链

```
main.cpp:main()
  → QApplication 创建
  → 加载 :/style.qss (setStyleSheet)
  → AppController 构造
  → controller.start()
     → initAuth()
     → initDevice()
     → initMainWindow()
     → initLoginPage()
```

### 1.2 详细步骤

#### Step 1: QSS 样式加载 (`main.cpp:19-21`)

```cpp
QFile qss(":/style.qss");
qss.open(QFile::ReadOnly);
app.setStyleSheet(qss.readAll());
```

- 从 Qt 资源系统加载预编译的 464 行 QSS 样式表
- 一次性应用到 `QApplication`，所有子控件自动继承
- 若文件不存在(资源未编译)，静默跳过

#### Step 2: 认证初始化 (`AppController::initAuth()`)

```
new AuthController(this)
  → AuthController::initialize()
     → DbManager::init()
        → 检查/创建 qlite/ 目录
        → QSqlDatabase::addDatabase("QSQLITE", "kst_connection")
        → 设置 databaseName = "<exe目录>/qlite/kst_login.db"
        → db.open()
        → CREATE TABLE IF NOT EXISTS login (...)
        → 若 login 表为空 → INSERT 默认管理员 (admin/123456/administrator)
```

- 数据库使用命名连接 `"kst_connection"`，与主线程默认连接隔离
- 若 `qlite/` 目录无写入权限，弹出 `QMessageBox::critical` 并退出

#### Step 3: 设备控制器初始化 (`AppController::initDevice()`)

```
new DeviceController(this)
  → DeviceController::initialize(storageDir)
     → new ClientModule (Pimpl 内部构造五层管道)
     → m_client->setStorageDir("<exe>/Data")
     → registerCallbacks() — 注册 16 个 std::function → Qt Signal 桥接
```

**registerCallbacks() 注册的回调**:
- `onLog` → emit `logMessage(QString)`
- `onConnectionChange` → emit `connected()` / `disconnected()`
- `onFileList` → 转换 `vector<FileEntry>` → `QList<QVariantMap>` → emit `fileListReady(QList)`
- `onProgress` → emit `transferProgress(QVariantMap)`
- `onTransferDone` → emit `transferDone(QString, bool)`
- `onDeviceStatus` → emit `deviceStatusUpdated(QVariantMap)`
- `onSelfTestResult` / `onSelfTestProgress` → 对应信号
- `onError` → emit `deviceError(int, QString)`
- `onDdcParams` / `onStoragePolicy` / `onWaveformList` / `onPlaybackStatus` / `onPlaybackComplete` / `onVersionInfo` / `onFileInfo`
- `onEvent` → emit `deviceEvent(QString, QString)`

#### Step 4: 主窗口预创建 (`AppController::initMainWindow()`)

```
new MainWindow()
  → setupUi()
     → QSplitter 水平分割
       ├── 左侧: DeviceWidgets (IP/端口/连接按钮/指示灯/容量)
       └── 右侧: QTabWidget
             ├── ParameterPage
             ├── FileManagerPage
             ├── PlaybackPage
             ├── SelfTestPage
             ├── SystemManagerPage
             └── LogManagerPage
     → 底部: LogWidgets (单例)
  → connectMainWindowSignals() — 全部信号槽连接
  → 窗口隐藏 (登录成功后才显示)
```

#### Step 5: 登录页显示 (`AppController::initLoginPage()`)

```
new LoginPage()
  → connect(LoginPage::loginRequested, AppController::onLoginRequested)
  → connect(LoginPage::loginSuccess, AppController::onLoginSuccess)
  → connect(AuthController::loginSuccess, AppController::onAuthLoginSuccess)
  → connect(AuthController::loginFailed, AppController::onAuthLoginFailed)
  → loginPage->show()
```

### 1.3 初始化时序图

```
main()
 │
 ├─ QApplication 构造
 ├─ setStyleSheet(qss)
 ├─ AppController 构造
 └─ controller.start()
      │
      ├─ initAuth()        ─── DbManager::init() → SQLite 建库/建表/默认数据
      ├─ initDevice()      ─── new ClientModule (五层管道)
      │                        registerCallbacks() (16 个回调桥接)
      ├─ initMainWindow()  ─── new MainWindow + connectMainWindowSignals()
      └─ initLoginPage()   ─── new LoginPage + show()
```

---

## 2. 用户登录与认证

### 2.1 登录流程

```
用户在 LoginPage 输入用户名/密码 → 点击登录
  → LoginPage::on_btnLogin_clicked()
     → 提取 username/password
     → emit loginRequested(username, password)
  → AppController::onLoginRequested(username, password)
     → m_auth->login(username, password)
```

### 2.2 AuthController::login() 实现

```
AuthController::login(username, password)
  → 1. 获取数据库连接 (连接名 "kst_connection")
  → 2. 准备 SQL: SELECT password, role FROM login WHERE username = :user
  → 3. query.bindValue(":user", username)
  → 4. query.exec()
  → 5. 若 !query.next()
       → emit loginFailed("用户名不存在")
       → return
  → 6. 比对 query.value(0).toString() == password (明文比对)
       → 不匹配 → emit loginFailed("密码错误")
       → return
  → 7. 更新 last_login: UPDATE login SET last_login = datetime('now','localtime') WHERE username = :user
  → 8. emit loginSuccess(username, role)
```

### 2.3 登录结果处理

```
AuthController::loginSuccess(username, role)
  → AppController::onAuthLoginSuccess(username, role)
     → m_currentUser = username
     → m_currentRole = role
     → 若 role == "administrator" → 显示 SystemManagerPage 标签页
     → 否则 → 隐藏 SystemManagerPage 标签页
     → m_loginPage->onLoginResult(true, username)

LoginPage::onLoginResult(true, username)
  → 若成功 → emit loginSuccess()
  → AppController::onLoginSuccess()
     → m_loginPage->hide()
     → m_mainWin->show()
     → 初始化各页面 (刷新用户列表等)
```

### 2.4 关键文件

| 文件 | 行数 | 作用 |
|------|------|------|
| `sqlite/DbManager.cpp` | 86 | 数据库建表、默认数据 |
| `ui_business/AuthController.cpp` | 311 | 登录验证、增删用户、改密码 |
| `UI/FunctionManager/LoginPage.cpp` | 64 | 登录 UI 交互 |

---

## 3. TCP 连接与心跳保活

### 3.1 连接建立流程

```
用户在 DeviceWidgets 输入 IP (默认 192.168.1.100) 和端口 (默认 6001)
  → 点击 "连接" 按钮
  → DeviceWidgets::on_btnConnectPanel_clicked()
     → 1. 校验 IP 格式:
          QHostAddress addr(ip)
          若 addr.isNull() 或 addr.protocol() == UnknownNetworkLayerProtocol
          → 提示 "IP 地址格式错误" → return
     → 2. 校验端口范围: 1 ≤ port ≤ 65535
     → 3. emit connectRequested(ip, port)

  → AppController lambda
     → m_device->connectToDevice(ip, port)
        → m_client->connectToDevice(host, port)
           → Impl::channel.connectToHost(addr, port)  // L0

  → TcpChannel::connectToHost(host, port)
     → 若已连接 → 先断开
     → 若 m_sock == nullptr → 创建 QTcpSocket
        → setSocketOption(SendBuffer, 8MB)
        → setSocketOption(ReceiveBuffer, 8MB)
     → m_sock->connectToHost(host, port)

  → QTcpSocket::connected 信号
     → TcpChannel::onSocketConnected()
        → m_connected = true
        → m_hbMissed = 0
        → m_hbTimer->start(intervalMs)    // 默认 5000ms
        → m_hbTimeout->start(timeoutMs)   // 默认 15000ms
        → onStateChange(LinkState::Connected)
```

### 3.2 心跳机制详解

```
心跳发送 (m_hbTimer timeout, 每 5000ms):
  TcpChannel::sendHeartbeat()
    → 构造 4 字节保活包: QByteArray("\xFF\x00\x00\x00", 4)
    → m_sock->write(heartbeat)
    → m_sock->flush()

心跳超时检测 (m_hbTimeout timeout, 每 15000ms):
  TcpChannel::checkHeartbeatTimeout()
    → m_hbMissed++
    → 若 m_hbMissed > maxRetry(3)
       → onStateChange(LinkState::Timeout)
       → 断开连接

收到任意数据时重置:
  TcpChannel::onReadyRead()
    → m_hbMissed = 0  // 收到的数据可能是心跳回复或正常数据帧
```

### 3.3 数据接收与分发

```
QTcpSocket::readyRead
  → TcpChannel::onReadyRead()
     → m_hbMissed = 0
     → QByteArray data = m_sock->readAll()
     → onData(data.constData(), data.size())
  → DataAccess::feed(data, len)  // L1: STX 帧同步
     → extractBinarySTXFrames()
        → 搜索 STX (0xA55A / 0xA5A5)
        → 读帧头、payload长度
        → CRC 校验
        → 控制帧 → onControlFrame(frame)
        → 数据帧 → onDataFrame(frame)
```

### 3.4 断开连接

```
用户点击 "断开" 或 心跳超时 或 Socket 错误
  → TcpChannel::disconnectFromHost()
     → m_hbTimer->stop()
     → m_hbTimeout->stop()
     → m_sock->disconnectFromHost()
     → m_connected = false
  → TcpChannel::onSocketDisconnected()
     → onStateChange(LinkState::Disconnected)
  → DeviceService::onDisconnected()
     → abortTransfer() — 中止当前传输 (若已连接则发 STOP)
     → RequestManager::onDisconnected() — 全部 pending 回调 NOT_CONNECTED
     → setMode(Idle)
     → onStateChange(Disconnected)
```

---

## 4. 版本协商 (自动)

### 4.1 触发时机

连接建立后**自动触发**，无需用户操作。

```
DeviceService::onConnected()
  → m_rm->onConnected()  // 重置 seq=1, 清空 pending
  → setMode(Idle)
  → m_rm->sendCommand("VERSION_NEGO", {}, callback, 3000)
```

### 4.2 请求与响应

**发送**:
```
sendCommand("VERSION_NEGO", {}, callback, 3000)
  → proto->buildCommandPayload("VERSION_NEGO", {})
     → {"cmd":"VERSION_NEGO"}
  → proto->resolveCmdCode("VERSION_NEGO") → 0x0002
  → proto->encodeControlFrame(seq=1, cmd=0x0002, flags=0, payload)
     → [0xA5][0x5A][0x00][0x00][0x00][0x01][0x00][0x02][0x00][0x00]...[CRC16]
  → m_pending[1] = {callback, 3000ms, timer}
  → onSendToDevice(frame)
```

**接收响应** (匹配 seq=1):
```
RequestManager::onControlFrameReceived(frame)
  → 查 m_pending[frame.seq=1]
  → 命中 → 取出回调 → erase pending
  → callback(code, data)
```

**解析**:
```cpp
callback(ErrorCode::OK, data) {
    VersionInfo vi;
    vi.proto_ver = data["proto_ver"].toInt(2);
    vi.sw_ver    = data["sw_ver"].toString("KPT_2.0").toStdString();
    vi.dev_model = data["dev_model"].toString().toStdString();
    vi.fw_ver    = data["fw_ver"].toString().toStdString();
    vi.max_chunk = data["max_chunk"].toDouble(1048576.0);
    onVersionInfo(vi);
    log("版本协商完成: fw=" + vi.fw_ver + " model=" + vi.dev_model);
}
```

### 4.3 协商结果用途

- `max_chunk`: 限制上传分块大小 (≤ 设备内存预算)
- `fw_ver` / `dev_model`: 诊断与兼容性检查
- `proto_ver`: 协议版本匹配验证

---

## 5. 文件列表获取

### 5.1 调用链

```
用户点击 "刷新" (FileManagerPage)
  → emit refreshRemoteRequested()
  → AppController → m_device->listFiles()
  → m_client->listFiles()
  → DeviceService::requestFileList()
```

### 5.2 实现步骤

```
DeviceService::requestFileList()
  → 1. 忙状态检查: if(isBusy()) return  // m_mode != Idle 则拒绝
  → 2. setMode(Mode::ReceivingList)      // 进入列表接收模式
  → 3. m_fileListCache.clear()
  → 4. m_rm->sendCommand("FILE_LIST", {}, callback, LIST_TIMEOUT(10s))
       → proto->buildCommandPayload("FILE_LIST", {}) → {"cmd":"FILE_LIST"}
       → resolveCmdCode("FILE_LIST") → 0x0201
       → encodeControlFrame(seq, 0x0201, 0, payload) → 写入 TCP

  → 5. 收到响应 (seq 匹配后):
       callback(ErrorCode::OK, data):
         → 解析 data["files"] JSON 数组
         → 遍历每个元素:
           FileEntry e;
           e.name     = obj["name"]
           e.size     = obj["size"]
           e.modified = obj["modified"]
           e.file_type = obj["type"]
           e.id       = obj["id"]
           e.checksum = obj["checksum"]
           out.push_back(e)
         → m_fileListCache = out       // 缓存供下载时查大小
         → m_te->fileListCache = out   // 同步到 TransferEngine
         → setMode(Mode::Idle)
         → onFileList(out)             // 通知上层
```

### 5.3 回调传递

```
DeviceService::onFileList(vector<FileEntry>)
  → ClientModule::onFileList 回调
     → DeviceController lambda: 转换 vector<FileEntry> → QList<QVariantMap>
       for (auto &e : entries):
         QVariantMap m;
         m["name"] = QString::fromStdString(e.name)
         m["size"] = QVariant::fromValue(e.size)  // qint64
         m["modified"] = QString::fromStdString(e.modified)
         m["type"] = QString::fromStdString(e.file_type)
         list.append(m)
       emit fileListReady(list)
  → FileManagerPage 槽函数:
     → 更新 QTableWidget / QTreeView
```

---

## 6. 单文件下载

### 6.1 调用链

```
用户在 FileManagerPage 选中文件 → 点击 "下载"
  → emit downloadRequested(filename)
  → AppController → m_device->downloadFile(filename)
  → m_client->downloadFile(filename)
  → DeviceService::downloadFile(filename)
```

### 6.2 详细实现步骤 (6 阶段)

```
═══════════════════════════════════════════════════════════════
阶段 1: 请求发起 (DeviceService::downloadFile)
═══════════════════════════════════════════════════════════════
  1. 忙状态检查: if(isBusy()) return
  2. 路径校验: validatePath(filename)
     → 拒绝含 "..", "/", "\" 的文件名 (防路径穿越)
  3. 查缓存获取文件大小:
     for (auto &f : m_fileListCache)
       if (f.name == filename) fileSize = f.size
  4. setMode(Mode::ReceivingFile)   // ★ 进入接收文件模式
  5. m_te->startDownload(filename, fileSize)

═══════════════════════════════════════════════════════════════
阶段 2: 发送下载请求 (TransferEngine::startDownload)
═══════════════════════════════════════════════════════════════
  6. 路径二次校验: validatePath(filename)
  7. 记录: m_dlFilename=filename, m_dlReceived=0, m_dlFileSize=fileSize
  8. m_dlActive = true
  9. requestCommand("FILE_DOWNLOAD", {path, offset:0, length:-1}, callback, 30000)
     → 委托 RM 发送控制帧
     → pending 注册: seq → handleDownloadResponse 回调

═══════════════════════════════════════════════════════════════
阶段 3: 设备 ACK (TransferEngine::handleDownloadResponse)
═══════════════════════════════════════════════════════════════
  10. 检查 code == OK (设备同意发送)
  11. 提取 file_size (可能不同于客户端估算)
  12. 创建本地文件:
      QString path = safePath(filename)  // 加时间戳后缀防重名
      m_dlFile = new QFile(path)
      m_dlFile->open(WriteOnly)
  13. m_dlTimer.start()  // 开始计时 (用于进度计算)

═══════════════════════════════════════════════════════════════
阶段 4: 数据接收 (TransferEngine::processFileData)
═══════════════════════════════════════════════════════════════
  14. TCP 字节流到达 → L1 DataAccess 检测 STX=0xA5A5 (数据帧)
  15. L2 UnifiedProtocol::decodeDataFrame → DataFrame{tid, offset, data}
  16. L4 DeviceService::onDataFrameReceived(frame)
      → if (m_mode == ReceivingFile) m_te->processFileData(frame)
  17. processFileData:
      → toWrite = min(data.size(), fileSize - received)
      → m_dlFile->write(data, toWrite)
      → m_dlReceived += written
      → onProgress(makeProgress(...))  // 计算百分比、速度、剩余时间
      → 若 m_dlReceived >= m_dlFileSize:
        → m_dlFile->close()
        → delete m_dlFile (句柄关闭，等待 DATA_COMPLETE 校验)

═══════════════════════════════════════════════════════════════
阶段 5: 传输完成确认 (DeviceService::handleDevicePush)
═══════════════════════════════════════════════════════════════
  18. 设备发送控制帧: {"cmd":"DATA_COMPLETE","params":{...}}
  19. RM seq 未命中 → onDevicePushEvent → handleDevicePush
  20. cmdName == "DATA_COMPLETE":
      → m_te->closeDownloadFile()  // 确保文件句柄关闭
      → 解析 status / sha256 / bad_ranges

  21a. 若 status == "ok" 且 sha256 非空:
        → Decoder::verifyFileAsync(filePath, sha256, callback)
           → std::thread 后台计算 SHA256
           → 计算完成 → QMetaObject::invokeMethod 切回主线程
           → 检查 m_alive (防 this 已析构)
           → sha256 匹配 → onTransferDone(filename, true)
           → sha256 不匹配 → QFile::remove → onTransferDone(filename, false)

  21b. 若 status == "partial":
        → 记录坏块区间 bad_ranges[]
        → onTransferDone(filename, false)  // 保留部分数据

  21c. 若 status 其他 (truncated/user_abort):
        → QFile::remove(filePath)
        → onTransferDone(filename, false)

═══════════════════════════════════════════════════════════════
阶段 6: 结果通知 (回调链)
═══════════════════════════════════════════════════════════════
  22. DeviceService::onTransferDone → ClientModule::onTransferDone
      → DeviceController lambda:
        emit transferDone(QString::fromStdString(filename), ok)
  23. FileManagerPage 槽函数:
      → 若成功 → 更新本地文件列表, 提示 "下载完成"
      → 若失败 → 提示 "下载失败"
```

### 6.3 进度计算

```cpp
// TransferEngine::makeProgress() — 由 processFileData 和 onUploadChunk 调用
Progress makeProgress(filename, received, total, timer) {
    Progress p;
    p.filename    = filename;
    p.transferred = received;
    p.total       = total;
    p.pct         = total > 0 ? (received * 100.0 / total) : 0;

    qint64 elapsedMs = timer.elapsed();
    if (elapsedMs > 0) {
        double bytesPerSec = received * 1000.0 / elapsedMs;
        p.speed_mbps = bytesPerSec / (1024.0 * 1024.0);  // MB/s
        p.remain_sec = (total - received) / bytesPerSec;  // 秒
    }
    return p;
}
```

---

## 7. 单文件上传

### 7.1 调用链

```
用户在 FileManagerPage 选本地文件 → 点击 "上传"
  → emit uploadRequested(localPath)
  → AppController → m_device->uploadFile(filename)
  → m_client->uploadFile(filename)
  → DeviceService::uploadFile(filename)
```

### 7.2 详细实现步骤 (5 阶段)

```
═══════════════════════════════════════════════════════════════
阶段 1: 请求发起 (DeviceService::uploadFile)
═══════════════════════════════════════════════════════════════
  1. 忙状态检查: if(isBusy()) return
  2. 路径校验: validatePath(filename)
  3. 检查本地文件存在:
     QString path = m_storageDir + "/" + filename
     if (!QFileInfo::exists(path)) → onError(FILE_NOT_FOUND)
  4. setMode(Mode::SendingAwaitingReady)  // ★ 进入等待上传就绪模式
  5. m_te->startUpload(filename)

═══════════════════════════════════════════════════════════════
阶段 2: 发送上传请求 (TransferEngine::startUpload)
═══════════════════════════════════════════════════════════════
  6. 路径二次校验
  7. 记录: m_ulFilename=filename, m_ulFileSize=QFileInfo(path).size()
  8. m_ulActive = true
  9. requestCommand("FILE_UPLOAD", {path, size}, callback, 5000)

═══════════════════════════════════════════════════════════════
阶段 3: 设备 ACK (TransferEngine::handleUploadResponse)
═══════════════════════════════════════════════════════════════
  10. 检查 code == OK (设备准备好接收)
  11. startUploadTransfer() — 启动分块发送管线

═══════════════════════════════════════════════════════════════
阶段 4: 分块上传循环 (TransferEngine::startUploadTransfer + onUploadChunk)
═══════════════════════════════════════════════════════════════
  12. 打开本地文件:
      m_ulFile = new QFile(path)
      m_ulFile->open(ReadOnly)

  13. 初始化限速器和定时器:
      m_ulSent = 0
      m_ulBucket = make_unique<TokenBucket>(125 * 1024 * 1024)  // 125 MB/s
      m_ulTicker = new QTimer()
      connect(m_ulTicker, timeout, onUploadChunk)
      m_ulTimer.start()    // 计时器
      m_ulTicker->start(1) // 立即触发第一次

  14. 每次 onUploadChunk 触发 (定时器回调):
      ┌─ 检查 m_ulFile 非空
      ├─ TokenBucket::consume(CHUNK_SIZE=1MB)
      │   → QMutex 加锁
      │   → replenish() — 按流逝时间补充令牌
      │   → 若可用令牌 >= 请求量 → 扣减返回
      │   → 若可用令牌不足   → 返回 0 (本次跳过)
      ├─ 若 allowed <= 0 → m_ulTicker->start(1) → return (等下次)
      ├─ toRead = min(allowed, m_ulFileSize - m_ulSent)
      ├─ buf = QByteArray(toRead, Uninitialized)
      ├─ m_ulFile->read(buf.data(), toRead)
      ├─ 编码数据帧:
      │   encodeDataFrame(tid=1, offset=m_ulSent, data=buf)
      │   → [0xA5][0xA5][TID:4B][OFFSET:8B][LENGTH:4B][DATA:N][CRC32C:4B]
      ├─ onSendToDevice(frame) → TcpChannel::send() → TCP 写入
      ├─ m_ulSent += nread
      ├─ onProgress(makeProgress(...)) — 通知进度
      ├─ 若发完 (m_ulSent >= m_ulFileSize):
      │   ├─ 清理: close/delete file, reset bucket, stop ticker
      │   └─ onTransferDone(filename, true)  ★ 完成
      └─ 若未发完:
          └─ m_ulTicker->start(max(1, CHUNK_SIZE*1000/GIGABIT_SPEED))
             // 动态计算间隔 (约 8ms for 1MB@125MB/s)

════════════════════════════════════════════════════════════════
阶段 5: 结果通知
════════════════════════════════════════════════════════════════
  15. onTransferDone → DeviceService::onTransferDone 回调
      → setMode(Idle)
      → 透传到上层 → DeviceController::transferDone 信号 → UI 更新
```

### 7.3 令牌桶限速原理

```
TokenBucket 算法:
  - capacity: 125MB (千兆线速)
  - tokens:   当前可用令牌数 (初始=capacity)
  - rate:     125MB/s 填充速率
  - lastRefill: 上次填充时间 (QElapsedTimer, 纳秒精度)

  consume(n):
    → QMutex 加锁
    → replenish():
        elapsed_ns = timer.nsecsElapsed()
        new_tokens = elapsed_ns * rate / 1e9
        tokens = min(capacity, tokens + new_tokens)
        lastRefill = timer.restart()  // 避免时间累积
    → 若 tokens >= n:
        tokens -= n → return n
      否则:
        return 0 (需等待补充)
```

---

## 8. 传输中止

### 8.1 调用链

```
用户点击 "中止" 按钮
  → emit abortRequested()
  → AppController → m_device->abortTransfer()
  → m_client->abortTransfer()
  → DeviceService::abortTransfer()
```

### 8.2 实现步骤

```
DeviceService::abortTransfer()
  → 1. m_te->abortTransfer()
       → 若 m_dlFile 打开 → 关闭、删除、置 nullptr
       → 若 m_ulFile 打开 → 关闭、删除、置 nullptr
       → 若 m_ulTicker 运行 → stop()
       → 清除 m_ulBucket (限速器)
       → m_dlActive = false / m_ulActive = false

  → 2. 若 m_inPlayback (回读中):
       → m_inPlayback = false
       → 恢复 m_storageDir = m_savedStorageDir
       → onPlaybackComplete(false, "用户中止")

  → 3. 根据当前模式发送对应 STOP 命令 (fire-and-forget):
       若 m_mode == ReceivingFile:
         sendCommand("FILE_DOWNLOAD_STOP", {}, nullptr, 1000)
       若 m_mode == SendingFile / SendingAwaitingReady:
         sendCommand("FILE_UPLOAD_STOP", {}, nullptr, 1000)
       若 m_mode == Playback:
         sendCommand("PLAYBACK_STOP", {playback_id}, nullptr, 1000)

  → 4. setMode(Mode::Idle)
  → 5. log("传输已中止")
```

---

## 9. 记录回读 (批量下载)

### 9.1 两种启动模式

| 模式 | 方法 | 说明 |
|------|------|------|
| 时间范围 | `startPlayback(startTime, endTime, savePath)` | 设备根据时间范围筛选文件 |
| 文件列表 | `startPlaybackByFiles(files, savePath)` | 客户端指定文件列表 |

### 9.2 时间范围模式实现步骤

```
═══════════════════════════════════════════════════════════════
阶段 1: 启动回读 (DeviceService::startPlayback)
═══════════════════════════════════════════════════════════════
  1. 忙状态检查: if(isBusy()) return
  2. 初始化回读上下文:
     m_playbackSavePath = savePath
     m_playbackQueue.clear()
     m_playbackIndex = 0
     m_playbackId++  // 唯一标识本次回读

  3. 构造参数:
     params["mode"]  = "time"
     params["start"] = startTime  // e.g. "2026-08-01 00:00:00"
     params["end"]   = endTime
     params["save_path"]  = savePath
     params["playback_id"] = m_playbackId

  4. setMode(Mode::Playback)  // ★ 进入回读模式
  5. sendCommand("PLAYBACK_START", params, callback, 15000)

═══════════════════════════════════════════════════════════════
阶段 2: 解析设备响应 (handlePlaybackStartResponse)
═══════════════════════════════════════════════════════════════
  6. 检查 code == OK
  7. 若 m_playbackQueue 为空 (时间模式):
     → 从 data["files"] 数组提取文件名:
       for (auto &f : files)
         m_playbackQueue.push_back(f["name"])

  8. 若队列为空 → setMode(Idle) → onPlaybackComplete(false, "无匹配文件")
  9. 初始化统计:
     m_playbackIndex       = 0
     m_playbackFailedCount = 0
     m_playbackTotalSize   = data["total_size"]
     m_playbackDoneSize    = 0
     m_inPlayback          = true
     m_savedStorageDir     = m_storageDir  // ★ 暂存原路径

  10. log("回读开始: N 个文件, totalSize bytes")
  11. downloadNextPlaybackFile() — 开始下载第一个

═══════════════════════════════════════════════════════════════
阶段 3: 串联下载循环 (downloadNextPlaybackFile)
═══════════════════════════════════════════════════════════════
  12. 若 m_playbackIndex >= m_playbackQueue.size():
        → 队列耗尽, 回读结束
        → m_inPlayback = false
        → 恢复 m_storageDir = m_savedStorageDir
        → setMode(Idle)
        → onPlaybackComplete(ok, summary)
        → return

  13. 取出下一个文件:
        nextFile = m_playbackQueue[m_playbackIndex++]

  14. log("回读下载[3/10]: rec_003.bin")

  15. 切换存储目录 (回读文件下载到专用目录):
        m_storageDir = m_playbackSavePath
        m_te->setStorageDir(m_storageDir)

  16. downloadFile(nextFile) — ★ 复用单文件下载管线
        → startDownload → FILE_DOWNLOAD → processFileData

═══════════════════════════════════════════════════════════════
阶段 4: 自动串联 (通过 DATA_COMPLETE 钩子)
═══════════════════════════════════════════════════════════════
  17. 每个文件下载完成后:
        handleDevicePush("DATA_COMPLETE") 中的逻辑:
        → SHA256 异步校验
        → onTransferDone 回调:
          → m_playbackDoneSize += dlFileSize  // 累计已完成
          → downloadNextPlaybackFile()         // ★ 递归串联下一个

  18. 若某个文件失败:
        → m_playbackFailedCount++
        → downloadNextPlaybackFile()  // 继续下一个 (不中断)
```

### 9.3 文件列表模式差异

```
startPlaybackByFiles(files, savePath)
  区别:
    → m_playbackQueue = files  // 直接使用客户端提供的列表
    → params["mode"] = "filelist"
    → params["files"] = [文件名数组]
    → 设备响应中不填充 m_playbackQueue (已有)
```

### 9.4 停止回读

```
stopPlayback()
  → 立即: m_inPlayback = false (阻止 DATA_COMPLETE 继续串联)
  → 发送: sendCommand("PLAYBACK_STOP", {playback_id}, callback)
  → 回调中: 恢复 m_storageDir → onPlaybackComplete(...)
```

---

## 10. DDC 参数设置与查询

### 10.1 设置参数

```
用户修改 ParameterPage 上 RX频率/TX频率/采样率/带宽 → 点击 "应用"
  → emit applyDDCRequested(rx, tx, sampleRate, bandwidth)
  → DeviceService::setDdcParams(DdcParams)

实现:
  1. 构造 JSON:
     {"cmd":"SET_DDC_PARAM", "params":{
       "rx_freq":"1.2G", "tx_freq":"800M",
       "sample_rate":200.0, "bandwidth":40.0}}

  2. setMode(Mode::Configuring)  // 进入配置模式

  3. sendCommand("SET_DDC_PARAM", params, callback, 5000)
     → resolveCmdCode → 0x0101
     → encodeControlFrame → TCP

  4. 收到响应:
     callback(code, data):
       → setMode(Mode::Idle)
       → 记录成功/失败日志
```

### 10.2 查询参数

```
DeviceService::getDdcParams()
  → sendCommand("GET_DDC_PARAM", {}, callback, 5000)
     → cmdCode: 0x0102

  收到响应:
    callback(OK, data):
      DdcParams p;
      p.rx_freq     = data["rx_freq"]
      p.tx_freq     = data["tx_freq"]
      p.sample_rate = data["sample_rate"]
      p.bandwidth   = data["bandwidth"]
      onDdcParams(p)  → 更新 UI 显示
```

---

## 11. 存储策略设置与查询

### 11.1 设置策略

```
DeviceService::setStoragePolicy(StoragePolicy)
  → 构造 JSON:
    {"cmd":"SET_STORAGE_POLICY", "params":{
      "circular":true, "file_size_mb":512, "split_policy":"time"}}

  → setMode(Mode::Configuring)
  → cmdCode: 0x0103

  → 响应: setMode(Idle) + 记录日志
```

### 11.2 查询策略

```
DeviceService::getStoragePolicy()
  → cmdCode: 0x0104

  → 响应解析:
    StoragePolicy sp;
    sp.circular     = data["circular"]
    sp.file_size_mb = data["file_size_mb"]
    sp.split_policy = data["split_policy"]
    onStoragePolicy(sp)
```

---

## 12. 波形上注、删除与列表

### 12.1 波形上注

```
uploadWaveform(filePath)
  → 1. 检查本地文件存在:
       QFileInfo fi(filePath)
       if (!fi.exists()) → return

  → 2. 发送 WAVEFORM_UPLOAD 请求:
       params["name"]   = fi.fileName()
       params["size"]   = fi.size()
       params["format"] = "iq16"
       cmdCode: 0x0105

  → 3. setMode(SendingAwaitingReady)

  → 4. 收到 ACK (code==OK):
       → m_te->startUploadTransfer(filename)
         ★ 直接启动分块上传管线 (跳过 FILE_UPLOAD 握手)
         → 打开文件 → TokenBucket → QTimer → onUploadChunk 循环
         → 发完 → onTransferDone(true)
```

### 12.2 波形删除

```
deleteWaveform(name)
  → sendCommand("WAVEFORM_DELETE", {name}, callback)
     → cmdCode: 0x0106
     → 记录成功/失败
```

### 12.3 波形列表

```
listWaveforms()
  → sendCommand("WAVEFORM_LIST", {}, callback)
     → cmdCode: 0x0107

  → 响应解析:
    解析 data["waves"] 数组
      WaveformEntry e;
      e.name        = wo["name"]
      e.size        = wo["size"]
      e.format      = wo["format"]
      e.sample_rate = wo["sample_rate"]
      e.center_freq = wo["center_freq"]
      e.uploaded_at = wo["uploaded_at"]
    onWaveformList(out)
```

---

## 13. 文件管理 (删除/重命名/格式化/详情)

### 13.1 批量删除

```
deleteFiles(paths)
  → 1. 构造参数:
       QJsonArray arr
       for (p : paths) arr.append(p)
       params["paths"] = arr
     → 2. sendCommand("FILE_DELETE", params, callback)
          cmdCode: 0x0301
     → 3. 记录结果
```

### 13.2 文件重命名

```
renameFile(oldPath, newPath)
  → 1. params["old_path"] = oldPath
       params["new_path"] = newPath
     → 2. sendCommand("FILE_RENAME", params, callback)
          cmdCode: 0x0302
     → 3. 记录重命名日志
```

### 13.3 格式化存储卷

```
formatStorage(volume)
  → 1. params["confirm"] = true  // 已确认
       params["volume"]  = volume
     → 2. sendCommand("FILE_FORMAT", params, callback)
          cmdCode: 0x0303
     → 3. 记录格式化结果
```

### 13.4 文件详情

```
getFileInfo(path)
  → 1. params["path"] = path
     → 2. sendCommand("FILE_INFO", params, callback)
          cmdCode: 0x0305

  → 3. 响应解析 (9 个字段):
       FileInfo fi;
       fi.name      = data["name"]
       fi.path      = data["path"]
       fi.size      = data["size"]
       fi.created   = data["created"]
       fi.modified  = data["modified"]
       fi.file_type = data["file_type"]
       fi.checksum  = data["checksum"]
       fi.is_locked = data["is_locked"]
       fi.ref_count = data["ref_count"]
       onFileInfo(fi)
```

---

## 14. 文件检索

### 14.1 实现步骤

```
searchFiles(FileSearchFilter)
  → 1. 构造可选过滤参数 (只发送非空的过滤条件):
       params["start_time"] = filter.start_time   // 必选: 开始时间
       params["end_time"]   = filter.end_time      // 必选: 结束时间
       若 name_filter 非空 → params["name_filter"]  // 文件名模糊匹配
       若 type_filter 非空 → params["type_filter"]  // 文件类型过滤
       若 min_size > 0     → params["min_size"]     // 最小大小
       若 max_size > 0     → params["max_size"]     // 最大大小

     → 2. sendCommand("FILE_SEARCH", params, callback)
          cmdCode: 0x0401

     → 3. 响应解析:
          解析 data["files"] 数组
          → FileEntry 列表
          → onFileList(out)  // 复用文件列表回调
```

### 14.2 过滤条件

| 字段 | 类型 | 说明 |
|------|------|------|
| `start_time` | string | 文件修改时间下限 |
| `end_time` | string | 文件修改时间上限 |
| `name_filter` | string | 文件名模糊匹配 (可选) |
| `type_filter` | string | 文件类型 (.bin/.dat) (可选) |
| `min_size` | int64 | 最小文件大小 (可选) |
| `max_size` | int64 | 最大文件大小 (可选) |

---

## 15. 自检与进度上报

### 15.1 启动自检

```
用户在 SelfTestPage 选择级别 → 点击 "开始自检"
  → emit selfTestRequested(level)  // "quick" | "full"
  → DeviceService::startSelfTest(level)

实现步骤:
  1. 构造参数:
     params["level"] = level  // "quick"(快速) 或 "full"(完整)

  2. sendCommand("SELF_TEST", params, callback, SELFTEST_TIMEOUT(120s))
     → cmdCode: 0x0601

  3. 最终响应 (所有项目完成后):
     callback(OK, data):
       解析 data["overall"] → "pass"/"fail"
       解析 data["items"] 数组:
         每个 item: name, status("pass"/"fail"/"running"), detail
       → onSelfTestResult(result)
```

### 15.2 进度上报 (设备主动推送)

自检期间，设备主动推送 `SELF_TEST_PROGRESS` 帧 (cmdCode: 0x0602)：

```
DeviceService::handleDevicePush(frame)
  → cmdName == "SELF_TEST_PROGRESS":
     → 解析 data:
       SelfTestItem item;
       item.name   = data["item"]    // e.g. "DDR Memory", "Flash", ...
       item.status = data["status"]  // "running"/"pass"/"fail"
       item.detail = data["detail"]
     → onSelfTestProgress(item)  // ★ 逐项更新 UI
```

### 15.3 数据传输路径

```
设备 → TCP → DataAccess → decodeControlFrame
  → RequestManager::onControlFrameReceived
  → seq 未命中 pending 表
  → onDevicePushEvent → handleDevicePush
  → cmdName match → 分发到对应处理器
```

---

## 16. 设备状态与遥测

### 16.1 主动查询

```
用户在 DeviceWidgets 点击 "刷新状态"
  → emit statusRefreshRequested()
  → DeviceService::getDeviceStatus()

实现:
  sendCommand("DEVICE_STATUS", {}, callback, 5000)
  → cmdCode: 0x0603

  响应解析 (13 个字段):
    DeviceStatus st;
    st.device_state  = data["device_state"]   // "idle"/"recording"/"playback"/"error"
    st.fw_ver        = data["fw_ver"]
    st.sn            = data["sn"]
    st.uptime_sec    = data["uptime_sec"]
    st.temperature_c = data["temperature_c"]
    st.voltage_mv    = data["voltage_mv"]
    st.total_gb      = data["total_gb"]
    st.used_gb       = data["used_gb"]
    st.free_gb       = data["free_gb"]
    st.usage_pct     = data["usage_pct"]
    st.link_speed    = data["link_speed"]
    st.is_recording  = data["is_recording"]
    st.current_file  = data["current_file"]
    onDeviceStatus(st)
```

### 16.2 订阅推送

```
DeviceService::subscribeStatus(intervalSec)
  → 构造参数:
    params["interval_sec"] = intervalSec
    params["events"] = ["storage", "temperature", "recording"]

  → sendCommand("SUBSCRIBE_STATUS", params, callback)
    → cmdCode: 0x0605

  → 收到 ACK:
    设备开始按 intervalSec 定时推送 STATUS_REPORT 帧
```

### 16.3 推送处理

```
设备定时推送 STATUS_REPORT (cmdCode: 0x0604):
  → seq 未命中 pending → handleDevicePush
  → cmdName == "STATUS_REPORT":
     → 解析 DeviceStatus → onDeviceStatus(st)

  → UI 更新:
    DeviceController::deviceStatusUpdated 信号
    → DeviceWidgets::onDeviceStatusUpdated
       → 更新容量进度条 (usage_pct)
       → 更新状态标签
       → 容量 ≥80% 橙色, ≥95% 红色
```

---

## 17. 用户管理 (增/删/改密码)

### 17.1 新增用户

```
SystemManagerPage 输入用户名/密码/角色 → 点击 "添加"
  → emit addUserRequested(name, pwd, role)
  → AuthController::addUser(name, pwd, role)

实现:
  1. 检查用户名是否已存在:
     SELECT COUNT(*) FROM login WHERE username = :name
     若 > 0 → emit userAddFailed("用户名已存在")

  2. 插入新记录:
     INSERT INTO login (username, password, role)
     VALUES (:name, :pwd, :role)

  3. emit userAdded(name)
  4. refreshUserList() → emit userListUpdated(users)
```

### 17.2 删除用户

```
AppController::onDeleteUserRequested(username)
  → 防删检查:
     if (username == m_currentUser) → 提示 "不能删除自己!" → return

  → AuthController::deleteUser(username)

实现:
  1. 防删最后管理员:
     查询: SELECT COUNT(*) FROM login WHERE role = 'administrator'
     若 = 1 且待删用户角色为 'administrator'
     → emit userDeleteFailed("不能删除最后一个管理员")

  2. 执行删除:
     DELETE FROM login WHERE username = :name

  3. emit userDeleted(name)
  4. refreshUserList()
```

### 17.3 修改密码

```
AuthController::changePassword(username, oldPwd, newPwd)
  1. 校验新密码长度:
     若 newPwd.length() < 4
     → emit passwordChangeFailed("新密码至少4位")

  2. 验证旧密码:
     SELECT password FROM login WHERE username = :name
     若 !query.next() 或 password != oldPwd
     → emit passwordChangeFailed("旧密码错误")

  3. 更新密码:
     UPDATE login SET password = :newPwd WHERE username = :name

  4. emit passwordChanged(name)
```

---

## 18. 日志系统

### 18.1 单例设计

```cpp
// LogWidgets.h
class LogWidgets : public QWidget {
    static LogWidgets* s_instance;   // 单例指针

    struct LogEntry {
        QString msg;
        QString level;   // "DEBUG" | "INFO" | "WARNING" | "ERROR"
        QString time;
    };

    QList<LogEntry> m_entries;
    QMutex m_mutex;                 // 线程安全
    static constexpr int MAX_ENTRIES = 2000;
};
```

### 18.2 写日志流程

```
任意层产生日志:
  → ClientModule::onLog(msg)  // std::function 回调
  → DeviceController: emit logMessage(QString::fromStdString(msg))
  → AppController::connectMainWindowSignals():
    connect(m_device, &DeviceController::logMessage, [](const QString &msg) {
        LogWidgets::instance()->appendLog("INFO", msg);
    });

  LogWidgets::appendLog(level, msg):
    → QMutexLocker lock(&m_mutex)
    → 若 m_entries.size() >= 2000 → removeFirst()  // FIFO 淘汰
    → m_entries.append({msg, level, QTime::currentTime()})
    → QMetaObject::invokeMethod(this, "refreshDisplay", Qt::QueuedConnection)
       // ★ 线程安全切回 UI 线程
```

### 18.3 日志来源

| 层 | 日志内容 | 示例 |
|----|---------|------|
| L0 TcpChannel | 连接/断开/Socket错误 | "连接已建立" "Socket错误: ..." |
| L1 DataAccess | 帧解析错误/STX扫描 | "[DataAccess] STX 搜索超限" |
| L4 DeviceService | 命令执行/状态变更/文件操作 | "FILE_LIST: 42 个文件" "下载: rec_001.bin" |
| L4 TransferEngine | 传输进度/文件创建/校验 | "SHA256校验失败: rec_001.bin" |
| UI 层 | 用户操作 | "用户 admin 登录成功" |

---

## 19. 回调桥接机制

### 19.1 架构图示

```
┌─────────────────────────────────────────────────────────────┐
│  GUI 层 (Qt Widgets)                                        │
│  ┌──────────────────────────────────────────────────────┐   │
│  │  Qt Signals & Slots                                   │   │
│  │  connect(btn, clicked, page, onBtnClicked)            │   │
│  │  connect(controller, signal, page, slot)              │   │
│  └──────────────────┬───────────────────────────────────┘   │
│                     │ emit signal / slot call                │
├─────────────────────┼───────────────────────────────────────┤
│  DeviceController   │  ★ 桥接层                             │
│  ┌──────────────────┴───────────────────────────────────┐   │
│  │  void registerCallbacks() {                           │   │
│  │    m_client->onFileList([this](auto &list) {           │   │
│  │      QList<QVariantMap> qlist;                        │   │
│  │      for (auto &e : list) {                           │   │
│  │        QVariantMap m; m["name"]=...; qlist<<m;        │   │
│  │      }                                                │   │
│  │      emit fileListReady(qlist);  // ★ std::function → Qt Signal │
│  │    });                                                │   │
│  │  }                                                    │   │
│  └──────────────────┬───────────────────────────────────┘   │
│                     │ std::function 回调                     │
├─────────────────────┼───────────────────────────────────────┤
│  ClientModule       │  Pimpl 门面                           │
│  ┌──────────────────┴───────────────────────────────────┐   │
│  │  void listFiles() { m->biz.requestFileList(); }       │   │
│  │  std::function<void(vector<FileEntry>&)> onFileList;  │   │
│  └──────────────────┬───────────────────────────────────┘   │
│                     │ Pimpl 透传                             │
├─────────────────────┼───────────────────────────────────────┤
│  五层管道 (L0→L1→L2→L4)                                     │
│  ┌──────────────────┴───────────────────────────────────┐   │
│  │  DeviceService::requestFileList()                      │   │
│  │    → m_rm->sendCommand(...)                           │   │
│  │    → 收到响应 → onFileList(out)  // 触发回调链          │   │
│  └──────────────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────────────┘
```

### 19.2 16 条回调桥接一览

| 编号 | ClientModule 回调 | DeviceController 信号 | 触发场景 |
|------|-------------------|----------------------|---------|
| 1 | `onLog` | `logMessage(QString)` | 任意层日志 |
| 2 | `onConnectionChange` | `connected()` / `disconnected()` | TCP 连接状态改变 |
| 3 | `onFileList` | `fileListReady(QList<QVariantMap>)` | FILE_LIST / FILE_SEARCH 响应 |
| 4 | `onProgress` | `transferProgress(QVariantMap)` | 下载/上传数据块到达 |
| 5 | `onTransferDone` | `transferDone(QString, bool)` | 传输完成 (含 SHA256 后) |
| 6 | `onDeviceStatus` | `deviceStatusUpdated(QVariantMap)` | STATUS_REPORT / DEVICE_STATUS |
| 7 | `onSelfTestResult` | `selfTestResultReady(QVariantMap)` | SELF_TEST 完成 |
| 8 | `onSelfTestProgress` | `selfTestProgressUpdated(QVariantMap)` | 自检逐项进度 |
| 9 | `onError` | `deviceError(int, QString)` | 任意层错误 |
| 10 | `onDdcParams` | `ddcParamsReceived(QVariantMap)` | GET_DDC_PARAM 响应 |
| 11 | `onStoragePolicy` | `storagePolicyReceived(QVariantMap)` | GET_STORAGE_POLICY 响应 |
| 12 | `onWaveformList` | `waveformListReady(QList<QVariantMap>)` | WAVEFORM_LIST 响应 |
| 13 | `onPlaybackStatus` | `playbackStatusUpdated(QString,int,qint64,qint64)` | PLAYBACK_STATUS 响应 |
| 14 | `onPlaybackComplete` | `playbackCompleted(bool, QString)` | 回读队列结束/中止 |
| 15 | `onVersionInfo` | `versionInfoReceived(QVariantMap)` | VERSION_NEGO 响应 |
| 16 | `onFileInfo` | `fileInfoReceived(QVariantMap)` | FILE_INFO 响应 |

### 19.3 关键设计决策

1. **数据转换在桥接层**: `std::vector<comm::FileEntry>` → `QList<QVariantMap>` 转换发生在 `DeviceController::registerCallbacks()` 中，使 GUI 层完全不接触 `comm::` 命名空间
2. **信号保证线程安全**: Qt 的 `emit signal` 自动通过 `QueuedConnection` 将回调结果排队到主线程事件循环
3. **单线程 UI 更新**: 所有 GUI 控件的更新最终都在主线程中执行，符合 Qt 的线程模型

---

## 附录: 全部命令-回调超时对照表

| 命令 | cmdCode | 超时 | 响应回调 | 说明 |
|------|---------|------|---------|------|
| VERSION_NEGO | 0x0002 | 3s | onVersionInfo | 连接后自动发送 |
| FILE_LIST | 0x0201 | 10s | onFileList | 大目录需更长超时 |
| FILE_DOWNLOAD | 0x0202 | 30s | handleDownloadResponse | 大文件列表场景 |
| FILE_UPLOAD | 0x0203 | 5s | handleUploadResponse | |
| FILE_DOWNLOAD_STOP | 0x0204 | 1s | nullptr (fire-and-forget) | |
| FILE_UPLOAD_STOP | 0x0205 | 1s | nullptr | |
| FILE_DELETE | 0x0301 | 5s | 记录日志 | |
| FILE_RENAME | 0x0302 | 5s | 记录日志 | |
| FILE_FORMAT | 0x0303 | 5s | 记录日志 | |
| FILE_INFO | 0x0305 | 5s | onFileInfo | |
| FILE_SEARCH | 0x0401 | 5s | onFileList | 复用文件列表回调 |
| SET_DDC_PARAM | 0x0101 | 5s | 记录日志 | Configuring 模式 |
| GET_DDC_PARAM | 0x0102 | 5s | onDdcParams | |
| SET_STORAGE_POLICY | 0x0103 | 5s | 记录日志 | Configuring 模式 |
| GET_STORAGE_POLICY | 0x0104 | 5s | onStoragePolicy | |
| WAVEFORM_UPLOAD | 0x0105 | 5s | 启动上传管线 | SendingAwaitingReady 模式 |
| WAVEFORM_DELETE | 0x0106 | 5s | 记录日志 | |
| WAVEFORM_LIST | 0x0107 | 5s | onWaveformList | |
| PLAYBACK_START | 0x0501 | 15s | handlePlaybackStartResponse | Playback 模式 |
| PLAYBACK_STOP | 0x0502 | 5s | onPlaybackComplete | |
| PLAYBACK_STATUS | 0x0503 | 5s | onPlaybackStatus | |
| SELF_TEST | 0x0601 | 120s | onSelfTestResult | 最长超时 |
| DEVICE_STATUS | 0x0603 | 5s | onDeviceStatus | |
| SUBSCRIBE_STATUS | 0x0605 | 5s | 记录日志 | |
| UNSUBSCRIBE_STATUS | 0x0606 | 5s | 记录日志 | |

---

> **文档结束** — 本文档基于 KPT 源代码全量分析生成，每个功能的实现步骤均可追溯到具体的类方法和代码行。
