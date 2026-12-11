# LiteWebRTC 验证记录

## 0.5 可靠性工具复验（2026-12-11）

本轮在 Linux x86_64（GCC 13.3、CMake 3.28）使用全新构建目录复验了全量可选功能、embedded、仅静态、WS-only、DataChannel-only、media-only、无 codec、diagnostics-only 和 RTP-TX-only 配置。三个新增工具在正常构建和 embedded preset 中默认关闭；全量配置通过显式选项启用它们。各配置的 CTest 均为 100% 通过；全量配置为 19/19，RTP-TX-only 关键回归为 3/3。全量配置同时生成 `liblitewebrtc.a` 和 `liblitewebrtc.so.0.5.0`，符号 SONAME 保持 `liblitewebrtc.so.0.4`；安装后的普通 C consumer 分别静态链接和动态载入运行成功，`sizeof(litewebrtc_p2p_config)` 为 296 B。DSO 导出 59 个 `litewebrtc_*` 公共函数，未导出 libjuice、mbedTLS、libSRTP、usrsctp 或旧 `easy_*` 符号。MinSizeRel 全量构建静态归档为 2,005,784 B、共享库为 784,184 B；embedded preset 分别为 1,994,406 B、779,680 B。

Sanitizer 构建（ASan/UBSan/LeakSanitizer）全功能 19/19 通过。隔离 network namespace 的 netem 测试通过延迟/抖动/2% 丢包/乱序/限速、100% 黑洞恢复和持续黑洞 consent expiry 三场；最后一场由 libjuice 在 29,937 ms 后报告 ICE failure。测试只修改临时 namespace，退出后清理。

ARM Rockchip 831 uClibc EABI5 交叉构建通过，产物包含 ARM 静态归档、ARM 共享库和合并示例。依赖目录没有改动，未运行真实手机、DeepEye 或公网服务互通；媒体互操作仍按手动 workflow 保留。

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

动态画面复测：模拟器用 30 张不同的图像循环替代单帧重复。独立对端在 H.264/H.265 预览和通话中验证解码像素及时间戳都变化，临时 MQTT 和 sanitizer 回归均通过。ADB 在 Infinix X6838 的 `DeepEye_1001` 预览确认 H.265 硬解、同一统计窗口 4.013 秒渲染 40 帧、渲染丢帧为 0；两张截图的视频区域有 430257 / 648000 个像素不同。

2026-12-10 手机补测：预览→挂断→通话→挂断→再次通话→挂断→预览→挂断→第三次通话，均建连并正常关闭，模拟器每个 peer 退出 status=0。通话期间模拟器每秒约接收 20 个视频 access unit、50 个音频包，手机下行约 10 fps、近期统计 `drop=0 freeze=0`；手机闭麦时模拟器音频接收为 0、视频继续。本轮是局域网 host↔host/UDP，未代表公网 TURN 或所有网络中断情况。

手动 ADB 驱动脚本 `sim/adb_av_test.ps1` 通过 UI 文本和设备行定位按钮，不使用硬编码坐标。Infinix X6838 上自动化预览显示 8 fps、通话显示 10 fps，两个会话均通过 App“结束当前会话”返回设备列表。第一次运行确认：当前 App 可能已有别的账号或设备在线，脚本只按设备号找 `DeepEye_1001`，不会清理或删除其它设备。

AI WSS 补测：修正共享 TLS 配置缺少 SNI、SHA-384 的真实站点兼容问题，保持 CA/主机名验证。真实后端两次全新 WSS 会话均完成合成语音 ASR、回复文本/音频、收到三包后取消、立刻新一轮、取消确认和旧轮隔离、Close 1000。正常/重说音频分别 8995/5773 B、9301/5773 B；每包解码、16kHz 样点和 `tts_final` 对账通过。详情与初期失败记录见 [AI测试](sim/AI_VOICE.md)。HTTPS票据由 Python 标准库取得，所有 WS/WSS 字节经过库的 C 实现。

自动化现为 7 组 CTest：新增 WS/WSS AI mock，覆盖上行流控、取消后立刻开 ASR、注入旧音频/文本和重复取消 ACK、异常 EOF 后重连及正常关闭。完整配置每组连过 3 次，ASan/UBSan/LeakSanitizer 每组通过，WS-only、P2P-only 通过，ARM 合并示例链接通过。SNI 与 SHA-384 签名链已加入本地 TLS 回归，不需要真实服务账号。线上 WSS 用两次全新系统 CA 验证会话，通过正常合成语音回复、取消→重说、Opus 解码/样点对账和干净关闭；本轮没有做无限压力或真实耳机听感评估。

