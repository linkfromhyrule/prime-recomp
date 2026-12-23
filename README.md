# Prime Recomp

Metroid Prime Trilogy (Wii, NTSC-U) running as native ARM64 code on Android, made on the device from your own disc.

The app reads the game code from your disc image, translates it into native code once (about 20 minutes the first time), and
then runs it on top of Dolphin and PrimeHack: Dolphin still does the graphics, sound and the rest of the Wii, PrimeHack adds the
shooter-style aiming and Prime-specific fixes. No PC is needed after installing the app.

**Not made or endorsed by Nintendo or Retro Studios. No game files come with the app or this repository: you need your own disc.**

**Version 0.1 is an early test version.** All three games start and are playable on the author's device, but nobody has played any of them from
start to finish with it yet. Save at the save stations, keep more than one save file, and expect bugs.

## What you need
- **An AYN Thor.** The app is built and tested on it: the bottom screen shows a live map, and the controls and button prompts are
  the Thor's. Similar ARM64 handhelds (e.g. AYN Odin) should work, without the map if there is no second screen. Android 10 or
  later, ARM64 only.
- **Your own Metroid Prime Trilogy disc, NTSC-U (game ID R3ME01)**, as a disc image: dumped from your own disc with a Wii and a
  dumping tool (ISO, WBFS, RVZ and the other formats Dolphin reads). PAL and Japanese discs are not supported. A modified disc
  (mod, randomizer) is allowed after a warning, but the map and controls are made for the original.
- **About 1 GB of free storage** for the translated code, plus the app itself.

## First start
1. Open the app and choose your disc image.
2. The app checks the disc and prepares all three games. Keep it open; if it is stopped, it continues from there next time. After
   some app updates it prepares the games again.
3. Pick a game and play. Settings (resolution, HD textures, music, controls) are on the start screen.

HD texture packs and button-prompt packs are not part of the app (they are third-party downloads); with them in the app's
`Load/Textures/R3M` folder and HD textures on, they are used as in PrimeHack.

## How it works
- `runner/translator/`: finds the functions of each executable (four DOLs and 165 RSO modules) and translates PowerPC to LLVM IR.
- `runner/`: the runtime (CPU state, memory access, a reference interpreter for what is not translated) and the instruction
  semantics as LLVM bitcode.
- `dolphin/`: PrimeHack (github.com/shiiion/dolphin, commit `53f53e0f5bad27ad62a807cb93b136d84f68777f`), changed for this project in December
  2026; most changes are marked "Prime Recomp". It adds a CPU core that runs the translated code, compiled on the device with LLVM and
  cached, and the start screen, map and controls of the Android app. Compare the folder with that commit for the full list of changes.
- `tools/`: the PC-side prototype and test bench (a Python translator, a recorder of real function calls in Dolphin, and a replay
  runner that checks the translated code against them).

## Building
Built on Windows 11 with Git Bash; other systems are untested. You need Git, Python 3, Node 22 or later, Java 17 (`JAVA_HOME`), and Edge or
Chrome (`PHR_BROWSER`), which draws the start screen's pictures once.
1. Clone into a short path (Windows path limits), with the submodules: `git clone --recursive <this repository> C:/pr`
2. Put the tools into `dl/` (or a folder named in `PHR_DL`):
   - `dl/android-sdk`: the Android SDK with platform 36, build tools 36.0.0, CMake 3.31.6 and NDK 29.0.14206865
   - `dl/llvm`: LLVM 23.1.7 for Windows; `dl/llvm-project-23.1.7.src.tar.xz`: its source. Both are from the official LLVM release.
3. `runner/build_llvm_android.sh` builds LLVM for ARM64 Android into `dl/llvm-android`.
4. `PHR_ONLINE=1 tools/android_build.sh` makes the debug APK, `PHR_ONLINE=1 tools/android_build.sh :app:assembleRelease` the release APK
   (unsigned: sign it with your own key and `apksigner`). `PHR_ONLINE=1` lets Gradle download what it needs; leave it out afterwards.

The released app also holds `Sys/PrimeRecomp/mp1_listgen.txt`, `mp2_listgen.txt` and `mp3_listgen.txt`: lists of the engine's graphics settings,
which prepare shaders ahead of time. They were measured from the running games and are not in this repository. Without them the app works, but
shaders are made while you play, so there are more short hitches in new places. `tools/shaders/` holds the scripts that made them.

Those scripts, the ones in `tools/harness/` and `tools/recomp/`, and the PC test programs in `runner/` are the author's own workbench: some have
fixed paths (`C:/phr`) or need files made from a disc. Comments that name `notes/` mean development notes that are not published.

## License
GPL version 2 or later, like Dolphin and PrimeHack (see `LICENSE`). The app also contains LLVM (Apache License 2.0 with LLVM
Exceptions) and the Oxanium font (SIL Open Font License 1.1); their license texts are in `licenses/` and in the app under
About > Licenses.
