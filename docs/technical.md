# pixgen: technical document

How pixgen is built. Read `design.md` first for what it does and why. Model
choices and measurements live in `models.md`. Much of the lower layer comes
from limgen (`~/Work/dev/limgen`, `docs/technical.md` there); where this
document says "as in limgen", limgen's document is the reference.

Status: written at step 0, corrected by P0's measurements (sections 4 and
6). P1 built the finish (section 5) and its two commands; P2 the engine
layer (sections 3 and 4) and `doctor` and `models` (section 9); P3 the
prompt, the job and the library (section 3), the sidecars (section 8) and
`sprite` and `refinish` (section 9); P4 characters, poses and walk sheets
(sections 3, 4, 8 and 9); P5 clips and cycles (the same sections); P6
the window (sections 2, 3, 7, 9 and 11).

## 1. Stack

- C++17, Qt 6.8 or newer (Core, Gui, Qml, Quick, QuickControls2, Network,
  Concurrent), qmake6 and make. Material style.
- No Python at runtime. The optional extras of P8 bring their own.
- Engine: stable-diffusion.cpp's `sd-cli`, the release limgen pins
  (`master-1106-532d2c1`, 15 November 2026), from limgen's engine packages,
  run through `QProcess`.
- Tests: Qt Test, run offscreen; shell tests for `bench/`.
- Target: Omarchy on Arch Linux, Wayland, Hyprland. NVIDIA first (the
  reference card), AMD and Intel through Vulkan.

## 2. Layout

```text
pixgen.pro
bin/build  bin/test  bin/install  bin/fake-sd-cli      as in limgen
src/main.cpp            app setup; `pixgen` or `pixgen open [screen]` starts the window
src/cli.{h,cpp}         the dispatcher and pixelate, palette (section 9)
src/climodels.cpp       doctor and models
src/clisprite.cpp       sprite and refinish
src/clisupport.h        what the commands share: exit codes, printing, the option parser
src/backend.{h,cpp}     the window's shared state for QML: engine, models, downloads, drafts, the GPU
src/desk.{h,cpp}        what the screens' desks share: the running job, its estimate, whether the next can run
src/spritedesk.{h,cpp}  the Sprites screen's state and actions
src/characterdesk.{h,cpp}  the Characters screen's
src/animationdesk.{h,cpp}  the Animation screen's
src/drafts.{h,cpp}      the window's drafts: a library of its own, and keeping into the real one
src/pixelimage.{h,cpp}  the QML item that shows pixel images at whole zooms on a checkerboard
src/jobsettings.{h,cpp} settings for sprite, pose and clip jobs, shared by the commands and the window
src/pixel/grid.{h,cpp}      fixed-factor reduction, grid detection (pure)
src/pixel/key.{h,cpp}       background keying and alpha threshold (pure)
src/pixel/oklab.{h,cpp}     sRGB <-> OKLab, distances (pure)
src/pixel/palette.{h,cpp}   palette files, nearest colour, k-means extraction, dithering (pure)
src/pixel/temporal.{h,cpp}  temporal hold, flicker measure (pure)
src/pixel/cycle.{h,cpp}     motion period and frame picking (pure)
src/pixel/sheet.{h,cpp}     packing, slicing, atlas JSON (pure)
src/finish.{h,cpp}      a finish recipe applied to raw images, built from the pixel modules
src/prompt.{h,cpp}      prompt building: description, sprite words, key colour, LoRA tags (pure)
src/catalogue.{h,cpp}   models and LoRAs with licences, from src/models.json   (from limgen, extended)
src/modelstore.{h,cpp}  downloads, checksums, shared and derived files          (from limgen, extended)
src/lorafile.{h,cpp}    safetensors headers and the LoRA tensor rename (pure)
src/hardware.{h,cpp}    GPU, backend, video memory, system RAM                 (from limgen, extended)
src/engine.h            Engine, its request and its errors                     (from limgen, extended)
src/sdcppengine.{h,cpp} Engine over sd-cli                                     (from limgen, extended)
src/progress.{h,cpp}    sd-cli output to progress events (pure)                (from limgen, extended)
src/library.{h,cpp}     raw images, sprites, sheets, cycles, characters        (from limgen, reworked)
src/character.{h,cpp}   a character: reference, palette, description; the store of characters
src/pose.{h,cpp}        directions, poses, their templates and words, the walk sheet layout, candidate ranking (pure)
src/sheetjob.{h,cpp}    a walk sheet: one pose job per cell, then the sheet
src/clicharacter.cpp    character, pose and sheet
src/motion.{h,cpp}      motions, their words, and the clip's start and end frames (pure)
src/clianimate.cpp      animate and cycle
src/job.{h,cpp}         one generation from the checks to the library, shared by window and CLI   (from limgen's Batch, reworked)
src/config.{h,cpp}  src/timings.{h,cpp}  src/theme.{h,cpp}  src/translator.{h,cpp}   (from limgen)
src/*.qml               the window: Main, TopBar, SetupPanel, the three screens, DraftTile, FullView, HelpOverlay
src/models.json         the catalogue, compiled in
src/templates/          pose templates drawn for pixgen by bench/draw-templates (CC0), compiled in
src/i18n/<code>.json
tests/main.cpp  tests/pixgen_tests.{pro,cpp} (P1)  tests/engine_tests.cpp (P2)  tests/sprite_tests.cpp (P3)
tests/pose_tests.cpp (P4)  tests/animation_tests.cpp (P5)  tests/window_tests.cpp (P6)
tests/bench-tools.sh  tests/data/
bench/                  P0 spike: file list, fetch, run, test sprites
```

`src/pixel/` is the one subfolder, because the finish is the largest and
most tested part. No CMake, no generated files or model weights committed.

## 3. Components

### Taken from limgen

Copied with their tests, then changed where this section says. limgen's
`docs/technical.md` section 3 describes the originals.

- **Engine, SdCppEngine, progress parser.** The request grows (section 4);
  `arguments()` stays the one place options are built, checked against the
  pinned `--help` text in `tests/data/sd-cli-help.txt`. The progress parser
  learns video runs: the high-noise and low-noise sampling stages, then the
  VAE decode of all frames.
- **Catalogue.** New roles `t5xxl` and `high-noise-diffusion-model`; a LoRA
  entry kind (file, base model id, licence class, default strength, trigger
  words, and for Wan which expert it goes to); a `minFreeRamMiB` next to
  `minFreeMiB` for each level; a `shared` mark on files limgen also lists.
