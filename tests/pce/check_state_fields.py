"""Save states: every field of the console's structures is either saved (runtime/pce/state.c) or in the lists of what is
not (tests/pce/state_tests.c: KEPT, SET). It compares the names in the headers, so it also notices a new field that
falls in the padding between two others, which state_tests cannot see.

Usage: python tests/pce/check_state_fields.py [PCERecomp folder]
Exit code 0 = every field accounted for.
"""
import re
import sys
from pathlib import Path

# structure: (header, function of state.c that saves it, name of its parameter there)
STRUCTS = {
    "HuC6280": ("cpu/huc6280.h", "io_cpu", "c"),
    "Pce": ("pce/pce.h", "io_pce", "p"),
    "Vce": ("pce/vce.h", "io_vce", "v"),
    "Vdc": ("pce/vdc.h", "io_vdc", "v"),
    "VdcSprite": ("pce/vdc.h", "io_sprite", "s"),
    "Psg": ("pce/psg.h", "io_psg", "p"),
    "PsgChannel": ("pce/psg.h", "io_channel", "c"),
    "CdRom": ("cd/cdrom.h", "io_cdrom", "cd"),
    "Scsi": ("cd/scsi.h", "io_scsi", "s"),
    "CdAudio": ("cd/cdaudio.h", "io_cdaudio", "a"),
    "Adpcm": ("cd/adpcm.h", "io_adpcm", "a"),
    "Hle": ("bios/hle.h", "io_hle", "h"),
}
# Structures inside others, each with a function of its own (io_section), and the BRAM (io_bram)
NESTED = {"Pce": {"cpu", "vce", "vdc", "psg"}, "CdRom": {"scsi", "audio", "adpcm", "bram"}}


def without_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)


def body(text, start):
    """The text between the first { after start and its }"""
    first = text.index("{", start)
    depth = 0
    for i in range(first, len(text)):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        if depth == 0:
            return text[first + 1:i]
    raise ValueError("unbalanced braces")


def fields(header, struct):
    names = []
    for decl in body(header, header.index(f"typedef struct {struct} {{")).split(";"):
        decl = decl.strip()
        if not decl:
            continue
        pointer = re.search(r"\(\s*\*\s*(\w+)\s*\)", decl)  # pointer to function
        if pointer:
            names.append(pointer.group(1))
            continue
        for part in re.sub(r"\[[^\]]*\]", "", decl).split(","):
            names.append(re.search(r"(\w+)\s*$", part).group(1))
    return names


def main():
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
    state = without_comments((root / "runtime/pce/state.c").read_text(encoding="utf-8"))
    tests = without_comments((root / "tests/pce/state_tests.c").read_text(encoding="utf-8"))
    errors, total = [], 0
    for struct, (path, function, param) in STRUCTS.items():
        names = fields(without_comments((root / "runtime" / path).read_text(encoding="utf-8")), struct)
        code = body(state, state.index(f"static void {function}(Io *io, "))
        saved = set(re.findall(rf"\b{param}->(\w+)", code)) | NESTED.get(struct, set())
        kept = set(re.findall(rf"\bKEPT\({struct}, (\w+)\)", tests))
        given = set(re.findall(rf"\bSET\({struct}, (\w+)\)", tests))
        total += len(names)
        for name in names:
            if name not in saved | kept | given:
                errors.append(f"{struct}.{name}: neither saved in state.c ({function}) nor listed in state_tests.c")
        for name in sorted((saved | kept | given) - set(names)):
            errors.append(f"{struct}.{name}: no such field in {path}")
        # buffer and index_buffer: only the part already drawn is saved
        for name in sorted(saved & kept - ({"buffer", "index_buffer"} if struct == "Vce" else set())):
            errors.append(f"{struct}.{name}: saved, but listed as kept")
    for e in errors:
        print(e)
    print(f"state_fields: {'FAILED' if errors else 'OK'} ({total} fields in {len(STRUCTS)} structures)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
