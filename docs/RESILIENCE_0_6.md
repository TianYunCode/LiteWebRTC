# 0.6：按需启用的媒体恢复与资源工具

0.6 延续嵌入式目标：四个新开关均默认 OFF，没有自动媒体引擎、后台调度线程、编码器、码率控制或业务重连策略。不需要时只保留小的能力查询与 DISABLED 入口。公开 config 布局与 0.4/0.5 一致，SONAME 继续为 `liblitewebrtc.so.0.4`。

```sh
cmake -S . -B build-resilience -C config/profiles/embedded.cmake \
  -DLITEWEBRTC_REORDER=ON -DLITEWEBRTC_RTCP_TOOLS=ON \
  -DLITEWEBRTC_RETRANSMIT=ON -DLITEWEBRTC_RECOVERY=ON
cmake --build build-resilience -j2
ctest --test-dir build-resilience --output-on-failure
./build-resilience/rtp_resilience
```

| 开关 | API 头文件 | 默认与可调参数 |
| --- | --- | --- |
| `LITEWEBRTC_REORDER` | `litewebrtc_reorder.h` | 16 包、1200 B/包、30 ms 等待；窗口 2..4096 包、包长 12..1500 B、等待时间可改 |
| `LITEWEBRTC_RTCP_TOOLS` | `litewebrtc_rtcp.h` | 不自动广告或发反馈；NACK/PLI 间隔 20/500 ms，单次最多 16 个缺包序号，可改为 1..256；统计去重窗口默认 64 包，可改 64..4096 |
| `LITEWEBRTC_RETRANSMIT` | `litewebrtc_retransmit.h` | 显式创建才分配缓存；默认 16 包、1200 B/包、300 ms 保留，容量/包长/期限可改；接收端 SRTP 窗口默认 64，可改 64..4096 |
| `LITEWEBRTC_RECOVERY` | `litewebrtc_recovery.h` | 仅提供显式重建函数，无自动重试、退避或消息重放 |

运行时 capability 查询应优先于本地编译宏，尤其是加载用户系统中的共享库时。关闭模块的操作返回 DISABLED。重排/RTCP 工具随 MEDIA 裁剪；RECOVERY 可单独用于 DataChannel-only。配置中的初值通过各自 `config_init` 设置，再由应用覆盖。创建后重排、统计、反馈、缓存记录和重传不做堆分配；回调借用数据，不可保存指针或重入修改同一对象。

## 接收重排和反馈

每条 RTP 流创建一个重排器，放在 SRTP 验证后、codec 组帧器前。`push` 验证并复制一包；`pump(now,budget,emit,user)` 按序输出，最多调用 budget 次 emit。它是网络包重排工具，不负责播放、音画同步或自适应延迟。首包确定 SSRC 与起始序号，首包之前的丢失无从推断。

在缺口后查询 `missing` 得到缺包序号；应用选择是否请求 NACK，并在 owning event loop 调用反馈对象。重排等待到期由下一次 pump 检查，跳过缺口并计数；迟到包、重复包不重复交付。窗口外包返回 AGAIN 且不接收，应用可先 pump、保留该包重试，或按自己的流重启策略显式 reset。空队列且遇到超大序号跳变时需要 reset，不会自动猜测新流。序号的单次比较范围小于 32768 包；不同 SSRC 需要新对象/reset。

feedback 对象提供 NACK PID/BLP 打包、去重与独立 NACK/PLI 冷却时间。应用控制重试次数、缺包年龄、周期、包预算和关键帧动作。emit AGAIN 保留完全相同 RTCP 字节，需用相同请求重试；不能在 pending 时换成另一条 NACK/PLI。fatal emit 后只允许清理：先同步撤销 peer 的待发包，再 `feedback_cancel`，防止同一 SRTCP index 重复保护。对象有 pending 时拒绝 destroy。各对象仅在拥有线程操作；emit/解析回调不得修改或销毁正在迭代的同一对象，输入 compound 数据在整个 parse 调用内保持不变。

`litewebrtc_p2p_set_rtcp_feedback(peer,video_flags,audio_flags)` 在 gather/SDP 前设置 NACK、PLI、reduced-size 能力，默认均为 0。offer/answer 使用双方交集，get 返回协商结果；不支持的 answer 能力被拒绝。非对称视频对所选两个 PT 取共同能力。声明支持意味着应用已经接好了对应处理，库不代替应用触发编码器关键帧。

`litewebrtc_rtcp_parse` 先验证整个 compound 长度，再输出 SR/RR/NACK/PLI 事件。事件及 FCI 指针仅在回调内有效；未知类型/FMT 跳过，不做业务动作。RR 包含 fraction/cumulative loss、extended sequence、jitter、LSR/DLSR。tracker 的输入应是通过 SRTP 验证的每个 RTP 包，置于重排器前，以保留实际到达抖动；history 应覆盖产品需要统计的迟到补包范围，更旧的包记为 late。RTP 时钟由调用方指定，例如视频 90000、Opus 48000、G722 8000。

