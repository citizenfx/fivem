# GhostMP

GhostMP is a detached multiplayer platform for GTA V — a standalone client,
server and scripting stack. Server scripts and client scripts share one
RAGE:MP-style `mp.*` API, executed by an embedded JavaScript runtime (PrimJS).

## Layout

- `code/` — engine: client, server, components (native + scripting).
- `code/components/ghost-scripting-primjs` — server JS runtime (PrimJS).
- `code/components/ghost-scripting-js` — client JS runtime.
- `vendor/primjs` — vendored PrimJS (headers + prebuilt lib).
- `tools/build/primjs` — PrimJS build recipe (clang-cl).

## Building

Windows, Visual Studio 2022 + clang-cl. Generate the solution with premake:

```
cd code
tools\ci\premake5.exe --game=server vs2022   # or --game=five for the client
```

Then build with MSBuild. The PrimJS component is compiled with clang-cl — see
`tools/build/primjs/` for the lib build and the vcxproj note.

## Scripting

Write resources against `mp.*` (`mp.players`, `mp.events`, `mp.voice`, …). See
the GhostMP docs for the full API.

---

Built on a fork of [CitizenFX/fivem](https://github.com/citizenfx/fivem).
Upstream components retain their original licenses (`LICENSE`).
