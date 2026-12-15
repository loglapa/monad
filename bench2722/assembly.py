"""Summarize the out-of-line benchmark kernels in GNU objdump -drw output."""
import csv
import re
import sys
from pathlib import Path


SYMBOL = re.compile(r"^[0-9a-f]+ <(bench_[a-z0-9_]+)>:$")
INSTRUCTION = re.compile(
    r"^\s*[0-9a-f]+:\s+((?:[0-9a-f]{2} )*[0-9a-f]{2})\s+(\S.*)$"
)
VEC_REGISTER = re.compile(r"\b[xyz]mm[0-9]+\b")


def read_kernels(path):
    kernels = {}
    function = None
    for line in path.read_text().splitlines():
        if not line:
            function = None
        elif match := SYMBOL.fullmatch(line):
            function = match[1]
            kernels[function] = []
        elif function and (match := INSTRUCTION.fullmatch(line)):
            encoding, instruction = match.groups()
            kernels[function].append((encoding, " ".join(instruction.split())))
    if len(kernels) != 20 or not all(kernels.values()):
        raise ValueError(f"Expected 20 nonempty kernels in {path}")
    return kernels


def main(run):
    with (run / "assembly.csv").open("w") as output:
        writer = csv.writer(output)
        writer.writerow(
            ("variant", "kernel", "code_bytes", "instructions", "vector_register_instructions",
             "same_as_macro_on", "same_as_macro_off", "vector_register_mnemonics")
        )
        for compiler in ("gcc", "clang"):
            variants = ("macro-on", "macro-off", "no-loop", "no-slp", "no-vector")
            matrix = {
                variant: read_kernels(run / f"{compiler}-{variant}" / "kernels.asm")
                for variant in variants
            }
            for variant, kernels in matrix.items():
                for name, instructions in sorted(kernels.items()):
                    vec = [
                        insn.split()[0] for _, insn in instructions
                        if VEC_REGISTER.search(insn)
                    ]
                    writer.writerow((
                        f"{compiler}-{variant}", name,
                        sum(len(encoding.split()) for encoding, _ in instructions),
                        len(instructions), len(vec),
                        instructions == matrix["macro-on"][name],
                        instructions == matrix["macro-off"][name],
                        " ".join(sorted(set(vec))),
                    ))


if __name__ == "__main__":
    main(Path(sys.argv[1]))
