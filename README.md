# LiteWebRTC

面向 Linux 嵌入式设备的模块化纯 C 通信库。一个仓库、一份 mbedTLS 源码、可交付静态归档与共享库；P2P、DataChannel、媒体和 WS/WSS 可以独立裁剪。业务信令、鉴权、录像协议、编解码和 UI 留给应用。当前为持续打磨中的 0.6 开发版，尚未接入深眸。

## 模块

| 模块 | 内容 | 上层负责 |
| --- | --- | --- |
| P2P | ICE/STUN/TURN、DTLS 1.2、证书指纹、SDP、连接状态 | 通过 MQTT/HTTP 等交换 SDP/candidate，身份鉴权、接听/挂断策略 |
| DataChannel | DCEP、可靠/有序/部分可靠 SCTP、消息边界、发送背压、可写事件、stream reset | 控制指令、文件块、校验、业务 ACK、断点续传 |
| 媒体 | SRTP/SRTCP；可裁剪的 H264/H265/VP8 与 Opus/G711/G722 RTP 格式适配、PLI/NACK 工具 | RGB/NV12/PCM 转换、编解码器、SSRC/时间戳、发送节奏、播放/音画同步、关键帧动作、反馈调度 |
| WS | RFC6455 客户端、TLS 1.2、CA/主机名验证、文本/二进制、分片、Ping/Pong、关闭握手 | URL、鉴权头、消息格式、凭据更新、重连和业务心跳策略 |

WS/WSS 和 P2P 共用 `litewebrtc_tls` 构建目标。WS-only 不编译 ICE、SCTP、SRTP 或 DTLS 服务端；P2P-only 不启用 WS 所需的 PEM、RSA 等额外 TLS 客户端特性。默认全部启用时只构建一套 mbedTLS。SHA-1 在 WebSocket upgrade 和 SRTP HMAC 中承担协议规定的用途，DTLS 证书指纹使用 SHA-256。

## 编译与裁剪

普通构建无需网络，依赖源码已固定在 `deps/`。需要 Linux、C11 编译器、CMake 3.21+、GNU ar 和系统 libc/pthread。默认同时生成合并静态库 `liblitewebrtc.a` 和动态库 `liblitewebrtc.so`；两者均包含所选模块与裁剪后的依赖。若设备只需要静态库，可用 `-DLITEWEBRTC_BUILD_SHARED=OFF` 关闭动态库。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build -j4
ctest --test-dir build --output-on-failure

# WS/WSS only
cmake -S . -B build-ws -DLITEWEBRTC_P2P=OFF
# P2P only
cmake -S . -B build-p2p -DLITEWEBRTC_WS=OFF
# 仅 DataChannel
cmake -S . -B build-data -DLITEWEBRTC_WS=OFF -DLITEWEBRTC_MEDIA=OFF
# 仅安全媒体传输
cmake -S . -B build-media -DLITEWEBRTC_WS=OFF -DLITEWEBRTC_DATA_CHANNEL=OFF
# 只生成静态库
cmake -S . -B build-static -DLITEWEBRTC_BUILD_SHARED=OFF
# 运行时内存检查
cmake -S . -B build-san -DLITEWEBRTC_SANITIZE=ON -DCMAKE_EXE_LINKER_FLAGS=-no-pie
cmake --build build-san -j4
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build-san --output-on-failure --repeat until-fail:5
```

`LITEWEBRTC_EXAMPLES=OFF` 排除示例，`LITEWEBRTC_TESTS=OFF` 排除测试。两者在 `add_subdirectory()` 接入时默认关闭。CMake 下游可分别链接 `LiteWebRTC::p2p` / `LiteWebRTC::ws`，或直接链接 `LiteWebRTC::shared`。静态归档用户链接 `build/liblitewebrtc.a -pthread`，动态库用户链接 `build/liblitewebrtc.so`（安装后可用 `-L<lib目录> -llitewebrtc`）。运行程序时需让动态链接器能找到 `.so`。`litewebrtc_combined` 示例仍用静态归档验证两个 API 不含重复 TLS 符号。

媒体格式使用独立的 `LITEWEBRTC_CODEC_H264/H265/VP8/OPUS/PCMA/PCMU/G722` 开关。内置预设有 `config/profiles/embedded.cmake`、`browser.cmake` 和 `vp8.cmake`；其中 embedded 只保留 H.264+Opus。用 `-C config/profiles/embedded.cmake` 加载预设，再用 `-D` 覆盖单项；无预设时启用全部已实现格式。运行时通过 `litewebrtc_p2p_codec_supported()` 和 `litewebrtc_p2p_get_codec_info()` 查询构建能力。固定容量的偏好数组放在 config 尾部；将 count 置 0 即使用单 codec 字段。详见 [媒体配置](docs/MEDIA.md)。

`LITEWEBRTC_RTP_TX` 单帧续传器、`LITEWEBRTC_DIAGNOSTICS` 轻量诊断和 `LITEWEBRTC_DATAGRAM_ADMISSION` 准入回调默认均为 OFF，按需求独立启用。续传器借用帧内存、不复制整帧；应用设置每次发包预算、TTL 并决定取消策略；TTL 仅在下一次 pump 检查，使用下层缓存的发送回调必须设置同步 discard hook。诊断关闭时不增加每个 peer 的计数状态。使用方式与真实 netem 弱网测试见 [0.5 可靠性工具](docs/RELIABILITY_0_5.md)。

0.6 的 `LITEWEBRTC_REORDER/RTCP_TOOLS/RETRANSMIT/RECOVERY` 也默认 OFF，分别提供有界 RTP 重排、RR/SR/NACK/PLI 解析与限频反馈、原 SRTP 密文缓存重发、显式完整会话重建。窗口、等待、缓存期限、反馈间隔由应用设置，不增加自动调度线程；资源容量查询不依赖诊断模块。配置、示例、内存和限制见 [0.6 恢复工具](docs/RESILIENCE_0_6.md)。

独立 C 程序可这样构建并运行：

```sh
cc -Iinclude -Imodules/ws/include examples/combined.c \
  -Lbuild -Wl,-rpath,"$PWD/build" -llitewebrtc -pthread -o build/combined_shared
