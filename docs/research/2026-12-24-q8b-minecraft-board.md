# Minecraft on the board: the package and what to do

`malum-gl/make_board_package.sh <work directory> [libraries]` makes `malum-mc.tar.gz`: Eclipse Temurin 25 for arm64
(the free OpenJDK build, checksum pinned), Malum's Vulkan libraries, `bin/java` (the Java a launcher is given),
`selftest.sh`, `mc_bench`, `gpu_bench`. No game files, no account data, nothing that logs in. Not run on the board.

## The official launcher cannot run there

Mojang's macOS launcher is x86_64 only, checked on 2026-12-24: `Minecraft.dmg` (bootstrap 2.1.3) and the
`launcher-core-ado` of Mojang's own launcher manifest both hold x86_64 binaries. The board has no Rosetta. A newer
arm64 launcher was not found.

Java itself is not the obstacle: the arm64 Java 25 is signed for JIT and for loading other libraries, and the
self-test passes on an Apple Mac. On the board it is untried.

**Instead: Prism Launcher** (free, open source, not from Mojang), 12.0.0, universal with arm64. It signs in to the
Microsoft account itself and needs a bought game. Whether to use it is the user's decision.

## Steps

On the Mac:

1. `malum-gl/make_board_package.sh build/board-package build/gl-final/out`
2. Copy it over (`B=~/Downloads/radxa-dragon-q8b/tools/b.sh`):
   `cat build/board-package/malum-mc.tar.gz | $B 'tar -C /Users/malum -xzf - && chown -R malum /Users/malum/malum-mc'`
3. `$B 'launchctl asuser 501 sudo -u malum /Users/malum/malum-mc/selftest.sh'`
   Expected: `java -version`, `PASS jit`, `mc_bench` ends with `PASS`.

On the board, by the user:

4. Download `PrismLauncher-macOS-12.0.0.zip` from <https://prismlauncher.org> (SHA-256
   `b39642404030a6200d3b064a5975a47c3dc32bc863e13554c46149a79d6b808b`), unpack, move to Applications, open.
5. Add the Microsoft account in Prism.
6. Make an instance of release 26.4.1, without mods.
7. Instance settings, Java: set the Java executable to `/Users/malum/malum-mc/bin/java`. Nothing else is needed: the
   script adds the two settings for Vulkan itself.
8. Start the game once, to the title screen, then close it.
9. `$B 'launchctl asuser 501 sudo -u malum /Users/malum/malum-mc/selftest.sh "/Users/malum/Library/Application Support/PrismLauncher"'`
   Expected besides: `PASS vulkan` with `Turnip Adreno`.
10. In the game's video settings choose the Vulkan graphics API, render distance 8, VSync on. Raise from there.

If it fails, the launcher's log of the instance says where. It contains the account's token: do not pass it on as it
is.

## Unknown until tried

- Java on this kernel (JIT memory on a processor that is not Apple's): step 3 tells.
- Prism itself, its sign-in window and the network on this system.
- Whether Prism's LWJGL for 26.4.1 on arm64 macOS has the SDL3 bindings step 9 looks for.
- Mouse capture, keyboard, sound in the game.
- Features the game's Vulkan renderer may need beyond those checked
  (`2026-12-24-q8b-minecraft-start.md`), and its speed.

## A load test before the game

`mc_bench` (`malum-vk/bench`) is shaped like the game: chunk sections drawn one by one or indirectly, atlas with mip
levels, solid, alpha-tested and blended layers, uploads each frame, a full-screen pass, two frames in flight, pictures
read back and checked. It is C on Turnip: the GPU's side of a game, not Java's, and not the game's own shaders, chunk
building or memory use. Its GPU time is a floor for comparison, not a forecast.
