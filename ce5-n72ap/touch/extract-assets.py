#!/usr/bin/env python3
"""Extract the N72AP Zephyr2 inputs from files exported by the owner."""

import argparse
import hashlib
from pathlib import Path
import plistlib


def controller_firmware(path):
    entries = plistlib.loads(path.read_bytes())
    if not isinstance(entries, dict):
        raise ValueError(f"{path}: expected a dictionary of controller firmware")
    board = entries.get("Z2F53,1")
    if isinstance(board, dict):
        firmware = board.get("Constructed Firmware")
        if isinstance(firmware, bytes) and 0 < len(firmware) <= 65535:
            return firmware
    raise ValueError(f"{path}: missing N72AP Z2F53,1 Constructed Firmware")


def calibration_values(node):
    if isinstance(node, dict):
        value = node.get("multi-touch-calibration")
        if isinstance(value, bytes):
            yield value
        yield from calibration_values(node.get("IORegistryEntryChildren"))
    elif isinstance(node, list):
        for child in node:
            yield from calibration_values(child)


def controller_calibration(path):
    values = set(calibration_values(plistlib.loads(path.read_bytes())))
    if len(values) != 1:
        raise ValueError(f"{path}: expected one multi-touch-calibration value")
    data = values.pop()
    if not 0 < len(data) <= 65535:
        raise ValueError(f"{path}: invalid calibration blob size")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mtprops", type=Path, help="iPod.mtprops from the N72AP")
    parser.add_argument("--ioreg", type=Path, help="AppleMultitouchSPI plist export from the N72AP")
    parser.add_argument("--output-dir", type=Path,
                        default=Path(__file__).resolve().parents[1] / "build" / "touch-assets")
    args = parser.parse_args()
    if args.mtprops is None and args.ioreg is None:
        parser.error("provide --mtprops, --ioreg, or both")

    try:
        assets = {}
        sources = {path.resolve() for path in (args.mtprops, args.ioreg) if path is not None}
        if args.mtprops is not None:
            assets["z2-n72.bin"] = controller_firmware(args.mtprops)
        if args.ioreg is not None:
            assets["z2-n72-cal.bin"] = controller_calibration(args.ioreg)
        for name in assets:
            if (args.output_dir / name).resolve() in sources:
                raise ValueError(f"output {name} would overwrite an input")
        args.output_dir.mkdir(parents=True, exist_ok=True)
        for name, data in assets.items():
            path = args.output_dir / name
            path.write_bytes(data)
            print(f"{path} ({len(data):,} bytes, SHA-256 {hashlib.sha256(data).hexdigest()})")
    except (OSError, ValueError, plistlib.InvalidFileException) as error:
        parser.exit(1, f"extract-assets.py: {error}\n")


if __name__ == "__main__":
    main()
