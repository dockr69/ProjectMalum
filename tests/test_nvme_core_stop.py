"""nvme_core.cpp must not give up memory that a controller which did not stop may still write to."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


def cut(source, start, end="\n}\n"):
    """The text from start up to and including the next end."""
    at = source.index(start)
    return source[at:source.index(end, at) + len(end)]


class TestNvmeCoreStop(unittest.TestCase):
    def test_controller_not_stopped(self):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        nvme = (KEXT / "nvme_core.cpp").read_text()
        internal = (KEXT / "nvme_core_internal.hpp").read_text()
        functions = [
            "bool wait_csts_ready(",
            "bool stop_controller(",
            "bool enable_controller_and_create_ioq(",
            "bool nvme_recover_controller_locked(",
            "bool ready_for_io_locked(",
            "bool submit_io_cmd_locked(",
            "void discard_driver(",
        ]
        constants = re.findall(r"^inline constexpr uint\d+_t k(?:Reg|Admin|Io)\w+ = .*\n", internal, re.M)
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "nvme_core_stop_consts.inc").write_text("".join(constants))
            (Path(tmp) / "nvme_core_stop_types.inc").write_text(cut(internal, "struct alignas(64) NvmeSqe {", "\n};\n"))
            (Path(tmp) / "nvme_core_stop.inc").write_text("".join(cut(nvme, f) for f in functions))
            exe = Path(tmp) / "nvme_core_stop_driver"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                 "-Wno-unused-const-variable", "-I", tmp, TESTS / "nvme_core_stop_driver.cpp", "-o", exe],
                check=True,
            )
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
