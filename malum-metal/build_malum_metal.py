#!/usr/bin/env python3
"""Build a signed universal Metal plug-in."""
import argparse
import os
import platform
import sys
import hashlib
import subprocess
from pathlib import Path

from notices import RESOURCE, runtime_notices

PROJECT = Path(__file__).resolve().parents[1]
SRC_M = Path(__file__).with_name("MalumV3DMetal.m")
GRAPHICS = PROJECT / "malum-metal"
OUT = PROJECT / "build/graphics/out"
NAME = "MalumV3DMetal"
PRINCIPAL = "MalumV3DMTLDevice"
IDENTIFIER = "com.malum.MalumV3DMetal"
SCRATCH = Path(os.environ.get("MALUM_OUT_DIR", PROJECT / "build/malum-metal")).resolve()
WORK = PROJECT / "build/graphics" / NAME
CLANG = os.environ.get("MALUM_CLANG", "/opt/homebrew/opt/llvm/bin/clang")
LD64_LLD = os.environ.get("MALUM_LD64_LLD", "/opt/homebrew/opt/lld/bin/ld64.lld")
BUNDLE = SCRATCH / (NAME + ".bundle")
MFWS_LIBS = [OUT / "lib/libmfv3d.a", OUT / "lib/libmalum_mesa.a"]
MFCS_LIB = OUT / "lib/libair2nir.a"
MFCS_ZSTD = OUT / "obj/mfcs_zstd_stubs.o"
MFCS_LLVM_LIST = OUT / "llvm-static.libs"
LLVM_CONFIG = os.environ.get("LLVM_CONFIG", "/opt/homebrew/opt/llvm/bin/llvm-config")

INFO_PLIST = f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>{NAME}</string>
    <key>CFBundleIdentifier</key>
    <string>{IDENTIFIER}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>{NAME}</string>
    <key>CFBundlePackageType</key>
    <string>BNDL</string>
    <key>CFBundleShortVersionString</key>
    <string>2.0</string>
    <key>CFBundleVersion</key>
    <string>27</string>
    <key>NSPrincipalClass</key>
    <string>{PRINCIPAL}</string>
</dict>
</plist>
"""
INC = WORK / "inc"
TBD = WORK / "tbd"

MATH_H = """#pragma once
static inline float fabsf(float x) { return __builtin_fabsf(x); }
static inline float sqrtf(float x) { return __builtin_sqrtf(x); }
static inline float fminf(float a, float b) { return a < b ? a : b; }
static inline float fmaxf(float a, float b) { return a > b ? a : b; }
"""

TBDS = {
    "libobjc.A.tbd": """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/usr/lib/libobjc.A.dylib'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    symbols:
      - _objc_msgSend
      - _objc_msgSendSuper2
      - _objc_getClass
      - _class_getInstanceMethod
      - _method_getImplementation
      - _objc_alloc
      - _objc_alloc_init
      - _objc_retain
      - _objc_release
      - _objc_autorelease
      - _objc_autoreleasePoolPush
      - _objc_autoreleasePoolPop
      - _objc_autoreleaseReturnValue
      - _objc_retainAutoreleasedReturnValue
      - _objc_storeStrong
      - _objc_storeWeak
      - _objc_loadWeak
      - _objc_destroyWeak
      - _protocol_getName
      - _sel_getName
      - _object_getClassName
      - __objc_empty_cache
    objc-classes:
      - NSObject
...
""",
    "CoreFoundation.tbd": """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    symbols:
      - _CFRetain
      - _CFRelease
      - _CFEqual
      - _CFDictionaryGetValue
      - ___CFConstantStringClassReference
...
""",
    "Foundation.tbd": """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    symbols:
      - _NSLog
    objc-classes:
      - NSString
      - NSArray
      - NSDictionary
      - NSError
      - NSMethodSignature
      - NSInvocation
...
""",
    "IOSurface.tbd": """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    symbols:
      - _IOSurfaceGetID
      - _IOSurfaceGetSeed
      - _IOSurfaceIncrementUseCount
      - _IOSurfaceDecrementUseCount
      - _IOSurfaceCopyValue
      - _IOSurfaceCreate
      - _IOSurfaceGetPixelFormat
      - _IOSurfaceLock
      - _IOSurfaceUnlock
      - _IOSurfaceGetBaseAddress
      - _IOSurfaceGetWidth
      - _IOSurfaceGetHeight
      - _IOSurfaceGetBytesPerRow
      - _IOSurfaceGetAllocSize
      - _IOSurfaceGetPlaneCount
      - _IOSurfaceGetBaseAddressOfPlane
      - _IOSurfaceGetWidthOfPlane
      - _IOSurfaceGetHeightOfPlane
      - _IOSurfaceGetBytesPerRowOfPlane
      - _IOSurfaceGetBytesPerElementOfPlane
...
""",
    "Metal.tbd": """--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos, arm64e-macos ]
