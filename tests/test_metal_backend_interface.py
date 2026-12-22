"""Check the cut between the Metal plug-in and its GPU back end (mfcs.h, mfws.h, plugin/gpu_device.h) on the host."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MFCS = ROOT / "malum-air2v3d/runtime/mfcs.h"
MFWS = ROOT / "malum-metal/compositor/mfws.h"
PLUGIN = ROOT / "malum-metal/plugin"

# Types, functions and packet names of the V3D back end (v3d/mfv3d.h, malum-kext/v3d_jobs.h)
V3D_NAMES = re.compile(
    r"\b(?:mf_(?:submit|job|bo|cl|surface|rt|device|backend|iokit|offline|tfu|csd)(?:_\w+)?|v3d\w*|V3D\w*"
    r"|(?:bcl|rcl|qpu|uif)_\w+|Malum(?:Tfu|Cl|Csd)\w*)\b"
)
KERNEL_CALL = re.compile(r"\bIOConnect(?:Call|Map|Unmap|Set|Trap)\w*\s*\(")
SELECTOR = re.compile(
    r"\bMALUM_(?:GPU_INFO|SET_CLOCKS|(?:CREATE|RELEASE|SYNC)_BUFFER|SUBMIT_\w+|IMPORT_SURFACE|FRAMEBUFFER_\w+"
    r"|WAIT_SEQNO|QUERY_QUEUE|(?:ACQUIRE|FLIP|DIRECT)_SCANOUT|ENABLE_DISPLAY_SWAPS"
    r"|REGISTER_SCANOUT_CONVERSION|QUIET_\w+)\b"
)


def code(path: Path) -> str:
    """The file without its comments; line numbers stay."""
    def blank(m: re.Match) -> str:
        return m[0] if m[0].startswith('"') else "\n" * m[0].count("\n") or " "

    return re.sub(r'"(?:\\.|[^"\\\n])*"|/\*.*?\*/|//[^\n]*', blank, path.read_text(), flags=re.S)


def found(pattern: re.Pattern, path: Path) -> list[str]:
    return [f"{path.name}:{n}: {line.strip()}" for n, line in enumerate(code(path).split("\n"), 1)
            if pattern.search(line) and not line.startswith("extern ")]


class TestMetalBackendInterface(unittest.TestCase):
    def test_headers_compile_alone(self):
        cc = shutil.which("clang") or shutil.which("clang++")
        if not cc:
            self.skipTest("no clang")
        with tempfile.TemporaryDirectory() as work:
            # copies, so that no header beside them can be found
            for header in (MFCS, MFWS):
                shutil.copy(header, work)
            for names in (("mfcs.h",), ("mfws.h",), ("mfcs.h", "mfws.h"), ("mfws.h", "mfcs.h")):
                source = "".join(f'#include "{name}"\n' for name in names)
                for language in ("c", "c++"):
                    std = "c11" if language == "c" else "c++20"
                    with self.subTest(headers=names, language=language):
                        result = subprocess.run(
                            [cc, "-x", language, f"-std={std}", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                             "-I", work, "-"], input=source, capture_output=True, text=True)
                        self.assertEqual(result.returncode, 0, result.stderr)

    def test_headers_name_no_v3d_types(self):
        for header in (MFCS, MFWS):
            self.assertEqual(found(V3D_NAMES, header), [])

    def test_plugin_calls_the_kernel_through_the_device_layer(self):
        parts = sorted(PLUGIN.glob("*.inc"))
        self.assertTrue(parts)
        for part in parts:
            for pattern in (KERNEL_CALL, SELECTOR, re.compile(r"\b(?:MalumTfuJob|malum_request|mf_iokit_\w+)\b")):
                self.assertEqual(found(pattern, part), [])


if __name__ == "__main__":
    unittest.main()
