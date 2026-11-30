# CivNet — C++20 Authoritative 4X Strategy Server & Clients

A C++20 implementation of an authoritative client-server networking engine for a *Civilization*-style turn-based 4X strategy game, including:
- **`civ_server`**: Authoritative `poll()`-based server with Fog-of-War filtering, combat, cities, sequential/simultaneous turns, in-process bots, and session-token reconnection.
- **`civ_client`**: Zero-dependency CLI client + `--bot` headless network AI client.
- **`civ_gui_client`**: **raylib** graphical client (`1280x800` resizable window) with camera pan/zoom, Fog-of-War tile rendering, unit/city selection, production controls, scoreboard, and event log.

## Build

### Option A: CMake (Recommended — auto-fetches raylib 5.5 if not installed)
```bash
cmake -B build
cmake --build build -j
```
Binaries are placed in `build/civ_server`, `build/civ_client`, and `build/civ_gui_client`.

### Option B: Make (if `raylib` is installed system-wide)
```bash
make        # builds bin/civ_server and bin/civ_client
make gui    # builds bin/civ_gui_client (requires libraylib-dev)
```

## Run a Full Game
1. Start the server (1 remote player + 1 in-process bot, 20 turns):
   ```bash
   ./build/civ_server --port 7777 --players 1 --bots 1 --turns 20 --mode sequential
   ```
2. Launch the **raylib** graphical client:
   ```bash
   ./build/civ_gui_client --host 127.0.0.1 --port 7777 --name Caesar
   ```
   - **Left-click**: Select unit or city; click highlighted adjacent tile to move or attack.
   - **F**: Found a city with a selected Settler (or click the **Found City** button).
   - **WASD / Arrows / Right-drag**: Pan camera; **Mouse Wheel**: Zoom.
   - **Space**: End turn (or click **End Turn**).
3. Optional: connect an extra headless network bot:
   ```bash
   ./build/civ_client --host 127.0.0.1 --port 7777 --name NetBot --bot
   ```
