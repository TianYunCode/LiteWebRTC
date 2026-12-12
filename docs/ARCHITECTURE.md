# 职责与演进

LiteWebRTC 的目标是 Linux 原生端通用传输工具，DeepEye 是未来使用方之一。工程目前不接入 DeepEye，不包含设备 ID、业务 JSON、MQTT topic、`card-files` 协议、AI Opus wire 格式、存储和 UI。

## 共享与裁剪

mbedTLS 源码只维护一份，`litewebrtc_tls` 只编译一次。构建开关决定配置宏和源码集合，静态归档合并也只纳入一次。TLS 配置宏影响其结构大小，静态链接时不能让同一程序混用另一套不兼容 mbedTLS ABI 的头文件和静态库；应统一密码库目标。合并共享库 `liblitewebrtc.so` 将所选模块和依赖一起链接，只导出 LiteWebRTC 公开 API，依赖和内部符号在 DSO 内隐藏，因此不会将内部 mbedTLS ABI 暴露给调用方。两种交付方式的 API 与裁剪选项一致。

协议上下文彼此分离：P2P context 的证书/随机源与每个 WS 实例的 TLS 状态不共用可变对象；同线程 API 不等于全进程串行阻塞。WS DNS 和 CA 载入在 create 内，调用方应把初始化放在可阻塞的网络线程。P2P 内部有一个 libjuice I/O 线程，回调跨入应用前先通过有界队列。

## 库提供机制，应用提供决策

- 库产生连接、通道、可写、关闭、数据包事件，应用将它们映射到业务会话代次和生命周期。
- 每 peer 缓存配置在 socket 上生效；32 KiB/64 KiB 是默认预算，不是设备协议常量。不要为了一个文件下载应用把所有 peer 默认改成 MiB 级。
- accepted 只表示传输层接收。业务提交、磁盘写入 ACK、断点续传、取消事务仍由应用定义。
- RTP 工具处理 NAL 分片、扩展/填充头解析、组帧和丢失帧丢弃。0.6 可选重排器放在单流组帧器前，窗口/期限由应用设置，超时跳过缺口，无自适应播放缓冲。
- 库编码/解析 SR/RR/PLI/NACK、SDES CNAME，并提供可选丢包/jitter/RTT 统计和反馈冷却工具。应用选择周期、NACK 重试预算和关键帧动作；可选缓存直接重发原 SRTP 密文，不二次保护相同索引。无自动拥塞控制或音画同步。
- 可选单帧续传器与轻量诊断默认关闭，不增加媒体引擎。续传器仅借用当前编码帧并暂存一个 RTP 包；应用控制时钟、每次发送预算与取消策略。没有自动队列扩容、自动丢帧或隐式调度线程。
- 独立 set/get API 配置的可选发送准入回调只决定当前加密 datagram 是否提交到 ICE 已选路径，发送仍由 libjuice 执行；不提供路由替换或自定义加密通道。NULL 保留原路径，hint 不产生自动 pacing。ICE consent 失效由 libjuice 检测，库不另加心跳，瞬时 DISCONNECTED 不直接判死。
- 媒体格式是已编码 RTP payload 的适配器，不是编码器/解码器。原始 RGB/NV12/PCM 到 codec 的转换由业务或 SoC 插件完成；调用方仅广告本地实际能编码/解码的格式。构建开关会移除 RTP 适配代码并生成固定 ABI 的能力头文件，动态载入者使用 capability API 查询功能。首批内置 H264/H265/VP8 与 Opus/PCMA/PCMU/G722 格式描述和分片。
- WSS 验证 CA/主机名；应用获取和更新凭据，处理业务 ping、恢复会话、决定重试退避。协议 Ping/Pong 不等于业务任务活跃。

## 需要后续打磨的接口

当前 SDP 支持 BUNDLE 中一条 video、一条 audio、一个 application；应用可按偏好给出收发一致的 codec 列表，offer 中的 PT 保留到 answer 并按本地优先级选择。0.6 显式开关 NACK/PLI/reduced-size 协商并返回交集。仍可用单一格式和非对称 H264/H265 兼容旧流程。fmtp 支持仍有限；原地重协商/ICE restart 暂放，独立 full rebuild API 创建新会话以更新能力和恢复连接，不保留旧 DataChannel。详见 [0.6](RESILIENCE_0_6.md)。

DataChannel 已有 reset/reopen，通道发送缓存采用 per-peer FIFO；媒体与文件并发的优先级调度、队列公平性仍需要弱网测试。RTP 工具不是完整 WebRTC media engine。WSS 当前只启用 TLS 1.2，生产部署前应按目标服务的证书链、密码套件和平台校验，TLS 1.3/代理/压缩可以独立增加，不能静默降级验证。
