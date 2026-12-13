#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""PanoTune release bundle packager (build/release/manifest.json + SHA256SUMS)."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import shutil
import sys
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import panoflash as pf  # noqa: E402

PMOD_NAMES = (
    "icecast",
    "slimproto",
    "snapcast",
    "rtp_udp",
    "mpd",
    "sendspin",
    "maxmod",
    "flac",
    "mp3",
    "opus",
    "vorbis",
    "jpeg",
    "png",
    "tls",
)


def _file_meta(path: pathlib.Path) -> tuple[int, str, str]:
    data = path.read_bytes()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    sha = hashlib.sha256(data).hexdigest()
    return len(data), f"{crc:08x}", sha


def build_release(
    version: str,
    git_rev: str,
    dirty: int,
    build_dir: pathlib.Path,
    out_dir: pathlib.Path,
    base_url: str | None = None,
    pmod_names: tuple[str, ...] = PMOD_NAMES,
) -> dict:
    gw_src = build_dir / "gateware.bin"
    fw_src = build_dir / "net_app.ptfw"
    if not gw_src.is_file():
        raise FileNotFoundError(f"Missing gateware binary: {gw_src}")
    if not fw_src.is_file():
        raise FileNotFoundError(f"Missing firmware package: {fw_src}")

    pf.validate_gateware(gw_src.read_bytes())
    pf.validate_ptfw(fw_src.read_bytes())

    if base_url is None:
        base_url = f"https://github.com/dkgrizzly/panotune/releases/download/v{version}"
    base_url = base_url.rstrip("/")

    pmods_out = out_dir / "pmods"
    if out_dir.exists():
        shutil.rmtree(out_dir)
    pmods_out.mkdir(parents=True, exist_ok=True)

    gw_dst = out_dir / "gateware.bin"
    fw_dst = out_dir / "net_app.ptfw"
    shutil.copy2(gw_src, gw_dst)
    shutil.copy2(fw_src, fw_dst)

    gw_sz, gw_crc, gw_sha = _file_meta(gw_dst)
    fw_sz, fw_crc, fw_sha = _file_meta(fw_dst)

    sums_lines = [
        f"{gw_sha}  gateware.bin",
        f"{fw_sha}  net_app.ptfw",
    ]
    pmod_entries = []
    for name in pmod_names:
        fname = f"{name}.pmod"
        src = build_dir / fname
        if not src.is_file():
            raise FileNotFoundError(f"Missing production module: {src}")
        dst = pmods_out / fname
        shutil.copy2(src, dst)
        psz, pcrc, psha = _file_meta(dst)
        sums_lines.append(f"{psha}  pmods/{fname}")
        pmod_entries.append({
            "name": name,
            "filename": fname,
            "size": psz,
            "crc32": pcrc,
            "sha256": psha,
            "url": f"{base_url}/{fname}",
        })

    manifest = {
        "schema_version": 1,
        "target": "panologic-g1",
        "version": version,
        "git_rev": git_rev,
        "dirty": bool(dirty),
        "gateware": {
            "filename": "gateware.bin",
            "size": gw_sz,
            "crc32": gw_crc,
            "sha256": gw_sha,
            "url": f"{base_url}/gateware.bin",
        },
        "firmware": {
            "filename": "net_app.ptfw",
            "size": fw_sz,
            "crc32": fw_crc,
            "sha256": fw_sha,
            "url": f"{base_url}/net_app.ptfw",
        },
        "pmods": pmod_entries,
    }

    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    (out_dir / "SHA256SUMS").write_text("\n".join(sums_lines) + "\n", encoding="utf-8")
    return manifest


def main() -> int:
    ap = argparse.ArgumentParser(description="Package PanoTune release artifacts and manifest.json")
    ap.add_argument("--version", required=True)
    ap.add_argument("--git-rev", default="00000000")
    ap.add_argument("--dirty", type=int, default=0)
    ap.add_argument("--build-dir", default="build")
    ap.add_argument("--out-dir", default="build/release")
    ap.add_argument("--base-url", default=None)
    args = ap.parse_args()

    manifest = build_release(
        version=args.version.strip(),
        git_rev=args.git_rev.strip(),
        dirty=args.dirty,
        build_dir=pathlib.Path(args.build_dir),
        out_dir=pathlib.Path(args.out_dir),
        base_url=args.base_url,
    )
    print(
        f"Release v{manifest['version']} ({manifest['git_rev']}"
        f"{'+dirty' if manifest['dirty'] else ''}): "
        f"gw={manifest['gateware']['size']} B, "
        f"fw={manifest['firmware']['size']} B, "
        f"{len(manifest['pmods'])} pmods -> {args.out_dir}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
