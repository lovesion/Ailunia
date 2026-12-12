"""Link the same two-surface probe against two independently built zui archives."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def replace_one(args, suffix, new):
    index, = [i for i, word in enumerate(args) if word.endswith(suffix)]
    args[index] = str(new)


src = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("build", type=Path, help="baseline Meson build with surface_blur_region_test")
parser.add_argument("candidate", type=Path, help="separately built candidate libailunia_zui.a")
parser.add_argument("output", type=Path, help="new output directory")
args = parser.parse_args()
root = args.build.resolve(strict=True)
base, fixed = root / "libailunia_zui.a", args.candidate.resolve(strict=True)
if digest(base) == digest(fixed):
    parser.error("baseline and candidate libraries are identical")
build = args.output.resolve()
if build.exists():
    parser.error("select a new output directory")
build.mkdir()
os.environ.update(TMPDIR=str(build), CCACHE_DISABLE="1")
source = src / "path6-probe.cpp"
obj = build / "probe.o"
entries = json.loads((root / "compile_commands.json").read_text())
test = next(x for x in entries if x["file"].endswith("/tests/surface_blur_region_test.cpp"))
compile_args = shlex.split(test["command"])
for flag in ("-MF", "-MQ", "-MT"):
    if flag in compile_args:
        i = compile_args.index(flag)
        del compile_args[i:i + 2]
compile_args = [s for s in compile_args if s not in ("-MD", "-MMD")]
compile_args[compile_args.index("-o") + 1] = str(obj)
compile_args[compile_args.index("-c") + 1] = str(source)
subprocess.run(compile_args, cwd=root, check=True)
commands = subprocess.check_output(["ninja", "-t", "commands", "surface_blur_region_test"],
                                   cwd=root, text=True).splitlines()
template = shlex.split(commands[-1])
replace_one(template, "tests_surface_blur_region_test.cpp.o", obj)
before = {path: digest(path) for path in (base, fixed, source, obj, root / "ailunia")}
files = []
for label, library in (("base", base), ("fixed", fixed)):
    target = build / ("path6-" + label)
    line = template.copy()
    replace_one(line, "libailunia_zui.a", library)
    line[line.index("-o") + 1] = str(target)
    subprocess.run(line, cwd=root, check=True)
    files.append(target)
if digest(files[0]) == digest(files[1]) or any(digest(path) != sha for path, sha in before.items()):
    raise RuntimeError("identical executables or a build input changed")
for path in (*before, *files):
    print(digest(path), path)
