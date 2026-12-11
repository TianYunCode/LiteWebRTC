# 职责与演进

LiteWebRTC 的目标是 Linux 原生端通用传输工具，DeepEye 是未来使用方之一。工程目前不接入 DeepEye，不包含设备 ID、业务 JSON、MQTT topic、`card-files` 协议、AI Opus wire 格式、存储和 UI。

## 共享与裁剪

mbedTLS 源码只维护一份，`litewebrtc_tls` 只编译一次。构建开关决定配置宏和源码集合，静态归档合并也只纳入一次。TLS 配置宏影响其结构大小，静态链接时不能让同一程序混用另一套不兼容 mbedTLS ABI 的头文件和静态库；应统一密码库目标。合并共享库 `liblitewebrtc.so` 将所选模块和依赖一起链接，只导出 LiteWebRTC 公开 API，依赖和内部符号在 DSO 内隐藏，因此不会将内部 mbedTLS ABI 暴露给调用方。两种交付方式的 API 与裁剪选项一致。

协议上下文彼此分离：P2P context 的证书/随机源与每个 WS 实例的 TLS 状态不共用可变对象；同线程 API 不等于全进程串行阻塞。WS DNS 和 CA 载入在 create 内，调用方应把初始化放在可阻塞的网络线程。P2P 内部有一个 libjuice I/O 线程，回调跨入应用前先通过有界队列。

## 库提供机制，应用提供决策

- 库产生连接、通道、可写、关闭、数据包事件，应用将它们映射到业务会话代次和生命周期。
- 每 peer 缓存配置在 socket 上生效；32 KiB/64 KiB 是默认预算，不是设备协议常量。不要为了一个文件下载应用把所有 peer 默认改成 MiB 级。
- accepted 只表示传输层接收。业务提交、磁盘写入 ACK、断点续传、取消事务仍由应用定义。
- RTP 工具处理 NAL 分片、扩展/填充头解析、组帧和丢失帧丢弃。时间戳、SSRC、发送节奏、解码/渲染、反馈限频由调用方控制。组帧器是单流顺序接收器，乱序等待尚未实现；应用可在前面增加可选重排器。
- 库编码 PLI/NACK 和 Sender Report，应用调度反馈和关键帧请求。模拟器每秒发送 SR/SDES；库不自动决定周期 SR/RR、拥塞带宽估计或播放音画同步。
- WSS 验证 CA/主机名；应用获取和更新凭据，处理业务 ping、恢复会话、决定重试退避。协议 Ping/Pong 不等于业务任务活跃。

## 需要后续打磨的接口

当前 SDP 支持 BUNDLE 中一条 video、一条 audio、一个 application，可配置媒体方向、视频收发各自的 codec/PT 和本端 SSRC；fmtp 支持仍有限，不支持重协商或 ICE restart。独立媒体互通已用模拟设备验证，替换产品媒体链还要以实际 App 和公网条件验收。

DataChannel 已有 reset/reopen，通道发送缓存采用 per-peer FIFO；媒体与文件并发的优先级调度、队列公平性仍需要弱网测试。RTP 工具不是完整 WebRTC media engine。WSS 当前只启用 TLS 1.2，生产部署前应按目标服务的证书链、密码套件和平台校验，TLS 1.3/代理/压缩可以独立增加，不能静默降级验证。