- **ModelStore.** A `shared` file is looked for at the same folder and name
  in limgen's model folder (`LIMGEN_MODELS` or
  `$XDG_DATA_HOME/limgen/models`) and used from there when pixgen has no
  copy of its own; lookups compare sizes only, since hashing gigabytes on
  every lookup is too slow. `pixgen doctor --verify` checks contents, and
  `pixgen models pull <id> --verify` downloads again whatever fails, into
  pixgen's own folder, whose copy then comes first. pixgen never writes
  into limgen's folder. The first step of a pull runs from the event loop,
  so a failure at once is reported rather than lost. A LoRA whose catalogue entry says `rename: flux2` is
  rewritten after its checksum is verified, as `bench/rename-lora` does
  (tensor names only, bytes unchanged), into a second file whose checksum
  the catalogue also records; the downloaded original is kept for the
  licence notice. Limbicnation's LoRA needs this (P0).
- **Hardware.** Adds total and available system RAM (`/proc/meminfo`
  `MemAvailable`), since Wan's weights stream from RAM.
- **Library.** Reworked for pixgen's kinds of entry (section 8): raw image
  and sprite from P3; sheet, clip and cycle come with P4 and P5, characters
  in their own folder (section 7). Same rules: entries written beside their
  target and renamed into place, never overwritten, never modified
  afterwards. A raw image is the engine's PNG copied byte for byte; a sprite
  is saved from the finish. Ids as in limgen: the UTC date and six random
  hex digits (`2026-11-29-a3f9c1`). `take()` moves an entry of another
  library (the window's drafts) into this one, its files renamed with its
  id unchanged, so keeping a draft writes nothing new; an id already here
  is refused. limgen's discarding is not needed: drafts never enter the
  library until kept.
- **Config, Timings, Theme, Translator.** As in limgen, with pixgen's
  settings and paths. Config also keeps the window's sprite size, palette
  and background.

### New

- **Pixel modules** (section 5): pure functions on `QImage` and colour
  lists, no I/O.
- **Finish.** A recipe (key colour and tolerance, factor, reduction method,
  palette, dither, alpha threshold) applied to one raw image, or to a list
  of frames with the temporal hold. Stored with every sprite so it can be
  applied again.
- **Prompt.** Builds the model prompt from the description, the trigger
  words of the LoRAs used, and the key colour, in the wording P0 measured:
  `PXART4. A pixel art sprite of <description>, game asset, full body,
  centered, on a flat solid magenta background`. When a trigger already
  says "pixel art sprite" (Limbicnation's), the description follows it
  after a comma instead, as P0 asked that LoRA. The description is cleaned
  (spaces collapsed, trailing full stops and commas dropped). The key colour
  is magenta, or green for magenta and pink subjects (`--background`). The
  view ("side view", "facing left") comes with poses (P4). LoRA tags
  (`<lora:NAME:STRENGTH>`, `<lora:|high_noise|NAME:STRENGTH>` for Wan's
  high-noise expert) are added by `SdCppEngine` from the request.
- **Character.** Made from a sprite of the library: its raw image is the
  reference, its palette is locked, and its finish recipe (size, method,
  alpha, the locked palette) finishes every pose of it. A name, an id (the
  name in lower case with dashes, or given), the description (the sprite's,
  or given), the background colour and the LoRAs of the sprite. Stored in
  `characters/<id>.json`, written once like library entries; an id in use
  is refused. A sprite whose grid was left to detection (`--size native`)
  has its size locked too, so every pose comes out the same size. Every
  pose, sheet and cycle points to its character, and `refinish` keeps a
  character's palette: it refuses `--palette` and `--colors` for the sprite
  of a character, and finishes a character's raw image with the
  character's recipe.
- **Pose** (pure). The four directions (front, back, left, right) and the
  poses (stand, walk, walk-b, arms-raised, jump, lying), each with its
  template and its words: the view ("back view, facing away from the
  viewer") and the action ("walking away from the viewer, one foot
  lifted"), as P4 measured them (`models.md` section 5). Arms raised is
  drawn from the front, a jump from the side; lying has one template for
  every direction. `walk-b` is the other foot for front and back, and a
  second stride from the side. The walk sheet's layout. The ranking of
  candidates: the RMSE over RGB (0 to 1) between each candidate's raw
  image and the reference, furthest first; a candidate under half its
  run's median distance, in a run of three or more, is a near-copy. A
  candidate the library could not take has no distance and comes last.
- **Motion** (pure). The motions a sprite is animated in (walk, idle,
  bounce, attack), each with its words for the direction the sprite faces,
  its end frame, the frames kept by default and whether the cycle plays
  forward and back (section 4). The start frame: the sprite on its key
  colour, enlarged by the largest whole factor that keeps it within 384
  px, placed on whole cells of a canvas whose sides are multiples of 16.
  The end frame: the same, from the sprite as it is, one of its pixels
  lower (higher when the figure stands on the bottom row), or an eighth
  wider (as far as the room either side allows) and an eighth shorter on
  the same ground, all within the sprite's own size.
- **Templates.** Fourteen stick figures, 512x512, black on white, with a
  cue for the facing: a face from the front, a filled head from behind, a
  nose in profile (`src/templates/`, made by `bench/draw-templates`, CC0).
  A template of the user's own can be given instead; its licence is then
  unknown to pixgen and the sidecar says so.
- **Sheet job.** A walk sheet is fourteen pose jobs, one per pose of the
  layout (section 9), run one after the other; the two side strides of a
  row come from one job. Each job's candidates are filed as raw images and
  sprites like any pose, so a cell can be swapped later. The best-ranked
  candidate that is not a near-copy fills each cell, and the sheet is
  filed with its atlas.
- **Job.** Like limgen's `Batch`, for every kind of generation; P3 makes
  still sprites, P4 poses: the same job with the character's raw image and
  a template as references, the pose prompt, the character's finish, and
  the candidates ranked (above). P5 clips: a video model, its LoRA pairs
  (one file for each expert), the start and end frames written into the
  job's folder, one clip of 33 frames, filed unchanged in rows of 11 (kind
  `clip`), then the cycle (below), the estimate kept apart for each frame
  count. Checks, in order: the model is a known image or video model; each
  LoRA is known, was checked on that model and is asked for once (the
  model's default LoRAs when none are named, none with `--lora none`); the
  first level whose files are all installed is used (klein 4B: `q4_0`, then
  `q8_0`); the LoRA files are installed; the engine probe found a usable
  engine; free video memory and `MemAvailable` reach the level's
  `minFreeMiB` and `minFreeRamMiB`. Each refusal says what to do. Then one
  engine run draws `count` raw images at the model's native size (512x512
  for klein), seeds counting up from the first. Each raw image is filed,
  then finished with the recipe into a sprite filed with `source` pointing
  at it; a finish that fails (everything keyed out, say) keeps the raw image
  and reports why, so `refinish` can try other settings. When the library
  cannot take a raw image (a full disk), the images already filed are
  reported with that error and the rest are dropped. The job's files
  live in `~/.cache/pixgen/job-<random>/` and are removed afterwards,
  however the job ends. Timings are measured and blended as in limgen
  (`bench.json`, per model, level and backend) for the estimate printed
  before a run.
- **Cycle.** A clip's frames finished together with the sprite's recipe
  (its palette locked, its grid set to the clip's cell, the temporal hold),
  the loop found (or given, or the whole clip when there is none), the
  frames kept spread over it, and filed as one row of sprites with an
  atlas (kind `cycle`). `pixgen cycle` makes another from the same clip
  without the GPU.
- **Job settings.** What a sprite, a pose and a clip job are given, built
  the same way for the commands and the window: the default recipe of a
  sprite, a pose's settings from a character (its description, reference,
  recipe, background and LoRAs), and a clip's from a sprite (its
  character's recipe and description when it has one, else its own, with
  its palette locked). The commands read their options on top.

### The window (P6)

- **Drafts.** The window's jobs file into a library of their own,
  `$XDG_DATA_HOME/pixgen/drafts/<session>/`, held by
  `<session>.lock` while the window runs. Keeping a draft moves it into the
  library (`Library::take`) after everything it rests on that is still a
  draft: a sprite's raw image (`source`), a sheet's sprites (`cells`), a
  cycle's clip (`source`), a clip's sprite (`references`); each of those
  in turn. Nothing is copied or rewritten, so library entries stay as they
  were written. A window removes the folders of sessions whose lock no one
  holds (a window that closed or crashed) when it starts, and its own when
  it closes. Quitting while drafts are shown and not kept asks first.
- **Backend.** The state the screens share: the engine probe (off the UI
  thread, as in limgen), the GPU and memory, the catalogue, the setup and
  downloads (the image model's first level and its default LoRAs, or the
  video model's, the same files `pixgen models pull` fetches, with each
  licence and its class), the drafts, the library and the characters, the
  status line, and the GPU: one job at a time, whichever screen started it.
- **Desks.** One QObject per screen (`sprites`, `characters`, `animation`
  in QML), each holding its settings, its job (a `Job` or `SheetJob`, the
  same classes the commands run), and its drafts as a list of maps for
  QML. A job is prepared (`Job::prepare`) whenever its settings change, so
  the screen shows the estimate, the memory needed and available, or why
  it cannot run, before Space starts it; the check runs on a worker thread,
  since it asks `nvidia-smi` for the free video memory. Re-finishing
  (`Job::finishRaw`, `Job::makeCycle`) runs on a worker thread too, one at a
  time, the latest request winning, and files new drafts; a sheet is
  assembled again (`SheetJob::assemble`) on the UI thread, which takes a
  moment for sixteen small sprites. Keeping waits while a re-finish reads
  the files it would move.
  - Sprites: four images, each filed as a raw image and a sprite. A new size
    or palette finishes the raw images of the drafts not kept again; a kept
    sprite stays as it was kept. K keeps; C keeps and
    makes a character (a name is asked, the id is made from it); N keeps
    and opens the sprite in Animation.
  - Characters: the characters, the selected one's kept sprites, sheets and
    cycles, and either four pose candidates (ranked, near-copies marked) or
    a walk sheet (`SheetJob`, two candidates a pose). `[` and `]` put
    another candidate of its run in a cell, and the sheet is assembled
    again from the cells.
  - Animation: the library's sprites at most 384 px a side, a motion and a
    frame count; the clip as a strip of frames with the cycle's frames
    marked, and the cycle playing at its frames' durations. A new first
    frame, loop length, number of frames kept or playing order makes the
    cycle again from the clip.
- **PixelImage.** A `QQuickPaintedItem` that draws a PNG (or a rectangle of
  it: one frame of a cycle or a clip) at the largest whole zoom that fits,
  with nearest neighbour, on a checkerboard; an image larger than its place
  is drawn smaller and smoothed. Library files never change, so decoded
  images are cached by path.
- **Theme, Translator.** From limgen (Omacut's pattern): the accent and
  Hyprland's rounding followed live, the Omarchy language followed live,
  catalogs in `src/i18n/` (added in P7; until then every string is
  English, through `qsTr()` and `tr()`).

## 4. Engine

### Text to image (a sprite)

As limgen's batch, plus `--lora-model-dir <models>/loras` and LoRA tags in
the prompt. Raw images are 512x512, the size the pixel LoRAs were trained
at; the LoRA decides the block size and so the sprite size it suits (about
64 px for adirik, 100 to 128 px for Limbicnation; `models.md` section 5).
Smaller sprites are reduced further by the finish. With quantised weights
the pinned release applies LoRAs at run time (`--lora-apply-mode auto`
chooses `at_runtime`): about 10% slower and 0.4 GB more video memory on
distilled klein in P0.

After every run SdCppEngine reads `(N / M) LoRA tensors have been applied`
and fails the job when N is less than M, since a partly applied LoRA gives
wrong pictures without any other error (`tests/data/sd-cli-klein-lora-partial.log`).

### Reference edit (poses, directions, sheets from a character)

Adds `-r <character raw image>` and `-r <pose template>`, with
`--increase-ref-index` so the model can tell them apart. The pinned release
passes klein's references to the DiT as VAE latents (preset `flux2`). The
prompt, measured in P4:

```
PXART4. The <description> from image 1, drawn in the pose of the figure in image 2,
<action>, <view>, full body, same pixel art style, same colours, flat solid magenta background
```

The action must be in words: without it the model takes the direction from
the template but not the pose. The whole description, not a short name,
keeps the character's props. Only image models whose catalogue entry says
`"references": true` run poses: distilled klein, the one measured; klein
base with references lost the character in P0. A run of four candidates
takes about 20 s on the reference card.

### Video (a clip)

```
sd-cli -M vid_gen
  --diffusion-model <LowNoise.gguf> --high-noise-diffusion-model <HighNoise.gguf>
  --vae wan_2.1_vae.safetensors --t5xxl <umt5-xxl.gguf>
  --lora-model-dir <models>/loras
  -p "<prompt><lora:lightx2v-i2v-4step-low:1><lora:|high_noise|lightx2v-i2v-4step-high:1>"
  -i <start.png> [--end-img <end.png>]
  -W 384 -H 384 --video-frames 33
  --steps 4 --cfg-scale 1 --sampling-method euler
  --high-noise-steps 4 --high-noise-cfg-scale 1 --high-noise-sampling-method euler
  --flow-shift 3.0 --vae-tiling --temporal-tiling
  -o <clip>/f_%03d.png
```

These are the settings P0 settled (`models.md` section 5): about 90 s per
clip with the weights in the page cache, 130 s cold.

- `--vae-tiling --temporal-tiling` are always passed: without them the Wan
  VAE asks for 9.2 GB to encode 33 frames at 384x384 and the run fails in
  under two seconds (`tests/data/sd-cli-wan-vae-oom-no-tiling.log`).
- No `--offload-to-cpu`: the engine's own placement ran every clip within
  7.6 GB of video memory.
- Every LoRA asked for must have its `[I] load <file> using safetensors
  format` line, and every one the engine counts (image and low-noise LoRAs)
  a full `(N / N) LoRA tensors have been applied` line; otherwise the run
  fails. The pinned release prints no count for a high-noise LoRA, and for a
  LoRA file it cannot find it only warns (`can not found lora`) and draws
  without it (`tests/data/sd-cli-klein-missing-lora.log`).

- The start image is the sprite on the key colour, enlarged by a whole
  factor with nearest neighbour to about 384 px a side, padded to a multiple
  of 16 (`Motion::startFrame`). The factor is the clip's cell size, so the
  frames reduce onto the sprite's own pixels.
- The end image steers the motion (P5, `models.md` section 5). A walk and an
  attack end on the start image: the clip loops. For a walk the start is a
  mid-stride sprite (from the walk sheet) so the model has to take a step.
  An idle ends on the sprite one pixel lower, a bounce on the sprite
  squashed: from a standing pose with no other end, the model hardly moves
  (P0's slime, P5's idle). Those cycles play forward and back.
- The prompt is `<description> <motion words>, pixel art, flat solid
  magenta background, fixed camera`, with the description of the sprite's
  character when it has one.
- Frame counts are 5 to 81 in steps of four (Wan's temporal compression
  works in fours plus one); 33 by default.
- Swung props in an attack blur into the key's hue and are keyed out (P5);
  the attack is offered with that limit.
- Memory placement: the pinned release's auto-fit places weights on the
  GPU, then RAM, then disk. An explicit `--params-backend` turns auto-fit
  off; P0 needed none.

### Progress, cancel, errors

As in limgen: progress lines parsed from stderr, SIGTERM then SIGKILL after
a grace period, errors classified from exit status and output (the pinned
release can log an error and exit 0). Errors the engine logs before a
warning that it is retrying (`[W] VAE decode ran out of memory; retrying
with spatial+temporal tiling`) do not count: it recovers on its own, and
only what follows the last such retry is read
(`tests/data/sd-cli-wan-decode-retry.log`). A run that still fails after
the retry with no error line of its own (a non-zero exit, a crash) and
before saving any frame is judged on all of its output. A video run adds a RAM check before it
starts and a clear refusal when `MemAvailable` is below the level's
`minFreeRamMiB`.

## 5. The finish

Built in P1 (`src/pixel/`, `src/finish.cpp`). Every step is a pure
function with its own tests on made-up images. All colour comparisons are
in OKLab, where a distance of 0.02 is about the smallest difference people
see between flat patches.

1. **Key** (`key.cpp`). The key colour is the median of the border pixels
   (or the colour given). A pixel is background when its hue is within a
   tolerance of the key's and it has at least a third of the key's chroma
   (so dark outlines and greys never are), or when it is within 0.06 of the
   key. The hue tolerance comes from the border itself: its 90th-percentile
   hue spread plus 10 degrees, between 20 and 50, so drift toward crimson
   and soft shadows of the key hue are taken in. A key with too little
   chroma for hue to mean anything (grey, white) uses a colour distance
   instead. Only background connected to the border is removed by hue;
   enclosed areas are removed when within 0.08 of the key and at least 16
   pixels, so pink clothing and small details survive a magenta key. Last,
   two passes peel anti-aliased edge pixels: a sprite pixel next to the
   background whose colour lies (within 12 levels) on the straight line in
   sRGB between the key and a sprite neighbour, at least a third of the way
   to the key. The test is in sRGB because soft edges are mixes made there,
   by the model's decoder and by resampling; in OKLab the blend is off the
   line. An image with its own transparency is not keyed: alpha of at
   least one half is sprite.
2. **Cell size** (`grid.cpp`). Given (`--cell`), from the size asked for
   (`--size`, cell = image size / sprite size), or detected:
   - First, whether there is a grid at all: 2x2 cells, at the best of their
     four phases, keep at least 80% of the sprite's colour variance in an
     enlarged image (91 to 97% for P0's model output) and much less in art
     already at one pixel per cell (64 to 69% for pixgen's own finished
     sprites). Below 80%, the cell size is 1.
   - Then the autocorrelation of each row's and column's edge signal (the
     OKLab distance between neighbours, where either is sprite), averaged
     over all lines. Model output is pixel art only locally: blocks are even
     within a patch, but their phase drifts across the image, so edges summed
     down whole columns cancel out, and P1's first detection, which did
     that, found no period on any real image. The per-line autocorrelation
     does not depend on phase. The cell size is the first peak after lag 1
     that rises above the dip before it and reaches 60% of the highest peak
     (smaller bumps are noise, later peaks are multiples), refined between
     whole lags by a parabola through the peak and its neighbours.
   - Confidence is how far the peak stands above the dip before it, as a
     share of its height: near 1 for clean enlarged art, 0.1 to 0.8 for
     model output. Under 0.2 the command suggests `--size` or `--cell`.
   - Detection uses about eight frames spread over a clip; the frames share
     the grid, since a grid that moved between frames would make them
     flicker.
3. **Phase and reduce.** The phase on each axis is the one whose evenly
   spaced lines carry the most edge strength summed down the image: the
   best single fit to a drifting grid. It is reported within half a cell
   either way. The sprite is `round(image size / cell)` cells a side (or the
   size asked for). A source pixel belongs to the cell its centre falls in.
   A cell is opaque when at least half its pixels are sprite (`--alpha`).
   Its colour is the k-centroid (two clusters started from the darkest and
   lightest pixel, eight iterations; the larger cluster's centre, ties to
   the darker, since outlines are dark), or the most common colour after
   merging near-equal ones, the plain mean, or the centre pixel
   (`--method`).
4. **Palette** (`palette.cpp`). Given (`--palette`: `.gpl`, `.hex`,
   paint.net `.txt`, or colours typed out), or extracted from the reduced
   sprites, every frame together, by k-means in OKLab (k-means++ seeding
   with a fixed seed, so the same input gives the same palette), up to
   `--colors` colours (default 32). Each extracted colour is the member of
   its cluster nearest the centre, so the palette keeps the image's own
   colours rather than averages. Sorted dark to light.
5. **Map and dither.** Each opaque pixel takes the nearest palette colour.
   With `--dither bayer2` or `bayer4`, a pixel between its two nearest
   colours takes the second one where its position along the line between
   them passes the Bayer threshold, but only when the two are within 0.15 of
   each other; further apart the pattern reads as noise. Never error
   diffusion, which moves between frames.
6. **Frames.** The temporal hold: a pixel keeps its previous frame's colour
   while that colour is at most 0.02 further from the measured colour than
   the nearest one is (`--hold`). The flicker measure is the share of
   pixels going A to B to A over three frames. On P0's walk clip the hold
   took flicker from 6% to 3.5%.
7. **Cycle** (`cycle.cpp`). The mean difference between frames `lag` apart,
   for every lag where at least a quarter of the clip can be compared (a
   pixel opaque in only one frame counts 0.5). The loop is the lag with the
   lowest difference among local lows that are at most 75% of the highest
   difference at shorter lags, so noise in a still clip finds nothing. On
   P0's walk it is 16 (one full stride), not 8 (the other leg forward).
   `--pick N` keeps N frames evenly spread over one loop from `--start`.
8. **Sheet** (`sheet.cpp`). Frames packed left to right in rows of
   `--columns`, and an atlas in Aseprite's JSON layout (`frames` as an
   array with `frame`, `duration`; `meta` with the image name and size),
   which Godot, Unity and Phaser importers read.

## 6. Memory

- **Video memory**, as in limgen: each level has `minFreeMiB`; the engine's
  auto-fit places the weights; a run that runs out is retried once with
  `--vae-tiling`.
- **System RAM**, new: video levels have `minFreeRamMiB`. Wan 2.2 I2V A14B
  at Q3_K_M is about 14.4 GB of experts, 3.7 GB of text encoder (umt5-xxl at
  Q4_K_M) and 0.25 GB of VAE. In P0 a clip took `MemAvailable` from 22 to
  23 GB down to about 4 GB, so the level's `minFreeRamMiB` is 18000; below
  it pixgen refuses with exit 3 and the figures. A klein job at Q8_0
  takes up to about 9 GB of `MemAvailable` (its level's `minFreeRamMiB` is
  9000), at Q4_0 with the Q4_K_M encoder about 2.7 GB (4000), and never runs
  beside a Wan job.
- Weight pages are memory-mapped and count in the engine's resident size
  (38 GB for a Wan run), so resident size is no guide; `MemAvailable` is.

## 7. Files and paths

| Path | Contents |
|---|---|
| `~/.config/pixgen/config.json` | `engine`, the backend whose build runs (P2); the window's `size`, `palette` (a file name in the palettes folder, or empty for extracted) and `background` (P6) |
| `~/.local/share/pixgen/models/<folder>/` | downloaded and derived files (`PIXGEN_MODELS` overrides); `<file>.part` while downloading or deriving |
| `~/.local/share/pixgen/models/.download.lock` | held while a pull runs, so two pixgen processes never write the same file |
| `~/.local/share/limgen/models/<folder>/` | read only: shared files are used from here when present at the right size (`LIMGEN_MODELS` overrides) |
| `~/.local/share/pixgen/library/<yyyy-mm>/<id>.png` and `.json` | raw images, sprites, sheets, clips and cycles, with sidecars |
| `~/.local/share/pixgen/drafts/<session>/` and `<session>.lock` | the window's drafts until kept, laid out like the library; removed when no window holds the lock |
| `~/.local/share/pixgen/characters/<id>.json` | characters, written once |
| `~/.local/share/pixgen/palettes/` | the user's palettes (`.gpl`, `.hex`, `.txt`), offered in the window's palette choice |
| `~/.local/state/pixgen/bench.json` | measured timings, for estimates |
| `~/.cache/pixgen/job-<random>/` | a running job's files; removed after |
| `/usr/lib/limgen/<backend>/sd-cli` | the engine, from limgen's engine packages; `PIXGEN_ENGINE_DIR` or `LIMGEN_ENGINE_DIR` name another folder of `<backend>/sd-cli` or `<backend>/bin/sd-cli` (limgen's development builds), and `PIXGEN_SD_CLI` one program |

All honour the XDG variables.

## 8. Metadata

One JSON sidecar per library entry, written once and never changed:

- `id`, `kind` (`raw`, `sprite`; later `sheet`, `clip`, `cycle`),
  `created` (UTC, ISO 8601), `character` (null until P4).
- `description` (as typed, cleaned), `prompt` (as sent, without LoRA
  tags), `background` (`magenta` or `green`), `seed`, `steps`, `cfg`,
  `sampler`.
- `model`: `id`, `name`, `level`, and `files`: each file's role, name and
  SHA-256 (the preview decoder left out, since it does not change the
  image).
- `loras`: `id`, `name`, `file`, `sha256`, `strength`, `expert` (null for an
  image model, `low` or `high` for Wan), and `licence` (`id`, `class`).
- `references`: library ids or template names (empty until P4).
- `engine`: `name` (`sd-cli`), `version`, `backend`.
- `licences`: every model and LoRA involved (templates from P4), each with
  `for` (`model`, `lora`), `id`, `name`, `publisher` and `licence` (`id`,
  `class`, `summary`, `url`). A sprite's sidecar carries its raw image's
  list, so the sprite alone says what a game may do with it.
- `size`: the image's own size: 512x512 for a raw image, the sprite's for a
  sprite.
- For a pose: `character` (its id), `references` (`{"library": <raw image
  id>}` and `{"template": <name>}`, or `{"file": <name>}` for the user's
  own), `pose` (`direction`, `pose`, `template`), and in `licences` the
  template: pixgen's are CC0-1.0, `sellable`; the user's own are `unknown`,
  `restricted`, with "check that you may use it".
- For a raw image `source`, `finish` and `palette` are null. A sprite has
  `source` (its raw image's id), `finish` (the recipe, below), `palette`
  (`source`: `given` or `extracted`; `file`: the palette file's name, or
  null; `colors`), and the `grid` and `key` found, as `pixelate --json`
  reports them.

The recipe, as stored and as `refinish` reads it:

```json
{"key": {"mode": "auto"}, "grid": {"longest": 64}, "method": "kcentroid", "alpha": 0.5,
 "palette": null, "colors": 32, "dither": "none", "hold": 0.02}
```

`key.mode` is `auto`, `none` or `colour` (with `colour`); `grid` is `{}`
(detected), `{"cell": 4.5}`, `{"longest": 64}` or `{"size": [w, h]}`;
`palette` is null (extracted) or a list of hex colours.

A sheet's sidecar: `id`, `kind` (`sheet`), `created`, `character` (or
null), `size` (the sheet's), `frame` (one cell's size), `columns`, `rows`,
`cells` (each `name` and `sprite` id, row by row), `palette` (the colours
of the cells, which share the character's), `atlas` (Aseprite's JSON
layout, frames named after the cells), and `licences`: every model, LoRA
and template of every cell, once each.

A clip's sidecar: what a sprite's has (description, prompt, model, LoRAs
with `expert` `low` or `high`, engine, licences, seed, background,
character), with `references` (`{"library": <sprite id>}`), `motion`
(`motion`, `direction`, `words`, `end`: `same`, `lowered` or `squashed`,
`pingpong`, `pick`), `steps` (high-noise and low-noise), `frames`, `fps`
(16), `factor` (the cell size), `columns` (11), `frame` (one frame's size)
and `finish` (the recipe its cycles are finished with). A cycle's sidecar:
the clip's, with `source` (the clip's id), `cycle` (`start`, `period`,
`found`, `score`, `frames` kept, `pingpong`), `finish`, `palette`,
`flicker` (`before` and `after` the hold), `grid`, `key`, `frame`, and
`atlas`: Aseprite's layout, each frame's duration the loop's time over the
frames kept, and one tag named after the motion, `forward` or `pingpong`.

A character's file: `id`, `name`, `description`, `created`, `sprite` and
`raw` (library ids), `size`, `background`, `palette` (the locked colours),
`finish` (the recipe, with the palette set to them), and `loras` (`id`,
`strength`).

## 9. CLI

Every command takes `--json`. Built in P1:

```
pixgen pixelate <image or folder>... [--size N|WxH | --cell PX] [--key auto|none|#rrggbb]
                [--method kcentroid|dominant|mean|centre] [--alpha SHARE]
                [--palette FILE|COLOURS | --colors N] [--dither none|bayer2|bayer4]
                [--hold DIST] [--pick N [--start F] [--period P]] [--columns N] [--fps N]
                [--frames FOLDER | --output FILE] [--preview SCALE] [--json]
pixgen palette <palette file, colours, or images>... [--colors N] [--output FILE.gpl|.hex]
               [the finish options above, for images] [--json]
```

- One image gives one sprite, by default beside it as `<name>-pixel.png`.
  Several images, or a folder (its PNGs in name order), are frames of one
  clip: they share key colour, grid and palette, and give a sheet with its
  atlas (`<folder>-sheet.png` and `.json` beside the folder, or
  `--output`), or one PNG per frame with `--frames`.
- `--size N` sets the longer side and the other follows the image's shape,
  so cells stay square; `--size WxH` is taken as given; `--size native`
  keeps the grid found in the image (the default for `pixelate`).
  `--palette` and `--colors` together are refused.
- `--preview K` (2 to 32) also writes a copy enlarged K times with nearest
  neighbour, for looking at; the scale stops where a side would pass 8192
  pixels, and the file name says the scale used (`-x8.png`).
- Every file to be written (sprite or sheet, atlas, previews, numbered
  frames, a palette file) is planned before anything is written, and any
  that would replace an input, symbolic links included, is refused:
  originals are never written. Folders for outputs are created.
- A `--palette` value that looks like a file (it has a `/` or ends in
  `.gpl`, `.hex` or `.txt`) and does not exist is reported as missing.
- An image keyed out completely is an error, with or without a palette.
- `--json` reports the size, the grid (cell, offset, whether detected, its
  confidence), the key (mode, colour, hue tolerance, share removed), the
  palette (source and colours), for frames the kept frames, flicker before
  and after the hold and the loop found, and every file written.
- `pixgen palette` prints a palette file or list, converts it with
  `--output`, or extracts one from images after finishing them, so the
  palette is the sprite's.
- `pixgen doctor` (P2) probes the engine (version must be the pin, a GPU
  device must be listed), reads free video memory and `MemAvailable`, and
  reports every model level and LoRA as installed or not, and runnable here
  or not, with what to do. Exit 0 when the default image model can run,
  3 otherwise. `--verify` also checks every file's SHA-256.
- `pixgen models` lists models (kind, licence and class, levels, size to
  download, whether each runs here) and LoRAs (bases, strength, trigger,
  licence and class). `pixgen models pull <id>` fetches a model's level and
  the LoRAs used by default with it, or one LoRA, after printing each
  licence, every file and the space it takes; without `--yes` it asks, and
  without a terminal it refuses (exit 2). Derived files are made after the
  downloads. Ctrl+C pauses (exit 130); the same command resumes.

Built in P3:

```
pixgen sprite "<description>" [--size N|WxH|native | --cell PX] [--method M] [--alpha SHARE]
              [--palette FILE|COLOURS | --colors N] [--dither D] [--count N] [--seed N]
              [--model ID] [--lora ID[:STRENGTH]]... | --lora none] [--background magenta|green]
              [--engine B] [--json]
pixgen refinish <id> [the finish and palette options above] [--key auto|none|#rrggbb] [--json]
```

- `sprite` runs a job (section 3): `--count` images (1 to 8, default 4)
  from the default image model and its default LoRAs, each filed as a raw
  image and finished into a sprite of `--size` (default 64; the models draw
  65 to 170 px at 512x512, `models.md` section 5). It prints each sprite's
  id and path, and on stderr the estimate when one is known and each image
  as it is drawn. `--json` gives the model, level, LoRAs, prompt, first
  seed, the estimate, the licences, and for each image the sprite (id,
  path, size, grid, key, palette) and its raw image (id, path), or the
  error that kept it from being finished. A model or LoRA that is not
  `sellable` is named on stderr with its terms.
- `refinish` makes a new sprite from a sprite's raw image (or from a raw
  image), with no model run. A sprite's stored recipe is the starting point
  and only the options given change it: a new `--palette` replaces the
  stored one, `--colors` asks for an extracted palette, `--size` replaces
  `--cell` and the other way round. A raw image starts from `sprite`'s
  defaults. The sprite it started from stays as it is; `--json` names it as
  `from`.
