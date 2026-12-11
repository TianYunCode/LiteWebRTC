# DeepEye 模拟设备

`deep_eye_sim` 用于验证 LiteWebRTC 预览和双向通话。默认设备号与现有 App 绑定的测试设备相同：`DeepEye_1001`。它发送合成 320×240 视频和 48 kHz Opus 测试音，不访问摄像头或麦克风。收到 App 的媒体后只输出统计，不播放、不保存。

## 构建

```sh
cmake -S . -B build-sim -DLITEWEBRTC_EXAMPLES=ON -DLITEWEBRTC_WS=OFF
cmake --build build-sim --target deep_eye_sim -j4
```

生成 `build-sim/deep_eye_sim`。合成彩条和 440 Hz 测试音已包含在 `sim/media_*.h`，运行不需要 FFmpeg。要重新生成样本，维护机可以执行：

```sh
python3 sim/generate_media.py
```

## 本地库级测试

```sh
python3 -m venv build-sim/venv
build-sim/venv/bin/pip install -r sim/requirements.txt -r tests/requirements-interop.txt
build-sim/venv/bin/python sim/test_media.py build-sim/deep_eye_sim
```

测试覆盖：

- preview：设备发 H.265/H.264 与 Opus，独立 aiortc 解码画面和音频；
- call：双方都发媒体，模拟器只统计收到的 RTP 字节、包数、access unit 和 RTCP；
- `DeepEye_1001` 的 `device-control`、`real_video_on`、`real_audio_on`、keepalive、device_state、bye/bye_ack；
- DeepEye 口径 PT：设备发 H.265/105，接收 App H.264/104，Opus/111；
- 设 `SIM_MOSQUITTO=/path/to/mosquitto` 后额外启动临时本地 Mosquitto，信令走 `/deepEye/v1/DeepEye_1001/{command,response,heartbeat}`。测试包含 `invite/accept`、开关停流、恢复媒体及挂断。
- stock aiortc 用于 H.264 测试；其 H.265 测试通过仅测试进程启用的独立 RTP 解包器和 PyAV 解码完成。通话上行仍由 aiortc 的 H.264 编码器发送。

## 用手机 App 手动测试

先停止真机的 DeepEye 程序或断开它的网络，确保它不再使用同一设备号。然后在 Linux 的 LiteWebRTC 目录启动模拟器；以下路径适用于当前构建机：

```sh
build-sim/venv/bin/python sim/run_device.py \
  --config sim/config.example.ini \
  --credentials /home/terminal/wt-refactor/project/app/DeepEye/assets/credentials.ini \
  --binary build-sim/deep_eye_sim \
  --confirm-same-device-offline
```

`--credentials` 只读取 MQTT/TURN 用户名和密码，不复制凭据，不加载 AI 身份。也可用自备的 `sim/local.ini` 配置测试 broker，文件已被 Git 忽略。默认复用 App 原有绑定，不发送绑定信息；可选 `user_id` 仅在测试需要上报已知绑定身份时配置。模拟器启动后：

1. MQTT client 使用 `DeepEye_1001-DeepEye`；
2. 发送 `/deepEye/v1/DeepEye_1001/heartbeat`；
3. 订阅 `/deepEye/v1/DeepEye_1001/command` 和 `/deepEye/v1/all/broadcast`；
4. 接收 App 转发的 offer，自动应答并发布 answer/candidate；
5. App 发 `real_video_on` / `real_audio_on` 后开始生成帧；
6. 模拟器每秒打印 `video_tx_bytes`、`audio_tx_bytes`、`video_rx_bytes`、`audio_rx_bytes`、包数、组帧数、RTCP 数及序号跳跃。跳跃只是观测值，乱序到达时不等于最终丢包；
7. App 发送 `bye` 后模拟器回 `bye_ack` 并停止 peer。

模拟器实现了通用库验证需要的控制动作和 device_state。录像文件、云索引、OTA、AI WebSocket、灯光、录音保存和其他控制命令会明确回复 501，避免把业务未实现误报为媒体链路成功。

## 验收边界

本地测试证明上述配置下的 ICE/DTLS/SRTP/SCTP、SDP 和媒体链路可以工作；真实手机 App、公网 TURN 和弱网仍需验收。默认视频为 H.265，320×240、10 fps，30 个不同图像的 IDR 帧组成 3 秒循环；声音为 440 Hz 测试音，每个 Opus 包 20 ms。自动测试同时检查解码图像哈希与时间戳变化，防止“只不断收到同一张图”被误报为动态视频通过。FFmpeg/ffprobe 只用于生成测试素材，模拟器本身不链接编码库。

手动启动后先确认日志显示 `MQTT connected as DeepEye_1001`，再从 App 打开此设备。来电自动接受；预览和通话结束后均应回到等待下一会话。测试完成后用 `Ctrl-C` 退出，再恢复真机联网。

`server_info` ICE 更新默认关闭，使用明确配置的 STUN/TURN。需要测试动态下发时，可在本地配置中开启 `accept_server_ice = true`；只处理 `server_001` 的下发。此检查依赖测试 broker 的 topic ACL，不能替代服务端身份认证。
