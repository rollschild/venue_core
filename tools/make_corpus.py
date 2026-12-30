"""Write the seed corpus of the fuzz target (docs/DESIGN.md §5.3).

Each seed file is one byte for the configuration, then a command log.
The output is the same on each run, byte for byte (blueprint F32).
The build runs this script (fuzz/CMakeLists.txt). The seeds are not in git.

    python3 tools/make_corpus.py --tools <venue_tools> --out <directory>
"""

import argparse
import random
import subprocess
import sys
from pathlib import Path

# Byte 0 of an input (fuzz/fuzz_venue.cpp): bit 0 starts in the auction, bit 1
# selects strictly_increasing IDs, bit 2 selects the collar [95, 105], bit 3
# selects a maximum quantity of 20.
CONFIGS = range(16)

# Hand logs. Prices are inside [95, 105] and IDs increase, so that each log is
# valid in each configuration.
HAND_LOGS = {
    "sweep": [
        "N,1,1,S,100,5,GTC",
        "N,2,2,S,101,5,GTC",
        "N,3,3,S,102,5,GTC",
        "N,4,4,B,102,12,GTC",
    ],
    "priority": [
        "N,1,1,B,100,5,GTC",
        "N,2,2,B,100,5,GTC",
        "N,3,3,B,100,5,GTC",
        "D,4,1,3",
        "R,5,2,4,100,5,GTC",
        "N,6,5,S,100,9,IOC",
        "C,7,4",
    ],
    "rejects": [
        "N,1,1,B,100,5,GTC",
        "N,2,1,B,100,5,GTC",
        "N,2,2,B,100,5,GTC",
        "N,3,2,B,0,5,GTC",
        "N,4,3,B,100,0,GTC",
        "C,5,99",
        "D,6,1,9",
        "R,7,99,100,100,5,GTC",
        "U,8,100",
    ],
    "crossing_replace": [
        "N,1,1,B,99,5,GTC",
        "N,2,2,S,101,5,GTC",
        "R,3,1,3,101,7,GTC",
        "N,4,4,S,101,2,IOC",
    ],
    "auction": [
        "N,1,1,B,101,5,GTC",
        "N,2,2,S,99,5,GTC",
        "N,3,3,B,100,4,GTC",
        "N,4,4,S,100,6,GTC",
        "U,5,100",
        "N,6,5,B,100,1,IOC",
    ],
}

# Lines for the parser: each error of SPEC §8.1, and the line ends of D11.
PARSER_LOG = (
    b"N,1,1,B,100,5,GTC\r\n"
    b"\r\n"
    b"C,1x,2\n"
    b"N,2,2,B,-5,5,GTC\n"
    b"C,3,1,9\n"
    b"D,4,1\n"
    b"N,5,3,X,100,5,GTC\n"
    b"N,6,4,B,100,5,FOK\n"
    b"N,7,5,B,99999999999999999999,5,GTC\n"
    b"R,8,1,6,100,5,GTC\r\r\n"
    b"\n"
    b"Q,1\n"
    b"C,9,1"
)

GEN_SEEDS = range(1, 5)
GEN_COUNT = 100
RANDOM_SEED = 20261229
RANDOM_SIZE = 2048


def text_log(lines: list[str], end: bytes) -> bytes:
    return b"".join(line.encode() + end for line in lines)


def gen_log(tools: str, seed: int) -> bytes:
    return subprocess.run(
        [tools, "gen", str(seed), str(GEN_COUNT)], check=True, capture_output=True
    ).stdout


def corpus(tools: str) -> dict[str, bytes]:
    """Return each seed file: its name and its bytes."""
    files: dict[str, bytes] = {}
    for name, lines in HAND_LOGS.items():
        for config in CONFIGS:
            files[f"{name}_c{config}"] = bytes([config]) + text_log(lines, b"\n")
    for config in CONFIGS:
        files[f"sweep_crlf_c{config}"] = bytes([config]) + text_log(
            HAND_LOGS["sweep"], b"\r\n"
        )
        files[f"parser_c{config}"] = bytes([config]) + PARSER_LOG
    for seed in GEN_SEEDS:
        log = gen_log(tools, seed)
        for config in range(4):
            files[f"gen{seed}_c{config}"] = bytes([config]) + log
    files["random"] = random.Random(RANDOM_SEED).randbytes(RANDOM_SIZE)
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description="Write the fuzz seed corpus.")
    parser.add_argument("--tools", required=True, help="the venue_tools binary")
    parser.add_argument("--out", required=True, type=Path, help="write it here")
    args = parser.parse_args()

    files = corpus(args.tools)
    args.out.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (args.out / name).write_bytes(data)
    print(f"make_corpus: {len(files)} files written to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
