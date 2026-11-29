# CLAUDE.md

pixgen (PIXel art GENeration) is an Omarchy desktop app that makes pixel-art
game sprites with image and video models running on the local GPU: single
sprites on a true pixel grid and a chosen palette, the same character in new
poses and directions, walk sheets, and short animation cycles. Qt 6 Quick
front end in C++, stable-diffusion.cpp's `sd-cli` as the engine, the same
engine build limgen uses. The repository is public: write everything for the
community.

Read `docs/design.md` (what and why), `docs/technical.md` (how) and
`docs/models.md` (which models and why) before changing behaviour. They are
the spec. If code and docs disagree, ask which one is right rather than
silently picking one, and update the docs in the same change as the code.
`reports/` and `research_notes/` hold the November 2026 research the design
rests on; they are background, not spec.

## Status

Design written (step 0). P0, the engine spike, is done: results and the
decisions they led to are in `docs/models.md` section 5 (animation runs
locally, so P5 stays in the plan). P1, the finish (`src/pixel/`,
`src/finish.cpp`) with `pixgen pixelate` and `pixgen palette`, is done.
P2, the engine layer (references, LoRAs, video, shared and derived model
files) with `pixgen doctor` and `pixgen models`, is done. P3, still sprites
end to end (`src/prompt.cpp`, `src/job.cpp`, `src/library.cpp`) with
`pixgen sprite` and `pixgen refinish`, is done; klein 4B now runs at Q4_0
first (`docs/models.md` section 5). P4, characters, poses from stick-figure
templates and walk sheets (`src/character.cpp`, `src/pose.cpp`,
`src/sheetjob.cpp`, `src/templates/`) with `pixgen character`, `pixgen
pose` and `pixgen sheet`, is done. P5, animation with Wan 2.2 (`src/motion.cpp`,
clips and cycles in `src/job.cpp`) with `pixgen animate` and `pixgen cycle`,
is done. P6, the window (`src/backend.cpp`, `src/desk.cpp` and the three
desks, `src/drafts.cpp`, `src/pixelimage.cpp`, `src/*.qml`) with `pixgen`
and `pixgen open`, is done. P7 (export, packaging, translations) is next.

| # | Deliverable |
|---|---|
| P0 | Spike, no app code: klein LoRA strengths in `sd-cli`, the sheet LoRA on base and distilled klein, reference poses, Wan 2.2 I2V A14B and TI2V 5B on this card; captured `sd-cli` output for later tests |
| P1 | The pure pixel module and `pixgen pixelate`, `pixgen palette` |
| P2 | The engine layer ported from limgen (references, LoRAs, video mode); `pixgen doctor`, `pixgen models` |
| P3 | Still sprites end to end; `pixgen sprite` |
| P4 | Characters, poses and walk sheets; `pixgen pose`, `pixgen sheet` |
| P5 | Animation (only if P0 shows it runs here); `pixgen animate` |
| P6 | The window |
| P7 | Export formats, packaging, translations, README, `v0.1.0` |
| P8 | Optional extras in separate processes |

Do not start a milestone before the earlier ones are done and tested. P1
needs neither the GPU nor P0's results and may run beside P0.

## Conventions

