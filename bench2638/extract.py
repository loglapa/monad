"""Extract only code and calldata from the pinned EVM benchmark fixtures."""
import json
import sys
from pathlib import Path

source, target = map(Path, sys.argv[1:])
target.mkdir(exist_ok=True)
files = sorted(source.glob("*.json"))
assert len(files) == 8
for path in files:
    case, = json.loads(path.read_text()).values()
    tx = case["transaction"]
    code = bytes.fromhex(case["pre"][tx["to"]]["code"][2:])
    assert 0 < len(code) <= 24576
    (target / path.stem).write_text(code.hex())
    for index, data in enumerate(tx["data"]):
        (target / f"{path.stem}.{index}.input").write_text(bytes.fromhex(data[2:]).hex())
