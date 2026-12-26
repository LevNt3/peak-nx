# Contributing to peak-nx

Thanks for helping with **peak-nx**. Keep contributions focused, clean, and grounded in real Switch 1 hardware constraints.

## Scope & Target Hardware

- Target **Nintendo Switch 1** (Horizon OS, ARM64, ~3.2 GiB usable RAM in title takeover mode).
- Do not assume Win32, x86_64, Steamworks, or Switch 2 hardware (even where upstream code mentions `RuntimePlatform.Switch2`).
- Use open-source homebrew toolchains (`devkitPro`, `libnx`, `deko3d`, `uam`)—never proprietary Nintendo SDK headers, libraries, or keys.

## Hard Rules

1. **Read-only source install**: Treat your local Steam PEAK installation strictly as read-only. Never modify files inside it.
2. **Never commit game assets or generated packs**: Keep `scratch/`, `.venv/`, `switch-app/build/`, and all `.pkscn`/`.pkui` files out of git.
3. **No third-party DLL decompilations**: Do not decompile Unity, System, Mono, or third-party DLLs into this repository.
4. **No DRM bypass or piracy tooling**: Document platform SDKs (Steamworks, EOS, GDK, Switch) only as porting blockers and interface boundaries. The recompiled build's offline platform (`tools/recomp/platform/OfflinePlatform.cs`) is the one approved exception.

## Development Workflow

1. Fork or branch off `main` with a small, single-purpose change.
2. If you use an AI coding agent, follow [AGENTS.md](AGENTS.md). Provide your local PEAK install path in your prompt if convenient; otherwise the agent will search for `steamapps/common/PEAK`.
3. Verify your changes before opening a PR:
   - **Switch build**: compiles cleanly with zero new warnings (`-Wall -Wextra`):
     ```bash
     export DEVKITPRO=/opt/devkitpro
     cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
     cmake --build switch-app/build
     ```
   - **Asset packers**: run `tools/pack_scene.py` and/or `tools/pack_ui.py` with `--verify` whenever you change packer logic or binary formats (`pksc_format.h` / `pkui_format.h`).
   - **Hardware testing**: when touching rendering, memory, or gameplay, test in **title takeover** mode on a modded Switch and include relevant `perf.log` / `nxlink` numbers in your PR description.

## Pull Requests

- Keep commits and PRs concise and focused on one logical change.
- Explain **what** changed, **why**, and **how it was verified** (build only vs. tested on hardware).
- Do not include unrelated formatting churn or uncommitted scratch files.

## License

By contributing, you agree that your original contributions are licensed under the [MIT License](LICENSE).
