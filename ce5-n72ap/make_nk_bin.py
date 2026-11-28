#!/usr/bin/env python3
"""Build a single-region ARM Windows CE 5 ROM for the N72AP RAM test.

B000FF framing follows the public nk-bin and nkbin_maker examples. The ROM
tables use the CE 5 definitions in romldr.h, pehdr.h, and their on-disk layout
in stock CE 5 images. The ROM stores uncompressed sections directly in RAM.
"""

import argparse
from dataclasses import dataclass, field
from pathlib import Path
import re
import struct
import tempfile


BIN_HEADER = struct.Struct("<7sII")
RECORD = struct.Struct("<III")
ROM_HEADER = struct.Struct("<17I2H3I")
MODULE_ENTRY = struct.Struct("<IQ5I")
FILE_ENTRY = struct.Struct("<IQ4I")
MODULE_HEADER = struct.Struct("<HHIIHH5I18IH2x")
SECTION_ENTRY = struct.Struct("<6I")
MAGIC = b"B000FF\n"
FILETIME_UNIX_EPOCH = 116444736000000000
ROM_FILE_ATTRIBUTES = 0x7  # Read-only, hidden, system.
FILE_ATTRIBUTE_COMPRESSED = 0x800
PAGE_SIZE = 0x1000
ALLOCATION_GRANULARITY = 0x10000
PROCESS_SLOT_SIZE = 0x02000000
IMAGE_FILE_DLL = 0x2000
RESOURCE_IMAGE_BASE = 0xFFFFF000
SECTION_WRITE = 0x80000000
SECTION_EXECUTE = 0x20000000
SECTION_COMPRESSED = 0x2000


def require(condition, message):
    if not condition:
        raise ValueError(message)


def align_up(value, boundary=PAGE_SIZE):
    return (value + boundary - 1) & -boundary


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


@dataclass
class Manifest:
    start: int
    limit: int
    ram_start: int
    ram_end: int
    modules: list
    files: list = field(default_factory=list)
    fs_ram_percent: int = 0

    @classmethod
    def read(cls, path):
        regions = {}
        settings = {}
        entries = {"MODULES": [], "FILES": []}
        group = ""
        for number, raw in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
            line = raw.split(";", 1)[0].strip()
            if not line:
                continue
            if line in ("MEMORY", "CONFIG", *entries):
                group = line
                continue
            columns = re.findall(r'"[^"]*"|[^\s"]+', line)
            try:
                if group == "MEMORY":
                    name, start, size, kind = columns
                    require(name not in regions, f"Duplicate region {name}")
                    start, size = int(start, 16), int(size, 16)
                    require(0 < size and start + size < 1 << 32, f"Invalid region {name}")
                    regions[name] = (start, start + size, kind)
                elif group == "CONFIG":
                    key, value = (item.strip().upper() for item in line.split("=", 1))
                    require(key in {"COMPRESSION", "KERNELFIXUPS", "ROMSTART", "ROMSIZE", "ROMWIDTH",
                                    "FSRAMPERCENT"},
                            f"Unsupported setting {key}")
                    require(key not in settings, f"Duplicate setting {key}")
                    settings[key] = value
                elif group in entries:
                    name, source, region, flags = columns
                    require(region == "NK" and flags == "SH", "Expected an NK SH entry")
                    name = name.strip('"')
                    require(0 < len(name) <= 255 and name == name.strip(" .") and
                            all(" " <= char <= "~" and char not in '\\/:*?"<>|' for char in name),
                            "Invalid ROM entry name")
                    entries[group].append((name.lower(), path.parent / source.strip('"')))
                else:
                    raise ValueError("Expected MEMORY, CONFIG, MODULES, or FILES")
            except ValueError as error:
                raise ValueError(f"{path}:{number}: {error}") from error

        require("NK" in regions and "RAM" in regions and "LCD" in regions,
                "Expected NK, RAM, and LCD memory regions")
        start, limit, kind = regions["NK"]
        ram_start, ram_end, ram_kind = regions["RAM"]
        lcd_start, _, lcd_kind = regions["LCD"]
        require(kind == "RAMIMAGE" and ram_kind == "RAM" and lcd_kind == "RESERVED"
                and limit <= ram_start < ram_end <= lcd_start, "Invalid N72AP ROM/RAM/LCD layout")
        require(all(value % PAGE_SIZE == 0 for value in (start, limit, ram_start, ram_end)),
                "ROM and RAM boundaries must be page aligned")
        if "ROMSTART" in settings:
            require(int(settings["ROMSTART"], 16) == start, "ROMSTART conflicts with NK")
        if "ROMSIZE" in settings:
            require(int(settings["ROMSIZE"], 16) == limit - start, "ROMSIZE conflicts with NK")
        require(settings.get("ROMWIDTH", "32") == "32", "Only 32-bit ROMs are supported")
        fs_ram_percent = int(settings.get("FSRAMPERCENT", "0"), 16)
        require(0 <= fs_ram_percent <= 0xFFFFFFFF, "FSRAMPERCENT must be a 32-bit value")
        modules, files = entries["MODULES"], entries["FILES"]
        names = [name for name, _ in modules]
        require(names and names[0] == "nk.exe", "The module list must start with nk.exe")
        require({"coredll.dll", "filesys.exe"} <= set(names), "Missing the CE runtime or filesys.exe")
        names.extend(name for name, _ in files)
        require(len(names) == len(set(names)), "ROM entry names must be unique")
        return cls(start, limit, ram_start, ram_end, modules, files, fs_ram_percent)


