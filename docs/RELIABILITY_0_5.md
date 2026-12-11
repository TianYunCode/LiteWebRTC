# 0.5：轻量可靠性工具

本版本的可靠性功能服务于低内存嵌入式设备，不引入媒体引擎。新增模块默认关闭，通过独立 CMake 选项启用；没有运行时后台线程，没有自动重连、自动码率控制、播放缓冲、音画同步或全帧复制队列。库提供传输机制，应用选择发送顺序和丢帧策略。

```sh
# 最小媒体 preset：三项都关闭
cmake -S . -B build-small -C config/profiles/embedded.cmake

# 仅使用者需要时开启；可独立开关
cmake -S . -B build-tools -C config/profiles/embedded.cmake \
  -DLITEWEBRTC_RTP_TX=ON -DLITEWEBRTC_DIAGNOSTICS=ON -DLITEWEBRTC_DATAGRAM_ADMISSION=ON
cmake --build build-tools -j4
ctest --test-dir build-tools --output-on-failure
```

公开 `litewebrtc_p2p_config` 与 0.4 完全相同，字段偏移和大小不变；SONAME 保持 `liblitewebrtc.so.0.4`。新功能使用独立 API；各构建都导出相同的可选 API 入口。关闭诊断或 TX 时 capability 返回 0，操作返回 DISABLED（诊断输出清零），调用方应查询实际加载的 DSO，不能只依赖编译期宏。

三个开关 `LITEWEBRTC_RTP_TX`、`LITEWEBRTC_DIAGNOSTICS`、`LITEWEBRTC_DATAGRAM_ADMISSION` 默认 OFF。有效能力宏分别为 `LITEWEBRTC_HAS_RTP_TX`、`LITEWEBRTC_HAS_DIAGNOSTICS`、`LITEWEBRTC_HAS_DATAGRAM_ADMISSION`。Admission 使用固定四槽静态表，不增加 peer 字段或堆分配；OFF 时槽表与发送准入检查编译掉。槽在 peer 创建成功时保留，close 后仍可读，destroy 先停止并同步 ICE callback，再释放槽和队列。创建失败不登记槽。

## 单帧续传器

头文件 `litewebrtc_rtp_tx.h`。创建实例时传入现有 `litewebrtc_rtp_sender` 和最大帧尺寸（最多 16 MiB）。实例只借用一帧 immutable 编码数据，内部保存一个 MTU 包及游标；最大帧尺寸是校验上限，不是预分配大小。创建之后，begin/pump/cancel 不分配堆内存。

- `begin()` 拒绝替换活动帧，返回 AGAIN；不会偷偷挤掉旧帧。
- `pump(now_ms, packet_budget, emit, user)` 最多尝试指定包数。emit 返回 OK 后推进序号；AGAIN 时保存完全相同的包等待下次重试。
- 包预算由调用方确定，1..1024。可对音频和视频使用不同实例、不同预算；库不强制优先级或吞吐策略。
- 可选 TTL 使用调用方单调时钟，0 表示无期限。TTL 仅在下一次 pump 检查，无后台计时器。到期先同步 discard/cancel，清理成功返回 TIMEOUT；清理失败保留活动帧、待发包和序号。
- `get_info()` 查询待发包、借用帧长度、分配字节、下一 RTP 序号、完成/取消帧和背压次数。
- 完成或取消后才能 destroy。所有操作在一个 owning thread 上；emit 不得重入同一对象。

若 emit 调用 `litewebrtc_p2p_send_packet()`，必须先通过 `litewebrtc_rtp_tx_set_discard()` 设置撤销回调，例如包装 `litewebrtc_p2p_discard_pending_packet(peer)`。AGAIN 保留同一个包；TTL、cancel 或 emit 错误会同步调用 discard，成功后才推进 RTP sequence 并释放帧。discard 返回 AGAIN/错误时状态不变，destroy 仍返回 STATE；缺少回调时也不允许清掉下层 pending。无下层缓存的 emit 可设置一个返回 0 的 discard 函数。下层 peer 的暂存槽由 RTP/RTCP 共享，多 sender 必须串行协调，discard 回调必须只撤销当前 sender 对应的暂存包。缺失的 hook 可在阻塞时补装，替换/移除既有 hook 只能在 idle 时进行。
取消已发送一部分的 H264/H265 帧可能破坏解码参考链，应用负责请求关键帧、丢弃依赖帧或等待恢复。旧 `litewebrtc_rtp_packetize()` 保持同步、无状态语义，emit 出错后不能从头重新调用来恢复一个已部分发送的帧。

