# 迁移到 LiteWebRTC 0.3

0.3 将最初使用的 `easy_*` / `ep2p_*` / `ews_*` 标识统一为 LiteWebRTC 名称。此版本有意打破 C API 与 CMake 构建选项兼容性；请更新源码引用并全量重编依赖 LiteWebRTC 的程序。运行时通信协议和默认配置不因改名而改变。

## 头文件和 C API

| 0.2 及更早 | 0.3 |
| --- | --- |
| `easy_p2p.h` | `litewebrtc_p2p.h` |
| `easy_rtp.h` | `litewebrtc_rtp.h` |
| `easy_ws.h` | `litewebrtc_ws.h` |
| `ep2p_*`, `EP2P_*` | `litewebrtc_p2p_*`, `LITEWEBRTC_P2P_*` |
| RTP: `ep2p_rtp_*` | `litewebrtc_rtp_*` |
| RTCP: `ep2p_rtcp_*` | `litewebrtc_rtcp_*` |
| `ews_*`, `EWS_*`, `ews` | `litewebrtc_ws_*`, `LITEWEBRTC_WS_*`, `litewebrtc_ws` |

`EP2P_MAX_MESSAGE` 单独改为 `LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE`，明确它是 32 KiB 默认值，调用方仍可通过 `max_message_size` 设置接收上限。

例如，P2P 代码包含 `litewebrtc_p2p.h` 并调用 `litewebrtc_p2p_config_init()`；WebSocket 代码包含 `litewebrtc_ws.h` 并调用 `litewebrtc_ws_config_init()`。RTP 与 RTCP 函数分别使用自己的模块前缀，编解码类型仍由 P2P API 提供。

## CMake

| 0.2 及更早 | 0.3 |
| --- | --- |
| `LITE_P2P`, `LITE_WS` | `LITEWEBRTC_P2P`, `LITEWEBRTC_WS` |
| `EP2P_DATA_CHANNEL`, `EP2P_MEDIA` | `LITEWEBRTC_DATA_CHANNEL`, `LITEWEBRTC_MEDIA` |
| `EP2P_TESTS`, `LITE_EXAMPLES` | `LITEWEBRTC_TESTS`, `LITEWEBRTC_EXAMPLES` |
| `EP2P_SANITIZE`, `EP2P_DEBUG_DTLS` | `LITEWEBRTC_SANITIZE`, `LITEWEBRTC_DEBUG_DTLS` |
| `LITE_CROSS_PREFIX` | `LITEWEBRTC_CROSS_PREFIX` |
| `easy_p2p`, `easy_ws` | `litewebrtc_p2p`, `litewebrtc_ws` |
| `lite_tls` | `litewebrtc_tls` |

面向下游的 CMake 别名仍为 `LiteWebRTC::p2p` 和 `LiteWebRTC::ws`。合并静态库安装为 `liblitewebrtc.a`，公共头文件安装在 `include/litewebrtc/`。WS AI voice probe 的凭据环境变量现为 `LITEWEBRTC_WS_BEARER`。

如需动态链接，在 CMake 中链接 `LiteWebRTC::shared`，或链接安装的 `liblitewebrtc.so`。该共享库从相同的裁剪静态组件构建，默认导出头文件中声明的 LiteWebRTC API，并隐藏依赖和内部符号。使用 `-DLITEWEBRTC_BUILD_SHARED=OFF` 可只构建静态归档。

示例程序也使用新名称：`litewebrtc_p2p_echo`、`litewebrtc_ws_echo`、`litewebrtc_ws_ai_voice_probe` 和 `litewebrtc_combined`。0.3 的命名迁移版为 `0.3.0`；共享库起始版本是 `0.3.1`。媒体配置和 ABI 变更见 [0.4 迁移指南](MIGRATING_0_4.md)。

典型 WS-only 配置示例：

```sh
cmake -S . -B build-ws -DLITEWEBRTC_P2P=OFF
cmake --build build-ws
```
