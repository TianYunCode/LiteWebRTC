# 迁移到 0.4

0.4 增加编译期媒体格式开关、运行时能力查询，以及配置中的格式偏好列表。旧枚举数值保持：H264=0、H265=1、Opus=2、PCMA=3、PCMU=4；追加 VP8=5、G722=6。RGB/NV12/PCM 转换、编解码仍由应用负责，库不增加 codec 依赖。

配置结构体新增固定容量数组与 count 字段，所有裁剪组合均采用相同布局；0.3 的调用方需要使用新头文件重新编译。不要把旧配置指针传入 0.4 动态库。共享库继续使用 `SONAME liblitewebrtc.so.0.4`；0.5 不改变既有 config 字段布局。0.5 的新工具使用独立函数和 opaque 对象。

以 `litewebrtc_p2p_config_init()` 初始化结构后，保持 count=0 可继续使用原来的单格式字段。设定非零 `video_codec_count` / `audio_codec_count` 才使用列表模式；应用只能列入本机编码和解码链都支持的格式。`get_config()` 保留原配置快照，`get_media_info()` 返回协商结果，勿继续假设后者总等于配置首选项。

所有构建默认启用全部已实现格式适配，嵌入式应用应加载 `config/profiles/embedded.cmake` 或自己的 preset。被裁掉的格式在能力查询中返回 false/disabled，显式选择时创建 peer 返回 `DISABLED`。未启用的媒体方向无需配置对应 codec。运行时配置和编译期配置的完整例子见 [MEDIA.md](MEDIA.md)。
