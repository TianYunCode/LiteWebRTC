# LiteWebRTC 验证记录

环境：Linux x86_64、GCC 13.3、CMake 3.28.3；ARM 使用 Rockchip 831 uClibc EABI5 工具链。DeepEye 未接入或修改。

- 完整、仅 WS、仅 P2P、仅 DataChannel、仅媒体五种配置通过。
- 完整配置的 6 组 CTest 各通过 10 次；ASan、UBSan 和 LeakSanitizer 配置各通过 5 次。
- P2P：指纹篡改拒绝，32 KiB 默认预算，独立 peer 的 32/256 KiB SCTP 缓存，128 KiB 消息，背压、可写恢复、通道关闭重开，2 MiB 批量逐块校验。
- RTP：H.264/H.265 分片与组帧、Opus/G.711、序号回绕、丢包恢复、PLI/NACK、6000 个坏输入语料。
- WS：32 个本机独立协议场景和 15000 个拆分帧语料；包括握手、分片、掩码、Ping/Pong、UTF-8、长度限制、背压和关闭超时。WSS 接受可信证书，拒绝错误主机名和未受信证书。
- 独立 aiortc 1.14.0 验证两个发起方向和 32 KiB DataChannel 回显。
- 安装后的单一 `liblitewebrtc.a` 由普通 C 编译器同时链接两个模块。ARM/uClibc 下 P2P、WS 和合并示例交叉编译、链接通过。

体积参考：完整静态归档在 Linux x86_64 约 1.87 MiB，在 ARM/uClibc 约 1.75 MiB；WS-only 静态归档约 555 KiB。这是归档大小，并非最终固件增加量或运行内存。

新增模拟设备验收：独立对端成功解码 H.264/H.265 彩条与 Opus，临时本地 MQTT 跑通 `DeepEye_1001` 预览、呼叫接听、双向通话、媒体停流恢复及挂断。模拟器以 H.265/105 发送、H.264/104 接收、Opus/111 双向收发。P2P 集成、RTP 和模拟器媒体路径通过 ASan/UBSan/LeakSanitizer。详见 [手机手测步骤](sim/README.md)。

动态画面复测：模拟器用 30 张不同的图像循环替代单帧重复。独立对端在 H.264/H.265 预览和通话中验证解码像素及时间戳都变化，临时 MQTT 和 sanitizer 回归均通过。ADB 在 Infinix X6838 的 `DeepEye_1001` 预览确认 H.265 硬解、同一统计窗口 4.013 秒渲染 40 帧、渲染丢帧为 0；两张截图的视频区域有 430257 / 648000 个像素不同。此次手机联调走局域网直连，仅验证预览画面，不覆盖手机双向通话或公网 TURN。

仍待验收：手机 App 双向通话、ARM 真机长稳、真实公网 STUN/TURN 和弱网、浏览器媒体互通、更多独立 WSS 服务。当前 SDP 限制为每类型一条媒体轨，不支持 ICE restart 或重协商。RTP 组帧器处理顺序流和丢帧，无乱序等待队列；RTCP 工具编码 Sender Report，但库不自动调度 SR/RR 或重传。WSS 使用 TLS 1.2；代理、压缩、TLS 1.3 和服务端不在当前范围。详见 [架构与边界](docs/ARCHITECTURE.md)。
