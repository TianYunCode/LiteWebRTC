# Use cmake -C config/profiles/<profile>.cmake to load a preset, then override
# individual cache options with -D. Never remove enum IDs or public fields.
foreach(codec H264 H265 VP8 OPUS PCMA PCMU G722)
  option(LITEWEBRTC_CODEC_${codec} "Build ${codec} SDP/RTP adaptation (no encoder/decoder)" ON)
  set(LITEWEBRTC_HAS_${codec} 0)
  if(LITEWEBRTC_P2P AND LITEWEBRTC_MEDIA AND LITEWEBRTC_CODEC_${codec})
    set(LITEWEBRTC_HAS_${codec} 1)
  endif()
endforeach()
configure_file(config/litewebrtc_features.h.in generated/litewebrtc_features.h @ONLY)