@dataclass
class Section:
    name: str
    rva: int
    flags: int
    data: bytearray
    address: int = 0
    storage: int = 0
    packed: bytes | None = None


@dataclass
class Module:
    name: str
    file_size: int
    machine: int
    flags: int
    timestamp: int
    preferred_base: int
    image_size: int
    entry: int
    version: tuple
    stack_size: int
    subsystem: int
    directories: tuple
    sections: list
    base: int = 0

    @classmethod
    def read(cls, name, path, max_size):
        data = path.read_bytes()
        pe = u32(data, 0x3C)
        require(data[:2] == b"MZ" and data[pe:pe + 4] == b"PE\0\0",
                f"{path}: invalid PE signature")
        machine, count, timestamp, _, _, opt_size, flags = struct.unpack_from("<HHIIIHH", data, pe + 4)
        opt = pe + 24
        require(machine in (0x1C0, 0x1C2) and opt_size >= 96 and count > 0
                and struct.unpack_from("<H", data, opt)[0] == 0x10B,
                f"{path}: expected a 32-bit ARM PE")
        entry = u32(data, opt + 16)
        preferred = u32(data, opt + 28)
        image_size = u32(data, opt + 56)
        version = struct.unpack_from("<HH", data, opt + 48)
        subsystem = struct.unpack_from("<H", data, opt + 68)[0]
        require(version[0] == 5 and subsystem == 9 and u32(data, opt + 32) == PAGE_SIZE,
                f"{path}: expected a Windows CE 5 executable with 4 KiB sections")
        require(0 < image_size <= max_size and preferred + image_size <= (1 << 32),
                f"{path}: invalid PE image size")
        directory_count = u32(data, opt + 92)
        require(9 <= directory_count <= (opt_size - 96) // 8, f"{path}: invalid directory table")
        directories = tuple(struct.unpack_from("<II", data, opt + 96 + index * 8)
                            for index in range(directory_count))
        require(not any(directories[4]) and (directory_count < 15 or not any(directories[14])),
                f"{path}: certificate tables and CLR images are unsupported")

        sections = []
        end = 0
        for index in range(count):
            offset = opt + opt_size + 40 * index
            section_name = data[offset:offset + 8].split(b"\0", 1)[0].decode("ascii")
            size, rva, raw_size, raw_offset = struct.unpack_from("<4I", data, offset + 8)
            size = size or raw_size
            require(size and rva >= max(end, PAGE_SIZE) and rva % PAGE_SIZE == 0
                    and rva + size <= image_size and raw_offset + raw_size <= len(data),
                    f"{path}: invalid section {section_name}")
            content = bytearray(size)
            length = min(raw_size, size)
            content[:length] = data[raw_offset:raw_offset + length]
            sections.append(Section(section_name, rva, u32(data, offset + 36), content))
            end = align_up(rva + size)
        module = cls(name, len(data), machine, flags, timestamp, preferred, image_size,
                     entry, version, u32(data, opt + 72), subsystem, directories, sections)
        require(module.section_at(entry & ~1, 2).flags & SECTION_EXECUTE,
                f"{path}: entry is outside executable code")
        return module

    def section_at(self, rva, size):
        for section in self.sections:
            if section.rva <= rva and rva + size <= section.rva + len(section.data):
                return section
        raise ValueError(f"{self.name}: address RVA 0x{rva:X} is outside its sections")

    def relocate(self):
        if all(section.address == self.preferred_base + section.rva for section in self.sections):
            return
        directory, length = self.directories[5]
        require(directory and length, f"{self.name}: missing base relocations")
        fixups = self.section_at(directory, length)
        start = directory - fixups.rva
        end = start + length
        cursor = start
        while cursor < end:
            page, block_size = struct.unpack_from("<II", fixups.data, cursor)
            require(block_size >= 8 and block_size % 2 == 0 and cursor + block_size <= end,
                    f"{self.name}: malformed relocation block")
            for offset in range(cursor + 8, cursor + block_size, 2):
                fixup = struct.unpack_from("<H", fixups.data, offset)[0]
                kind = fixup >> 12
                if kind == 0:
                    continue
                require(kind == 3, f"{self.name}: unsupported relocation type {kind}")
                rva = page + (fixup & 0xFFF)
                section = self.section_at(rva, 4)
                location = rva - section.rva
                target = u32(section.data, location) - self.preferred_base
                if target == 0:
                    address = self.base
                else:
                    destination = self.section_at(target, 1)
                    address = destination.address + target - destination.rva
                struct.pack_into("<I", section.data, location, address)
            cursor += block_size


class Rom:
    def __init__(self, start, limit):
        self.start = start
        self.limit = limit
        self.cursor = start
        self.records = []

    def add(self, address, data):
        require(data and self.start <= address < address + len(data) <= self.limit,
                f"ROM data at 0x{address:08X} exceeds the NK region")
        self.records.append((address, data))

    def reserve(self, length, alignment=4):
        address = align_up(self.cursor, alignment)
        self.cursor = address + length
        require(address < self.cursor <= self.limit, "Insufficient space in the NK region")
        return address

    def store(self, data, alignment=4):
        address = self.reserve(len(data), alignment)
        self.add(address, data)
        return address

    def encode(self, entry):
        records = sorted(self.records, key=lambda item: item[0])
        require(records[0][0] == self.start, "Missing ROM start record")
        base, data = records[-1]
        result = bytearray(BIN_HEADER.pack(MAGIC, self.start, base + len(data) - self.start))
        end = self.start
        for address, data in records:
            require(address >= end, f"Overlapping ROM record at 0x{address:08X}")
            result.extend(RECORD.pack(address, len(data), sum(data) & 0xFFFFFFFF))
            result.extend(data)
            end = address + len(data)
        result.extend(RECORD.pack(0, entry, 0))
        return result


def kernel_toc_location(kernel, map_path):
    data = map_path.read_text(encoding="ascii", errors="replace")
    timestamp = re.search(r"^\s*Timestamp is ([0-9a-f]+)\b", data, re.MULTILINE | re.IGNORECASE)
    symbol = re.search(r"^\s*[0-9a-f]+:[0-9a-f]+\s+pTOC\s+([0-9a-f]+)\b", data,
                       re.MULTILINE | re.IGNORECASE)
    require(timestamp and int(timestamp[1], 16) == kernel.timestamp and symbol,
            f"{map_path}: link map must match kern.exe and contain pTOC")
    rva = int(symbol[1], 16) - kernel.preferred_base
    section = kernel.section_at(rva, 4)
    offset = rva - section.rva
    require(u32(section.data, offset) == 0xFFFFFFFF, "Unexpected pTOC initializer in kern.exe")
    return section, offset


def build_image(manifest, map_path, fixed_modules=None, packed_files=None, *, splash=None):
    fixed = {} if fixed_modules is None else fixed_modules
    compressed_files = {} if packed_files is None else packed_files
    require("nk.exe" not in fixed, "The kernel needs its original link map")
    modules = [fixed[name] if name in fixed else Module.read(name, path, manifest.limit - manifest.start)
               for name, path in manifest.modules]
    kernel = modules[0]
    require(all(module.machine == kernel.machine for module in modules), "Mixed ARM PE machine types")
    require(not any(kernel.directories[1]), "The kernel must be statically linked")
    kernel_data = [section for section in kernel.sections if section.name == ".KDATA"]
    require(len(kernel_data) == 1, "The ARM kernel must contain one .KDATA section")
    pointer, pointer_offset = kernel_toc_location(kernel, map_path)
    rom = Rom(manifest.start, manifest.limit)
    rom.reserve(kernel.image_size)
    shared_fixed = [module for module in fixed.values() if module.flags & IMAGE_FILE_DLL
                    and PROCESS_SLOT_SIZE <= module.base < 2 * PROCESS_SLOT_SIZE]
    ro_limit = min((module.base for module in shared_fixed), default=2 * PROCESS_SLOT_SIZE)
    rw_limit = min((section.address for module in shared_fixed for section in module.sections
                    if section.flags & SECTION_WRITE and 0 < section.address < PROCESS_SLOT_SIZE),
                   default=PROCESS_SLOT_SIZE)
    toc_entries = []
    for module in modules:
        is_dll = bool(module.flags & IMAGE_FILE_DLL)
        is_fixed = module.name in fixed
        if module is kernel:
            module.base = manifest.start
        elif is_dll and not is_fixed:
            ro_limit = (ro_limit - module.image_size) & -ALLOCATION_GRANULARITY
            require(ro_limit >= PROCESS_SLOT_SIZE, "Shared DLL code exceeds its process slot")
            module.base = ro_limit
        elif not is_fixed:
            module.base = module.preferred_base
            require(module.base + module.image_size <= PROCESS_SLOT_SIZE,
                    f"{module.name}: executable exceeds its process slot")
        section_entries = []
        for section in module.sections:
            if not is_fixed:
                section.address = module.base + section.rva
            if not is_fixed and is_dll and section.flags & SECTION_WRITE:
                rw_limit -= align_up(len(section.data))
                require(rw_limit > PAGE_SIZE, "Writable DLL data exceeds its process slot")
                section.address = rw_limit
            payload = section.data if section.packed is None else section.packed
            flags = section.flags & ~SECTION_COMPRESSED
            if section.packed is not None:
                require(is_fixed and section.flags & SECTION_COMPRESSED and
                        0 < len(payload) < len(section.data), f"{module.name} has an invalid packed section")
                flags |= SECTION_COMPRESSED
            if module is kernel:
                if section is kernel_data[0]:
                    # CE reads the L1 table through a 64 KiB large-page alias.
                    section.address = rom.reserve(len(section.data), ALLOCATION_GRANULARITY)
                section.storage = section.address
                rom.add(section.storage, payload)
            else:
                alignment = 4 if flags & SECTION_COMPRESSED else PAGE_SIZE
                section.storage = rom.store(payload, alignment)
            section_entries.append(SECTION_ENTRY.pack(
                len(section.data), section.rva, len(payload), section.storage, section.address, flags))
        if not is_fixed:
            module.relocate()

        name_pointer = rom.store(module.name.encode("ascii") + b"\0")
        directories = tuple(value for entry in module.directories[:9] for value in entry)
        header = MODULE_HEADER.pack(
            len(module.sections), module.flags, module.entry, module.base, *module.version,
            module.stack_size, module.image_size, 0, 0, module.timestamp,
            *directories, module.subsystem,
        )
        header_pointer = rom.store(header)
        sections_pointer = rom.store(b"".join(section_entries))
        stamp = FILETIME_UNIX_EPOCH + module.timestamp * 10_000_000
        load_address = manifest.start if module is kernel else module.sections[0].storage
        toc_entries.append(MODULE_ENTRY.pack(
            ROM_FILE_ATTRIBUTES, stamp, module.file_size, name_pointer, header_pointer, sections_pointer,
            load_address,
        ))

    for name, path in manifest.files:
        attributes = ROM_FILE_ATTRIBUTES
        if name in compressed_files:
            content = compressed_files[name]
            size = path.stat().st_size
            require(0 < len(content) < size, f"{name} has invalid packed file data")
            storage = rom.store(content)
            attributes |= FILE_ATTRIBUTE_COMPRESSED
        else:
            content = path.read_bytes()
            size = len(content)
            storage = rom.store(content, PAGE_SIZE) if content else 0
        name_pointer = rom.store(name.encode("ascii") + b"\0")
        stamp = FILETIME_UNIX_EPOCH + path.stat().st_mtime_ns // 100
        toc_entries.append(FILE_ENTRY.pack(
            attributes, stamp, size, len(content), name_pointer, storage,
        ))

    if splash is not None:
        formats = {320 * 480 * 4: b"N72S", 256 * 4 + 320 * 480: b"N72P"}
        require(len(splash) in formats, "N72AP splash must be 320x480 BGRX or indexed")
        splash_address = rom.store(splash, PAGE_SIZE)
        rom.add(manifest.start + 0x50, struct.pack("<4sI", formats[len(splash)], splash_address))

    dll_first = ((ro_limit - PROCESS_SLOT_SIZE) & 0xFFFF0000) | (rw_limit >> 16)
    toc_address = rom.reserve(ROM_HEADER.size + sum(map(len, toc_entries)))
    header = ROM_HEADER.pack(
        dll_first, PROCESS_SLOT_SIZE, manifest.start, rom.cursor, len(modules),
        manifest.ram_start, manifest.ram_start, manifest.ram_end,
        0, 0, 0, 0, len(manifest.files), 1, manifest.fs_ram_percent, 0, 0, kernel.machine, 2, 0, 0, 0,
    )
    rom.add(toc_address, header)
    rom.add(toc_address + ROM_HEADER.size, b"".join(toc_entries))
    struct.pack_into("<I", pointer.data, pointer_offset, toc_address)
    entry = manifest.start + kernel.entry
    displacement = entry - (manifest.start + 8)
    require(displacement % 4 == 0 and -(1 << 25) <= displacement < (1 << 25),
            "The kernel entry needs an ARM branch from the start of the ROM")
    rom.add(manifest.start, struct.pack("<I", 0xEA000000 | ((displacement >> 2) & 0x00FFFFFF)))
    rom.add(manifest.start + 0x40, struct.pack("<4sI", b"ECEC", toc_address))
    rom.add(manifest.start + 0x48, struct.pack("<I", toc_address - manifest.start))
    return rom.encode(entry)


def decode_records(data):
    magic, base, length = BIN_HEADER.unpack_from(data)
    require(magic == MAGIC and 0 < length and base + length < (1 << 32), "Invalid B000FF header")
    limit = base + length
    cursor = BIN_HEADER.size
    end = base
    records = []
    while True:
        address, size, checksum = RECORD.unpack_from(data, cursor)
        cursor += RECORD.size
        if address == 0:
            require(checksum == 0 and cursor == len(data), "Invalid B000FF launch record")
            entry = size
            break
        require(size and end <= address and address + size <= limit and cursor + size <= len(data),
                f"Invalid B000FF record at 0x{address:08X}")
        payload = data[cursor:cursor + size]
        require(sum(payload) & 0xFFFFFFFF == checksum, f"Bad checksum at 0x{address:08X}")
        records.append((address, payload))
        end = address + size
        cursor += size
    require(records and records[0][0] == base and end == limit, "B000FF span does not match its records")
    return base, limit, entry, records


def verify_image(data):
    base, limit, entry, records = decode_records(data)

    def at(address, size):
        for start, payload in records:
            offset = address - start
            if 0 <= offset < len(payload) and 0 <= size <= len(payload) - offset:
                return payload[offset:offset + size]
        raise ValueError(f"ROM pointer 0x{address:08X} extends outside its data record")

    def name_at(address):
        name = bytearray()
        for step in range(256):
            character = at(address + step, 1)[0]
            if character == 0:
                require(name, "Empty ROM entry name")
                return name.decode("ascii")
            name.append(character)
        raise ValueError("Unterminated ROM entry name")

    branch = u32(at(base, 4), 0)
    displacement = ((branch & 0xFFFFFF) ^ 0x800000) - 0x800000
    require(branch >> 24 == 0xEA and base + 8 + displacement * 4 == entry,
            "ROM start branch does not target the launch entry")
    signature, toc = struct.unpack("<4sI", at(base + 0x40, 8))
    offset = u32(at(base + 0x48, 4), 0)
    require(signature == b"ECEC" and toc == base + offset, "Invalid CE ROM signature or table pointer")
    header = ROM_HEADER.unpack(at(toc, ROM_HEADER.size))
    require(header[2:4] == (base, limit) and header[4] > 0, "ROMHDR does not describe the image")
    require(header[5] <= header[6] < header[7] and header[7] % PAGE_SIZE == 0,
            "ROMHDR has an invalid RAM range")
    module_table = toc + ROM_HEADER.size
    modules = []
    for index in range(header[4]):
        row = at(module_table + index * MODULE_ENTRY.size, MODULE_ENTRY.size)
        _, _, _, name_ptr, e32_ptr, o32_ptr, _ = MODULE_ENTRY.unpack(row)
        modules.append(name_at(name_ptr))
        e32 = MODULE_HEADER.unpack(at(e32_ptr, MODULE_HEADER.size))
        section_count, _, entry_rva, load_base = e32[:4]
        require(section_count > 0, f"{modules[-1]} has no sections")
        resource_rva, resource_size = e32[15:17]
        resource_only = (entry_rva == 0 and load_base == RESOURCE_IMAGE_BASE
                         and e32[1] & IMAGE_FILE_DLL and resource_size > 0)
        resource_section = False
        launch_section = False
        for section in SECTION_ENTRY.iter_unpack(at(o32_ptr, SECTION_ENTRY.size * section_count)):
            size, rva, stored, source, destination, flags = section
            if flags & SECTION_COMPRESSED:
                require(index > 0 and 0 < stored < size,
                        f"{modules[-1]} has an invalid compressed section")
            else:
                require(size == stored > 0, f"{modules[-1]} has an invalid uncompressed section")
            at(source, stored)
            if resource_only:
                require(destination == 0 and not flags & (SECTION_EXECUTE | SECTION_WRITE),
                        f"{modules[-1]} has an invalid resource-only section")
                resource_section |= rva <= resource_rva and resource_rva + resource_size <= rva + size
            if rva <= (entry_rva & ~1) < rva + size and flags & SECTION_EXECUTE:
                launch_section = True
                if index == 0:
                    require(destination + entry_rva - rva == entry and source == destination,
                            "Kernel section address conflicts with the launch record")
        require(launch_section or resource_section, f"{modules[-1]} has no entry point or resource section")
        if index == 0:
            require(modules[-1] == "nk.exe" and entry == load_base + entry_rva,
                    "Launch record does not select the kernel entry")
    require({"coredll.dll", "filesys.exe"} <= set(modules), "ROM is missing required modules")
    file_table = module_table + header[4] * MODULE_ENTRY.size
    names = list(modules)
    for index in range(header[12]):
        row = at(file_table + index * FILE_ENTRY.size, FILE_ENTRY.size)
        attributes, _, size, stored, name_ptr, source = FILE_ENTRY.unpack(row)
        name = name_at(name_ptr)
        if attributes & FILE_ATTRIBUTE_COMPRESSED:
            require(0 < stored < size, f"{name} has an invalid compressed file size")
        else:
            require(size == stored, f"{name} has an invalid uncompressed file size")
        if stored:
            at(source, stored)
        else:
            require(source == 0, f"{name} has an invalid empty file pointer")
        names.append(name)
    require(len(names) == len({name.casefold() for name in names}), "ROM has duplicate entry names")
    return base, limit, entry, toc, len(records), modules


def write_image(path, data):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(data)
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def flatten_image(data):
    base, limit, _, records = decode_records(data)
    image = bytearray(limit - base)
    for address, payload in records:
        offset = address - base
        image[offset:offset + len(payload)] = payload
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bib", nargs="?", type=Path,
                        default=Path(__file__).with_name("build") / "rom-test" / "ce.bib")
    parser.add_argument("-o", "--output", type=Path, help="default: NK.bin next to ce.bib")
    parser.add_argument("--flat-output", type=Path, metavar="NK.NB0",
                        help="also write a flat ROM, with unused space zero-filled")
    parser.add_argument("--kernel-map", type=Path, help="link map matching kern.exe")
    parser.add_argument("--verify", type=Path, metavar="NK.BIN", help="verify a ROM produced by this script")
    args = parser.parse_args()
    try:
        inputs = []
        if args.verify:
            path = args.verify
            data = path.read_bytes()
        else:
            manifest = Manifest.read(args.bib)
            map_path = args.kernel_map or manifest.modules[0][1].with_suffix(".map")
            if not args.kernel_map and not map_path.is_file():
                map_path = map_path.parent.parent / map_path.name
            path = args.output or args.bib.with_name("NK.bin")
            inputs = [args.bib, map_path, *(source for _, source in (*manifest.modules, *manifest.files))]
            require(path.resolve() not in {item.resolve() for item in inputs},
                    "The output path overlaps an input")
            data = build_image(manifest, map_path)
        base, limit, entry, toc, count, names = verify_image(data)
        if args.flat_output:
            require(args.flat_output.resolve() not in {item.resolve() for item in (*inputs, path)},
                    "The flat output path overlaps the BIN or one of its inputs")
        if not args.verify:
            write_image(path, data)
        if args.flat_output:
            flat = flatten_image(data)
            write_image(args.flat_output, flat)
            print(f"{args.flat_output}  ({len(flat):,} flat bytes)")
        print(f"{path}  ({len(data):,} bytes)")
        print(f"B000FF: 0x{base:08X} to 0x{limit - 1:08X}, {count} checksummed records")
        print(f"Launch: 0x{entry:08X}  ROMHDR: 0x{toc:08X}  Modules: {', '.join(names)}")
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"make_nk_bin.py: {error}\n")


if __name__ == "__main__":
    main()