pixgen follows the conventions of Omarchy's own apps and of limgen
(`~/Work/dev/limgen`, https://github.com/jtreguer/limgen). If the
`omarchy-app` skill is available, load it before writing code. In short:

- One window, one job, keyboard first (`?` lists shortcuts, `Q` quits and asks
  when work would be lost, Space is the main action).
- C++ owns logic (QObjects with `Q_PROPERTY` and `Q_INVOKABLE`), QML owns
  layout and keys. `QGuiApplication`, Material dark style, theme accent,
  `theme.radius` for every corner.
- Every visible string through `qsTr()`/`tr()`, translations in
  `src/i18n/<code>.json`, numbers and dates through the locale.
- Heavy work through command-line tools via `QProcess` (`sd-cli`, and the
  optional Python extras of P8), never by linking their libraries.
- Headless commands for everything the window does, each with `--json`.
- Comments explain why, in full sentences. Commit messages are short and
  imperative.
- Docs and UI text in plain English: short direct sentences, no marketing
  words.
- Code taken from limgen keeps its MIT notice; note the limgen commit it was
  copied from in the commit message.

## Commands

These exist from P0 on:

```
bench/fetch [folder...]     # P0 model files into ~/.local/share/pixgen/models/ (about 32 GB)
bench/run <name> -- <sd-cli args>     # one measured sd-cli run into build/bench/<name>/, a row in runs.tsv
bench/stills <name> <model> <template> [lora:strength]   # four subjects x four images, contact sheet; model klein, klein-q4, klein-q4q4 or base
bench/video <name> <a14b|ti2v> <start.png> <prompt> ...  # one Wan clip, GIF and frame sheet
bench/rename-lora <in> <out>          # map a klein LoRA's diffusers names to ones sd-cli applies
tests/bench-tools.sh [name]           # tests for the scripts above; no GPU, no network
```

`bin/test` runs `tests/bench-tools.sh` too; it must pass before a commit.

The engine is limgen's: `bin/build-engine` in the limgen checkout builds
`sd-cli` at the pinned release into `<limgen>/build/engine/<backend>/bin/`.
The bench scripts find it through `LIMGEN_DIR` (the limgen checkout,
default `~/Work/dev/limgen`) or `PIXGEN_SD_CLI`; the app looks in limgen's
engine packages (`/usr/lib/limgen`), or in `PIXGEN_ENGINE_DIR`,
`LIMGEN_ENGINE_DIR` or `PIXGEN_SD_CLI` (section 7 of `docs/technical.md`).

These exist from P1 on:

```
bin/build      # qmake6 + make into build/pixgen
bin/test       # builds, runs the Qt tests offscreen (CLI tests through PIXGEN_BINARY), then tests/bench-tools.sh
build/pixgen [open [sprites|characters|animation]]   # the window
build/pixgen pixelate <image or folder>... [--size N] [--pick N] [--preview K] [--json]
build/pixgen palette <file, colours or images> [--output FILE.gpl]
build/pixgen doctor [--json]                     # engine, GPU, memory, installed models
build/pixgen models [list | pull ID --yes]       # models and LoRAs with their licences
build/pixgen sprite "<description>" [--size N] [--palette P] [--count N] [--json]   # raw images and sprites into the library
build/pixgen refinish <id> [--size N] [--palette P] [--json]   # a new sprite from a library raw image, no GPU
build/pixgen character new <sprite-id> --name NAME   # lock a sprite's look and palette as a character
build/pixgen pose <character> --direction back --pose walk [--json]   # four candidates, best first
build/pixgen sheet <character> [--json]          # 4x4 walk sheet, about 2.5 minutes; --cells to choose by hand
build/pixgen animate <sprite-id> --motion walk|idle|bounce|attack [--json]   # a clip and a cycle, about 2 minutes, 18 GB of RAM
build/pixgen cycle <clip-id> [--start F] [--period P] [--pick N]   # another cycle from a clip, no GPU
bench/poses <name> <reference> <template> <subject> <view> [action]   # one pose run of four, as a strip
bench/draw-templates src/templates               # redraw the CC0 pose templates
```

The library is `~/.local/share/pixgen/library/` (`XDG_DATA_HOME`); point
`XDG_DATA_HOME` elsewhere to try `sprite` without filling it.

On a machine without limgen's engine package, point pixgen at limgen's
development builds: `PIXGEN_ENGINE_DIR=~/Work/dev/limgen/build/engine`.
`PIXGEN_SD_CLI=bin/fake-sd-cli` works without a GPU.

`bin/install` comes with packaging (P7).

## Review and tests before every commit

1. Tests for the change: written or extended, shown failing against broken
   code and passing against the change (the `aldo-test-specialist` agent
   when available).
2. A review of the diff and its tests (the `vera` agent when available). Fix
   what it finds, or record why a finding was rejected.

`bin/test` must pass once it exists. Mention in the commit message that both
steps ran.

## Rules that must hold

- **No network access except a model download the user confirmed.** No
  telemetry, no update checks, no prompts sent anywhere.
- **Never commit model weights, generated images, `build/` or personal
  data.** Fixtures, screenshots and examples use made-up content: sprites
  drawn for the tests, never sprites from a game.
- **Every model and LoRA is in the catalogue with its licence, and every
  sprite's sidecar names the licence of each model and LoRA that made it.**
  A game developer must be able to check what they may sell.
- **The default catalogue allows selling what it makes.** Anything else
  (non-commercial weights, unclear Civitai permissions) is an opt-in extra,
  labelled in the window and in `--json` output, and never a default.
- A LoRA's own licence does not lift its base model's terms: a LoRA is only
  added for a base model already allowed in the catalogue.
- Files are written beside their target and renamed into place. Library
  entries are never modified after they are written.
- `sd-cli` arguments are built in one place (`SdCppEngine::arguments()`)
  for the pinned engine version only, the one limgen pins. Changing the pin
  means updating that function, its tests and `docs/models.md`, in both apps.
- Pure modules stay pure: the pixel module (grid, key, palette, dither,
  temporal hold, frame picking), the prompt builder and the progress parser
  do no I/O.
- A model or LoRA is added only with a P0-style measurement row in
  `docs/models.md`. Gated models stay out of the catalogue.

## CLI exit codes

0 success, 1 error, 2 usage, 3 not runnable here (no backend, not enough
video memory or RAM, model missing), 130 interrupted.
