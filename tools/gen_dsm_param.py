#!/usr/bin/env python3
"""Convert a MAX98390 DSM tuning file into src/dsm_param.h.

Two input formats are accepted:

  *.bin  The binary DSM parameter file used by the Linux max98390 driver and
         exported by MAX98390 DSM Sound Studio. Layout:

             bytes  0..1   start register, little endian
             bytes  2..3   payload length in bytes, little endian
             bytes  4..15  reserved
             bytes 16..    one 8-bit value per consecutive register

  *.txt  A plain list of register/value pairs, one per line. Values may be
         written as "0x2101 0x0C", "0x2101,0x0C" or "2101 0C". Comments
         starting with #, // or ; are ignored. Bare numbers are read as hex,
         because MAX98390 register dumps are hex by convention. A pasted C
         array such as "0x2101, 0xd0," is accepted too; lines without a pair
         are ignored.

  *.98390  A MAX98390 configuration/tuning export. Only the lines inside the
         [Control Registers] section are read; everything else is ignored.

Registers that the firmware owns (reset, PCM interface, gain, enables) are
dropped from the generated table so a full-device dump cannot overwrite the
CM108B I2S setup or turn the amp on mid-load. The skipped registers are
reported on the console.

The script runs automatically as a PlatformIO pre-build step. It looks for one
of dsm_param.bin, dsm_param.txt or dsm_param.98390 in the project root, then in
data/. Exactly one may exist: with more than one the build stops, because
silently picking one would leave the other tuning in effect. An export that
declares a production sample rate other than 48 kHz is reported, since the
firmware runs the PCM interface at 48 kHz.

If no file is found an empty header is generated and the firmware keeps the
DSP path disabled. Standalone use:

    python3 tools/gen_dsm_param.py [input] [-o output]
"""

from __future__ import annotations

import argparse
import re
import sys
from datetime import datetime
from pathlib import Path

HEADER_NAME = "dsm_param.h"
PAYLOAD_OFFSET = 16  # MAX98390_DSM_PAYLOAD_OFFSET
MAX_PARAM_SIZE = 1024  # MAX98390_DSM_PARAM_MAX_SIZE
MIN_PARAM_SIZE = 670  # MAX98390_DSM_PARAM_MIN_SIZE (Linux driver check)
MIN_REGISTER = 0x2000  # MAX98390_SOFTWARE_RESET
MIN_BLOB_REGISTER = 0x2011  # MAX98390_IRQ_CTRL (Linux blob lower bound)
MAX_REGISTER = 0x24FF  # MAX98390_R24FF_REV_ID
DSM_FIRST_REGISTER = 0x2101  # first DSP coefficient in a tuning blob
DSM_LAST_COEFFICIENT = 0x23AF  # last coefficient before DSM control regs
CONTROL_SECTION = "[Control Registers]"
INPUT_NAMES = (
    "dsm_param.bin",
    "dsm_param.txt",
    "dsm_param.98390",
    "mySpeakerTune_48kHz_reg_uC.txt",
)
EXPECTED_SAMPLE_RATE = "48kHz"
SAMPLE_RATE_RE = re.compile(r"Production_Sample_Rate\s*=\s*(\S+)", re.IGNORECASE)
REGISTER_LINE_RE = re.compile(r"^0x[0-9a-fA-F]{4}\s+0x[0-9a-fA-F]{2}\s*$")
CONTROL_SECTION_RE = re.compile(r"\[Control Registers\]", re.IGNORECASE)


class InputError(ValueError):
    """A problem with the chosen tuning file, reported without a traceback."""


# A token is either 0x-prefixed or a bare run of exactly 2 or 4 hex digits.
# The exact lengths keep words like "MAX98390_Control_Registers" from being
# mistaken for data.
TOKEN_RE = re.compile(r"0[xX][0-9a-fA-F]+|\b(?:[0-9a-fA-F]{2}|[0-9a-fA-F]{4})\b")
COMMENT_RE = re.compile(r"(//|#|;)")

