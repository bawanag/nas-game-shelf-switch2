<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

<div align="center">

<img src="icon.jpg" alt="NAS Game Shelf for Switch 2 icon" width="160">

# NAS Game Shelf for Switch 2

**Keep your Switch 2 homebrew game library on your NAS, and pull games back to the SD card in minutes.**

[![License: GPL v3+](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Switch%202%20homebrew-e60012.svg)
![Language](https://img.shields.io/badge/language-C11-555.svg)
![Protocol](https://img.shields.io/badge/remote-SMB%202%2F3%20%7C%20FTP-orange.svg)
![Status](https://img.shields.io/badge/status-0.1.0%20preview-yellow.svg)

English | [简体中文](README.zh-CN.md)

</div>

## ⚠️ Warning

> [!WARNING]
> **The network the NS2 is connected to must not have internet access.**
>
> If the NS2 can reach the internet while it runs homebrew, unpredictable errors can happen, and sync results cannot be guaranteed.
> Before using this app, make sure that:
>
> - the router blocks internet access for the NS2 (for example with a firewall rule on its MAC or IP address), so it can only reach the LAN;
> - the NS2 and the NAS are on the same LAN and can reach each other directly;
> - the remote address in the settings is a NAS address on your LAN.
>
> The app itself only connects to the NAS you configure and never goes to the internet, but that does not replace isolating the
> console at the network level.

## What is it?

NAS Game Shelf for Switch 2 is a homebrew app (`.nro`) for the Nintendo Switch 2 that runs in a homebrew loader. It manages games converted
with nx2-relink and nx2-flow games (`nx2-flow/games/` plus their saves), and you decide where each game lives:

| Plan | Meaning |
|---|---|
| **Save at both side** | A full copy on the SD card and on the NAS |
| **Save only at local** | The game stays on the SD card. The NAS copy, saves included, goes to the NAS recycle folder `.trash` |
| **Save only at remote** | The game stays on the NAS only. The local game files are removed, but **your save files stay on the SD card** and an MD5-verified copy is kept on the NAS |

## Why use it?

- **The SD card stops being a limit.** Large games take tens of GB. Keep the games you play on the card and leave the rest on the NAS,
  which has plenty of space.
- **Fast over the LAN.** Moving a game back is a LAN copy, not a download from the internet. The console can stay offline.
- **One screen, no PC needed.** You do not have to take the SD card out, copy folders by hand or keep the `.nro` and its data folder
  matched yourself.
- **Saves are treated as the most valuable data.** They are always read back and compared by MD5, never deleted without a verified
  copy, and backed up before they are overwritten.
- **Play from the shelf.** Open a game and choose **Play this game**: the shelf closes and the game starts, no need to find it in
  the homebrew menu. nx2-flow games start through nx2-flow's game loader and come back to the shelf when closed.
- **Sync a game to the console only when you want to play it.** You can unpack games on the NAS first, so you no longer have to keep
  copying files back and forth to free up space.

## Screenshots

<!-- Screenshots go in docs/screenshots/, e.g. ![Main screen](docs/screenshots/main.png) -->


## How it works

### Architecture

```mermaid
flowchart LR
    subgraph NS2["Switch 2 (homebrew loader)"]
        UI["UI thread<br/>grid · dialogs · settings<br/>(SDL2)"]
        W["Worker thread<br/>owns all I/O"]
        ENG["Sync engine<br/>plan → copy → verify → commit"]
        VFS["VFS layer<br/>list · stat · read · write · rename · df"]
        SD[("SD card<br/>switch/nx2-relink/*.nro<br/>nx2-relink/&lt;name&gt;/<br/>nx2-flow/games/<br/>nx2-flow/&lt;tid&gt;/save*/")]
        UI -- "commands" --> W
        W -- "state snapshots (mutex)" --> UI
        W --> ENG --> VFS
        VFS -- "POSIX" --> SD
    end
    subgraph NAS["NAS share"]
        RT[("&lt;remote root&gt;<br/>switch/nx2-relink/*.nro<br/>nx2-relink/&lt;name&gt;/<br/>nx2-flow/games/<br/>nx2-flow/&lt;tid&gt;/save*/<br/>.gameshelf/ · .trash/")]
    end
    VFS -- "SMB 2/3 (libsmb2)<br/>FTP (passive mode)" --> RT
```

The remote root uses the same layout as the SD card, so you can also copy a game to the NAS by hand. The app picks it up and builds
its manifest the first time it syncs.



## Requirements

| Item | Notes |
|---|---|
| Console | Nintendo Switch 2 with a homebrew loader that runs `.nro` files (developed with kaiHEN + ounce-hbloader / hbmenu) |
| Games | Games converted with nx2-relink (`switch/nx2-relink/<name>.nro` + `nx2-relink/<name>/`), and nx2-flow games (`nx2-flow/games/` entries plus their save folders `nx2-flow/<title id>/save*/`, `lfs-save*/`; nothing else of nx2-flow is synced) |
| NAS | Any SMB 2.1 / 3.x server with NTLMv2 login, such as Synology, QNAP, TrueNAS, Samba or Windows (SMB1 is not supported), or any FTP server with passive mode (`ftp://host[:port]/folder`; plain text, no FTPS) |
| Network | Console and NAS on the same LAN. The app does not need or use internet access |
| SD card | FAT32 or exFAT |

## Installation

1. Get `nasgameshelf.nro`, either from a release or by [building it yourself](#building-from-source).
2. Copy it to the SD card, for example `sdmc:/switch/nasgameshelf/nasgameshelf.nro`.
   > ⚠️ Do **not** put it into `switch/nx2-relink/`. Every `.nro` in that folder is treated as a game.
3. On the NAS, create a folder for the library, for example `\\NAS\share\game_shelf`. Create a **dedicated account** that can only
   access that folder.
4. Start **NAS Game Shelf for Switch 2** from the homebrew menu, press **−** to open the settings, and fill in:

   | Field | Example |
   |---|---|
   | Remote link type | `SMB` or `FTP` (press **A** or left/right to switch) |
   | Remote url | SMB: `\\192.168.1.10\share\game_shelf` or `smb://192.168.1.10/share/game_shelf`; FTP: `ftp://192.168.1.10:21/game_shelf` (port 21 if left out) |
   | Username / Password | the dedicated NAS account. For FTP, an empty username logs in as `anonymous` |
   | Strict verify | Off by default. When on, every file is read back after writing, which takes about twice as long |

   Press **Test connection**, then **Apply**. The `switch/nx2-relink/` and `nx2-relink/` folders are created on the NAS if missing.
   > FTP sends the password and the data in plain text (no FTPS), so use it only on the isolated LAN. The free space of the FTP
   > server is shown only when it supports the `AVBL` command; otherwise it is shown as unknown.

5. **Playing a game from the shelf.** Press **A** on a game, then **A** on **Play this game** and confirm. The shelf exits and
   the homebrew loader starts the game's `.nro` (`envSetNextLoad`, the way hbmenu itself starts programs). When the game is
   closed, the homebrew menu comes back.
   - Open the shelf from hbmenu **started over a game (hold R)**: a port needs the whole of the console's memory. Otherwise the
     option is greyed out with the reason.
   - Only a complete local copy can be played, not during a sync or while an FTP client is writing. Unsynced changes are lost
     (the dialog says how many).
   - Tip: to keep the shelf at the top of hbmenu, star it there (or create an empty `sdmc:/switch/.nasgameshelf.nro.star`);
     starred programs come first.
   - **nx2-flow games** show **Play this game (nx2-flow game loader)**. The shelf hands the game to
     `sdmc:/switch/nx2-flow/nx2-game.nro` with `menu=<the shelf>` (and `room=` from the game's `game.cfg`, if set), so the game
     runs directly from `nx2-flow/games/` — never through LayeredFS (a `start=layered` in `menu.cfg` is ignored), nothing is
     unpacked — and the shelf comes back when the game is closed. The option is greyed out with the reason when
     `nx2-flow/.layered` exists, the loader is missing, the local copy is incomplete, a sync is running or an FTP client is writing.

### nx2-flow games

- **What is synced:** each entry of `nx2-flow/games/` (`.nup`, split `.nup.00`…, `.nsp`, `.xci` or an unpacked game folder) and,
  in `nx2-flow/<title id>/`, only the save folders `save/`, `saves/`, `lfs-save/` and `lfs-saves/`. They go to the same paths
  under the remote root. `game.cfg`, logs, mods and caches stay local and are never uploaded.
- The local `nx2-flow/<title id>/` folder is never deleted by the shelf, even with **Save only at remote**; on the NAS, a removed
  game's folders go to `.trash` as usual.
- The manifests of nx2-flow games are kept in `manifests/flow/` (local) and `.gameshelf/manifests/flow/` (NAS).
- Limits: nothing of nx2-flow is synced while `nx2-flow/.layered` exists (LayeredFS mode); only the default `games` folder is
  supported (a custom `games=` in `menu.cfg` is not); the title id of an `.xci` comes only from its file name or an existing
  manifest; starting `.nsp`/`.xci` through the loader is experimental — `.nup` and unpacked folders are the tested cases.

The app keeps its own files in `sdmc:/config/nasgameshelf/`:

| File | Content |
|---|---|
| `config.json` | Remote settings. The password is obfuscated, **not encrypted** |
| `log.txt`, `log.prev.txt` | Run log. Passwords are never written |
| `manifests/`, `journal.json` | Per-game file lists with MD5, and the journal of the running sync |
| `cache/icons/` | Cached icons and titles of remote games |
| `save_backup/<name>/<time>/` | Local saves backed up before a download overwrote them |

## Building from source

### Toolchain

- [devkitPro](https://devkitpro.org/) **devkitA64** and **libnx**;
- **libounce**, the Switch 2 homebrew support library. The Makefile includes `$(DEVKITPRO)/libounce/switch2_rules`;
- portlibs: `SDL2`, `SDL2_ttf`, `SDL2_image` and their static dependencies;
- `nacptool` and `elf2nro` from switch-tools.

libsmb2 and cJSON are already in `third_party/`, so nothing else needs to be downloaded.

### Build

```sh
git clone <this repository> nas-game-shelf-switch2
cd nas-game-shelf-switch2
make -j"$(nproc)"          # → nasgameshelf.nro
make clean
```

The app icon is `icon.jpg` (256×256) in the repository root. It is drawn by `tools/mkicon.py`; run `python3 tools/mkicon.py` (needs Pillow) to regenerate it, or replace the file with your own.

### Building in Docker (recommended)

Install the toolchain in a container so the host stays clean. Any image with devkitA64 + libnx + libounce + the SDL2 portlibs works:

```sh
docker run --rm -v "$PWD":/work -w /work <your-devkita64-libounce-image> make -j"$(nproc)"
```

## Testing

The engine, models and VFS do not depend on the console, so they build and run on Linux with AddressSanitizer and UBSan:

```sh
make -C tests check        # unit tests: config, URL parsing, manifests, plans, sync, cancel, recovery, damaged saves,
                           # nx2-flow scan/sync/launch, and the FTP client against a local test ftpd
make -C tests smbcheck     # builds the SMB integration checkers: smbcheck, smbls, workercheck
```

The integration checkers connect to a real SMB server. Credentials are read **only from environment variables** and never appear on
the command line. The checkers create and delete files in the folder, so always use a scratch folder:

```sh
export GS_URL='\\192.168.1.10\share\scratch' GS_USER='testuser'
read -rs GS_PASS && export GS_PASS
build/host/smbcheck
mkdir -p /tmp/gs_wc && build/host/workercheck /tmp/gs_wc   # optional: GS_BAD_HOST=<unused LAN IP>
```

## Roadmap

- [x] SMB 2/3 backend, live remote monitoring
- [x] Three storage plans, MD5-verified saves, cancel and recovery
- [x] Also act as an FTP server (port 6700, toggled with L), so files on the NS2 can be managed at the same time
- [x] Delete a game on both sides (saves are kept); R lists the saves of deleted games
- [x] Game list order: both sides, then console only, then NAS only
- [x] Host game check: shows the game hbmenu runs over and puts a red/yellow "!" at the bottom left of games that may not run on it
  (GPU remote memory, system resource and 0400/0100 stack, from the game's nx2-relink log or the r/switch2hacks host table)
- [x] Space check before a sync: local deletes first, then downloads, then uploads; the sync does not start when the peak need
  plus a 2 GB reserve does not fit, and every job checks the free space again before it writes
- [x] Play a game from the shelf ("Play this game" in the game dialog; needs hbmenu started over a game)
- [x] FTP backend (passive EPSV/PASV, MLSD/MLST with LIST/SIZE/MDTM fallback, resume with REST/APPE)
- [x] nx2-flow games: `nx2-flow/games/` and the save folders of `nx2-flow/<title id>/` synced to the same paths on the remote;
  not synced while `nx2-flow/.layered` exists (LayeredFS mode); "Play this game" starts them
  through nx2-flow's game loader (`/switch/nx2-flow/nx2-game.nro`, never LayeredFS, nothing unpacked) and comes back to the shelf
- [ ] Skip the save backup when the downloaded save is identical to the local one
- [ ] Optional `.trash` retention policy
- [ ] Touch screen support and a localized UI
- [ ] Sync more kinds of games, such as emulator games

## License

NAS Game Shelf for Switch 2 is free software, released under the **GNU General Public License v3.0 or later**. See [LICENSE](LICENSE).

Third-party components:

| Component | License | Path |
|---|---|---|
| [libsmb2](https://github.com/sahlberg/libsmb2) | LGPL-2.1-or-later (library part) | `third_party/libsmb2` |
| [cJSON](https://github.com/DaveGamble/cJSON) | MIT | `third_party/cjson` |
| SDL2, SDL2_ttf, SDL2_image | zlib | linked from portlibs |

*This project is not affiliated with or endorsed by Nintendo. "Nintendo Switch" is a trademark of Nintendo. Use it only with games
you legally own.*
