#!/usr/bin/env python3
"""Create the parameter SFO and a Vita package without unsafe shell quoting.

The upstream vita.cmake helper builds a cmd.exe string with unquoted absolute
source paths.  This workspace (and many Windows checkouts) contains spaces, so
that command silently packages nothing.  Passing argv directly fixes it and
keeps VPK content limited to our wrapper and LiveArea assets.
"""
from __future__ import annotations

import argparse
import subprocess
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--eboot", type=Path, required=True)
    parser.add_argument("--sfo", type=Path, required=True)
    parser.add_argument("--mksfoex", type=Path, required=True)
    parser.add_argument("--vpk-tool", type=Path, required=True)
    parser.add_argument("--extras", type=Path, required=True)
    parser.add_argument("--title-id", required=True)
    parser.add_argument("--app-name", required=True)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.sfo.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            str(args.mksfoex),
            "-d",
            "ATTRIBUTE2=12",
            "-s",
            f"APP_VER={args.version}",
            "-s",
            f"TITLE_ID={args.title_id}",
            args.app_name,
            str(args.sfo),
        ],
        check=True,
    )

    additions = [
        (args.extras / "cpuinfo", "cpuinfo"),
        (args.extras / "meminfo", "meminfo"),
        (args.extras / "urandom", "urandom"),
        (args.extras / "livearea/icon0.png", "sce_sys/icon0.png"),
        (args.extras / "livearea/pic0.png", "sce_sys/pic0.png"),
        (
            args.extras / "livearea/startup.png",
            "sce_sys/livearea/contents/startup.png",
        ),
        (args.extras / "livearea/bg0.png", "sce_sys/livearea/contents/bg0.png"),
        (
            args.extras / "livearea/template.xml",
            "sce_sys/livearea/contents/template.xml",
        ),
        *(
            (args.extras / f"livearea/frame{i}.png", f"sce_sys/livearea/contents/frame{i}.png")
            for i in range(1, 6)
        ),
    ]
    command = [str(args.vpk_tool)]
    for source, destination in additions:
        if not source.is_file():
            raise SystemExit(f"missing LiveArea/extras input: {source}")
        command += ["-a", f"{source}={destination}"]
    command += ["-s", str(args.sfo), "-b", str(args.eboot), str(args.output)]
    if args.output.exists():
        args.output.unlink()
    subprocess.run(command, check=True)
    if not args.output.is_file() or args.output.stat().st_size == 0:
        raise SystemExit(f"VPK tool did not create {args.output}")
    print(f"Created {args.output} ({args.output.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