SR 的 NTP 映射和发包计数仍由调用方提供。把收到 SR 的时间通过 `tracker_sender_report` 登记，再查询 RR；远端 RR 的 LSR/DLSR 可用 `rtcp_rtt` 换算毫秒。它需要与发送 SR 相同的 NTP 时钟。没有 SR、跨半个 compact-NTP 周期或无效延迟时返回 AGAIN。SSRC/序号大跳变需重建统计器，不含 RFC3550 完整源 probation 或拥塞带宽估计。

若未协商 reduced-size RTCP，使用已有 SR/新增 RR 加 `rtcp_sdes_cname` 组成 compound，再追加反馈，遵守对端的 RTCP profile。helper 不隐式发送 SDES，也不把裸 NACK/PLI 的生成等同于允许发送。`examples/rtp_resilience.c` 展示接收重排、缺包查询、NACK、补包和 RR+SDES 的 API 组合。

## 密文重传

每 peer 可显式绑定一个缓存，记录成功交给 libjuice 的 RTP **密文**。收到经过 SRTCP 验证的 NACK 后，应用先匹配 media SSRC，再调用 `retransmit_send`，直接重发原密文，不再次调用 SRTP protect。这样既不重复消耗索引，也不绕过接收端防重放。已成功验证过的重复包仍会被远端丢弃；只有之前丢失、尚未验证、仍处于 replay window 内的包能恢复。此功能不是 RFC4588 RTX，不协商 RTX PT/apt。

缓存采用固定环形槽，满后淘汰最旧包，超长包不缓存；`get_info` 报告容量、覆盖、超长、命中、过期和重发计数。max_age=0 表示不按时间淘汰，但仍受包数限制。AGAIN 时由应用决定何时重试，库不插入后台重传任务。RTP/RTCP 暂存槽有待发密文时拒绝抢占它。应用必须限频、限制每次处理 NACK 的数量，并结合 RTT/帧期限，避免过期补包消耗带宽。

接收端 `set_srtp_replay_window` 应与乱序/重传深度配合，在 gather/SDP 前设置；发送端缓存更多包不能扩大远端窗口。close/failure/destroy 会解绑并清空缓存，缓存对象由调用方另行 destroy。重建会话后必须重新绑定缓存，旧 SRTP 密文不会进入新密钥会话。

## 显式会话恢复与能力调整

当前固定 libjuice 版本的公开 API 没有原地 ICE restart。`peer_rebuild(&peer,config_or_NULL)` 提供可验证的完整会话重建：先检查参数，再销毁旧 peer、创建 NEW peer，重新建立 ICE、DTLS、SRTP、SCTP。NULL 复用原 config；传新 config 可改 codec、方向、缓存等，再重新交换 offer/answer。admission、反馈和 replay-window 设置自动保留。

它不保留 DataChannel、未送达消息、SSRC 发送器或业务会话状态。应用负责停止旧 sender、处理缓存对象、更新 peer 指针、增加业务 generation、丢弃旧 SDP/candidate、gather、信令交换和重新开通 channel。重建不产生额外关闭事件；需要事件时先调用 close。无效替换配置会保留旧 peer；销毁成功但创建失败时 `*peer=NULL`，旧会话已经结束。应用不能在 poll/admission 回调内重建。

真正原地 ICE restart、同一 DTLS/SCTP 会话上重协商、glare/rollback、保留 DataChannel 的无缝切网仍暂放。需要对底层依赖和完整 offer/answer 状态机做独立设计验收，不能用“换 peer”冒称支持这些能力。

## 资源与 ABI 验证

`litewebrtc_resources.h` 提供无分配的 config 容量预估和 peer 快照，独立于 DIAGNOSTICS 开关。输出包含当前构建 context/peer/datagram 尺寸、队列容量、消息上限和 SCTP 预算；排除第三方堆、内核 socket、证书、分配器元数据和 helper 对象，不能作为完整运行 RAM 上限。静态归档大小也不等于固件增长量。

```sh
cmake --install build-resilience --prefix "$PWD/build-resilience/stage"
python3 tests/abi.py build-resilience/stage
python3 tests/resources.py build-resilience/recovery_tests 100
```

ABI 脚本把 config 声明与 0.4 基线 `66ee128` 比较，编译独立新旧 consumer、检查 DSO 精确导出和 SONAME。需要带基线提交的 Git 历史，可指定另一个已知 0.4 ref。资源脚本不访问公网，输出同进程两端反复建连/消息/关闭/重建的 wall/CPU/peak RSS；ARM 的测试程序已可交叉编译，真实板端应再执行同一 workload。

## 本轮暂放

- 公网 NAT/防火墙/STUN/TURN 验收按用户要求暂放。
- ARM 真机峰值 RAM、CPU、切网和小时/天级长稳：当前没有目标板运行环境，交付测试程序供板端复测；x86 结果不代替真机验收。
- 原地 ICE restart、保留会话的重协商：底层公开接口和现有状态机限制，先交付明确的 full rebuild。
- 自动码率、FEC、播放器、音画同步、业务消息重放和自动重连：保留应用策略边界，不作为默认媒体引擎加入。

最终实际运行结果见 `VALIDATION.md`。独立手机/真实 AI/高成本媒体互通没有在本轮重复运行。