# These are written by the firmware itself, in a fixed order and with values
# proven on this board. Taking them from a dump would break the I2S format,
# change the safe gain/volume, or enable the amp before loading finishes.
MANAGED_REGISTERS = {
    0x2000: "software reset",
    0x2012: "clock monitor config",
    0x201B: "PCM RX enable A",
    0x201C: "PCM RX enable B",
    0x2021: "PCM channel source",
    0x2024: "PCM mode / word length",
    0x2025: "PCM master/slave mode",
    0x2026: "PCM BCLK setup",
    0x2027: "PCM sample rate",
    0x203A: "AMP_EN",
    0x203B: "tone generator",
    0x203C: "speaker source select",
    0x203D: "speaker gain",
    0x2050: "power gate control",
    0x23BA: "DSM digital volume",
    0x23E1: "DSP_GLOBAL_EN",
    0x23FF: "GLOBAL_EN",
}


def parse_number(token: str) -> int:
    """Parse a dump token. Bare tokens are hex too, as dumps are hex."""
    return int(token, 16)


def parse_bin(data: bytes) -> list[tuple[int, int]]:
    if len(data) < PAYLOAD_OFFSET + 1:
        raise ValueError("file is too short to contain a DSM header")

    start = data[0] | (data[1] << 8)
    size = data[2] | (data[3] << 8)

    if size == 0:
        raise ValueError("payload length is zero")
    if size > MAX_PARAM_SIZE:
        raise ValueError(
            f"payload length {size} exceeds the {MAX_PARAM_SIZE}-byte maximum"
        )
    if start < MIN_BLOB_REGISTER:
        raise ValueError(
            f"start register 0x{start:04X} is below 0x{MIN_BLOB_REGISTER:04X}"
        )
    if start + size - 1 > MAX_REGISTER:
        raise ValueError(
            f"payload ends at 0x{start + size - 1:04X}, past 0x{MAX_REGISTER:04X}"
        )
    if len(data) < PAYLOAD_OFFSET + size:
        raise ValueError(
            f"file holds {len(data)} bytes but the header claims {size} "
            f"payload bytes after a {PAYLOAD_OFFSET}-byte header"
        )
    if len(data) < MIN_PARAM_SIZE:
        print(
            f"dsm_param: warning: {len(data)} bytes is below the Linux "
            f"driver minimum of {MIN_PARAM_SIZE}; loading anyway",
            file=sys.stderr,
        )

    return [(start + i, data[PAYLOAD_OFFSET + i]) for i in range(size)]


def parse_text(text: str) -> list[tuple[int, int]]:
    pairs: list[tuple[int, int]] = []

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = COMMENT_RE.split(raw, maxsplit=1)[0]
        tokens = TOKEN_RE.findall(line)
        if not tokens:
            continue
        if len(tokens) < 2:
            # A lone prefixed number is a broken data line; other prose is not.
            if any(t.lower().startswith("0x") for t in tokens):
                raise ValueError(
                    f"line {lineno}: expected '<register> <value>', got {raw.strip()!r}"
                )
            continue

        pairs.append(parse_pair(tokens, lineno, raw))

    if not pairs:
        raise ValueError("file contains no register/value pairs")

    return pairs


def parse_maxim_config(text: str) -> list[tuple[int, int]]:
    """Read the [Control Registers] block of a .98390 export."""
    pairs: list[tuple[int, int]] = []
    in_registers = False

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line[0] in ";#":
            continue
        if line.startswith("["):
            in_registers = line.lower().startswith("[control registers]")
            continue
        if not in_registers:
            continue

        tokens = TOKEN_RE.findall(COMMENT_RE.split(line, maxsplit=1)[0])
        if len(tokens) < 2:
            raise ValueError(
                f"line {lineno}: expected '<register> <value>', got {line!r}"
            )
        pairs.append(parse_pair(tokens, lineno, raw))

    if not pairs:
        raise ValueError("no registers found in [Control Registers]")
    return pairs


