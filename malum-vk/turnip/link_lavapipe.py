#!/usr/bin/env python3
"""Compiles C sources with the flags Mesa compiled lvp_device.c with and links them with Lavapipe into a program.

link_lavapipe.py BUILD_DIR OUTPUT LLVM_INCLUDE_DIR [-I DIR | -DNAME]... SOURCE...
BUILD_DIR: Mesa's build of libvulkan_lvp. Objects go next to OUTPUT. A source ending in .o is linked as it is, one
ending in .m is compiled without Mesa's flags and with ARC."""
import json
import shlex
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TARGET = "src/gallium/targets/lavapipe/libvulkan_lvp.dylib"


def main():
    b, output, llvm, *rest = sys.argv[1:]
    include = []
    while rest[0].startswith("-"):
        n = 2 if rest[0] == "-I" else 1
        include += ["".join(rest[:n])]
        rest = rest[n:]
    commands = json.loads(Path(b, "compile_commands.json").read_text())
    cc = next(c for c in commands if c["file"].endswith("lavapipe/lvp_device.c"))
    flags = shlex.split(cc["command"])
    drop = set()
    for f in ("-o", "-c", "-MF", "-MQ"):
        if f in flags:
            drop |= {flags.index(f), flags.index(f) + 1}
    flags = [x for i, x in enumerate(flags) if i not in drop and x != "-MD"]
    # Mesa's own code warns with these flags, ours must not go unseen: the caller sees what -Wall says about it
    flags += ["-w", *include, "-I" + llvm, "-I" + b + "/../mesa/src/compiler/nir", "-I" + b + "/src/compiler/nir"]
    objects = Path(output + ".objects")
    objects.mkdir(exist_ok=True)

    def build(source):
        if source.endswith(".o"):
            return source
        o = str(objects / (Path(source).name + ".o"))
        if source.endswith(".m"):
            subprocess.run(["clang", "-fobjc-arc", "-O1", "-w", *include, "-c", source, "-o", o], check=True)
        else:
            subprocess.run(flags + ["-c", source, "-o", o], cwd=cc["directory"], check=True)
        return o

    with ThreadPoolExecutor() as pool:
        linked = list(pool.map(build, rest))
    lines = subprocess.run(["ninja", "-C", b, "-t", "commands", TARGET], check=True, capture_output=True,
                           text=True).stdout.splitlines()
    link = shlex.split(next(x for x in reversed(lines) if "-o " + TARGET + " " in x))
    link = [x for x in link if x != "-shared" and not x.startswith("-Wl,-install_name")]
    link[link.index("-o") + 1] = output
    link[1:1] = linked + ["-w"]
    subprocess.run(link + ["-framework", "Metal", "-framework", "Foundation", "-lc++"], cwd=b, check=True)


try:
    main()
except subprocess.CalledProcessError as e:
    sys.exit(f"{e.cmd[0]} failed with status {e.returncode}")  # it has said why
