# Live DS view (Kizuna capture setup page)

The part of the Kizuna capture setup page that draws a DS game's two screens in the browser. It runs in a Web
Worker and contains [melonDS](https://github.com/melonDS-emu/melonDS), so it is licensed under the
**GNU General Public License, version 3 or later** (`LICENSE`). The rest of the setup page talks to it only through
the worker's messages (packets in, pictures and sound out) and is not part of this folder.

| File | What it is |
|---|---|
| `index.js` | the module the page imports: starts the worker, hands it packets, draws the pictures |
| `worker.js` | the worker: runs the engine |
| `sound.js` | plays the game's sound the engine makes, in an AudioWorklet, and says when each picture is heard |
| `engine/dsview.cpp` | the engine: reads the capture packets and drives melonDS's graphics and sound chip to draw both screens and rebuild the game's sound |
| `engine/Platform.cpp` | the platform layer melonDS needs (files, threads; no network, sound or camera) |
| `engine/MELONDS` | the melonDS commit and the Emscripten image the engine is built with |
| `engine/melonds-viewer-hooks.patch` | Kizuna's change to melonDS: two hooks for the viewer (`src/GPU.cpp`, `src/GPU3D.cpp`) |
| `engine/melonds-clip-bounds.patch` | Kizuna's change to melonDS: keeps the 3D renderer inside its buffer on nonsense coordinates (`src/GPU3D_Soft.cpp`) |
| `engine/build.sh` | builds `dsview.js` and `dsview.wasm` |

melonDS is used unchanged apart from the two patches above (changed by Kizuna, December 2026).

## Building

Needs Docker. The build has no network access.

    git clone https://github.com/melonDS-emu/melonDS ~/melonDS
    git -C ~/melonDS checkout 1e654443e4c0a54b40709c0208aa0eeba41e6142
    ds-live-view/engine/build.sh ~/melonDS       # writes ds-live-view/dsview.js and dsview.wasm

Released versions are tagged (`ds-live-view-1`, …). The `dsview.wasm` of each has the SHA-256:

| Tag | `dsview.wasm` SHA-256 | What changed |
|---|---|---|
| `ds-live-view-1` | `053f108f53e34212e3e9d619684b72e48927b8a8ff6ebf8bf29b10a878edf5b6` | first release: both screens |
| `ds-live-view-2` | `18f0edee62d6d978024152f35d75c055927b4a122b8a6935a662e141411b4f69` | the game's sound (`sound.js`, sound in `engine/dsview.cpp`) |
| `ds-live-view-3` | `7b688198080678bac88f965afe2df98596bdabd134410477792ae473a122c938` | Kizuna capture 1.0: streamed sound, samples that arrive late, a page that joins in the middle of a game, the Record button's sound, messages when the picture is behind |

Comments in the code mention Kizuna's own design notes and issues; those are not public and not needed to build or
change it.