## 可选诊断

头文件 `litewebrtc_diagnostics.h`。`get_diagnostics()` 通过调用方提供的结构体返回统计，库不分配输出缓存、不格式化或打印日志。计数包含接收队列高水位、底层背压/错误次数、媒体包收发量、状态切换、最后错误阶段及连接耗时；选中候选对只在查询时取得，不占每个 peer 的字符串存储。返回的 peer/队列容量不包含第三方堆、消息队列或内核 socket 的完整内存，不应误认为总内存值。

关闭诊断时 per-peer 不保留新增计数器；启用后才增加一个小计数结构。原有 stats API 不变。错误阶段只描述库观察到的失败层，不代替远端日志或业务身份验证。

尺寸以 `VALIDATION.md` 的最终测量为准。结构尺寸不包括队列、依赖堆、kernel socket 或完整运行 RSS。诊断只在 owning thread 查询，可在只读 poll 回调内调用，不得与 send/close/destroy 并发。I/O 线程更新的队列计数和 owning thread 更新的诊断计数由 peer mutex 保护。媒体发送计数只在成功提交 libjuice 后增加，不代表对端交付；准入拒绝不计 sent。last_error 保留原始 callback/libjuice/mbedTLS/libSRTP 值，由 stage 解释。ICE 状态通过 live juice_get_state 查询；候选是结果结构拥有的复制字符串（未选定/关闭时可为空），状态名是进程寿命的静态字符串。
## 故障注入测试

启用 admission 后，在 peer 创建后、gather/SDP 前通过 `litewebrtc_p2p_set_datagram_admission()` 设置 `{callback,user,burst_hint_packets}`；NULL 清除，独立 get API 在 close 后仍返回该设置。get_config 继续返回原来的 config 快照。OFF 时非空 setter 明确返回 DISABLED。回调接收已经 DTLS/SRTP 保护、将交给 ICE 已选路径的数据报，OK 后仍由 libjuice 发送，不能替换传输/路由。AGAIN 表示不接纳，标准 P2P 错误原样传播，未知返回值映射 SYSTEM，诊断保存原值。busy 标志有界拒绝重入 send/poll/close/destroy/set。ICE consent 流量不经过此回调，hint 不触发自动 pacing 或后台服务。
`reliability_tests` 通过此公开回调注入 AGAIN，校验相同 SRTP 密文重试、明确放弃暂存包、续传器配合底层发送、8 轮建连/销毁、重复关闭和有界 DataChannel 发送。公开 API 的 `admission_tests` 同时链接静态和共享库验证；不存在 linker wrap 或生产库测试开关。

独立 privileged 测试只创建并修改临时 network namespace 的 loopback qdisc，不改变主机网卡、路由或防火墙：

```sh
sudo python3 tests/netem.py build-tools/reliability_tests
```

它验证延迟/抖动/2% 丢包/乱序/限速，以及短暂 100% 黑洞恢复后，带顺序校验的 256 KiB DataChannel 完整到达，并检查队列预算。第三场景持续隔离，等待 libjuice 内建约 30 秒 consent 过期，确认 ICE-stage 失败。库不会在短暂 DISCONNECTED 时立即关闭，也不添加另一个心跳或计时器。测试退出删除命名空间；权限不足会明确报错，不会静默跳过后宣称通过。

这些是有限场景验收。公网 TURN、真实切网、长时间断网后的重新建连、真实设备内存和 CPU 长稳仍需单独测试。RTP 重排、RTCP 自动反馈和拥塞控制未在本版本加入，应用可按需求另外实现或后续选择扩展。