install-name: '/System/Library/Frameworks/Metal.framework/Versions/A/Metal'
exports:
  - targets: [ arm64-macos, arm64e-macos ]
    objc-classes:
      - _MTLDevice
      - _MTLObjectWithLabel
      - MTLTextureDescriptor
...
""",
}


def bundle_cdhash(arch: str) -> str:
    report = subprocess.run(
        ["/usr/bin/codesign", "-d", "--arch", arch, "-vvv", str(BUNDLE)],
        stderr=subprocess.PIPE, text=True, check=True).stderr
    hashes = [line[7:] for line in report.splitlines() if line.startswith("CDHash=")]
    if len(hashes) != 1 or len(hashes[0]) != 40 or len(bytes.fromhex(hashes[0])) != 20:
        raise ValueError(f"Invalid final {arch} CDHash")
    return hashes[0]


def build_slices(arm64: Path, binary: Path) -> None:
    # Each input comes from this build. Only the universal bundle is installed.
    adapter = WORK / "prepare-slice"
    source = SRC_M.parent / "packaging/slice.cpp"
    arm64e = WORK / "device.arm64e"
    subprocess.run(["xcrun", "clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    source, "-o", adapter], check=True)
    subprocess.run([adapter, arm64, arm64e], check=True)
    subprocess.run(["xcrun", "lipo", "-create", arm64, arm64e, "-output", binary], check=True)
    arches = subprocess.check_output(["xcrun", "lipo", "-archs", binary], text=True)
    if sorted(arches.split()) != ["arm64", "arm64e"]:
        raise ValueError(f"Unexpected Metal architectures: {arches.strip()}")


def missing_symbols(binary: Path) -> list[str]:
    """What nothing defines. Mesa's tables name every Vulkan function weakly, also those a driver does not have."""
    listing = subprocess.check_output(["xcrun", "nm", "-m", "-u", binary], text=True)
    return [line.split()[-3] for line in listing.splitlines()
            if line.endswith("(dynamically looked up)") and " weak " not in f" {line} "]


