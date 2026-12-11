# Format support changes runtime code size; enum IDs and ABI stay fixed.
# Optional diagnostics and resumable RTP TX are off by default.
# Use cmake -C config/profiles/<profile>.cmake, then override options with -D.
foreach(codec H264 H265 VP8 OPUS PCMA PCMU G722)
  option(LITEWEBRTC_CODEC_${codec} "Build ${codec} SDP/RTP adaptation (no encoder/decoder)" ON)
  set(LITEWEBRTC_HAS_${codec} 0)
  if(LITEWEBRTC_P2P AND LITEWEBRTC_MEDIA AND LITEWEBRTC_CODEC_${codec})
    set(LITEWEBRTC_HAS_${codec} 1)
  endif()
endforeach()
option(LITEWEBRTC_RTP_TX "Build optional single-frame resumable packetizer" OFF)
option(LITEWEBRTC_DIAGNOSTICS "Build optional counters and error-stage queries" OFF)
option(LITEWEBRTC_DATAGRAM_ADMISSION "Build optional per-peer datagram admission hook" OFF)
set(LITEWEBRTC_HAS_RTP_TX 0)
set(LITEWEBRTC_HAS_DIAGNOSTICS 0)
set(LITEWEBRTC_HAS_DATAGRAM_ADMISSION 0)
if(LITEWEBRTC_P2P AND LITEWEBRTC_MEDIA AND LITEWEBRTC_RTP_TX AND
   (LITEWEBRTC_HAS_H264 OR LITEWEBRTC_HAS_H265 OR LITEWEBRTC_HAS_VP8 OR
    LITEWEBRTC_HAS_OPUS OR LITEWEBRTC_HAS_PCMA OR LITEWEBRTC_HAS_PCMU OR LITEWEBRTC_HAS_G722))
  set(LITEWEBRTC_HAS_RTP_TX 1)
endif()
if(LITEWEBRTC_P2P AND LITEWEBRTC_DIAGNOSTICS)
  set(LITEWEBRTC_HAS_DIAGNOSTICS 1)
endif()
if(LITEWEBRTC_P2P AND LITEWEBRTC_DATAGRAM_ADMISSION)
  set(LITEWEBRTC_HAS_DATAGRAM_ADMISSION 1)
endif()
configure_file(config/litewebrtc_features.h.in generated/litewebrtc_features.h @ONLY)