- Exit codes: 2 for bad options, an unknown model, LoRA or library id; 3
  when files are missing or memory is short, with the figures; 1 when the
  engine fails, or when any image could not be finished (the others are
  kept and reported); 130 on Ctrl+C, with nothing added to the library.

Built in P4:

```
pixgen character new <sprite-id> --name NAME [--id ID] [--description TEXT] [--json]
pixgen character list [--json]
pixgen character show <id> [--json]
pixgen pose <character> [--direction front|back|left|right]
            [--pose stand|walk|walk-b|arms-raised|jump|lying] [--template FILE]
            [--count N] [--seed N] [--model ID] [--lora ...] [--engine B] [--json]
pixgen sheet <character> [--count N] [--seed N] [--model ID] [--lora ...] [--engine B] [--json]
pixgen sheet <character> --cells ID,ID,... [--json]
```

- `character new` makes a character from a sprite of the library (section
  3). The id defaults to the name in lower case with dashes.
- `pose` draws `--count` candidates (default 4) of the character in a
  direction (default front) and pose (default stand), finished with the
  character's recipe, filed as raw images and sprites, and listed best
  first: furthest from the reference, near-copies marked. A pose that has no
  template for the direction (arms raised from the side, a jump from the
  front) is refused with the directions it has. `--template` uses the
  user's own figure, with the direction and pose words still from
  `--direction` and `--pose`, so the pair must be one pixgen has words for. The model is the default image model and the
  LoRAs are the character's, unless `--model` or `--lora` say otherwise.
