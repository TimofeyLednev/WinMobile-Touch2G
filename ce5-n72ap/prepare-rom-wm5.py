#!/usr/bin/env python3
"""Package the PPC_USA Windows Mobile 5 shell for the N72AP RAM boot."""

import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import pefile

from make_nk_bin import (
    FILE_ENTRY, MODULE_ENTRY, MODULE_HEADER, ROM_HEADER, SECTION_COMPRESSED, SECTION_ENTRY,
    Manifest, Module, Section, align_up, build_image, decode_records, flatten_image,
    require, verify_image, write_image,
)
import wm5_content


PORT = Path(__file__).resolve().parent
PPC_USA_SHA256 = "7e5476179912538d9ce1bd4e03fadb966e4e4e3f5cf7213e98c69b487376d840"
DONOR_MODULES = (
    "coredll.dll", "commctrl.dll", "ole32.dll", "oleaut32.dll", "cellcore.dll",
    "ceshell.dll", "ws2.dll", "ossvcs.dll", "aygshell.dll", "shell32.exe",
    "ciphase2.exe", "gwes.exe", "gwes.exe.0409.mui",
    "shellres.dll", "shellres.96.dll", "tapres.dll", "tapres.96.dll",
    "tshres.dll", "tshres.96.dll", "shellresapps.dll", "shellresapps.96.dll",
    "coredll.dll.0409.mui", "commctrl.dll.0409.mui",
    "cplmain.cpl", "imaging.dll", "imgdecmp.dll", "outres.dll", "outres.96.dll",
    "winsock.dll", "shlwapi.dll", "iphlpapi.dll", "btdrt.dll", "zlib.dll",
)
DONOR_FILES = ("wince.nls", "default_stwater.gif", "default_stwater_240_240.gif")
REGISTRY = r'''
[HKEY_LOCAL_MACHINE\Software\Microsoft\Today]
    "Enabled"=dword:1

[HKEY_CURRENT_USER\Software\Microsoft\Today]
    "UseStartImage"=dword:1

[HKEY_CURRENT_USER\ControlPanel\Sip]
    "MenuBarHeight"=dword:1a

[HKEY_LOCAL_MACHINE\Init]
    "Launch61"="ciphase2.exe"
    "Depend61"=hex:32,00

[HKEY_LOCAL_MACHINE\System\Events]
    "System/ColdInitPhase2Done"="Pocket PC setup"
'''