def parse_pair(tokens: list[str], lineno: int, raw: str) -> tuple[int, int]:
    try:
        reg = parse_number(tokens[0])
        val = parse_number(tokens[1])
    except ValueError:
        raise ValueError(f"line {lineno}: cannot parse {raw.strip()!r}") from None

    if not (MIN_REGISTER <= reg <= MAX_REGISTER):
        raise ValueError(
            f"line {lineno}: register 0x{reg:04X} is outside "
            f"0x{MIN_REGISTER:04X}..0x{MAX_REGISTER:04X}"
        )
    if not (0 <= val <= 0xFF):
        raise ValueError(f"line {lineno}: value 0x{val:X} does not fit in one byte")
    return reg, val


def parse_file(path: Path) -> list[tuple[int, int]]:
    data = path.read_bytes()
    if path.suffix.lower() == ".bin":
        return parse_bin(data)
    text = data.decode("utf-8", errors="replace")
    if CONTROL_SECTION.lower() in text.lower():
        return parse_maxim_config(text)
    return parse_text(text)


def drop_managed(
    pairs: list[tuple[int, int]],
) -> tuple[list[tuple[int, int]], list[int]]:
    kept: list[tuple[int, int]] = []
    skipped: list[int] = []
    for reg, val in pairs:
        if reg in MANAGED_REGISTERS:
            skipped.append(reg)
        else:
            kept.append((reg, val))
    return kept, skipped


def render_header(pairs: list[tuple[int, int]]) -> str:
    lines = [
        "// Auto-generated by tools/gen_dsm_param.py - do not edit by hand.",
        "// Source: dsm_param.bin, dsm_param.txt or dsm_param.98390.",
        "",
        "#pragma once",
        "",
    ]

    if not pairs:
        lines += [
            "#define DSM_PARAM_PRESENT 0",
            "#define DSM_PARAM_COUNT 0",
            "#define DSM_PARAM_START 0x0000",
            "",
        ]
        return "\n".join(lines)

    lines += [
        "#include <stdint.h>",
        "",
        "#define DSM_PARAM_PRESENT 1",
        f"#define DSM_PARAM_COUNT {len(pairs)}",
        f"#define DSM_PARAM_START 0x{pairs[0][0]:04X}",
        "",
        "struct DsmParam {",
        "  uint16_t reg;",
        "  uint8_t val;",
        "};",
        "",
        "static const DsmParam dsmParams[DSM_PARAM_COUNT] = {",
    ]

    for i in range(0, len(pairs), 8):
        chunk = ", ".join(
            f"{{0x{reg:04X}, 0x{val:02X}}}" for reg, val in pairs[i : i + 8]
        )
        lines.append(f"  {chunk},")

    lines += [
        "};",
        "",
    ]
    return "\n".join(lines)


def write_if_changed(path: Path, text: str) -> bool:
    try:
        if path.read_text(encoding="utf-8") == text:
            return False
    except FileNotFoundError:
        pass
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return True


def _looks_like_tuning(path: Path) -> bool:
    """True if a file is plausibly a MAX98390 tuning export."""
    suffix = path.suffix.lower()
    if suffix in (".98390", ".bin"):
        return True
    if suffix != ".txt":
        return False
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return False
    if re.search(r"\[Control Registers\]", text, re.IGNORECASE):
        return True
    hits = sum(1 for line in text.splitlines()
               if re.match(r"^0x[0-9a-fA-F]{4}\s+0x[0-9a-fA-F]{2}\s*$", line.strip()))
    return hits >= 5


def find_input(project_dir: Path) -> Path | None:
    """Return the single tuning file, or None. Refuse to guess between two."""
    found: list[Path] = []
    seen: set[Path] = set()

    for name in INPUT_NAMES:
        for folder in (project_dir, project_dir / "data"):
            candidate = folder / name
            if candidate.is_file() and candidate not in seen:
                found.append(candidate)
                seen.add(candidate)

    for folder in (project_dir, project_dir / "data"):
        if not folder.is_dir():
            continue
        for candidate in sorted(folder.iterdir()):
            if not candidate.is_file() or candidate in seen:
                continue
            if _looks_like_tuning(candidate):
                found.append(candidate)
                seen.add(candidate)

    if len(found) > 1:
        listing = "\n".join(
            f"  {path}  (modified {datetime.fromtimestamp(path.stat().st_mtime):%Y-%m-%d %H:%M})"
            for path in found
        )
        raise InputError(
            "more than one tuning file is present:\n"
            f"{listing}\n"
            "keep exactly one (rename or move the others out of the project "
            "root and data/) so the build cannot use the wrong tuning."
        )
    return found[0] if found else None


