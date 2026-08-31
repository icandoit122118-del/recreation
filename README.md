# recreation

A modern, ECS driven game engine that loads Bethesda game content (Skyrim SE,
Fallout 4, Fallout 76) and plays it on a Vulkan rendering stack.

The engine never renders or simulates Bethesda data directly. ESM/ESL plugins,
BSA/BA2 archives, NIF meshes and legacy materials are converted into engine
native formats at load time. Everything downstream (renderer, world streaming,
networking) only knows engine formats.

## Layout

The engine itself (core, ECS, asset formats, Vulkan renderer, networking) lives
in the sibling `rx` repo. This repo is the Bethesda content layer and the game
runtime on top of it.

| Module | Purpose |
| --- | --- |
| `components/bethesda` | ESM/ESL/BSA/BA2/NIF readers and converters |
| `components/world` | cell streaming and gameplay components |
| `components/quest` | quest definitions, stages, objectives and tracking |
| `components/dialogue` | dialogue topics, responses and scene playback |
| `components/audio` | ambient beds and sound catalog |
| `components/weather` | WTHR/CLMT climate selection driving the physical sky |
| `components/script` | scripting host, per game Papyrus and Obscript adapters |
| `components/modstream` | content-addressed mod catalog, cache and Vfs mount |
| `components/gamenet` | game side replication over rx's net layer |
| `runtime` | entry point, main loop, UI, editor, actors |
| `sdk` | C# modding and multiplayer platform |
| `tools` | offline tooling |

### Terrain editing

The in-game map editor's Terrain tool writes a compact non-destructive
`.recterrain` height diff; Bethesda plugins and archives are never rewritten.
Raise, lower, smooth, and flatten strokes update streamed LAND meshes, ground
queries, and colliders live, with each drag grouped into one undo operation.

Terrain and object layout data load on first editor entry and save together with
F5 or the Save toolbar button. Set `REC_TERRAIN_EDITS` to choose the diff path;
otherwise it sits beside `editor_layout.reclayout` with a world-specific
`editor_layout.<world>_<hash>.recterrain` name. The binary format and
source-fingerprint rules live in `components/world/terrain_edits.h`. For
automated captures or a terrain-first authoring session, `RX_EDITOR=1` opens the
editor at startup and `RX_EDITOR_TERRAIN=1` selects the Raise tool.

### Hair

Characters wear a strand groom: the hair NIF's cards are resampled into guide
strands that trace the original silhouette, simulated, and drawn as ribbons.
What colours them is a scattering model in `runtime/character/hair_sss.h`. A
strand is a pigmented dielectric fibre, so an authored hair colour (HCLF/CLFM)
is inverted into melanin concentrations and per-channel absorption, and from
those come the colour of light that crosses a fibre, the colour that survives
the lit edge of a lock, and the multiple scattering between neighbouring
strands. Hair transmits warm because the two melanins absorb blue hardest,
which is why a backlit head glows red at the ear and the hair line, and why
blonde blooms where black stays flat.

The transmit terms ride the material, so hair cards, brows and beards carry
them straight into the shading. The groom takes the scattered strand colour and
the tier's strand density; a per-strand transmission lobe in the strand shader
itself is the next step, and lives in the engine repo rather than here.

`RX_HAIR_SSS=off|low|medium|high|ultra` picks how much of that the GPU is asked
for. Each step adds a light path (`off` is the reflection highlight alone,
`low` adds transmission, `medium` the coloured secondary lobe, `high` the
multiple scattering); `ultra` also doubles the guide strands and thins the
ribbons, because scattering between strands needs strands to scatter between.
Estimated cost runs from 1x at `off` to 12x at `ultra`, so the tier is a real
settings knob rather than a free switch, and `off` restores exactly the shading
that came before it.

It ships as `auto`, which follows the render quality tier the host resolved for
the machine: a tile GPU gets the reflection lobe alone, a handheld the analytic
transmit terms, a flagship the denser groom. Naming a tier — on the command
line, in the environment, or as `hair.sss` in a platform profile's `[options]`
— overrides that, which is what makes an A/B possible on any machine.

## Building

