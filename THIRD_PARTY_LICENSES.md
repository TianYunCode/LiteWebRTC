# Third-party licenses

LiteWebRTC vendors C sources used by its selectable build profiles.
The original license files remain in each dependency directory.

| Dependency | Version | License | Used for |
| --- | --- | --- | --- |
| [libjuice](https://github.com/paullouisageneau/libjuice) | v1.7.6 | Mozilla Public License 2.0 | ICE, STUN, TURN |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) | mbedtls-3.6.8 | Apache-2.0 or GPL-2.0-or-later | shared TLS/DTLS 1.2 and certificate handling |
| [usrsctp](https://github.com/sctplab/usrsctp) | 0.9.5.0 | BSD-3-Clause | optional SCTP/DataChannel |
| [libsrtp](https://github.com/cisco/libsrtp) | v2.8.3 | BSD-3-Clause | optional SRTP/SRTCP |

LiteWebRTC source files are MIT licensed. The selected dependency license obligations still apply to the final product; keep this file and the dependency license files in firmware source/package distributions.