def declared_sample_rate(path: Path) -> str | None:
    """Read [Production Sample Rate] from a Sound Studio export, if present."""
    if path.suffix.lower() == ".bin":
        return None
    match = SAMPLE_RATE_RE.search(path.read_text(encoding="utf-8", errors="replace"))
    return match.group(1) if match else None


def is_expected_rate(rate: str) -> bool:
    normalised = rate.replace(" ", "").lower()
    return normalised in {"48khz", "48k", "48000", "48000hz", "48.0khz"}


def generate(input_path: Path | None, output_path: Path) -> int:
    pairs: list[tuple[int, int]] = []
    if input_path is not None:
        try:
            pairs = parse_file(input_path)
        except ValueError as exc:
            print(f"dsm_param: {input_path}: {exc}", file=sys.stderr)
            return 1

        rate = declared_sample_rate(input_path)
        if rate is not None and not is_expected_rate(rate):
            print(
                f"dsm_param: warning: {input_path.name} was tuned at {rate}, "
                f"but this firmware runs the PCM interface at "
                f"{EXPECTED_SAMPLE_RATE}; the DSM coefficients will not behave "
                f"as tuned",
                file=sys.stderr,
            )

        pairs, skipped = drop_managed(pairs)
        if skipped:
            names = ", ".join(f"0x{reg:04X}" for reg in sorted(set(skipped)))
            print(
                f"dsm_param: skipped {len(skipped)} firmware-managed write(s): {names}"
            )
        if not pairs:
            print(
                "dsm_param: no tunable registers left after filtering",
                file=sys.stderr,
            )
            return 1

        if not any(
            DSM_FIRST_REGISTER <= reg <= DSM_LAST_COEFFICIENT for reg, _ in pairs
        ):
            print(
                "dsm_param: warning: no DSM coefficients (0x2101..0x23AF) "
                "found; the DSP path would run without a speaker model",
                file=sys.stderr,
            )

    changed = write_if_changed(output_path, render_header(pairs))
    if input_path is None:
        print(
            "dsm_param: warning: no tuning file found (looked for "
            + ", ".join(INPUT_NAMES)
            + " in the project root and data/) - DSP path stays disabled",
            file=sys.stderr,
        )
    elif pairs:
        registers = f"0x{pairs[0][0]:04X}..0x{pairs[-1][0]:04X}"
        state = "updated" if changed else "up to date"
        print(
            f"dsm_param: {input_path.name}: {len(pairs)} registers "
            f"({registers}) -> {output_path} [{state}]"
        )
    return 0


def run_platformio(env) -> None:
    project_dir = Path(env["PROJECT_DIR"])
    try:
        input_path = find_input(project_dir)
    except InputError as exc:
        print(f"dsm_param: {exc}", file=sys.stderr)
        env.Exit(1)
        return
    output_path = project_dir / "src" / HEADER_NAME
    if generate(input_path, output_path) != 0:
        env.Exit(1)


def main(argv: list[str] | None = None) -> int:
    default_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "input",
        nargs="?",
        type=Path,
        help="tuning file (.bin or .txt); default: auto-detect in project",
    )
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        default=default_root / "src" / HEADER_NAME,
        help=f"generated header (default: src/{HEADER_NAME})",
    )
    args = parser.parse_args(argv)

    if args.input is None:
        try:
            args.input = find_input(default_root)
        except InputError as exc:
            print(f"dsm_param: {exc}", file=sys.stderr)
            return 1

    return generate(args.input, args.output)


try:  # PlatformIO injects Import() into the script globals.
    Import("env")  # type: ignore[undefined-name]
except NameError:
    env = None

if env is not None:
    run_platformio(env)
elif __name__ == "__main__":
    sys.exit(main())