- `sheet` draws a 4x4 walk sheet: rows front, left, right, back; in each,
  walk, stand, walk again (`walk-b` from the front and back, a second
  stride from the side), then arms raised (front), a jump (left, right) or
  lying (back). Fourteen runs of `--count` candidates (default 2; at least
  2 for the side strides), about two and a half minutes on the reference
  card. It
  prints the sheet's id and path, and with `--json` the cells, each with
  the sprite chosen and the other candidates, so a script can build
  another sheet with `--cells`. Seeds count up from `--seed` across the
  runs, one per image, so no two images share one. Ctrl+C keeps the poses
  already filed and makes no sheet; if a run gives no sprite at all, the
  sheet fails, and `--json` still lists the cells drawn so far.
- `sheet --cells` builds a sheet from 16 sprites of the character (its
  poses, and the sprite it was made from), row by row, without the GPU. A sprite of another character or another size is
  refused (exit 2).
- Exit codes as for `sprite`: 2 for bad options, an unknown character,
  model or LoRA, a model without references; 3 when not runnable; 1 when a
  cell has no sprite (its poses stay in the library); 130 on Ctrl+C.

Built in P5:

```
pixgen animate <sprite-id> [--motion walk|idle|bounce|attack] [--direction D] [--words TEXT]
               [--frames N] [--pick N] [--seed N] [--model ID] [--lora ...] [--engine B] [--json]
pixgen cycle <clip-id> [--start F] [--period P] [--pick N] [--hold DIST] [--pingpong | --forward] [--json]
```

