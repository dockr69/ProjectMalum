"""malum-vk/bench/mc_bench, the load shaped like Minecraft, over Lavapipe (macOS; needs the Vulkan headers of a Mesa
tree, glslang's SPIR-V already in the tree, and MALUM_LVP_ICD: a libvulkan_lvp.dylib)."""
import os
import pathlib
import re
import shutil
import subprocess
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
MESA_INCLUDE = pathlib.Path(os.environ.get("MESA_INCLUDE", pathlib.Path.home() / "Downloads/mesa-pin/include"))
ICD = os.environ.get("MALUM_LVP_ICD", "")

needs = pytest.mark.skipif(sys.platform != "darwin" or not shutil.which("clang") or not MESA_INCLUDE.is_dir()
                           or not os.path.isfile(ICD), reason="needs macOS, clang, Mesa headers and MALUM_LVP_ICD")


@pytest.fixture(scope="module")
def bench(tmp_path_factory):
    out = tmp_path_factory.mktemp("mc") / "mc_bench"
    subprocess.run(["sh", str(ROOT / "malum-vk/bench/build_mc_bench.sh"), str(out)], check=True,
                   env={**os.environ, "MESA_INCLUDE": str(MESA_INCLUDE)})
    return out


def run(bench, *args):
    return subprocess.run([str(bench), ICD, "--size", "640x360", "--load", "light", "--distance", "3", *args],
                          capture_output=True, text=True, timeout=120)


@needs
@pytest.mark.parametrize("draws", ["direct", "indirect"])
def test_frames_read_back_right(bench, draws):
    r = run(bench, "--frames", "12", "--draws", draws, "--check-every", "3")
    assert r.returncode == 0, r.stdout + r.stderr
    assert re.search(r"checks: [4-9] read-backs, 0 wrong", r.stdout), r.stdout
    assert "GPU ms" in r.stdout and "CPU ms" in r.stdout and re.search(r"world\s+[0-9.]+", r.stdout)


@needs
def test_direct_and_indirect_draw_the_same(bench):
    r = run(bench, "--verify")
    assert r.returncode == 0, r.stdout + r.stderr
    assert "direct and indirect: the same picture" in r.stdout


@needs
def test_split_times_the_layers(bench):
    r = run(bench, "--frames", "6", "--split")
    assert r.returncode == 0, r.stdout + r.stderr
    for stage in ("upload", "solid", "cutout", "translucent", "post"):
        assert re.search(rf"\b{stage}\s+[0-9.]+", r.stdout), r.stdout


@needs
def test_a_broken_picture_is_noticed(bench):
    r = run(bench, "--frames", "4", "--break-probes")
    assert r.returncode == 1 and "wrong" in r.stdout, r.stdout + r.stderr


windowed = pytest.mark.skipif(os.environ.get("MALUM_WINDOW_TESTS") != "1",
                              reason="opens windows on this Mac's screen: MALUM_WINDOW_TESTS=1")


@needs
@windowed
def test_a_window_is_checked_on_the_screen(bench):
    r = run(bench, "--frames", "8", "--window")
    assert r.returncode == 0, r.stdout + r.stderr
    assert "window's own picture: shows the frames" in r.stdout, r.stdout
    assert re.search(r"screen: (verified|not verified on screen)", r.stdout), r.stdout


@needs
@windowed
def test_frames_that_never_reach_the_screen_fail(bench):
    r = run(bench, "--frames", "8", "--window", "--hide-window")
    assert r.returncode == 1 and "screen: NOT ON SCREEN" in r.stdout, r.stdout + r.stderr
