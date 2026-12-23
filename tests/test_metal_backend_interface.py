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
GPU_VA = ROOT / "malum-air2v3d/runtime/mf_gpu_va.h"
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
            for header in (MFCS, MFWS, GPU_VA):
                shutil.copy(header, work)
            for names in (("mfcs.h",), ("mfws.h",), ("mfcs.h", "mfws.h"), ("mfws.h", "mfcs.h")):
                source = "".join(f'#include "{name}"\n' for name in names)
                for language, width in (("c", ""), ("c++", ""), ("c", "-DMF_GPU_VA64"), ("c++", "-DMF_GPU_VA64")):
                    std = "c11" if language == "c" else "c++20"
                    with self.subTest(headers=names, language=language, width=width):
                        result = subprocess.run(
                            [cc, "-x", language, f"-std={std}", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                             *filter(None, [width]), "-I", work, "-"], input=source, capture_output=True, text=True)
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

    def test_addresses_are_not_cut_to_32_bits(self):
        # clang's -Wshorten-64-to-32 finds the implicit ones, but not a cast; V3D_VA marks what only the V3D runs
        cast = re.compile(r"\(uint32_t\)\s*(?:\w+->|out3?\[1\])(?:_?\w*[vV]a\b)?")
        address = re.compile(r"[vV]a\b|out3?\[1\]")
        narrow = re.compile(r"\buint32_t (?:\w+(?: = \w+)?, )*\*?\w*[vV]a\b(?! \*?\w)")
        for part in sorted(PLUGIN.glob("*.inc")):
            for line in found(narrow, part) + [x for x in found(cast, part) if address.search(x)]:
                self.assertIn("V3D_VA(", line)

    def test_the_vulkan_back_end_defines_the_whole_interface(self):
        code = "\n".join(p.read_text() for p in (ROOT / "malum-vk/backend").glob("mvk*.c"))
        text = re.sub(r"/\*.*?\*/", "", MFCS.read_text(), flags=re.S)
        names = set(re.findall(r"^[a-z][\w \*]*?\b(mf(?:cs|rp)_\w+)\(", text, flags=re.M))
        self.assertGreater(len(names), 80)
        missing = [n for n in sorted(names) if not re.search(rf"^[a-z][\w \*]*\b{n}\([^;]*?\{{", code, flags=re.M)]
        self.assertEqual(missing, [])

    def test_both_device_layers_have_the_same_functions(self):
        def names(path):
            text = code(path)
            return set(re.findall(r"\b(?:rv_gpu_\w+(?=\()|RV_GPU_(?!CALL|NO_|BAD_)[A-Z_]+|RvGpuCopy)", text))
        v3d = names(PLUGIN / "gpu_device.h")
        self.assertIn("rv_gpu_import_surface", v3d)
        self.assertEqual(v3d, names(ROOT / "malum-vk/plugin/gpu_device.h"))

    def test_copy_plans_above_4_gigabytes(self):
        cc = shutil.which("clang")
        if not cc:
            self.skipTest("no clang")
        source = """#include "transfer.h"
int main(void) {
    const uint64_t high = 1ull << 32;
    MalumTfuCopy c;
    /* 64 x 64 pixels that begin or end at 4 GB */
    const int above = malum_tfu_copy_plan((MalumTfuImage){(mf_gpu_va)(high + 4096), 0, 256},
                                          (MalumTfuImage){4096, 0, 256}, 64, 64, &c) && c.iia == high + 4096;
    const int last = malum_tfu_copy_plan((MalumTfuImage){(mf_gpu_va)(high - 16384), 0, 256},
                                         (MalumTfuImage){4096, 0, 256}, 64, 64, &c);
    const int across = malum_tfu_copy_plan((MalumTfuImage){(mf_gpu_va)(high - 16320), 0, 256},
                                           (MalumTfuImage){4096, 0, 256}, 64, 64, &c);
    return above | last << 1 | across << 2;
}
"""
        for flags, expected in (([], 2), (["-DMF_GPU_VA64"], 7)):
            with self.subTest(flags=flags), tempfile.TemporaryDirectory() as work:
                program = Path(work, "plan")
                subprocess.run([cc, "-x", "c", "-std=c11", *flags, "-I", ROOT / "malum-metal", "-", "-o", program],
                               input=source, text=True, check=True)
                self.assertEqual(subprocess.run([program]).returncode, expected)


if __name__ == "__main__":
    unittest.main()