- `animate` runs a clip job (section 3) from a sprite of the library, at
  most 384 px a side. The direction is the sprite's pose, else front;
  `--words` replaces the motion's words, while the end frame and the frames
  kept stay `--motion`'s. A walk from a sprite that is not a walk pose is
  drawn, with a note (and `note` in `--json`) naming the `pose` command
  that makes a mid-stride one, unless `--words` describes the motion. Before it starts it prints the estimate and the memory
  needed and available; below the level's `minFreeRamMiB` it refuses with
  exit 3 and both figures. It prints the clip's and the cycle's ids and
  paths, the loop and the flicker; `--json` gives them with the frames
  kept. A clip whose cycle cannot be made exits 1; the clip stays.
- `cycle` makes another cycle from a clip without the GPU: another first
  frame, loop length, number of frames, hold, or playing order.

Planned:

| Command | Milestone |
|---|---|
| `pixgen doctor [--verify] [--engine B]`, `pixgen models [list | pull ID [--level L] [--yes]]` | P2, built |
| `pixgen sprite`, `pixgen refinish` | P3, built |
| `pixgen character new|list|show`, `pixgen pose`, `pixgen sheet` | P4, built |
| `pixgen animate`, `pixgen cycle` | P5, built |
| `pixgen export <id> --format sheet|frames|gif`, `pixgen licences <id>` | P7 |
| `pixgen open [sprites|characters|animation]` | P6, built |

