# Prime Recomp

Metroid Prime Trilogy (Wii, NTSC-U) running as native ARM64 code on Android, made on the device from your own disc.

The app reads the game code from your disc image, translates it into native code once (about 25 minutes on the AYN Thor), and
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
- **About 1.5 GB of free storage**, besides your disc image. Measured on the Thor after preparing and trying all three games: 1.1 GB (the app
  185 MB, the translated games 560 MB, saved shaders 345 MB; the shaders grow a little as you play). HD textures need much more, see below.

## First start
1. Install the APK, open the app and choose your disc image.
2. The app checks the disc and prepares all three games: about 25 minutes. Plug the device in and leave the screen on (the work pauses while it
   is off). If it is stopped, it continues from there next time. After some app updates it prepares the games again.
3. Pick a game and play. Settings (resolution, HD textures, music, controls) are on the start screen.

**The fan gets loud during the first couple of minutes of a game. That is normal.** The app then prepares the game's graphics (shaders) on all
processor cores while you already play. The fan calms down once that is done. New areas can bring a short burst again.

The bottom-screen map has four colour themes. Classic is the default; the in-game menu (Back button) changes it under "Map theme".

## HD textures and button icons
Both are optional, and neither comes with the app: the texture packs are other people's work, downloaded from their authors' pages.

**The game shows the original Wii button icons (Wii Remote and Nunchuk) until you install packs 1 and 2 and turn on HD textures.** From these two
packs the app draws icons for your own controller (R2, L2, A, ...). They follow your button settings.

| Pack | Author | What it does | Size | Where to get it |
|---|---|---|---|---|
| 1. HD Interface Textures (v1.7, PNG) | Terg500 | Sharp HUD, menus and texts. **Needed for the button icons** | about 160 MB | [Dolphin forums][interface], first post |
| 2. PrimeHack Controller Icons | jvook | Gamepad art. **Needed for the button icons** | about 1 MB | [same thread][interface], jvook's post of 13 January 2022 |
| 3. "Another" Metroid Prime HD Texture Pack | Venomalia | Sharper world textures, a download per game | about 9 GB download, 12 GB installed | [Dolphin forums][world], first post |

[interface]: https://forums.dolphin-emu.org/Thread-metroid-prime-trilogy-hd-interface-texture-pack
[world]: https://forums.dolphin-emu.org/Thread-another-metroid-prime-1-2-3-or-trilogy-hd-texture-pack-ai

### 1. Extract the downloads
The packs are archives (`.zip`, `.7z`) and must be extracted; the app can't read them as they are. A PC is easiest: right-click > Extract, or
[7-Zip](https://www.7-zip.org) for `.7z`. If a download comes in parts (`.7z.001`, `.7z.002`), put all parts in one folder and extract only the `.001`
file; 7-Zip finds the rest.

### 2. Put the extracted folders on the device
If you extracted them on a PC: connect the device by USB, choose file transfer on it, and copy the folders into its `Download` folder.

**Don't copy them from the PC straight into `Android/data/org.primerecomp.android`.** The copy seems to work, but Android then keeps the app from
reading those files, and nothing changes in the game.

### 3. Copy them into the app's folder, on the device
Open Prime Recomp once first, so that the folder exists. Then use Android's own **Files** app (most other file managers can't open this place):

1. Open `Download` and select the folders (hold the first one, tap the others).
2. Three-dot menu > **Copy to...**
3. Open the side menu (three lines, top left), scroll down and choose **Prime Recomp**, then `Load` > `Textures` > `R3M`.
4. Tap **Copy** and wait until the notification is gone. Packs 1 and 2 take about a minute.
5. Delete the folders in `Download`; they are no longer needed. Until then they take the space twice, so copy pack 3 one game at a time.

Copy folders, not archives. When you are done, `R3M` should look like this:

```
Load/Textures/R3M/
    0EXTRA - PrimeHack Controller Button Icons/    from pack 2
    1MAIN - HD Interface Pack/                     from pack 1
    1MAIN - HD Texts/                              from pack 1
    2HD - Prime 1/                                 from pack 3 (you choose this name)
    2HD - Prime 2/                                 from pack 3
    2HD - Prime 3/                                 from pack 3
```

- **Pack 1** has an `R3M` folder: copy what is **inside** it. Its `Extras` folder is optional.
- **Pack 2** has its `R3M` folder under `Load/Texture`: copy what is inside that one. Its `Config` folder is not needed.
- **Pack 3:** put the extracted folder of each game **inside `R3M`** and rename it as shown. This differs from the author's instructions on
  purpose: if a texture is in several packs, the first folder in alphabetical order wins, and with these names the sharp HUD and the button icons
  win over the world textures.
- Keep the words "Interface" and "Controller" in the names of the folders from packs 1 and 2: the app finds them by these words.

### 4. Turn them on
On the start screen: **Settings > HD textures: On**. Then start a game. If it was running, close it and start it again.

The app now makes one more folder in `R3M`, `0 - PrimeHackDS Button Prompts`, with the icons for your buttons. To have them drawn again, delete it.

### If something doesn't show
- **Still Wii buttons:** packs 1 and 2 must both be there, directly in `R3M` (not `R3M/R3M`), and HD textures must be on.
- **Still nothing:** open `R3M` in the Files app through **Prime Recomp** (step 3). If a folder looks empty there, it was copied from a PC straight into
  `Android/data`: delete it on the PC and copy it as described above.
- **A button you mapped as a combination** (such as L1 + Up) keeps its standard icon.
- **No HD world textures:** pack 3 needs a graphics chip that supports BC7 textures. The Thor's does.
- Leave "Prefetch Custom Textures" in the advanced settings off: pack 3 is far larger than the device's memory.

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

## Credits
- **PrimeHack** by shiiion and contributors, and the **Dolphin** emulator by the Dolphin team, which this is built on.
- **Terg500**, **jvook** and **Venomalia** for the texture packs above. They are not included.
- Written with [Claude Code](https://claude.com/claude-code), Anthropic's AI coding assistant, directed and tested on the device by linkfromhyrule.

## License
GPL version 2 or later, like Dolphin and PrimeHack (see `LICENSE`). The app also contains LLVM (Apache License 2.0 with LLVM
Exceptions) and the Oxanium font (SIL Open Font License 1.1); their license texts are in `licenses/` and in the app under
About > Licenses.
