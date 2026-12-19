#!/usr/bin/env python3
"""
collect-bank.py

Reads a bank spec file, resolves note indices to lexicographically sorted files
within $HOME/loopo-banks/<stub>/loops, and copies them into a destination
directory renamed sequentially as x000.wav, x001.wav, etc.
"""

import argparse
import re
import shutil
import sys
from pathlib import Path

# Semitone offsets from C within an octave
BASE_NOTES = {
    "c": 0,
    "d": 2,
    "e": 4,
    "f": 5,
    "g": 7,
    "a": 9,
    "b": 11,
}

# Matches note letter (A-G, case-insensitive), optional accidental (# or b), and octave integer
NOTE_PATTERN = re.compile(r"^([a-gA-G])([#b]?)(-?\d+)$")


class CustomArgumentParser(argparse.ArgumentParser):
    """Forces exit code 1 with full help output on any argument parsing error."""
    def error(self, message: str) -> None:
        sys.stderr.write(f"Error: {message}\n\n")
        self.print_help(sys.stderr)
        sys.exit(1)


def parse_note_offset(note_str: str) -> int:
    """
    Converts a note string (e.g., 'c2', 'd#3', 'bb2') into a non-negative
    semitone offset where c2 == 0.
    """
    match = NOTE_PATTERN.match(note_str)
    if not match:
        raise ValueError(f"Invalid note format: '{note_str}'")

    note_char, accidental, octave_str = match.groups()
    semitone = BASE_NOTES[note_char.lower()]

    if accidental == "#":
        semitone += 1
    elif accidental == "b":
        semitone -= 1

    octave = int(octave_str)
    offset = (octave - 2) * 12 + semitone

    if offset < 0:
        raise ValueError(
            f"Note '{note_str}' resolves to negative offset {offset} (must be >= 0, i.e., >= c2)"
        )

    return offset


def get_sorted_dir_files(source_dir: Path) -> list[Path]:
    """
    Lists files in source_dir sorted alphabetically by filename (matching standard
    LC_ALL=C / ASCII lexicographical 'sort' order).
    """
    if not source_dir.is_dir():
        raise FileNotFoundError(f"Source directory does not exist: {source_dir}")

    entries = [p for p in source_dir.iterdir() if p.is_file()]
    entries.sort(key=lambda p: p.name)
    return entries


def resolve_spec_file(spec_path: Path, base_bank_dir: Path) -> list[Path]:
    """
    Parses the bank spec file and returns the ordered list of resolved source file paths.
    Ignores blank lines, lines starting with '#', and whitespace-preceded inline '#' comments.
    """
    if not spec_path.is_file():
        raise FileNotFoundError(f"Bank spec file not found: {spec_path}")

    resolved_files: list[Path] = []
    dir_cache: dict[str, list[Path]] = {}

    with spec_path.open("r", encoding="utf-8") as f:
        for line_num, raw_line in enumerate(f, start=1):
            stripped = raw_line.strip()
            if not stripped or stripped.startswith("#"):
                continue

            # Strip inline comments only when '#' is preceded by whitespace
            content = re.split(r"\s+#", stripped, maxsplit=1)[0].strip()
            if not content:
                continue

            parts = content.split()
            if len(parts) < 2:
                raise ValueError(
                    f"Line {line_num} in '{spec_path}' must contain a dir stub and at least one note: '{content}'"
                )

            dir_stub = parts[0]
            note_tokens = parts[1:]

            if dir_stub not in dir_cache:
                source_dir = base_bank_dir / dir_stub / "loops"
                dir_cache[dir_stub] = get_sorted_dir_files(source_dir)

            files_in_dir = dir_cache[dir_stub]

            for note in note_tokens:
                try:
                    offset = parse_note_offset(note)
                except ValueError as e:
                    raise ValueError(f"Line {line_num}: {e}") from e

                if offset >= len(files_in_dir):
                    raise IndexError(
                        f"Line {line_num}: Note '{note}' (offset {offset}) out of range for "
                        f"'{dir_stub}' (contains {len(files_in_dir)} files)"
                    )

                resolved_files.append(files_in_dir[offset])

    return resolved_files


def prepare_dest_dir(dest_dir: Path, dry_run: bool) -> None:
    """
    Ensures dest_dir is ready for output:
    - Creates dest_dir if it does not exist (unless dry_run).
    - If dest_dir exists and is non-empty, clears it ONLY if its directory name
      is 'loops' and it contains exclusively '.wav' files; otherwise errors out.
    """
    if not dest_dir.exists():
        if not dry_run:
            dest_dir.mkdir(parents=True, exist_ok=True)
        return

    if not dest_dir.is_dir():
        raise FileExistsError(f"Destination exists and is not a directory: {dest_dir}")

    entries = list(dest_dir.iterdir())
    if not entries:
        return

    resolved_name = dest_dir.resolve().name
    if resolved_name != "loops":
        raise FileExistsError(
            f"Destination directory '{dest_dir}' is not empty and is not named 'loops'"
        )

    non_wav_entries = [
        p.name for p in entries if not (p.is_file() and p.name.lower().endswith(".wav"))
    ]
    if non_wav_entries:
        raise FileExistsError(
            f"Refusing to clear '{dest_dir}': contains non-.wav items: {', '.join(non_wav_entries)}"
        )

    if not dry_run:
        for wav_file in entries:
            wav_file.unlink()


def main() -> None:
    parser = CustomArgumentParser(
        prog="collect-bank.py",
        description="Collect and rename audio loops based on a bank spec file.",
        usage="%(prog)s [-h] [-n] bank_spec dest_dir",
    )
    parser.add_argument(
        "bank_spec",
        type=Path,
        help="Path to the bank specification file",
    )
    parser.add_argument(
        "dest_dir",
        type=Path,
        help="Destination directory (must be empty, or named 'loops' containing only .wav files)",
    )
    parser.add_argument(
        "-n",
        "--dry-run",
        action="store_true",
        help="Print file mappings without creating, deleting, or copying anything",
    )

    try:
        args = parser.parse_args()
    except SystemExit as e:
        sys.exit(1 if e.code == 0 else e.code)

    base_bank_dir = Path.home() / "loopo-banks"

    try:
        # Resolve spec first so invalid specs fail before clearing any existing .wav files
        resolved_paths = resolve_spec_file(args.bank_spec, base_bank_dir)
        prepare_dest_dir(args.dest_dir, args.dry_run)

        if not resolved_paths:
            print("Warning: No entries found in bank spec file.", file=sys.stderr)
            return

        pad_width = max(3, len(str(len(resolved_paths) - 1)))

        for idx, src_path in enumerate(resolved_paths):
            dest_filename = f"x{idx:0{pad_width}d}.wav"
            dest_path = args.dest_dir / dest_filename

            print(f"{src_path} => {dest_path}")
            if not args.dry_run:
                shutil.copy2(src_path, dest_path)

    except (FileNotFoundError, FileExistsError, IndexError, ValueError, OSError) as err:
        print(f"Error: {err}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
