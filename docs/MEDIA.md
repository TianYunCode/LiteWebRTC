# 媒体格式与应用配置

LiteWebRTC 的媒体模块处理信令格式协商、已编码 RTP payload 的分片/组帧以及 DTLS-SRTP。它不包含音视频 encoder/decoder，也不转换原始采集数据。RGB888/NV12 等摄像头格式应由业务或 SoC 插件转成 H.264/VP8/H.265 等编码帧；麦克风 PCM 应编码为 Opus/G.711/G.722 后发送。库 API 收到 VP8 encoded frame 或 H.264/H.265 Annex-B access unit 时不需要 CPU codec 依赖。DataChannel 可承载任意应用数据，但不视作协商的媒体轨。

## 编译期能力

每个格式有独立开关，关闭后格式 metadata、SDP 名称和对应 RTP 实现都从 P2P 库移除；公开枚举 ID 和结构体字段保持固定，不随 preset 改变，保证同一 0.4 版本下静态与共享构建的结构体布局一致。0.4 增加了配置字段，需要重新编译旧调用方；共享库 SONAME 为 `liblitewebrtc.so.0.4`，避免旧 0.3 程序误加载新 ABI。默认开启完整格式集合，适合开发与回归；嵌入式构建可载入小型 preset：

```sh
cmake -S . -B build-embedded -C config/profiles/embedded.cmake
cmake --build build-embedded

cmake -S . -B build-browser -C config/profiles/browser.cmake
cmake --build build-browser

cmake -S . -B build-vp8 -C config/profiles/vp8.cmake
cmake --build build-vp8
```

也可直接设置单项，例如 `-DLITEWEBRTC_CODEC_H265=OFF -DLITEWEBRTC_CODEC_VP8=OFF`。若上层已禁用 P2P/媒体，即使 codec 选项保持 ON，该编译的有效能力仍为 OFF。安装 P2P API 时同时安装 `litewebrtc_features.h`，它描述当前构建实际启用的格式。

共享库运行时由应用调用 `litewebrtc_p2p_codec_supported()` / `litewebrtc_p2p_get_codec_info()` 查询格式能力，避免假设它与加载的 DSO 配置相同。静态库消费者可以用同一查询，能力结果相同。

## 运行时偏好与协商

先调用 `litewebrtc_p2p_config_init()`。把首选格式放在数组的前面；库校验配置并在创建 peer 时复制数组。`video_codec_count` / `audio_codec_count` 大于 0 时启用偏好列表；零则使用向后兼容的 singleton `video_codec` / `audio_codec` 字段。配置只能选择编译进库且调用方确实可以双向处理的 codec。格式缺失时返回 `LITEWEBRTC_P2P_DISABLED`；非法、重复或跨媒体类型的列表返回 `LITEWEBRTC_P2P_INVALID`。非对称收发模式仅能指定单一视频格式。

例如，让 H.264 优先、VP8 次之：

```c
litewebrtc_p2p_config config;
litewebrtc_p2p_config_init(&config);
config.media = 1;
config.video_codec_count = 2;
config.video_codecs[0] = LITEWEBRTC_P2P_H264;
config.video_codecs[1] = LITEWEBRTC_P2P_VP8;
```

应答方按自己的本地优先次序从共同支持列表中选出一个格式。Answer 的 PT 必须与 Offer 中对应格式的 PT 一致；offerer 验证答复属于自己的 offer。当前偏好列表模式每条媒体轨只选定一个 codec；应用应读取媒体查询结果后再初始化编码器，不能假设首选项必然选中。不支持同一条轨会话中途切换 codec，也不支持重协商。

协商完成后调用 `litewebrtc_p2p_get_media_info()` 查看实际发送/接收 codec、方向和 PT。提交帧时传入已编码数据并使用协商出的 PT、时间戳和本地 SSRC。H.264/H.265 的 RTP helper 输入 Annex-B；VP8 helper 输入 VP8 coded frame 本身，不含 IVF 容器头；Opus/G.711/G.722 输入 codec 定义的单个 RTP payload。组帧回调提供 Annex-B（H.264/H.265）、VP8 coded frame 或 codec payload。

## 首批格式

| 格式 | 编码方式 | RTP 适配 | 默认 PT |
| --- | --- | --- | ---: |
| H.264 | RFC 6184，packetization-mode 1 | Annex-B 转 single-NAL/FU-A；接收 FU-A/STAP-A | 96 |
| H.265 | RFC 7798 | Annex-B 转 single-NAL/FU；接收 FU/AP | 97 |
| VP8 | RFC 7741 | 编码帧分片，接收简单/常见扩展 descriptor | 98 |
| Opus | RFC 7587 | 单 RTP payload | 111 |
| PCMA/PCMU | RFC 3551 | 静态 PT 8/0，单 payload | 8/0 |
| G.722 | RFC 3551 | 静态 PT 9，8 kHz RTP clock | 9 |

H.264 profile 及 packetization-mode、H.265 fmtp、VP8 descriptor 扩展和其它浏览器方言仍须用真实目标 peer 验收。能力查询表示库具备相应 SDP/RTP 适配，不表示某个远端、硬件或应用编码器也支持该格式。未实现 VP9/AV1/PCM 原始媒体；需要时按新增适配器单独评估，不会隐式增加依赖。

表中 PT 适用于偏好列表 Offer。兼容旧接口的单格式视频 Offer 继续使用 96，非对称接收项使用 97；接受远端 Offer 时使用远端提供的合法 PT。G.722 的输入是编码数据，编码采样率为 16 kHz，但协议约定的 RTP 时间戳为 8 kHz，不要混用。

示例 `media_echo` / `media_echo_shared` 不采集硬件、不编码：将对端送来的编码帧组装后再分片回传。安装 `tests/requirements-interop.txt` 的独立测试依赖后，运行 `python tests/media_interop.py build/media_echo` 可验证 VP8/H264 与 Opus/PCMA/PCMU/G722 的双向信令和真实编码帧解码。它是测试工具，库构建本身不依赖 Python 或这些 codec 包。