Built in P6: `pixgen` with no command, or `pixgen open`, starts the
window; `pixgen open characters` (or `sprites`, `animation`) opens on that
screen. Anything else after `open` is answered as a command (exit 2).

Exit codes as in `CLAUDE.md`.

## 10. Packaging

`pixgen` Arch package depending on `qt6-declarative`, `qt6-base` and one
of limgen's engine packages (`limgen-engine-vulkan` by default). No engine
of its own. Desktop file, icon, translations as in limgen.

## 11. Testing

- `bin/test` builds and runs the Qt tests offscreen, then
  `tests/bench-tools.sh`. `tests/main.cpp` runs every test class
  (`PixgenTests` for P1, `EngineTests` for P2, `SpriteTests` for P3, `PoseTests` for P4, `AnimationTests` for P5,
  `WindowTests` for P6);
  `bin/test <name>` runs one test from whichever class has it.
- Pixel modules: tests on small images drawn in code (a 4x4 checker
  enlarged 8x with noise added, a figure on magenta with a white enclosed
  gap, a two-frame flicker case, a synthetic walk with a known period).
- `sd-cli` arguments and progress parsing against captured real output from
  P0 (`tests/data/`).
- `bin/fake-sd-cli` from limgen, extended: reference images must be PNGs,
  LoRA tags must name files in `--lora-model-dir` and print the engine's
  applied-tensor lines (`FAKE_SD_CLI_MODE=lora-partial` prints 86 of 172),
  and `-M vid_gen` prints the real stage lines (encode tiles with the same
  total as the steps, on purpose) and writes numbered frames (for a prompt
  on a flat key colour, the made-up sprite with its body changing shade
  every four frames, a loop of eight). A prompt that
  asks for a flat magenta or green background gets a made-up sprite of 8 px
  blocks on that colour, so the finish has something to work on;
  `FAKE_SD_CLI_MODE=blank` draws a plain image instead, which the finish
  keys out completely, and `FAKE_SD_CLI_BLANK_IMAGES=1,2` draws only the
  listed images of a batch (numbered from 0) that way, for a job in which
  some images can be finished and some cannot. `FAKE_SD_CLI_HANG_FROM=N`
  makes the Nth image call of the log, and every later one, hang as
  `MODE=hang` does, so a test can interrupt a sheet after some runs; `FAKE_SD_CLI_BLANK_FROM=N`
  does the same for `MODE=blank`, so a sheet can fail at a later run.
  `FAKE_SD_CLI_KEEP_DIR=DIR` makes a video call copy its start and end
  frames to `DIR/<n>-init.png` and `DIR/<n>-end.png`, since the job folder
  is removed afterwards. `FAKE_SD_CLI_MODE=retry-ok` and `retry-fails` play
  the engine's own retry of a Wan decode that ran out of memory, then save
  every frame, or stop with exit 1. A hanging fake leaves when its parent
  is gone, so a test that dies first leaves no engine behind.