def compile_plugin(obj: Path, gpu: str = "v3d") -> None:
    """The plug-in's own code. gpu: whose device layer it gets, the V3D's or the Vulkan back end's (malum-vk)."""
    INC.mkdir(parents=True, exist_ok=True)
    TBD.mkdir(parents=True, exist_ok=True)
    (INC / "math.h").write_text(MATH_H)
    (INC / "string.h").write_text("""#pragma once
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int strcmp(const char *a, const char *b);
size_t strlen(const char *s);
""")
    (INC / "stdio.h").write_text("#pragma once\n")
    for name, body in TBDS.items():
        (TBD / name).write_text(body)

    res_dir = subprocess.check_output([CLANG, "-print-resource-dir"], text=True).strip()
    res_inc = f"{res_dir}/include"

    subprocess.run([
        CLANG, "-target", "arm64-apple-macos15.0", "-mcpu=cortex-a76", "-x", "objective-c",
        "-nostdinc", "-I", str(INC), "-I", str(SRC_M.parent), "-isystem", res_inc,
        "-I", str(SRC_M.parent / "freestanding"),
        "-I", str(OUT / "generated"),
        "-I", str(OUT / "mesa-build/src/broadcom/cle"),
        "-I", str(OUT.parent / "mesa/src"),
        "-O2", "-fno-stack-protector", "-fno-builtin",
        "-DMALUM_GRAPHICS_DIAGNOSTICS=" + os.environ.get("MALUM_GRAPHICS_DIAGNOSTICS", "0"),
        "-DMALUM_CPU_COMPOSITOR=" + os.environ.get("MALUM_CPU_COMPOSITOR", "1" if gpu == "vulkan" else "0"),
        *(["-DMALUM_GPU_VULKAN", "-DMF_GPU_VA64"] if gpu == "vulkan" else []),
        "-fobjc-runtime=macosx-15.0", "-fno-objc-arc", "-fobjc-weak",
        # LLVM 22+ emits objc_msgSend$sel / objc_msgSendClass$sel$cls stubs; lld can't
        # synthesize the class variant. Disable both to get plain objc_msgSend calls.
        "-fno-objc-msgsend-selector-stubs", "-fno-objc-msgsend-class-selector-stubs",
        "-I", str(GRAPHICS / "compositor"), "-I", str(PROJECT / "malum-air2v3d/runtime"),
        "-c", str(SRC_M), "-o", str(obj),
    ], check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--gpu", choices=("v3d", "vulkan"), default="v3d")
    parser.add_argument("--object", type=Path, help="only compile the plug-in's own code to this file")
    args = parser.parse_args()
    global SCRATCH, BUNDLE
    if args.gpu == "vulkan" and "MALUM_OUT_DIR" not in os.environ:  # the V3D's bundle has the same name
        SCRATCH = PROJECT / "build/malum-metal-vulkan"
        BUNDLE = SCRATCH / (NAME + ".bundle")
    if (sys.platform, platform.machine()) != ("darwin", "arm64"):
        raise SystemExit("MalumV3DMetal requires an Apple silicon Mac with Xcode. See malum-metal/README.md.")
    if any(c.isspace() for c in str(PROJECT)):
        raise SystemExit("Mesa compiler flags require a repository path without whitespace.")
    if args.object:
        return compile_plugin(args.object, args.gpu)
    inputs = Path(os.environ.get("MALUM_GRAPHICS_INPUTS", PROJECT / "build/downloads")).resolve()
    if not (inputs / "mesa-26.3.2.tar.xz").is_file():
        raise SystemExit(f"Missing {inputs}/mesa-26.3.2.tar.xz. See malum-metal/README.md.")
    if os.environ.get("MALUM_GRAPHICS_DIAGNOSTICS", "0") not in {"0", "1"}:
        raise SystemExit("MALUM_GRAPHICS_DIAGNOSTICS must be 0 or 1")
    env = dict(os.environ, MALUM_GRAPHICS_INPUTS=str(inputs))
    for script in ("mesa/build.sh", "build_graphics.sh"):
        subprocess.run(["bash", GRAPHICS / script], cwd=PROJECT, env=env, check=True)
    SCRATCH.mkdir(parents=True, exist_ok=True)
    obj = WORK / "device.arm64.o"
    arm64_bin = WORK / "device.arm64"
    compile_plugin(obj, args.gpu)
    # Mesa uses the SDK's libSystem and IOKit. Only emit stubs for the other dependencies.
    link_libs = [str(TBD / name) for name in TBDS]
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    rt = Path(subprocess.check_output(["xcrun", "clang", "-print-resource-dir"], text=True).strip())
    llvm_libdir = subprocess.check_output([LLVM_CONFIG, "--libdir"], text=True).strip()
    llvm = ["-L" + llvm_libdir] + MFCS_LLVM_LIST.read_text().split()
    if args.gpu == "vulkan":
        backend = WORK / "vulkan"
        print("[METAL] building the Vulkan back end with Turnip")
        subprocess.run(["bash", PROJECT / "malum-vk/plugin/build_backend.sh", backend], check=True)
        gpu_libs = (backend / "link.args").read_text().splitlines() + llvm
        system = ["-framework", "IOKit", "-framework", "IOSurface", "-dead_strip",
                  "-undefined", "dynamic_lookup"]
    else:
        print(f"[METAL] linking the AIR compute back end (mfcs, static LLVM from {llvm_libdir})")
        print(f"[METAL] linking the V3D back end from {GRAPHICS}")
        gpu_libs = [str(MFCS_LIB), str(MFCS_ZSTD)] + llvm + [str(p) for p in MFWS_LIBS]
        system = ["-framework", "IOKit"]
    link_libs = gpu_libs + link_libs + [
        "-syslibroot", sdk, *system, "-lexpat", "-lz", "-lc++", "-lSystem",
        str(rt / "lib" / "darwin" / "libclang_rt.osx.a")]
    subprocess.run([
        LD64_LLD, "-arch", "arm64", "-platform_version", "macos", "15.0", "15.0",
        "-fixup_chains", "-bundle", "-adhoc_codesign",
        # Nothing else is looked up in the bundle. With its C++ symbols exported, dyld merges the weak ones
        # with the application's, and an application with an LLVM of its own (Blender) mixes the two.
        "-exported_symbol", "_OBJC_CLASS_$_MalumV3DMTLDevice",
        str(obj),
        *link_libs, "-framework", "CoreFoundation",
        "-o", str(arm64_bin),
    ], check=True)

    if args.gpu == "vulkan":
        missing = missing_symbols(arm64_bin)
        if missing:
            raise SystemExit("[METAL] undefined: " + " ".join(missing))

    # Seal the final universal bundle, including Info.plist. A thin linker
    # signature does not cover bundle metadata. Export only the signed bytes.
    macos_dir = BUNDLE / "Contents" / "MacOS"
    macos_dir.mkdir(parents=True, exist_ok=True)
    (BUNDLE / "Contents" / "Info.plist").write_text(INFO_PLIST)
    notices = BUNDLE / RESOURCE
    notices.parent.mkdir(exist_ok=True)
    notices.write_bytes(runtime_notices())
    exe = macos_dir / NAME
    build_slices(arm64_bin, exe)
    exe.chmod(0o755)
    subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none",
                    str(BUNDLE)], check=True)
    subprocess.run(["/usr/bin/codesign", "--verify", "--strict", "--all-architectures",
                    str(BUNDLE)], check=True)
    cd_arm64 = bundle_cdhash("arm64")
    cd_arm64e = bundle_cdhash("arm64e")
    raw = exe.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    (SCRATCH / "CDHASHES.txt").write_text(f"arm64  {cd_arm64}\narm64e {cd_arm64e}\n")
    print(f"BUNDLE={BUNDLE}")
    print(f"OUT_SIZE={len(raw)}")
    print(f"OUT_SHA256={sha}")
    print(f"CDHASH_ARM64={cd_arm64}")
    print(f"CDHASH_ARM64E={cd_arm64e}")


if __name__ == "__main__":
    main()