New box? The setup scripts take an unknown machine to a buildable state:
install the toolchain and shader compilers, fetch the third-party deps, clone
the sibling repos (rx, zetanet, libultragui) and report anything still missing.
Building recreation requires a sibling rx checkout (the engine); its SDK deps
(FidelityFX/DLSS/NRD/Jolt) are fetched into that checkout by
`../rx/tools/get_*.sh`. Point at an rx elsewhere with
`-DRECREATION_RX_DIR=/path/to/rx`.

```sh
scripts/setup.sh                 # Linux/macOS: do everything
scripts/setup.sh --check         # report only, change nothing
```

```powershell
powershell -ExecutionPolicy Bypass -File scripts\setup-windows.ps1
```

These are the same scripts CI uses, so the dependency set never drifts from
what the build actually needs. Then configure and build:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Vulkan headers and the volk loader are pinned and fetched at configure time,
no SDK install needed. At runtime a Vulkan 1.3 driver is required for
rendering, without one (or without a window) the renderer degrades to a stub.
SDL3 and zlib stay optional at build time: without SDL3 the runtime is
headless (pass `-DRECREATION_FETCH_SDL3=ON` to download it), without zlib
compressed plugin records are rejected at load time.

Targets: Windows, Linux, Android (via the NDK toolchain file).

With Nix, `nix develop` provides the toolchain, SDL3, the Vulkan loader,
validation layers and tools. Configure with the pinned dependency set via
`cmake -B build/nix -G Ninja $RECREATION_FETCHCONTENT_FLAGS`, and launch
Vulkan binaries through the `vkrun` wrapper so the loader and the host GPU
driver are found. `nix build` produces a hermetic build from the same pins.

## Mods

Mod compatibility follows the same rules the original games use. Plugins merge
records with last loaded winning, loose files override archives, and mount
order in the VFS decides priority. Papyrus is game specific and handled by per
game adapters in `components/script`.

### Multiplayer asset streaming

A server distributes its own UGC to joining players, FiveM style. Point the host
at a mods directory whose immediate subdirectories are resources:

```sh
recreation-server --mods-dir ./server_mods --port 29700
```

The host catalogs every file (content hashed) and offers the manifest on join.
Files a resource should keep server-side (configs, source data, secrets) stay off
clients by listing them in a `.streamignore` at the resource root, gitignore
style (`server/`, an exact path, or `*.ext`); excluded files never enter the
catalog, so the server cannot even be asked for them.

The host mounts its own catalogued mods too, so a listen server sees exactly the
content it streams to clients. A connecting client diffs the manifest against its
local cache, pulls only the content it is missing over the reliable file
transporter, verifies it, and mounts the resources into its asset Vfs so the
host's custom meshes, textures and scripts resolve like loose files:

```sh
recreation --connect <host> --asset-cache ./cache
```

### Scripting RPC

Server-side mod scripts drive multiplayer through a typed RPC channel. A C# mod
calls `Rpc.Emit(name, args)` (client to host), `Rpc.ToClient(peer, name, args)`
or `Rpc.Broadcast(name, args)` (host to clients), and subscribes with
`Rpc.On(name, e => ...)`. For the ask-and-answer case a client calls
`Rpc.Request(name, args, reply => ...)` and the server answers authoritatively
with `Rpc.OnRequest(name, req => req.Reply(...))`. Calls ride the session's
reliable channel. The host also raises a `ClientAssetsReady` event once a player
has finished streaming the server's mods, so a mod can hold the player until
their UGC has arrived:

```csharp
EventBus.Subscribe<ClientAssetsReady>(e =>
    Rpc.ToClient(e.Peer, "welcome", Value.String("Mods loaded, have fun!")));
```

A mod declares which side it runs on with `[Realm(ModRealm.Server|Client|Shared)]`
(no tag means Server). A host starts its Server and Shared mods, a connecting
client starts Client and Shared mods, and single-player runs everything, so
authoritative gameplay stays on the server while client mods handle UI, local
effects and `Rpc.Emit` requests. Authoritative mutations a client mod attempts
are gated, so it cannot diverge from the server.

`sdk/templates/mod` is a buildable starting point, and `sdk/README.md` covers the
managed API surface.
