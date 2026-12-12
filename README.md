# WiiCompiled on Apple TV (tvOS)

An Apple TV port of [WiiCompiled](https://github.com/patchzyy/Wiicompiled), the native static
recompilation of Mario Kart Wii. It runs the **base game** as a native Apple TV app. It runs
on the **Apple TV HD** (A8, 2 GiB RAM) and on every **Apple TV 4K**.

As on every other platform, there is no Nintendo code or data in this repository. The game files
come from your own disc image. **A finished build contains your copy of the game: never share it or
upload it unencrypted.**

> [!NOTE]
> **Status.** The port is in daily use on an Apple TV HD and has been installed on a first-generation
> Apple TV 4K. On the HD (with its defaults: 30 fps races, the Wii's 640x528 picture, no shadows) a
> one-player race runs at about 29 of 30 fps and a two-player race at about 26. Apple TV 4K models get
> 60 fps races, shadows and a sharper picture by default (see [Apple TV 4K defaults](#apple-tv-4k-defaults));
> their speed has not been measured yet.

There are two ways to build:

- **[Full setup without a Mac](#full-setup-step-by-step-no-mac)** (recommended): GitHub builds the
  app, and a small server running Linux at home (a Raspberry Pi works) installs it on the Apple TV and keeps
  it signed. This is how the port is developed and tested.
- **[Building on a Mac](#building-on-a-mac)** with Xcode, if you have one.

## Full setup, step by step (no Mac)

Plan for about an hour of your own time, plus about 45 minutes of waiting for the first build and
up to half an hour for the first install.

### What you need

| | |
| --- | --- |
| **Your own disc image** | A clean PAL `RMCP01`, NTSC-U `RMCE01` or NTSC-J `RMCJ01` image you dumped yourself. |
| **A GitHub account** | And the [GitHub CLI](https://cli.github.com/) (`gh`), logged in with `gh auth login`. |
| **A server running Linux** | On the same network as the Apple TV: a Raspberry Pi 4 or 5 with Raspberry Pi OS, or any Debian/Ubuntu machine. It needs Docker, `git`, `python3`, `openssl` and about 10 GB of free space. It installs the app and renews its signature every week. |
| **An Apple ID for sideloading** | A free one works. Use a separate account, not your main one. |
| **An Apple TV** | Apple TV HD or any Apple TV 4K, on **tvOS 17 or later** (the network pairing below needs it). |
| **Something to play with** | A game controller (MFi, Xbox Wireless, DualShock 4 or DualSense, paired in the Apple TV's Bluetooth settings), or the **first-generation Siri Remote** (the black one with a glass touch surface), which works like a Wii Wheel. See [Controls](#controls). |

### 1. Make your own copy of this repository

Fork it on GitHub (or create a new repository and push this one to it). On a fork, open the
**Actions** tab once and enable workflows. Then clone it on the server:

```bash
gh repo clone <you>/<your repository> wiicompiled-tvos-src
cd wiicompiled-tvos-src
```

A public repository is fine and has unlimited build minutes: your game files only ever reach GitHub
encrypted (step 3). A private repository on the free plan only gets about 200 macOS build minutes a
month, which is not enough for a build.

### 2. Extract your disc

Download [nodtool](https://github.com/encounter/nod/releases) for your computer (for a Raspberry Pi,
the Linux ARM64 build) and extract the disc:

```bash
./nodtool extract /path/to/RMCP01.iso ~/mkw-extract
mkdir -p ~/wiicompiled-tvos
cp -R ~/mkw-extract/*/ ~/wiicompiled-tvos/DATA     # a folder holding files/ and sys/
ls ~/wiicompiled-tvos/DATA                          # should list: files  sys
```

### 3. Encrypt the game files and give GitHub the key

This packs `DATA` into AES-256 encrypted parts and creates a random key the first time:

```bash
bash Launcher/tvos/encrypt-game-data.sh ~/wiicompiled-tvos/DATA ~/wiicompiled-tvos/upload ~/wiicompiled-tvos/key.txt
gh release create game-data ~/wiicompiled-tvos/upload/mkw-data.tar.enc.part-* \
  --title "Encrypted game data" --notes "AES-256; key is the MKW_DATA_KEY secret"
gh secret set MKW_DATA_KEY --body "$(tr -d '\r\n' < ~/wiicompiled-tvos/key.txt)"
rm -rf ~/wiicompiled-tvos/upload
```

**Keep `key.txt` private and back it up.** Every build is encrypted with it, and anyone who has it
can decrypt everything you publish. Never commit it.

### 4. Build the app on GitHub

```bash
gh workflow run tvos.yml
gh run watch
```

The first build takes about 45 minutes. It publishes the app, encrypted with your key, as a release
named `tvos-<run number>`. The defaults build an app that runs on every Apple TV with the game files
inside it (about 2.7 GB). The [workflow options](#github-workflow-options) list the alternatives, for
example `-f cpu=apple-a10` for an app that only runs on an Apple TV 4K but uses its chip better.

### 5. Download and decrypt the app

```bash
bash Launcher/tvos/fetch-ipa.sh ~/wiicompiled-tvos/key.txt ~/wiicompiled-tvos
```

This writes `~/wiicompiled-tvos/WiiCompiled.ipa` (the newest `tvos-*` release; add a tag such as
`tvos-12` to pick another).

If the build finished but its **Publish** step failed with "Resource not accessible by integration"
(GitHub refuses this when the commit you built changes a workflow file), the encrypted app is still
kept with the run for 5 days. Download and decrypt it by hand:

```bash
gh run download <run id> -D ~/wiicompiled-tvos/run
find ~/wiicompiled-tvos/run -name 'WiiCompiled.ipa.enc.part-*' | sort | xargs cat \
  | openssl enc -d -aes-256-cbc -pbkdf2 -iter 200000 -md sha256 -pass file:"$HOME/wiicompiled-tvos/key.txt" \
  > ~/wiicompiled-tvos/WiiCompiled.ipa
rm -rf ~/wiicompiled-tvos/run
```

### 6. Install atvloadly and pair the Apple TV

[atvloadly](https://github.com/bitxeno/atvloadly) signs the app with your Apple ID, installs it over
the network and renews the signature before it expires. On the server:

```bash
sudo apt-get -y install avahi-daemon
sudo systemctl restart avahi-daemon
sudo docker run --security-opt seccomp:unconfined -d --name=atvloadly --restart=always -p 5533:80 \
  -v /etc/atvloadly:/data -v /var/run/dbus:/var/run/dbus -v /var/run/avahi-daemon:/var/run/avahi-daemon \
  bitxeno/atvloadly:latest
```

1. On the Apple TV, open **Settings > Remotes and Devices > Remote App and Devices** and leave that
   screen open.
2. On a computer or phone, open `http://<server address>:5533`. Click your Apple TV and
   enter the code it shows.
3. Add your sideloading Apple ID in atvloadly. Apple sends a verification code to that account's
   trusted devices; enter it promptly.

atvloadly has no password, so keep it on your home network only. If the Apple TV does not show up,
restart the Apple TV and try again, or see atvloadly's FAQ.

### 7. Install WiiCompiled

In atvloadly, open your Apple TV's install page, choose `~/wiicompiled-tvos/WiiCompiled.ipa` and
click **Install**. Sending 2.7 GB over Wi-Fi takes 10 to 30 minutes.

- **Close WiiCompiled before every install** (double-click the TV button and swipe it away): an
  install can wait for a long time while the game is open.
- A free Apple ID signs apps for 7 days. atvloadly renews them on its own, as long as the Linux
  computer and the Apple TV are on. A free Apple ID can keep at most 3 sideloaded apps active.
- After a tvOS update you may need to pair again (step 6).

### 8. First start

Open **WiiCompiled** from the Home screen.

- The first start shows "Compiling shaders" for a while. Later starts are faster.
- The first start after an install sometimes closes by itself. Just open it again.
- Its options appear in the Apple TV's **Settings > Apps > WiiCompiled** after this first start. See
  [Controls](#controls) for everything else, including the hidden in-game settings bar.
- To update later, repeat steps 4, 5 and 7. Your saves and settings stay.

### Optional: small updates (copy the game files once)

Every normal build carries the whole game, so each update sends 2.7 GB to the Apple TV. Instead, the
game files can be copied once into the app's data folder, where updates leave them alone. Builds
then shrink to about 35 MB and install in a few minutes.

1. Install [pymobiledevice3](https://github.com/doronz88/pymobiledevice3) on the server and
   pair it with the Apple TV (separately from atvloadly). Leave the Apple TV on **Settings > Remotes
   and Devices > Remote App and Devices** while you run `remote pair`, and enter the code it shows:
   ```bash
   python3 -m venv ~/pmd3 && ~/pmd3/bin/pip install pymobiledevice3
   ~/pmd3/bin/pymobiledevice3 remote pair
   ```
2. Start the tunnel it uses to reach the Apple TV, and leave it running (a `systemd` service is
   handy):
   ```bash
   sudo ~/pmd3/bin/pymobiledevice3 remote tunneld
   ```
3. In a second terminal, find the app's bundle identifier. atvloadly adds your team ID to it, for
   example `local.wiicompiled.tvos.ABCDE12345`:
   ```bash
   ~/pmd3/bin/pymobiledevice3 apps list --tunnel "" | grep -i wiicompiled
   ```
4. Close WiiCompiled on the Apple TV, then copy your `DATA` folder into the app (2.6 GB, a while):
   ```bash
   ~/pmd3/bin/pymobiledevice3 apps push --tunnel "" <bundle id> ~/wiicompiled-tvos/DATA /Library/Caches/WiiCompiled
   ```
   This creates `Library/Caches/WiiCompiled/DATA` in the app's container.
5. From now on build with the game files left out:
   ```bash
   gh workflow run tvos.yml -f game_data=separate
   ```
   When an app has no `DATA` folder of its own, it reads `Library/Caches/WiiCompiled/DATA` instead.

tvOS may delete an app's `Library/Caches` when the Apple TV runs very low on storage. If the game
then reports a disc read error, copy `DATA` again (step 4) or install a normal build.

The same tunnel lets you back up the game's data folder (saves, settings and logs) with
`pymobiledevice3 apps pull`; see [Where the app keeps its data](#where-the-app-keeps-its-data).

## Building on a Mac

### What you need

| Requirement | Notes |
| --- | --- |
| A Mac with **Xcode** (not just the Command Line Tools) | Install the **tvOS** platform: Xcode > Settings > Components. Xcode 15 or later; Xcode 16+ recommended. |
| CMake ≥ 3.25, Ninja, .NET 8 SDK | `brew install cmake ninja` and `brew install --cask dotnet-sdk@8` |
| `python3` and `git` | Both ship with Xcode. The first configure downloads Dawn, SDL3 and Dawn's dependencies, so it needs network access. |
| [nodtool](https://github.com/encounter/nod/releases) | Extracts your disc image, exactly as in [the macOS guide](docs/building-macos.md). |
| A clean **PAL `RMCP01`, NTSC-U `RMCE01` or NTSC-J `RMCJ01`** disc image you dumped yourself | Same hash-pinned releases as every other platform. |
| An Apple TV on **tvOS 15 or later**, paired with Xcode | Apple TV: Settings > Remotes and Devices > Remote App and Devices. Mac: Xcode > Window > Devices and Simulators > select the Apple TV > Pair. |
| An Apple ID in Xcode | A free Personal Team works, but its provisioning profiles expire after 7 days (re-sign and reinstall). A paid account lasts a year. |

About 20 GB of free disk space is needed during the build. The finished app is about as large as your
extracted `Assets/DATA` folder plus the game executable; the build warns if it exceeds tvOS's 4 GB
app size limit.

### 1. Get the source onto the Mac

Clone this repository with its `aurora-main` submodule, then apply the port's graphics-library patch
to the submodule:

```bash
git clone --recurse-submodules <this repository's URL> wiicompiled-tvos-src
cd wiicompiled-tvos-src
git -C aurora-main apply ../tvos-port-patches/aurora-tvos.patch
```

### 2. Create a provisioning profile (device builds only)

The app is signed with a development profile that covers its bundle identifier and your Apple TV.
The simplest way to get one is to let Xcode create it once:

1. In Xcode: File > New > Project > **tvOS** > **App**. Any name works.
2. Set **Team** to your Apple ID's team and **Bundle Identifier** to the identifier you will build
   with, for example `com.yourname.wiicompiled`.
3. Pick your Apple TV as the run destination and press Run once. Xcode registers the device and
   writes the profile to `~/Library/Developer/Xcode/UserData/Provisioning Profiles`.

The build script finds that profile automatically. It also picks the certificate in your keychain
that the profile names, so you normally pass only `--bundle-id`.

### 3. Build, sign and install

Find your Apple TV's identifier:

```bash
xcrun devicectl list devices
```

Then build and install (run the script through `bash`; the executable bit may not survive a copy):

```bash
bash Launcher/tvos/build-tvos.command \
  --game /path/to/RMCP01.iso \
  --nodtool ./nodtool \
  --bundle-id com.yourname.wiicompiled \
  --output-dir build-tvos/Products \
  --install --device "<your Apple TV identifier>" --launch
```

The first run translates the game and builds Dawn from source, so it takes a while. Later runs reuse
the translation and the native build. `--game`/`--nodtool` can be dropped once `Assets/` holds a
verified extraction.

Useful options (`--help` lists all of them):

| Option | Effect |
| --- | --- |
| `--cpu apple-a10` / `apple-a12` / `apple-a15` | Tune for Apple TV 4K (1st / 2nd / 3rd generation). The result **does not run on an Apple TV HD**. The default, `apple-a8`, runs on every Apple TV. |
| `--no-bundle-data` | Leave the game files out of the app (see [small updates](#optional-small-updates-copy-the-game-files-once)). |
| `--app-art DIR` | Add a home-screen icon and Top Shelf picture (see [below](#home-screen-icon-and-top-shelf)). |
| `--simulator` | Build for the Apple TV Simulator on an Apple Silicon Mac. It is ad-hoc signed, and `--install --launch` targets the booted simulator. The simulator renders on the Mac's GPU, so it is no stand-in for A8 performance or GPU limits. |
| `--provisioning-profile PATH`, `--sign-identity ID` | Choose the profile or certificate yourself. |
| `--no-sign` | Leave the app unsigned, for example to sign it with your own tooling. |
| `--deployment-target 17.0` | Raise the minimum tvOS version (default 15.0). |

`xcrun devicectl` needs Xcode 15+ and an Apple TV on tvOS 17 or later. On older tvOS versions, install
`build-tvos/Products/WiiCompiled.app` from Xcode's Devices and Simulators window (the **+** under
Installed Apps).

## GitHub workflow options

`.github/workflows/tvos.yml` runs on a GitHub-hosted Mac (Actions > **tvOS build** > Run workflow, or
`gh workflow run tvos.yml -f <option>=<value>`):

| Option | Values |
| --- | --- |
| `cpu` | `apple-a8` (default, every Apple TV), `apple-a10` (Apple TV 4K 1st generation and later), `apple-a12`, `apple-a15`. |
| `game_data` | `bundled` (default, the game files inside the app) or `separate` (see [small updates](#optional-small-updates-copy-the-game-files-once)). |
| `pgo` | `off` (default), `generate` or `use`, for [profile-guided optimization](#how-the-port-works). `use` needs `.profraw` files on a `pgo-data` release; `pgo_profiles` picks which. |
| `translated_slp`, `thin_lto` | Experimental compiler options (see [How the port works](#how-the-port-works)). |

Things to know:
- GitHub's Macs are small (3 cores, 7 GB of RAM) and a job may run at most 6 hours.
- Only one tvOS build runs at a time; a second one waits.
- Your game data is decrypted only on the build machine, and the app is encrypted again before it
  is published. Releases and run artifacts hold nothing readable without your key.

## Apple TV 4K defaults

The app checks which Apple TV it runs on (`runtime/include/platform/host_device.h`). The Apple TV
HD gets the cuts it needs: 30 fps races, no shadows or particle effects, the Wii's 640x528 picture and 4x
texture filtering. Every Apple TV 4K races at the console's 60 fps with shadows, particle effects, a 1.5x
picture (960x792) and full texture filtering. These are only defaults: a
value chosen in Settings > Apps > WiiCompiled or in the settings bar is saved and wins. The startup log names the choice
(`deviceTier=appletv-4k`), and `MKW_DEVICE_TIER=hd` or `=4k` forces it. For the best code on a 4K
only, build with `cpu=apple-a10` (first generation and later).

## Home-screen icon and Top Shelf

The repository has no Apple TV artwork, so a build without your own pictures has a blank icon. Put
PNG files with these exact names in one folder:

| Files | Size | What it is |
| --- | --- | --- |
| `icon-1x-back.png`, `icon-1x-front.png` (and optionally `icon-1x-middle.png`) | 400x240 | The home-screen icon. tvOS stacks the layers and moves them apart when the icon is highlighted, so put the background in `back` and what should stand out in `front`. Front and middle layers need transparency. |
| `icon-2x-back.png`, `icon-2x-front.png` (and optionally `icon-2x-middle.png`) | 800x480 | The same layers at twice the size. |
| `topshelf-1x.png`, `topshelf-2x.png` | 1920x720, 3840x1440 | The banner above the top row when the app is highlighted there. |
| `topshelf-wide-1x.png`, `topshelf-wide-2x.png` | 2320x720, 4640x1440 | The same banner for wide Top Shelf layouts. |

On a Mac, pass that folder with `--app-art DIR` to `build-tvos.command`. For the GitHub build, encrypt
it with your key and add it to the `game-data` release; every later build picks it up:

```bash
tar -C /path/to/art-folder -cf - . \
  | openssl enc -aes-256-cbc -pbkdf2 -iter 200000 -md sha256 -salt -pass file:"$HOME/wiicompiled-tvos/key.txt" \
  > ~/wiicompiled-tvos/tvos-art.tar.enc
gh release upload game-data ~/wiicompiled-tvos/tvos-art.tar.enc --clobber
```

The home screen can take a few minutes after an install to show a new Top Shelf picture. Use only
pictures you are allowed to use; they end up inside the app, never in the repository.

## Controls

- **Playing:** a controller is mapped to the GameCube controller, exactly as on desktop builds.
  Mapping, rumble and the other options live in the settings bar.
- **Settings app:** the main options (resolution, 30 fps races, shadows, particle effects, Siri
  Remote steering sensitivity) are in the Apple TV's **Settings > Apps > WiiCompiled**
  (`runtime/resources/tvos/Settings.bundle`, `src/platform/tvos/settings_app_tvos.cpp`). A value
  changed there is written to Config.toml the next time the game starts; the page always shows
  what the game uses, including changes made in the settings bar.
- **Settings bar** (the desktop's F10), for everything else: hold the Siri Remote's touch surface
  down and press **Play/Pause** twice. Move with the D-pad or the remote's arrows, confirm with
  **A** or **Select**, go back with **B** or **Menu**; **Play/Pause** or **Menu** closes it. A
  controller's **View / Share / Create** button opens and closes it too. The game's input is paused while the bar is open.
- **Siri Remote Menu** during play opens the exit prompt (the desktop's Escape), except with a
  first-generation remote (below), where Menu is the game's Back. The **TV** button returns to
  the Home screen as usual.
- The Siri Remote never takes a player slot as a game controller. Its arrows and Select reach the settings bar.
- **First-generation Siri Remote** (the black one with a glass touch surface, which has motion
  sensors; later remotes have none) also plays the game, as a player of its own: player 1 when no
  controller is connected, otherwise the next free player (with one controller it is player 2), so
  a controller and the remote can race each other. Its player is only chosen outside races.
  - **Menus:** swipe to move (one step per swipe), click to select (A), Menu to go back (B).
  - Swipes are recognized by tvOS itself, as in the Apple TV's own menus, so hold the remote
    upright to swipe.
  - **Races:** hold it sideways like a Wii Remote in a Wii Wheel (face toward you or tilted back)
    and **click once to take the wheel** (a remote lying on its side never takes over). It then
    drives its player however far you turn it, until you pause or the race ends:

    | Remote | In the race |
    | --- | --- |
    | Tilt it like a wheel | Steer |
    | (nothing) | Accelerate, held automatically once the race has started (not during the countdown, where it would burn out) |
    | Click the touch surface | Brake / reverse |
    | Play/Pause | Use item; tilt the face up to throw back, down to throw forward |
    | Rest a finger on the touch surface | Hop / drift |
    | Shake | Trick off a ramp, or a wheelie on a bike |
    | Menu | Pause |

    After pausing, the remote works the pause menu (swipe, click to choose, Menu to resume);
    hold it sideways and click again to drive. After the finish line it is back in menu mode.
  - **Steering sensitivity** (settings bar > Controller settings > Siri Remote, 1 to 10, saved as
    `siri_remote_steering` under `[controller]`): how far you turn the remote for full lock, 100 - 5
    x level degrees. The default 6 is 70 degrees; 9 is the old fixed 55 degrees. It applies at
    once, also mid-race (pause with Menu, then open the settings bar), or at the next launch when
    chosen in Settings > Apps > WiiCompiled.
  - `MKW_SIRI_REMOTE=0` in the launch environment turns this off; `MKW_SIRI_REMOTE_LOCK` (degrees
    of tilt for full lock, 10 to 120, read at launch; a valid value replaces the sensitivity level
    for that launch), `MKW_SIRI_REMOTE_DEADZONE` (default 5), `MKW_SIRI_REMOTE_SHAKE` (g, default 1.3) and `MKW_SIRI_REMOTE_INVERT=1` tune it
    (`runtime/src/platform/tvos/siri_remote_wheel_tvos.cpp`).
  - **Wii Remote mode** (experimental): `siri_remote = "wiimote"` under `[controller]` in
    Config.toml (or `MKW_SIRI_REMOTE=wiimote`) makes the remote a virtual Wii Remote on the game's
    own Bluetooth stack instead of player 1's GameCube controller. Held upright it points: tilt it
    up and down to move the pointer vertically, twist it left and right to move it sideways (or
    turn it, when the remote reports a gyroscope); click = A, Menu = B, swipe = +Control Pad.
    Held sideways with the touch surface on the left (or right; it is turned round for the game)
    it is a Wii Wheel: the game steers and does tricks from its own motion sensing, 2 is held
    once the race has started, click = 1 (brake), a finger on the surface = B (drift), Play/Pause
    = +Control Pad (item), Menu = + (pause). `MKW_SIRI_POINTER_INVERT_X=1` /
    `MKW_SIRI_POINTER_INVERT_Y=1` flip the pointer and `MKW_SIRI_REMOTE_INVERT=1` the tilt
    (`runtime/src/platform/tvos/siri_wiimote_tvos.cpp`).
- **Real Wii Remotes are not supported:** tvOS only lets apps use controllers the system manages
  through the GameController framework.

## Where the app keeps its data

tvOS gives apps no persistent storage beyond a small key-value store, so everything the game writes
lives in the app container's `Library/Caches/WiiCompiled`:

| Path | Contents |
| --- | --- |
| `NAND/` | The emulated Wii NAND, including **your save data** |
| `Config.toml` | Settings (written by the settings bar, and at start-up from **Settings > Apps > WiiCompiled**) |
| `Cache/` | Renderer pipeline cache |
| `Logs/` | Run logs and crash reports |

The data survives app updates. tvOS may **purge** it when the Apple TV runs very low on storage, and
deleting the app removes it. To back up your saves or collect logs for a bug report, copy the folder
off the Apple TV with `pymobiledevice3 apps pull --tunnel "" <bundle id> /Library/Caches/WiiCompiled <local folder>`
(set up as in [small updates](#optional-small-updates-copy-the-game-files-once)), or with **Download
Container** in Xcode's Devices and Simulators window.

The game files themselves are read from `WiiCompiled.app/DATA`. Setting `paths.dvd_root` in
`Config.toml` still overrides that location.

### Game files and save backups on a home server

A computer on the home network (a Raspberry Pi works) can hold the game files and a copy of the
saves, which frees most of the 2.6 GB the game data takes and protects saves from a purge:

1. Copy the extracted disc's `files/` folder to the server, then run `Launcher/tvos/game_server.py`
   there (Python 3, standard library only). It reads `~/wiicompiled-tvos/server/games.json`, which
   maps a game code to its folders, and `~/wiicompiled-tvos/server/token`, a shared secret:

   ```json
   {"RMCP": {"data": "/home/pi/games/RMCP/files", "saves": "/home/pi/games/RMCP/saves"}}
   ```

2. Add the server to the device's `Config.toml`:

   ```toml
   [remote]
   url = "http://<server address>:8730"
   token = "<the contents of the token file>"
   ```

3. Remove the large folders from the device's `DATA/files` (`thp`, `Race`, `sound`, `Scene`). Keep
   `DATA/sys` and the small folders: the game needs `sys/` before it can reach the server.

At start-up the game merges the server's file list into the disc index; files still on the device
are used first. Reads go through a 32 MiB in-memory cache that reads 4 MiB ahead. If the server cannot be
reached, the game keeps retrying a read for about half a minute and then reports a disc read error,
so the server must be running while you play.

Saves under `NAND/title/00010004/<game>` (`524d4350` for RMCP) that are missing on the device are downloaded before the game reads
them, and a save that changed is uploaded once it has been unchanged for five seconds. The server
keeps the last 50 earlier versions in `saves/history/`.

## Not supported on tvOS

- **Retro Rewind.** The Retro Rewind product builds, but its pack expects a writable folder (an app
  bundle is read-only) and the port has not been designed or tested for it.
- **Wii Remotes**, **Discord presence**, **Steam Input** and **MetalFX upscaling** (no Apple TV GPU
  older than Apple7 supports MetalFX).
- **Building locally on Windows or Linux.** Apple's tvOS SDK only exists on macOS; use the
  [GitHub workflow](#full-setup-step-by-step-no-mac) instead.

## How the port works

The translator, the translated game code and almost all of the runtime are identical to the desktop
builds. The tvOS-specific pieces:

- **Guest memory.** Desktop builds reserve a fixed 4 GiB virtual range so that every guest address
  maps directly to a host address. A tvOS process cannot get that range: arm64 Darwin maps a 4 GiB
  `__PAGEZERO`, and a 2 GiB Apple TV HD leaves only a few GiB of user address space in total. On tvOS
  `GuestFlat::RequiresCheckedAccess()` is therefore a compile-time `true`. Every guest load and store,
  including the translator's `FlatWriteRam*` stores, goes through the existing checked page-table
  path (`Memory::*`), backed by per-region stores with the same MEM1/MEM2 mirroring as macOS
  (`runtime/src/platform/tvos/guest_flat_memory_tvos.cpp`). This needs no entitlement and costs
  some speed.
- **Start-up and stack.** UIKit has to own the process, so `main()` hands control to SDL
  (`SDL_RunApp`). The guest's main thread runs on the host main thread's stack, which tvOS limits to
  1 MiB (macOS and Linux give it 8 MiB). The runtime is therefore started on an 8 MiB stack, still on
  the main thread, using the same AArch64 context switch the guest fibers use
  (`runtime/src/platform/tvos/tvos_app.cpp`).
- **CPU target.** Desktop AArch64 builds use `-mcpu=native`, which on a Mac would describe the Mac's
  CPU. tvOS builds use `-mcpu=apple-a8` (`MKW_TVOS_CPU`).
- **SLP vectorization.** Translated code defaults to `-fno-slp-vectorize`. On tvOS, use
  `build-tvos.command --translated-slp` or configure CMake with
  `-DMKW_TVOS_TRANSLATED_SLP=ON` to test `-fslp-vectorize`. The PPC floating-point options
  (`-fno-fast-math -ffp-contract=off`) still apply. Omitting `--translated-slp` sets the CMake
  option back to `OFF`. For direct CMake builds, pass `-DMKW_TVOS_TRANSLATED_SLP=OFF` to reset
  an existing cache. Ninja rebuilds the translated objects and their precompiled header when
  the compile flag changes, so either switch can reuse the native build directory.
  Guest-visible results involving NaN payloads,
  signed zero, and subnormals with FPCR flush-to-zero enabled need comparison on Apple TV hardware.
  In the default runtime mode, the `[math-native]` logs can flag early discrepancies. For each of `PSMTXConcat` and
  `PSMTXMultVec`, the runtime checks up to 4096 eligible calls by comparing the native output
  bits with the guest memory written by the base translation, which is built with the selected
  SLP setting. Compare logs from SLP-off and SLP-on builds on the same hardware and workload to
  investigate whether SLP contributed to a mismatch. The GitHub workflow exposes the setting as
  the `translated_slp` input.
  The translated build uses `-O2`. Commit `07a36ee` tried `-O3`, and `086bb7a` reverted it after
  Apple TV HD measurements showed similar frame rates and longer game-thread times.
- **Link order.** With the CMake cache option `MKW_TVOS_LINK_ORDER=ON` (off by default;
  `build-tvos.command` does not pass it), the tvOS executable is linked with `-order_file`
  (`runtime/src/platform/tvos/WiiCompiled.order`), which places the functions a 2P race keeps busy
  next to each other, game thread first. It changes only where functions sit. On the Apple TV HD it
  measured about 1 ms per frame slower than the default layout, so it stays off. To regenerate
  the list, record a profile (`MKW_SAMPLE_PROFILE`, below), copy its `Logs/profile-1234.bin` and
  `.txt` (1234 is the process ID) into the repository root, and run, from there,
  `python3 Launcher/tvos/make-order-file.py build-tvos/Products/WiiCompiled.app/WiiCompiled runtime/src/platform/tvos/WiiCompiled.order profile-1234`
  with the exact `WiiCompiled` executable that recorded the profile (profiles carry no build ID).
- **Profile-guided optimization.** The game code (translated code and runtime) can be compiled with
  a profile of what runs in a race:
  1. Build with `build-tvos.command --pgo-generate` (workflow input `pgo: generate`). That build counts
     every branch it takes, so it runs slower; use it only to record.
  2. Run a race with `MKW_PGO_WINDOW=<start>:<end>` in the launch environment: the counters are cleared
     `<start>` seconds after launch (once loading is over) and written at `<end>` to
     `Logs/pgo-<pid>.profraw` (`runtime/src/platform/tvos/pgo_profile_tvos.cpp`).
  3. Merge with the same Xcode's `xcrun llvm-profdata merge -o pgo.profdata *.profraw` and build with
     `--pgo-use pgo.profdata`. The workflow input `pgo: use` does this with the `.profraw` files
     attached to the `pgo-data` release; `pgo_profiles` (a download pattern such as
     `pgo-188*.profraw`) merges only some of them, to compare recordings.
  Functions the profile does not match (after code changes) are compiled as without it.
- **ThinLTO.** `build-tvos.command --thin-lto --translated-slp` (CMake `-DMKW_TVOS_THIN_LTO=ON`,
  workflow input `thin_lto`) compiles the translated code and `mkw_runtime_common` to bitcode and
  optimizes them again when the executable links, so small functions can be inlined across shard and
  runtime files. It needs `--translated-slp`, because the link-time optimizer vectorizes regardless of
  the compile flags. Code generation then happens in the link, at `-O2` with two threads (more time
  and memory in the link). Aurora, Dawn, SDL and the Objective-C++ platform files are not affected.
  It works with `--pgo-use`.
- **Graphics.** aurora's Metal path runs unchanged. Dawn and SDL3 are built from aurora's pinned
  sources. A small patch (`aurora-main/cmake/patches/apply-dawn-tvos-gpu-family.cmake`) makes Dawn
  query the GPU family on tvOS: the A8 is Metal family Apple2 and lacks base-vertex/base-instance
  draws and sampler compare functions, which Dawn otherwise assumes every Apple TV has. Release
  builds skip Dawn's validation, so a second patch
  (`aurora-main/cmake/patches/apply-imgui-wgpu-no-base-vertex.cmake`) stops ImGui's WebGPU renderer
  from drawing with a base vertex: it binds each overlay window's vertices at an offset instead. Without
  it, Metal raises `APINotSupported` on the A8 as soon as a second overlay window appears.
- **Audio.** Music ducking uses `AVAudioSession.secondaryAudioShouldBeSilencedHint`
  (`external_audio_tvos.mm`) instead of macOS Core Audio process objects.
- **Paths.** User data lives in `Library/Caches` (`runtime/src/platform/host_platform.cpp`), and the
  DVD root defaults to the `DATA` folder inside the app bundle (`runtime/include/runtime_config.h`).

## Measuring performance

Two switches, both read from the launch environment, measure the game on the device without
Instruments. With [pymobiledevice3](https://github.com/doronz88/pymobiledevice3) and a running
`pymobiledevice3 remote tunneld`:

```sh
pymobiledevice3 developer dvt launch "<bundle id> --race-cpu" \
    --env MKW_PERF_STATS=1 --env MKW_SAMPLE_PROFILE=45:60:1000
```

- `--race-cpu` boots straight into a 12-racer 150cc VS race on Luigi Circuit with the CPU driving
  your kart, so every run measures the same scene with nobody holding a controller
  (`--race=<course id>` picks another course and lets you drive).
- `MKW_PERF_STATS=1` writes the game thread's busy milliseconds per frame (average, median, 95th
  percentile, worst) to the run's `console.log` every 240 frames. `MKW_PERF_STATS=2` adds the frame
  time (median, 95th percentile, share of frames over 33.3 ms and 25 ms) and splits the game
  thread's time per frame into its CPU time, off-CPU time inside each kind of wait (VI pacing, GX
  sync, GX ring full, GX previous frame, AX join, window) and the unaccounted rest, which is mostly
  time it was runnable without a free core. It also logs Aurora's averages per recorded frame
  (draws, merged GX draws, and staging KiB for vertex, index, uniform, storage and texture data)
  and the total pipelines created over the window, Aurora's texture binds issued and skipped as
  already bound, and per presented frame the display-list scan cache's front hits, map hits,
  misses and clears and the indirect-call memo misses. Staging usage includes offscreen work and can
  include uniforms reserved for interpolation. It reads the thread CPU clock in every wait, so use it
  for measuring only.
- `MKW_AX_VOICE_CAP=<1..100>` (or `[audio] voice_cap_percent`) lowers AX's DSP-cycle budget to
  that share of the game's own, so AX stops its lowest-priority voices sooner (the Wii's own voice
  culling). 100, the default, leaves it untouched.
- `MKW_RACE_30FPS=0/1` sets the starting value of the "30 fps races" setting (`[video] race_30fps`, on
  by default on the Apple TV HD only) for that launch, in place of the saved one; the settings bar can still
  change it, and a change there is saved. With it on, one- and two-player races use the game's own 3-4 player
  mode, two game updates per drawn frame, so the race runs nearer real speed at fewer drawn frames.
- `MKW_MATH_NATIVES=0` turns off the native `PSMTXConcat` / `PSMTXMultVec`
  (`runtime/src/hle/math_natives.cpp`); `verify` checks every call against the translation instead
  of only the first 4096.
- Set `AURORA_FRAME_SLOTS=3` before graphics initialization to let Aurora record a third frame while the
  render worker still owns two. All other values use two slots. Aurora logs the selected count at
  graphics startup. Both modes use five staging buffers. The extra slot can reduce GX worker waits
  under render load and allow one more frame to queue up for presentation.
- `AURORA_SKIP_REDUNDANT_BINDS=0` makes Aurora re-bind a GX draw's texture group even when the same
  group is already bound in the render pass (by default that bind is skipped). Aurora logs the mode.
- `MKW_GX_DL_FRONT_CACHE=0` turns off the small direct-mapped cache in front of the display-list scan
  cache map (`runtime/src/hle/gx/gx_dl.cpp`).
- `MKW_DISPATCH_MEMO_HIGH_BITS=0` indexes the indirect-call memo (`guest_abi/dispatch.h`) with the
  low bits of its hash, as before build 67. By default it uses the high bits, which spreads out
  targets that share their low address bits. The runtime logs the mode.
- `MKW_GX_PUBLISH_BYTES=<256..65536>` sets how much new GX work the game thread batches before handing
  it to the GX worker (default 2048 bytes): fewer hand-offs against later-seen work. Anything that waits
  on the worker hands over what is pending first.
- `MKW_GX_WORKER_PRIO=<15..47>` sets the GX worker thread's priority (default 45 on tvOS, just
  below the game thread's 47, unless `MKW_GX_WORKER_QOS` is set; `off` leaves it in its QoS class
  instead).
- `MKW_SAMPLE_PROFILE=<delay>:<duration>:<Hz>` starts the built-in sampling profiler
  (`runtime/src/platform/tvos/sample_profiler_tvos.cpp`) after `<delay>` seconds. It writes
  `Logs/profile-<pid>.bin` (program counter and frame-pointer call chain of every thread that used
  CPU time, sampled `<Hz>` times a second for `<duration>` seconds) and `Logs/profile-<pid>.txt`
  (each thread's CPU share and priority, and the loaded images).
  `python3 Launcher/tvos/analyze-profile.py Logs/profile-<pid> WiiCompiled.app/WiiCompiled` turns
  them into per-thread self and inclusive time by function.

## Troubleshooting

- **"the appletvos SDK was not found"**: install the tvOS platform in Xcode and select Xcode with
  `sudo xcode-select -s /Applications/Xcode.app`.
- **"no unexpired tvOS provisioning profile covers …"**: redo step 2 with the same bundle identifier,
  or pass `--provisioning-profile`.
- **The app starts and closes immediately**: copy the app's data folder off the Apple TV (see
  [Where the app keeps its data](#where-the-app-keeps-its-data)) and read the newest `console.log`
  under `Logs/`. The first start after an install sometimes closes once on its own; open it again.
- **atvloadly cannot find the Apple TV, or installs fail after a tvOS update**: pair again (Settings >
  Remotes and Devices > Remote App and Devices), restart the Apple TV, and check that `avahi-daemon`
  runs on the server.
- **An install never finishes**: close WiiCompiled on the Apple TV (double-click the TV button and
  swipe it away) and wake the Apple TV.
- **Disc read error at start-up** with a `separate` build: tvOS deleted the copied game files; copy
  `DATA` again ([small updates](#optional-small-updates-copy-the-game-files-once), step 4).
- **A configure error mentioning `apply-dawn-tvos-gpu-family.cmake`**: the pinned Dawn revision
  changed. Update the anchors in that patch to the new source.

## Credits
- **[WiiCompiled](https://github.com/patchzyy/Wiicompiled)** by patchzyy and contributors - the
  recompilation, translator and runtime this port is built on.
- **inkwreck** - making the logo
- **[aurora](https://github.com/encounter/aurora)** - the GX rendering/windowing backend this
  project's whole graphics layer sits on. MIT licensed.
- **[Dawn](https://dawn.googlesource.com/dawn)** - Google's WebGPU implementation, powering
  aurora's Direct3D, Vulkan and OpenGL backends.
- **[Dolphin Emulator](https://github.com/dolphin-emu/dolphin)** - an invaluable reference for Wii
  hardware behavior during development, plus the source of the free DSP coefficient ROM and the
  unmodified default WiiConnect24 bootstrap tree bundled with the runtime.
- **[Retro Rewind](https://wiki.tockdom.com/wiki/Retro_Rewind)** by ZPL and team - the mod
  distribution this project supports.
- **[Wheel Wizard](https://github.com/TeamWheelWizard/WheelWizard)** - the mod manager this
  project integrates with as a launch backend.
- **[atvloadly](https://github.com/bitxeno/atvloadly)** and
  **[pymobiledevice3](https://github.com/doronz88/pymobiledevice3)** - installing and managing the
  app without a Mac.
- Everyone in the static recompilation community.

Bundled third-party components and their licenses live in
[`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md).

## License

WiiCompiled is free software: you can redistribute it and/or modify it under the terms of the
[GNU General Public License, version 3](LICENSE) as published by the Free Software Foundation.

WiiCompiled is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
General Public License for more details.

Any mkwii distribution making use of WiiCompiled must be licensed under GPL v3.0.

Not affiliated with, endorsed by, or associated with Nintendo. Mario Kart Wii is a trademark of
Nintendo. No Nintendo intellectual property is contained in, distributed with, or obtainable
through this project.
