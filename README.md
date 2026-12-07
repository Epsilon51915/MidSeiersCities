# MidSeiers Cities — C++20 Authoritative 4X Strategy Server & Clients

A C++20 authoritative client-server networking engine and raylib GUI client for a *Civilization*-style turn-based 4X strategy game.

## What's Included
- **`civ_server`**: Authoritative `poll()`-based server with Fog-of-War filtering, terrain movement costs, A* + Minimax AI bots, combat, cities, sequential/simultaneous turns, and session-token reconnection.
- **`civ_gui_client`**: **raylib** graphical client (`1280x800` resizable window) featuring:
  - **Intro Screen**: Editable Commander Name, Server Host, and Port fields, plus a terrain movement cost & controls reference.
  - **In-Game Map & HUD**: `Camera2D` pan/zoom, Fog-of-War rendering, Mountain/Forest/Hills/Plains/Grass/Water tiles, movement-cost-aware reachability highlights, hover tile cost readout, audio (`assets/audio/`), scoreboard, and event log.
  - **Game Win / Defeat Screen**: Victory/Defeat banner, ranked player standings, empire summary, and Return to Title / Quit controls.
- **`civ_client`**: Zero-dependency CLI client and `--bot` headless network AI client.

## Terrain Movement Costs
| Terrain | Movement Cost |
| :--- | :--- |
| Grass / Plains | `1` MP |
| Forest / Hills | `2` MP |
| Mountain / Water | Impassable |

## Build

### CMake (Recommended — auto-fetches raylib 5.5 if not installed)
```bash
cmake -B build
cmake --build build -j
```

### Make (if `raylib` is installed system-wide)
```bash
make        # builds bin/civ_server and bin/civ_client
make gui    # builds bin/civ_gui_client
```

## Run a Full Game
1. Start the server (1 remote player + 1 in-process A*/Minimax bot, 20 turns):
   ```bash
   ./build/civ_server --port 7777 --players 1 --bots 1 --turns 20 --mode sequential
   ```
2. Launch the **raylib** graphical client from the repository root (so `assets/audio/` is found):
   ```bash
   ./build/civ_gui_client
   ```
   Enter your name, host (`127.0.0.1`), and port (`7777`) on the Intro screen and click **Connect & Join Match** (or pass `--autoconnect` to skip straight to connecting).
