#!/usr/bin/env python3
"""Fetch pinned release archives and retain only runtime/build/license files.

First-party build dependency: Python 3 standard library, only for maintainers.
Normal builds use the checked-in deps tree and never access the network.
"""
import hashlib
import io
import json
from pathlib import Path
import re
import tarfile
import urllib.request
import argparse

ROOT = Path(__file__).resolve().parents[1]
SPECS = {
    "libjuice": ("paullouisageneau/libjuice", "v1.7.6", ["src", "include"], []),
    "mbedtls": ("Mbed-TLS/mbedtls", "mbedtls-3.6.8", ["include", "library"], []),
    "usrsctp": ("sctplab/usrsctp", "0.9.5.0", ["usrsctplib"], []),
    "libsrtp": ("cisco/libsrtp", "v2.8.3", ["srtp", "crypto", "include", "cmake"],
                ["CMakeLists.txt", "config_in_cmake.h", "Config.cmake.in"]),
}


def tls_sources():
    cmake = (ROOT / "cmake" / "dependencies.cmake").read_text()
    names = re.search(r"set\(tls_sources\s+([^)]*)\)", cmake)[1].split()
    for extra in re.findall(r"list\(APPEND tls_sources\s+([^)]*)\)", cmake):
        names.extend(extra.split())
    return {f"{name}.c" for name in names} | {"debug.c", "ssl_debug_helpers_generated.c"}


def excluded(name, relative, tls):
    path = relative.as_posix()
    if name == "libjuice":
        return path == "src/server.c"
    if name == "mbedtls":
        return relative.parts[0] == "library" and relative.suffix == ".c" and relative.name not in tls
    if name == "usrsctp":
        return path == "usrsctplib/netinet6/sctp6_usrreq.c" or relative.name == "CMakeLists.txt"
    return relative.parts[:2] == ("crypto", "test") or relative.name in {
        "aes_icm_ossl.c", "aes_gcm_ossl.c", "hmac_ossl.c",
        "aes_icm_mbedtls.c", "aes_gcm_mbedtls.c", "hmac_mbedtls.c",
        "aes_icm_nss.c", "aes_gcm_nss.c", "hmac_nss.c",
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cache-dir', type=Path, help='reuse pinned NAME.tar.gz archives offline')
    args = parser.parse_args()
    previous_path = ROOT / "deps" / "lock.json"
    previous = json.loads(previous_path.read_text()) if previous_path.exists() else {}
    manifest = {}
    tls = tls_sources()
    for name, (repo, tag, directories, files) in SPECS.items():
        url = f"https://codeload.github.com/{repo}/tar.gz/refs/tags/{tag}"
        cached = args.cache_dir / (name + '.tar.gz') if args.cache_dir else None
        if cached and cached.exists():
            archive = cached.read_bytes()
        else:
            request = urllib.request.Request(url, headers={"User-Agent": "LiteWebRTC-vendor"})
            archive = urllib.request.urlopen(request, timeout=90).read()
        digest = hashlib.sha256(archive).hexdigest()
        if name not in previous or previous[name]["sha256"] != digest:
            raise RuntimeError(f"{name}: release archive hash changed")
        destination = ROOT / "deps" / name
        destination.mkdir(parents=True, exist_ok=True)
        if destination.is_symlink():
            raise RuntimeError(f"{destination}: symlink")
        kept = []
        with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
            for member in tar:
                if not member.isfile():
                    continue
                relative = Path(*Path(member.name).parts[1:])
                if not relative.parts or ".." in relative.parts or relative.is_absolute():
                    continue
                top = relative.parts[0]
                target = destination / relative
                if not target.resolve().is_relative_to(destination.resolve()) or target.is_symlink():
                    raise RuntimeError(f"{target}: unexpected path")
                license_file = len(relative.parts) == 1 and top.upper().startswith(
                    ("LICENSE", "COPYING", "NOTICE", "AUTHORS", "COPYRIGHT"))
                if not (top in directories or relative.as_posix() in files or license_file) or excluded(name, relative, tls):
                    if target.is_file() and target.read_bytes() == tar.extractfile(member).read():
                        target.unlink()
                    continue
                target.parent.mkdir(parents=True, exist_ok=True)
                data = tar.extractfile(member).read()
                if target.exists() and target.read_bytes() != data:
                    raise RuntimeError(f"{target}: local changes")
                if not target.exists():
                    target.write_bytes(data)
                kept.append(relative.as_posix())
        manifest[name] = {
            "repository": f"https://github.com/{repo}", "tag": tag,
            "archive": url, "sha256": digest, "files": len(kept),
            "bytes": sum((destination / path).stat().st_size for path in kept),
            "retained_directories": directories,
        }
        print(name, tag, digest, len(kept), "files", flush=True)
    previous_path.write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