def adapt_coredll(text):
    # Use PAGE_READWRITE for the anonymous locale mapping on the CE 5.0 kernel.
    locale_patch = (0x2E734, (0xE3A02111,), (0xE3A02004,))
    # CeRegTestSetValueW returns a Win32 error code.
    registry_patch = (0x205BC, (0xE92D40F0, 0xE24DD010), (0xE3A00078, 0xE12FFF1E))
    # CeMountDBVolEx returns FALSE and sets ERROR_CALL_NOT_IMPLEMENTED.
    set_last_error = 0x17334
    call_site = 0x1E9E8
    branch = 0xEB000000 | (((set_last_error - call_site - 8) // 4) & 0xFFFFFF)
    database_patch = (
        0x1E9E0,
        (0xE92D4010, 0xE59F400C, 0xE1A0E00F, 0xE12FFF14, 0xE8BD4010, 0xE12FFF1E),
        (0xE92D4010, 0xE3A00078, branch, 0xE3A00000, 0xE8BD4010, 0xE12FFF1E),
    )
    for address, before, after in (locale_patch, registry_patch, database_patch):
        words = struct.Struct(f"<{len(before)}I")
        offset = address - text.rva
        require(offset >= 0 and words.unpack_from(text.data, offset) == before,
                f"PPC_USA coredll.dll differs at RVA 0x{address:X}")
        words.pack_into(text.data, offset, *after)


def adapt_today(text):
    def call(address, target):
        return 0xEB000000 | (((target - address - 8) // 4) & 0xFFFFFF)

    # The RAM profile provisions Today at build time. Skip the periodic
    # layout rebuild that waits for the donor's persistent provisioning.
    retry_timer = 0x31E50 - text.rva
    require(retry_timer >= 0 and struct.unpack_from("<I", text.data, retry_timer)[0] == 0xEB002203,
            "PPC_USA shell32.exe differs at the Today retry timer")
    struct.pack_into("<I", text.data, retry_timer, 0xE1A00000)

    # Finish the donor shell's Welcome screen path once its ready event is set.
    # The RAM profile already has its stock folders, settings, and touch data.
    ready_call = 0x7068
    ready = 0x5FA0
    finish_welcome = 0x137EC
    offset = ready_call - text.rva
    require(offset >= 0 and struct.unpack_from("<I", text.data, offset)[0] == call(ready_call, ready),
            "PPC_USA shell32.exe differs at the shell ready call")
    stub = text.rva + align_up(len(text.data), 4)
    instructions = (
        0xE92D4010,                # push {r4, lr}
        call(stub + 4, ready),    # Signal the shell ready event.
        0xE3A00001,                # Finish Welcome and show Today.
        call(stub + 12, finish_welcome),
        0xE8BD4010,                # pop {r4, lr}
        0xE12FFF1E,                # bx lr
    )
    require(stub + len(instructions) * 4 <= align_up(text.rva + len(text.data)),
            "The shell startup code needs space in the last code page")
    text.data.extend(bytes(stub - text.rva - len(text.data)))
    text.data.extend(struct.pack("<6I", *instructions))
    struct.pack_into("<I", text.data, offset, call(ready_call, stub))


def read_donor(bin_path):
    payload = bin_path.read_bytes()
    require(hashlib.sha256(payload).hexdigest() == PPC_USA_SHA256,
            "Expected the US English Windows Mobile 5.0 Pocket PC Device Emulator PPC_USA.bin")
    base, end, _, _ = decode_records(payload)
    flat = flatten_image(payload)
    signature, toc = struct.unpack_from("<4sI", flat, 0x40)
    require(signature == b"ECEC" and base <= toc <= end - ROM_HEADER.size,
            "Invalid PPC_USA ROM table")
    h = ROM_HEADER.unpack_from(flat, toc - base)
    require(h[2:4] == (base, end) and h[17] == 0x1C2, "Unexpected PPC_USA ROM header")
    modules = {}
    for index in range(h[4]):
        position = toc - base + ROM_HEADER.size + index * MODULE_ENTRY.size
        row = MODULE_ENTRY.unpack_from(flat, position)
        start = row[3] - base
        name = flat[start:flat.index(0, start)].decode("ascii").lower()
        modules[name] = row
    files = {}
    table = toc - base + ROM_HEADER.size + h[4] * MODULE_ENTRY.size
    for index in range(h[12]):
        row = FILE_ENTRY.unpack_from(flat, table + index * FILE_ENTRY.size)
        start = row[4] - base
        name = flat[start:flat.index(0, start)].decode("ascii").lower()
        files[name] = row
    return base, flat, h[17], modules, files


def donor_modules(base, flat, machine, entries, files, names, keep_compressed):
    fixed = {}
    for name in names:
        _, _, file_size, _, e32_address, o32_address, _ = entries[name]
        e32 = MODULE_HEADER.unpack_from(flat, e32_address - base)
        count, flags, entry, address, major, minor, stack, image_size, _, _, timestamp = e32[:11]
        pe = pefile.PE(str(files[name]), fast_load=True)
        hdr = pe.OPTIONAL_HEADER
        require(pe.FILE_HEADER.Machine == machine and
                (hdr.ImageBase, hdr.AddressOfEntryPoint, pe.FILE_HEADER.TimeDateStamp,
                 hdr.MajorSubsystemVersion, hdr.MinorSubsystemVersion) ==
                (address, entry, timestamp, major, minor),
                f"{files[name]} does not match its PPC_USA ROM entry")
        pe_sections = {section.VirtualAddress: section for section in pe.sections}
        sections = []
        for index in range(count):
            position = o32_address - base + index * SECTION_ENTRY.size
            size, rva, stored, source, target, attributes = SECTION_ENTRY.unpack_from(flat, position)
            section = pe_sections.get(rva)
            require(section is not None and section.Misc_VirtualSize == size,
                    f"{name} has an unexpected section at RVA 0x{rva:X}")
            data = section.get_data()[:size].ljust(size, b"\0")
            if stored and not attributes & SECTION_COMPRESSED:
                length = min(size, stored)
                require(data[:length] == flat[source - base:source - base + length],
                        f"{name} differs from the donor ROM at RVA 0x{rva:X}")
            label = section.Name.rstrip(b"\0").decode("ascii")
            packed = None
            patched_code = label == ".text" and name in ("coredll.dll", "shell32.exe")
            if keep_compressed and not patched_code and attributes & SECTION_COMPRESSED and 0 < stored < size:
                packed = bytes(flat[source - base:source - base + stored])
            sections.append(Section(label, rva, attributes, bytearray(data), target, packed=packed))
        if name == "coredll.dll":
            adapt_coredll(next(section for section in sections if section.name == ".text"))
        if name == "shell32.exe" and keep_compressed:
            adapt_today(next(section for section in sections if section.name == ".text"))
        directories = tuple(zip(e32[11:29:2], e32[12:29:2]))
        fixed[name] = Module(name, file_size, machine, flags, timestamp, address, image_size,
                             entry, (major, minor), stack, e32[-1], directories, sections, address)
    return fixed


def expanded_files(manifest, donor, file_entries, base, flat, output, display_size):
    existing = {name for name, _ in manifest.files}
    packed = {}
    for name, row in file_entries.items():
        if name in existing or name in wm5_content.BOOT_FILES:
            continue
        _, _, size, stored, _, source = row
        if not size and name not in donor:
            file = output / name
            file.write_bytes(b"")
        else:
            file = donor[name]
        require(file.stat().st_size == size, f"{file} has an unexpected size")
        if 0 < stored < size:
            packed[name] = bytes(flat[source - base:source - base + stored])
        manifest.files.append((name, file))

    width, height = display_size
    wallpaper = output / f"default_stwater_{width}_{height}.gif"
    wm5_content.today_wallpaper(donor["default_stwater.gif"], wallpaper, display_size)
    manifest.files.append((wallpaper.name, wallpaper))
    setup = output / "initobj.dat"
    wm5_content.object_store(donor["initflashfiles.dat"], {name for name, _ in manifest.files}, setup)
    manifest.files.append((setup.name, setup))
    return packed


def stage_classicube(manifest, kit, output, executable):
    executable = executable.resolve(strict=True)
    link = output / "ClassiCube.lnk"
    command = r'"\Program Files\ClassiCube\CC-arm.exe"'
    link.write_bytes(f"{len(command)}#{command}".encode("ascii"))
    manifest.files.extend((("cc-arm.exe", executable), (link.name, link)))

    # Platform Builder's ROM compression library is a 32-bit host DLL.
    system = Path(os.environ["SystemRoot"])
    wow64 = system / "SysWOW64"
    host = (wow64 if wow64.is_dir() else system / "System32") / "WindowsPowerShell/v1.0/powershell.exe"
    codec = kit / "PUBLIC/COMMON/OAK/BIN/I386/compress.dll"
    with tempfile.TemporaryDirectory(prefix="n72-rom-compress-") as temp:
        packed = Path(temp) / "cc-arm.compressed"
        subprocess.run([str(host), "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-File", str(PORT / "compress-rom-file.ps1"),
                        str(codec), str(executable), str(packed)], check=True)
        return packed.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wince-root", type=Path, required=True)
    parser.add_argument("--donor-bin", type=Path, required=True)
    parser.add_argument("--donor-files", type=Path, required=True,
                        help="extracted Windows directory with ROM files and reconstructed ARM PE modules")
    parser.add_argument("--donor-registry", type=Path, help="directory of donor .reg or .rgu fragments")
    parser.add_argument("--board", type=Path, default=PORT / "build" / "rom-wm5-base")
    parser.add_argument("--expanded", action="store_true", help="include donor programs and Today content")
    parser.add_argument("--classicube", type=Path, help="bundle a Windows CE ARM ClassiCube executable")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.classicube and not args.expanded:
        parser.error("--classicube requires --expanded")
    try:
        donor_dir = args.donor_files.resolve()
        donor = {path.name.lower(): path for path in donor_dir.iterdir()
                 if path.is_file()}
        required = set(DONOR_MODULES + DONOR_FILES)
        require(required <= donor.keys(), "Missing donor files: " + ", ".join(sorted(required - donor.keys())))
        base, flat, machine, entries, file_entries = read_donor(args.donor_bin)
        names = wm5_content.program_modules(DONOR_MODULES, entries, donor) if args.expanded else DONOR_MODULES
        fixed = donor_modules(base, flat, machine, entries, donor, names, args.expanded)
        board = args.board.resolve()
        manifest_path = board / "ce.bib"
        manifest = Manifest.read(manifest_path)
        board_text = manifest_path.read_text(encoding="utf-8-sig")
        portrait = "; N72AP display: portrait" in board_text.splitlines()
        require({"touch.dll", "n72disp.dll"} <= {name for name, _ in manifest.modules},
                "Stage the N72AP display and touch drivers with prepare-rom-desktop.ps1 first")
        require({"default.fdf", "wince.nls", "z2-n72.bin", "z2-n72-cal.bin"} <=
                {name for name, _ in manifest.files}, "The board manifest needs its registry and touch assets")
        excluded = fixed.keys() | {"explorer.exe", "shcore.dll", "ieceext.dll"}
        manifest.modules = [(name, path) for name, path in manifest.modules if name not in excluded]
        manifest.modules += [(name, donor[name]) for name in names]

        profile = "rom-wm5-expanded" if args.expanded else "rom-wm5"
        if portrait:
            profile += "-portrait"
        if args.classicube:
            profile += "-classicube"
        default_output = PORT / "build" / profile
        output = (args.output or default_output).resolve()
        require(output != board and output != donor_dir,
                "Use a separate output directory for the Pocket PC ROM")
        output.mkdir(parents=True, exist_ok=True)
        registry = output / "pocketpc.reg"
        original = (PORT / "desktop.reg").read_text(encoding="ascii")
        settings = original.replace('"explorer.exe"', '"shell32.exe"') + REGISTRY
        if args.expanded:
            registry_dir = args.donor_registry
            if registry_dir is None:
                prepared = donor_dir.parent.parent / "Registry"
                registry_dir = prepared if prepared.is_dir() else donor_dir
            settings += wm5_content.registry_settings(registry_dir)
        registry.write_text(settings, encoding="cp1252")
        kit = args.wince_root.resolve()
        regcomp = kit / "PUBLIC/COMMON/OAK/BIN/I386/regcomp.exe"
        subprocess.run([str(regcomp), str(registry), str(output)], check=True,
                       env={**os.environ,
                            "PATH": str(kit / "SDK/BIN/I386") + os.pathsep + os.environ["PATH"]})
        replacements = {"default.fdf": output / "default.fdf", "wince.nls": donor["wince.nls"]}
        manifest.files = [(name, replacements.get(name, path)) for name, path in manifest.files]
        manifest.files += [(name, donor[name]) for name in DONOR_FILES[1:]]
        packed = {}
        splash = None
        if args.classicube:
            packed["cc-arm.exe"] = stage_classicube(manifest, kit, output, args.classicube)
        if args.expanded:
            size = (320, 480) if portrait else (480, 320)
            packed.update(expanded_files(manifest, donor, file_entries, base, flat, output, size))
            splash = wm5_content.boot_splash(donor["welcomehead.96.png"], portrait)
        data = build_image(manifest, board / "kern.map", fixed, packed, splash=splash)
        start, end, entry, _, records, modules = verify_image(data)
        flat = flatten_image(data)
        write_image(output / "NK-wm5.bin", data)
        write_image(output / "NK-wm5.nb0", flat)

        config = board_text.split("\nMODULES\n", 1)[0]
        contents = ["; Build with prepare-rom-wm5.py to preserve the donor module addresses.", config]
        for label, group in (("MODULES", manifest.modules), ("FILES", manifest.files)):
            contents.append(label)
            contents.extend(f'    "{name}" "{path}" NK SH' for name, path in group)
            contents.append("")
        (output / "ce.bib").write_text("\n".join(contents), encoding="utf-8")

        print(f"{output / 'NK-wm5.bin'} ({len(data):,} bytes)")
        print(f"{output / 'NK-wm5.nb0'} ({len(flat):,} bytes)")
        print(f"{records} B000FF records, 0x{start:08X}-0x{end - 1:08X}, launch 0x{entry:08X}")
        print(", ".join(modules))
    except (OSError, ValueError, KeyError, StopIteration, struct.error, pefile.PEFormatError,
            subprocess.CalledProcessError) as error:
        parser.exit(1, f"prepare-rom-wm5.py: {error}\n")


if __name__ == "__main__":
    main()
