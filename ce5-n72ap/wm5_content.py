"""Stage the Pocket PC donor's program set, shell registry, and RAM files."""

import re

import pefile

from make_nk_bin import require


PROGRAMS = (
    "bubblebreaker.exe", "calc.exe", "calendar.exe", "clock.exe", "dlagent.exe",
    "fexplore.exe", "iexplore.exe", "mstsc40.exe", "notes.exe", "peghelp.exe",
    "pimg.exe", "poutlook.exe", "ppt.exe", "pword.exe", "pxl.exe", "repllog.exe",
    "shfind.exe", "solitare.exe", "tasks.exe", "tmail.exe", "wmplayer.exe",
)
# The shell and these applications also load modules by name at runtime.
SUPPORT_MODULES = (
    "bbres.dll", "browsres.dll", "calnot.exe", "calstore.dll", "calupd.exe",
    "cespell.dll", "commdlg.dll", "coreres.dll", "ctlpnl.exe", "gx.dll",
    "hotvoice.exe", "htmlnote.dll", "imagelib.dll", "inkobj.dll", "jscript.dll",
    "mlang.dll", "mmtimer.dll", "mp3dmod.dll", "msim.dll", "notify.dll",
    "officeres.dll", "pegcards.dll", "pimapi.dll", "pimdlg.dll", "pimgdll.dll",
    "pimstore.dll", "pimutil.dll", "pptres.dll", "pwwiff.dll", "pxlfile.dll",
    "quartz.dll", "riched20.dll", "riresdll.dll", "shutil.dll", "softkb.dll",
    "tmailutl.dll", "toolhelp.dll", "tpcutil.dll", "webview.dll", "wmadecoder.dll",
    "wmploc.dll", "wmpocx.dll", "wmvdecoder.dll",
)
REGISTRY_PREFIXES = (
    "[hkey_classes_root\\",
    r"[hkey_current_user\controlpanel\sip",
    r"[hkey_current_user\software\microsoft\shell",
    r"[hkey_current_user\software\microsoft\today",
    "[hkey_local_machine\\controlpanel\\",
    r"[hkey_local_machine\drivers\builtin\sip]",
    r"[hkey_local_machine\software\microsoft\inbox",
    r"[hkey_local_machine\software\microsoft\office",
    r"[hkey_local_machine\software\microsoft\shell",
    r"[hkey_local_machine\software\microsoft\spell check",
    r"[hkey_local_machine\software\microsoft\today",
)
# The CE 5.0 filesystem uses default.fdf. The board is provisioned in RAM.
BOOT_FILES = {"boot.hv", "default.hv", "user.hv", "coldinit.lnk"}
CREATE_DIRECTORY = re.compile(
    r'^(?:root|Directory\("[^"]*"\))\s*:-\s*(?:PermDir|Directory)\("[^"]*"\)$',
    re.I,
)
COPY_ROM_FILE = re.compile(
    r'^Directory\("([^"]*)"\)\s*:-\s*(?:PermFile|File)\("[^"]+",\s*"\\Windows\\([^"]+)"\)$',
    re.I,
)


def program_modules(shell, rom_entries, donor_files):
    names = dict.fromkeys((*shell, *PROGRAMS, *SUPPORT_MODULES))
    index = 0
    modules = list(names)
    while index < len(modules):
        name = modules[index]
        require(name in rom_entries and name in donor_files, f"Missing donor module {name}")
        image = pefile.PE(str(donor_files[name]), fast_load=True)
        image.parse_data_directories(directories=[1, 13])
        imports = (getattr(image, "DIRECTORY_ENTRY_IMPORT", []) +
                   getattr(image, "DIRECTORY_ENTRY_DELAY_IMPORT", []))
        dependencies = [item.dll.decode("ascii").lower() for item in imports]
        resource = f"{name}.0409.mui"
        if resource in rom_entries:
            dependencies.append(resource)
        if name.endswith(".dll"):
            dpi_resource = f"{name[:-4]}.96.dll"
            if dpi_resource in rom_entries:
                dependencies.append(dpi_resource)
        for dependency in dependencies:
            if dependency not in names:
                names[dependency] = None
                modules.append(dependency)
        index += 1
    return modules


def registry_settings(directory):
    fragments = sorted(directory.glob("*.reg")) or sorted(directory.glob("*.rgu"))
    require(fragments, f"Expected donor .reg or .rgu files in {directory}")
    sections = []
    for fragment in fragments:
        raw = fragment.read_bytes()
        encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "cp1252"
        text = raw.decode(encoding, errors="replace")
        blocks = re.split(r"(?m)^(?=\[-?HKEY_)", text, flags=re.IGNORECASE)
        sections.extend(block.strip() for block in blocks if block.lower().startswith(REGISTRY_PREFIXES))
    return "\n" + "\n\n".join(sections) + "\n"


def object_store(source, files, output):
    text = source.read_bytes().decode("utf-16le").lstrip("\ufeff")
    rules = []
    for line in text.splitlines():
        rule = line.strip().rstrip(";")
        if CREATE_DIRECTORY.fullmatch(rule):
            rules.append(rule)
        elif match := COPY_ROM_FILE.fullmatch(rule):
            directory, name = match.groups()
            # Keep the driver's calibrated touch and the iPod's normal USB startup.
            if directory.lower() != r"\windows\startup" and name.lower() in files:
                rules.append(rule)
    require(rules, f"No object-store entries in {source}")
    if "cc-arm.exe" in files:
        rules.extend((
            r'Directory("\Program Files"):-Directory("ClassiCube")',
            r'Directory("\Program Files\ClassiCube"):-File("CC-arm.exe","\Windows\cc-arm.exe")',
            r'Directory("\Windows\Start Menu\Programs\Games"):-File("ClassiCube.lnk","\Windows\ClassiCube.lnk")',
        ))
    output.write_bytes(("\r\n".join(rules) + "\r\n").encode("utf-16le"))


def today_wallpaper(source, output, size):
    from PIL import Image, ImageOps

    with Image.open(source) as wallpaper:
        frame = ImageOps.fit(wallpaper.convert("RGB"), size, method=Image.Resampling.LANCZOS)
        frame.save(output, format="GIF")


def boot_splash(source, portrait=False):
    from PIL import Image

    with Image.open(source) as artwork:
        require(artwork.size == (320, 320), "Unexpected Pocket PC splash dimensions")
        if portrait:
            require(artwork.mode == "P", "The portrait splash requires the Pocket PC color palette")
            frame = Image.new("P", (320, 480))
            frame.putpalette(artwork.getpalette())
            frame.paste(artwork.crop((0, 0, 320, 1)).resize((320, 80)), (0, 0))
            frame.paste(artwork, (0, 80))
            frame.paste(artwork.crop((0, 319, 320, 320)).resize((320, 80)), (0, 400))
            palette = bytes(frame.getpalette()).ljust(256 * 3, b"\0")
            colors = Image.frombytes("RGB", (256, 1), palette).tobytes("raw", "BGRX")
            return colors + frame.tobytes()

        artwork = artwork.convert("RGB")
        frame = Image.new("RGB", (480, 320))
        frame.paste(artwork.crop((0, 0, 1, 320)).resize((80, 320)), (0, 0))
        frame.paste(artwork, (80, 0))
        frame.paste(artwork.crop((319, 0, 320, 320)).resize((80, 320)), (400, 0))
        return frame.transpose(Image.Transpose.ROTATE_90).tobytes("raw", "BGRX")
