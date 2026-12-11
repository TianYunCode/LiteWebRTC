# AI 语音 WS/WSS 验证

这是 DeepEye Opus v2 的应用层验证工具，不把 AI JSON/二进制协议加入 litewebrtc_ws 核心。所有 WebSocket 帧、TLS、证书校验、缓存和关闭握手均经 C 程序 `litewebrtc_ws_ai_voice_probe` 与 LiteWebRTC 的 litewebrtc_ws 实现；Python 仅驱动协议和合成音频。

## 本地自动回归

```sh
cmake -S . -B build -DLITEWEBRTC_P2P=OFF
cmake --build build -j4
ctest --test-dir build --output-on-failure -R 'ws_'
```

AI `ws_ai_voice` 测试用本地 mock WebSocket 服务，无公网、账号或 Python WebSocket 包依赖。主机需有 `libopus`；CI 的 full/WS/sanitizer 配置会安装运行时库，其他系统缺库时 CTest 会清楚标为 skipped。

回归覆盖：原始 WS 对端异常断开、连接重建；20ms/320 样点上行、60ms/960 样点下行；`0x22` 报文边界、裸 Opus 解码、上行额度耗尽与 `audio_flow` 恢复、下行信用和终态帧数；正常回复、播放三包后取消、不等待取消 ACK 即刻开新 ASR；注入旧轮迟到音频/文本和重复 `voice_cancelled` 并核对隔离；正常 Close 1000。WS 协议测试还覆盖 SNI 与 SHA-384 证书链，这是本轮真实服务接入发现并修正的 WSS 兼容项。

## 真实 DeepEye 测试后端

真实模式会使用测试账号的 AI 配额。脚本默认只跑一组“正常回复→中断→重新说话”，最多 5 组；输入由 eSpeak 现场合成，不读取手机或主机麦克风。主机需安装 `espeak-ng`、FFmpeg 和 libopus，它们只用于测试，不进入 LiteWebRTC 运行依赖。

```sh
python3 sim/ai_voice_test.py \
  --binary build-full2/modules/ws/litewebrtc_ws_ai_voice_probe \
  --credentials /path/to/credentials.ini \
  --espeak /usr/bin/espeak-ng \
  --sessions 1
```

测试前运行 strict P2P/WSS 和 sanitizer 检查时，请在独立构建目录把 `LITEWEBRTC_SANITIZE=ON` 打开后构建对应 target；该真实脚本自身会新启动 WSS 进程。设备凭据只读 `[ai]`，向 `/device/ai/ticket` 取短期票据后经私有环境变量传给 C 子进程，不打印或写入版本库。使用系统 CA 验证证书链和主机名；`--ca` 可指定用户预先信任的 CA bundle。不要将抓取的服务器叶证书当成 CA，也不要关闭校验。

合成输入是两句英文短问句，控制 ASR 误识别导致的回复长度。脚本打印 `AI_TEXT` 识别文本/回复文本，以及 `AI_AUDIO` 每秒接收 Opus payload 字节、累计字节和包数。音频解码和帧长检查仍会执行，但不扬声器播放、不保存下行数据。信用在收到包并验证后立即消费，所以不代表真实设备播放队列节奏。

通过日志包含 `AI_WS_OPEN`、`AI_TURN_OK`、`AI_INTERRUPT`、`AI_CANCEL_ACK`、`AI_SESSION_OK` 和 `AI_WS_CLOSED cleanly`。例如用 `--sessions 2` 验证关闭后创建全新连接能再次使用。

## 本轮真实后端结果

2026-12-10，系统默认 CA 和主机名验证全程开启，连续两条全新 WSS 连接各通过：

| 会话 | 正常回答 | 取消回答 | 重新提问 | 正常关闭 |
| --- | --- | --- | --- | --- |
| 1 | 8995 B / 47 包 | 下行 3 包后取消，收到确认 | 5773 B / 30 包，样点对账正确 | Close 1000 |
| 2 | 9301 B / 48 包 | 下行 3 包后取消，收到确认 | 5773 B / 30 包，样点对账正确 | Close 1000 |

取消后的旧轮分别隔离 2 条和 17 条迟到事件。早期中文合成导致 ASR 误识别并出现超长回答的尝试未通过，不列入结果。日志 `artifacts/ai-live-final.log` 只在本机忽略目录，含服务端文本但不含票据或 secret，不进入 Git。这是两次在线回归，不能证明模型输出、后端和公网链路长期稳定。
