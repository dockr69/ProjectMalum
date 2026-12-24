"""malum-gl/board-package: the Java a launcher is given, and the self-test's choice of jars, over a fake Java."""
import pathlib
import shutil
import subprocess
import sys

import pytest

PACKAGE = pathlib.Path(__file__).resolve().parents[1] / "malum-gl/board-package"

FAKE = '#!/bin/sh\necho "vk=$SDL_VULKAN_LIBRARY"\nfor a in "$@"; do echo "arg=$a"; done\n'

pytestmark = pytest.mark.skipif(sys.platform == "win32" or not shutil.which("sh"), reason="needs a POSIX shell")


@pytest.fixture
def package(tmp_path):
    root = tmp_path / "with a space"
    for name in ("bin/java", "selftest.sh"):
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(PACKAGE / pathlib.Path(name).name, target)
        target.chmod(0o755)
    java = root / "jre/Contents/Home/bin/java"
    java.parent.mkdir(parents=True)
    java.write_text(FAKE)
    java.chmod(0o755)
    return root


def test_java_passes_the_launchers_arguments_on(package, tmp_path):
    before = sorted(p for p in tmp_path.rglob("*"))
    r = subprocess.run([str(package / "bin/java"), "-cp", "a b.jar", "Main", "--accessToken", "s e c"],
                       capture_output=True, text=True, check=True)
    lines = r.stdout.splitlines()
    library = f"{package}/lib/libvulkan.1.dylib"
    assert lines == [f"vk={library}", f"arg=-Dorg.lwjgl.vulkan.libname={library}", "arg=-cp", "arg=a b.jar",
                     "arg=Main", "arg=--accessToken", "arg=s e c"]
    assert sorted(p for p in tmp_path.rglob("*")) == before  # nothing written
    assert r.stderr == ""


def test_selftest_takes_the_jars_of_the_installation(package, tmp_path):
    game = tmp_path / "my game"
    for module in ("lwjgl", "lwjgl-sdl", "lwjgl-vulkan"):
        for version in ("3.3.3", "3.4.3-mojang"):
            folder = game / "libraries/org/lwjgl" / module / version
            folder.mkdir(parents=True)
            for kind in ("", "-natives-macos-arm64"):
                (folder / f"{module}-{version}{kind}.jar").write_text("")
    r = subprocess.run([str(package / "selftest.sh"), str(game)], capture_output=True, text=True, check=True)
    classpath = next(line for line in r.stdout.splitlines() if "lwjgl-sdl" in line)
    assert classpath.count(".jar") == 6 and "3.3.3" not in classpath


def test_selftest_says_when_there_are_no_jars(package, tmp_path):
    r = subprocess.run([str(package / "selftest.sh"), str(tmp_path)], capture_output=True, text=True)
    assert r.returncode != 0 and "no LWJGL with SDL3" in r.stdout + r.stderr