./build/combined_shared
```

```sh
cmake --install build --prefix "$PWD/stage"
# stage/lib/liblitewebrtc.a
# stage/lib/liblitewebrtc.so -> liblitewebrtc.so.0.4 -> liblitewebrtc.so.0.6.0
# stage/include/litewebrtc/{litewebrtc_p2p.h,litewebrtc_rtp.h,litewebrtc_ws.h,litewebrtc_features.h}
# stage/include/litewebrtc/{litewebrtc_diagnostics.h,litewebrtc_rtp_tx.h}
# stage/include/litewebrtc/{litewebrtc_reorder.h,litewebrtc_rtcp.h,litewebrtc_retransmit.h,litewebrtc_recovery.h,litewebrtc_resources.h}

export CROSS_COMPILE=/opt/toolchain/bin/arm-linux-uclibcgnueabihf-
cmake -S . -B build-arm -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux.cmake -DLITEWEBRTC_TESTS=OFF
cmake --build build-arm -j4
```

## P2P API 与可调预算

头文件在 `include/litewebrtc_p2p.h`。先调用 `litewebrtc_p2p_config_init()`，再覆盖产品需要的字段；配置在创建 peer 时快照。一个进程一个 context，最多 4 个 peer；每 peer 最多 8 条 DataChannel。所有 API 由同一个拥有线程调用。libjuice 的共享 I/O 线程仅向有界队列收包，不执行应用回调。

| 配置 | 默认值 | 说明 |
| --- | ---: | --- |
| `max_message_size` | 32 KiB | 本端接收消息上限；最高 16 MiB，SDP 对外公布 |
| `sctp_send_buffer` | 64 KiB | 每 association 的 SCTP 缓存；库的独立发送队列也以此为预算 |
| `sctp_recv_buffer` | 64 KiB | 每 association 设置，必须覆盖接收消息上限 |
| `buffered_low_threshold` | 16 KiB | 可在运行期通过 setter 更新 |
| `incoming_queue_packets` | 16 | 可调 1..1024，每槽最大 1500 字节加元数据 |
| `outgoing_queue_packets` | 8 | 可调 1..1024 |
| `mtu` | 1200 | UDP payload 上限，可调 576..1400 |
| `connect_timeout_ms` | 30000 | 建连超时 |

`litewebrtc_p2p_get_config()` 查询快照；`litewebrtc_p2p_get_data_info()` 返回协商发送上限、接收上限、实际 socket 缓存、**库队列**占用和低水位。库队列占用不包含已经交给 SCTP 的字节，因此不能当作“对端收到”的证明。总内存还包括 socket 协议缓存和包队列。

`litewebrtc_p2p_channel_send()` 成功表示整条消息已复制并接收；`LITEWEBRTC_P2P_AGAIN` 表示本条消息未入队，保留原数据后重试；永久超限返回 `LITEWEBRTC_P2P_TOO_LARGE`。`on_writable` 在越过低水位或有空间重试被拒消息时通知。`litewebrtc_p2p_channel_close()` 停止新发送，排空已接受的库队列后做 SCTP stream reset；完成触发 `on_channel_closed`。销毁 peer 会中止剩余数据。应用层文件完成仍需要自己的最终 ACK/哈希。

完整 SDP：gather → poll 到 gathering_done → offer/answer → set_remote_description → 持续 poll。Trickle 候选可在导入远端 SDP 后用 `litewebrtc_p2p_add_remote_candidate()` 导入。指纹必须从可信业务信令得到；库验证证书指纹，不承担用户身份鉴权。

## WS API

头文件在 `modules/ws/include/litewebrtc_ws.h`。`litewebrtc_ws_config_init()` 默认接收消息上限 1 MiB、发送队列 64 KiB、连接 10s、读空闲 60s、关闭 3s；均可由调用方设置。发送队列包含帧和元数据开销，实际单条发送上限从 `litewebrtc_ws_get_stats()` 查询。`litewebrtc_ws_send()` 的 OK/AGAIN/TOO_LARGE 含义与 P2P 一致。

`litewebrtc_ws_create()` 复制 URL/请求头并加载 trust store、解析 DNS；这两项可能阻塞，不要放在 UI/实时音频线程。`litewebrtc_ws_poll()` 非阻塞推进 TCP/TLS/upgrade/帧处理。回调由 poll 所在线程执行，允许 send/close/query，不允许递归 poll/destroy。新实例用于重连，不自动重放旧消息。当前实现 TLS 1.2，不支持 WebSocket 压缩、代理、HTTP redirect、TLS 1.3 或 WS 服务端。

WSS 默认严格验证证书链、有效期和主机名；`ca_file` 可提供 PEM 信任链，默认读 `/etc/ssl/certs/ca-certificates.crt`。板端应提供自己的可信 CA 文件。业务鉴权头只在 TLS 握手验证完成后发送。无跳过证书校验选项。URL userinfo、CRLF、受保护的握手头覆盖被拒绝。

## 示例与测试

| 程序/脚本 | 用途 |
| --- | --- |
| `litewebrtc_p2p_echo offer/answer` | 两端复制 SDP，可靠 DataChannel 互通 |
| `data_bulk [块数]` | 同进程两 peer、有界发送队列、逐块内容校验；默认 2 MiB |
| `rtp_roundtrip` | H265 Annex-B 分片到 RTP，再组帧 |
| `media_echo` / `media_echo_shared` | 已编码媒体 RTP 组帧后回传；配合 `tests/media_interop.py` 验证对端实际解码 |
| `reliability_tests` / `tests/netem.py` | 确定性背压、生命周期、有界 DataChannel；隔离命名空间的弱网回归 |
| `rtp_resilience` / `media_repair_tests` | 公开 API 组合示例；真实 SRTP 丢包、NACK、缓存重发、重排和重建测试 |
| `recovery_tests [轮数]` / `tests/resources.py` | 显式重建、DataChannel 重新开通、CPU/峰值 RSS 与容量统计 |
| `tests/abi.py 安装目录` | 0.4 config ABI、安装消费者、精确 DSO 导出及 SONAME |
| [`deep_eye_sim`](sim/README.md) | 同号模拟设备、合成媒体、预览/通话、每秒统计；可接测试 MQTT |
| `litewebrtc_combined` | 合并归档同时初始化 P2P/WS |
| `litewebrtc_ws_echo` | WS/WSS、自定义头、接收和关闭示例；命令参数见下方 |
| [`litewebrtc_ws_ai_voice_probe` / `sim/ai_voice_test.py`](sim/AI_VOICE.md) | C WS/WSS 传输、合成语音、逐秒接收量、打印文本、取消后重说；本地回归和显式真实后端测试 |
| `tests/interop.py` | 独立 aiortc DataChannel offer/answer、32 KiB 互通；测试环境使用 requirements 文件 |
| `modules/ws/tests/protocol.py` | 原始 socket/ssl 测试服务：分片、控制帧、畸形帧、证书拒绝、超时 |
| `litewebrtc_ws_unit` / `rtp_tests` | 坏输入语料、边界向量、媒体丢包恢复 |

使用上述 `build` 目录构建时，WebSocket 示例位于 `build/modules/ws/`。调用格式如下，`-` 表示省略对应参数：

```text
./build/modules/ws/litewebrtc_ws_echo URL [文本|-] [CA文件|-] [模式]
```

GitHub Actions 覆盖模块和格式裁剪配置、共享库和仅静态库的交付方式，并单独运行媒体独立对端互通。验证范围和剩余限制见 `VALIDATION.md`，库与业务的边界见 `docs/ARCHITECTURE.md`。交叉编译成功不代表 ARM 真机运行通过；本地重复运行也不是长期线上稳定性保证。

0.3 的公开 API 与 CMake 选项改名及迁移方式见 [`docs/MIGRATING_0_3.md`](docs/MIGRATING_0_3.md)。
0.4 新增格式配置及列表协商，配置结构体变更，需要重新编译调用方，详见 [`docs/MIGRATING_0_4.md`](docs/MIGRATING_0_4.md)。
0.5 增加可选工具和独立 admission set/get API；既有 config ABI 与 `.so.0.4` 保持，详见 [可靠性说明](docs/RELIABILITY_0_5.md)。
0.6 增加可选 RTP/RTCP 恢复工具和资源查询，继续保持既有 config ABI；full rebuild 不等于原地 ICE restart，详见 [恢复工具](docs/RESILIENCE_0_6.md)。

## 来源和许可

自有代码 MIT；依赖保留各自许可证，见 `THIRD_PARTY_LICENSES.md`。`deps/lock.json` 固定归档 SHA-256，`tools/vendor.py` 按构建白名单保留源码；`--cache-dir` 可使用固定归档离线复现。普通构建不下载依赖。