- Downloads go to an HTTP server inside the test, through a network manager
  that refuses every other host (from limgen's tests); the commands run as
  child processes with `PIXGEN_DOWNLOAD_BASE` pointing at it.
- Overrides with `PIXGEN_*` names point every path at temporary folders:
  `PIXGEN_SD_CLI`, `PIXGEN_ENGINE_DIR`, `PIXGEN_MODELS`, `LIMGEN_MODELS`,
  `PIXGEN_CATALOGUE`, `PIXGEN_DOWNLOAD_BASE`, `PIXGEN_NVIDIA_SMI`,
  `PIXGEN_DRM_ROOT`, `PIXGEN_MEMINFO`, `XDG_CONFIG_HOME`, and from P3
  `XDG_DATA_HOME` (the library), `XDG_STATE_HOME` (timings) and
  `XDG_CACHE_HOME` (job folders).
- The window: the drafts and `Library::take` on made-up entries; the desks
  driven through their properties and slots with `bin/fake-sd-cli`, as QML
  would (a batch, keeping, a character, a pose, a sheet and a cell swap, an
  animation and a new cycle, one GPU job at a time); `Main.qml` loaded
  offscreen with every screen shown, failing on any QML warning.
- Real engine runs are manual and recorded in `models.md`.

## 12. Milestones

| # | Deliverable |
|---|---|
| P0 | Spike, no app code. Measure on the reference card: Limbicnation and adirik LoRA strength sweeps in `sd-cli`; the svntax sheet LoRA on klein base and distilled; klein with character and pose references; Wan 2.2 I2V A14B Q3_K_M at 384x384 and 33 frames (time, peak video memory, peak RAM), with and without lightx2v, with the walk LoRA, with start = end; TI2V 5B on the same sprite. Capture `--help`, image, edit and video progress output into `tests/data/`. Write the results and the chosen defaults into `models.md`. |
| P1 | Done: `pixgen.pro`, `bin/build`, `bin/test`; the pixel modules (`src/pixel/`), Finish; `pixgen pixelate`, `pixgen palette`. Tried on P0's raw images and clips. |
| P2 | Done: engine layer from limgen, extended (section 3): references, LoRAs, video, the LoRA check, shared and derived files, system memory; `pixgen doctor`, `pixgen models [list|pull]`. Checked against the real engine (`models.md` section 5). |
| P3 | Done: Prompt, Job, Library, Timings; `pixgen sprite`, `pixgen refinish`. klein 4B at Q4_0 measured against Q8_0 (`models.md` section 5). |
| P4 | Done: Character, pose templates, sheets; `pixgen character`, `pixgen pose`, `pixgen sheet`. Poses measured (`models.md` section 5). |
| P5 | Done: clip jobs, cycles; `pixgen animate`, `pixgen cycle`. Motions measured (`models.md` section 5). |
| P6 | The window: three screens (section 3), drafts, setup and downloads; `pixgen open`. |
| P7 | Export formats, `pixgen licences`, packaging, translations, README, `v0.1.0`. |
| P8 | Optional extras in separate processes: RD Flow 64 (non-commercial, opt-in), BiRefNet matting, the Girona inbetweener, Z-Image Turbo with tarn59 as a second style. |

## 13. Risks

- **Animation may not run here.** Wan A14B needs more RAM than a normal
  desktop leaves free, and no 8 GB sprite run has been published. P0
  decides; pixgen is useful without it (stills, poses, walk sheets).
- **LoRA loading in sd.cpp is unproven** for these klein LoRAs, and the
  rsLoRA strengths reported elsewhere differ by a factor of 20. P0.
- **Engine churn.** Shared with limgen: one pin, one argument builder,
  tests against `--help`.
- **Training-data provenance** of community LoRAs is mostly unknown. The
  licence class records what the publisher states; the README says that
  this is all pixgen can check.
- **Grid reduction quality** differs between sprite styles, and the public
  pipelines disagree on direct reduction versus redrawing. The finish
  offers both reduction methods and keeps the raw image so either can be
  applied later.