2026-12-11，0.3 命名迁移复验：在全新构建目录验证完整配置 7/7、WS-only 3/3、P2P-only 3/3、DataChannel-only 2/2、媒体-only 2/2，以及 ASan/UBSan/LeakSanitizer 完整配置 7/7，全部通过；ARM/uClibc 示例和合并静态库交叉编译通过。安装后的三个新头文件与单一归档由普通 C 编译器链接、运行成功；`nm` 核实 43 个公开函数均以 `litewebrtc_*` 导出，无旧 API 符号。独立 aiortc 的双向 DataChannel/32 KiB 回显，以及 H.264/H.265 预览和双向通话共五种模拟媒体场景通过，每个场景解码得到 13 张不同画面。第三方依赖没有变更。本轮使用本机 WS/WSS mock，未重复调用真实 AI 后端或操作手机。

2026-12-11，共享库验证：默认 full 构建同时交付 `liblitewebrtc.a` 和带 `SONAME liblitewebrtc.so.0` 的 `liblitewebrtc.so.0.3.1`，关闭 `LITEWEBRTC_BUILD_SHARED` 时仅交付静态归档。full 与 ASan/UBSan/LeakSanitizer 配置分别通过 12/12；WS-only 5/5、P2P-only 5/5、DataChannel-only 3/3、媒体-only 3/3、仅静态配置 7/7，全通过；ARM/uClibc 静态与共享库均编译链接成功。安装后的动态库由独立 C 程序编译、运行，导出符号表恰好包含该配置的 43 个 LiteWebRTC 公共函数，第三方和内部符号隐藏；依赖没有产生额外的动态库依赖（Linux libc/pthread 除外）。共享库版 aiortc 双向 DataChannel 互通及 H.264/H.265 模拟预览和双向通话五种场景全部通过。WS-only、P2P-only、DataChannel-only 和媒体-only 动态库分别导出 11、32、25、32 个与裁剪配置相符的公开函数。

2026-12-11，0.4 格式裁剪与列表协商：全量和 ASan/UBSan/LeakSanitizer 配置均通过 14/14；嵌入式预设通过 13/13。browser、VP8-only、H265-only、无视频/无 Opus 的音频配置、全 codec 关闭以及 media-only 的格式/组帧静态与共享回归各通过 4/4；DataChannel-only 5/5，WS-only 5/5，仅静态配置的集成/格式/RTP 3/3。各启用 codec 均以真实 ICE/DTLS/SRTP 两端建连及双向 RTP 收包验证，禁用 codec 的能力查询、peer 创建与 RTP helper 返回 disabled。格式列表覆盖本地优先级、单格式回退、无共同格式、数组拷贝快照、重复/越界、答复 PT 篡改拒绝、H264 packetization-mode 拒绝，以及 G711/G722 静态 PT 无 rtpmap。VP8 向量覆盖分片、扩展 PictureID/TL0PICIDX/T/K、序号回绕、重复、丢包恢复和截断。

独立 aiortc 1.14/PyAV 实际解码验证静态和共享 `media_echo`，每种交付 12 场：VP8/Opus、H264/Opus、VP8/PCMA、VP8/PCMU、VP8/G722 分别以 native offer/answer 连接，以及双向多格式 offer 的 VP8/PCMU 回退。原 H264/H265 模拟设备的五种预览/通话场景仍通过并产生变化画面。ARM/uClibc 的静态库、共享库及示例交叉编译通过，未在 ARM 真机运行。安装后的独立 C 程序成功载入 `SONAME liblitewebrtc.so.0.4`，45 个公共函数精确导出，内部适配器隐藏。各裁剪配置 `litewebrtc_p2p_config` 均为 296 B；关闭的格式 RTP 实现符号和 codec SDP 名称未进入 P2P 归档。Linux MinSizeRel 全量归档 1,986,486 B，共享库 778,632 B；embedded（H264+Opus）分别 1,983,052 / 774,400 B。差异仅为传输适配代码，库中没有新增编码器、解码器或外部协议依赖。测试没有操作 DeepEye 或真实 AI 后端。

仍待验收：ARM 真机长稳、真实公网 STUN/TURN、断网/弱网/切网、浏览器媒体互通、更多独立 WSS 服务。当前 SDP 限制为每类型一条媒体轨，不支持 ICE restart 或重协商。RTP 组帧器处理顺序流和丢帧，无乱序等待队列；RTCP 工具编码 Sender Report，但库不自动调度 SR/RR 或重传。WSS 使用 TLS 1.2；代理、压缩、TLS 1.3 和服务端不在当前范围。详见 [架构与边界](docs/ARCHITECTURE.md)。
