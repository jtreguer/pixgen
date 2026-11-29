# pixgen: design document

pixgen (PIXel art GENeration) makes pixel-art sprites for 2D games with
image and video models that run on the user's own machine. This document
says what it does and why. `technical.md` says how, and `models.md` records
which models it runs and why they were chosen. The research behind both is
in `reports/Pixel art sprite generation models.md` and `research_notes/`.

Status: design written (step 0); P0 (the engine spike), P1 (the finish),
P2 (the engine layer), P3 (still sprites), P4 (characters, poses and walk
sheets) and P5 (animation), from the command line, and P6 (the window),
done.

## 1. Purpose

A small game needs hundreds of sprites: characters in four or eight
directions, walk and attack cycles, monsters, props. Drawing them takes
weeks. Hosted generators (Retro Diffusion, PixelLab, Scenario) charge per
image or per month, need an account and send every prompt to a third party,
and open tools such as ComfyUI workflows assume a 24 GB card and a node
graph.

pixgen does the job on an ordinary 8 GB card, from the keyboard, and gives
back sprites a game can use as they are: on a real pixel grid, in the
palette the game uses, with a transparent background, as single images,
sheets or frame sequences, with every model and LoRA licence recorded.

## 2. Background

- Open image models (FLUX.2 klein 4B, Z-Image Turbo) draw convincing pixel
  art with a LoRA, but the result is "fake" pixel art: large images whose
  blocks are uneven, with in-between colours and soft edges. Turning it into
  real sprites is a deterministic step: find the grid, keep one colour per
  cell, map to a palette, key out the background.
- Image models keep a character's look when given a reference image, and
  can redraw it in a new pose or direction, but they have no memory across
  frames, so animations drawn frame by frame do not move well. The working
  open pipelines take motion from a video model, Wan 2.2 I2V A14B, and then
  reduce its frames onto the grid and palette.
- stable-diffusion.cpp runs all of these on consumer GPUs. limgen already
  builds it at a pinned release, measured on the reference card (an RTX 3070
  Ti with 8 GB).

## 3. Goals

1. Make a sprite from a short description at a chosen size (16 to 128
   pixels a side), on a true pixel grid, in a chosen palette, with a
   transparent background.
2. Keep a character: draw it once, then make it again in other poses and
   directions with its look and palette unchanged.
3. Make walk sheets for humanoid characters in four directions.
4. Make short animation cycles (walk, idle, attack, effects) from one
   sprite, on this machine if it can, and say so plainly when it cannot.
5. Hold every frame of a character to one palette, without flicker.
6. Export what game engines import: PNG sheets with a JSON atlas, one PNG
   per frame, and a GIF to look at.
7. Run entirely offline after the first model download. No account, no
   telemetry, no prompts leaving the machine.
8. Make licences plain: the default models allow selling what they make,
   anything else is opt-in and labelled, and every sprite records what made
   it.
9. Be scriptable: every action the window offers also exists as a command
   with `--json`.
10. Follow the Omarchy app conventions: one window, keyboard first, theme
    accent and corner rounding, the user's language, installed as an Arch
    package.

## 4. Non-goals

- A pixel-art editor. pixgen makes sprites; Aseprite, LibreSprite and
  Pixelorama exist for touching them up. pixgen opens nothing for editing
  beyond choosing frames.
- Tile sets, terrain and UI art at first. They may come later; the pixel
  module would serve them unchanged.
- LoRA training inside the app.
- Hosting or redistributing model weights. They are downloaded from their
  publishers at the user's request, with the licence shown first.
- Cloud generation, accounts, prompt sharing. Hosted services remain the
  user's fallback for what this card cannot run, and pixgen does not call
  them.
- Replacing limgen. Theme backgrounds and generic images stay there.

## 5. Principles

- **The finish decides the quality.** Models make large, approximate
  images; pixgen's own deterministic code (grid, palette, key, frame choice)
  makes them sprites. That code is tested without a GPU and gets the most
  care.
- **One palette per character.** A character's palette is fixed when it is
  made and applies to every sprite, sheet and frame made from it afterwards.
- **Keep the raw image.** The model's large output is stored unchanged
  beside the sprite made from it, so a new palette or grid can be applied
  without generating again.
- **Local and private.** Network access only to download a model the user
  chose.
- **Honest about cost.** Before a download: size, licence, disk space left.
  Before a generation: the expected time on this machine, and for video the
  RAM it needs. An animation that would take ten minutes says so first.
- **Honest about licences.** Section 9.
- **Reproducible.** Every sprite records the prompt, seed, models, LoRAs and
  strengths, references, palette and finish settings it was made with.
- **Say what's wrong.** Not enough video memory or RAM, a missing model, a
  grid that cannot be found: reported in the window and on stderr, with what
  to do next.

## 6. Concepts

- **Sprite.** One finished image at its final size (for example 32x32), with
  binary transparency, every pixel from the palette.
- **Raw image.** What the model drew, 512x512, the size the pixel LoRAs
  were trained at. Its pixel blocks are 3 to 8 px by model, LoRA and
  subject, so its own pixel grid makes a sprite of 65 to 170 px (P1,
  `models.md` section 5); the sheet LoRA's whole sheet is 128 px (32 px a
  cell). The finish turns the raw image into the sprite at its own grid, or
  at the size the user asks for, reducing further.
- **Finish.** The deterministic steps from raw image to sprite: key out the
  background, reduce the grid by the known factor (k-centroid by default),
  threshold alpha, map every pixel to the nearest palette colour in OKLab,
  optionally dither (Bayer, never error diffusion).
- **Palette.** A list of colours: from a `.hex` or `.gpl` file, picked by
  hand, a known retro palette, or extracted from a character's first sprite
  (k-means in OKLab, up to 32 colours).
- **Key colour.** The flat background colour the model is asked for
  (magenta by default, green for magenta-heavy characters), removed by hue
  from the border inwards, so enclosed gaps and white clothing survive.
- **Character.** A named reference sprite and its raw image, a palette, and
  a description. New sprites of the character use the reference image.
- **Pose template.** An image showing the pose or direction wanted, given
  to the model beside the character reference: pixgen's are stick figures
  drawn for it (CC0), with a face, a filled head or a nose to show which way
  they face; the user may give their own.
- **Sheet.** Several sprites of one character in a grid. The walk sheet is
  4x4: three walk frames in each of four directions plus jump, arms raised
  and lying poses.
- **Clip.** A video model's output for one animation: 33 frames at 8x the
  sprite size, stored as lossless PNGs.
- **Cycle.** The frames picked from a clip (4 to 8 by default) that loop as
  one animation, finished with the character's palette and the temporal hold.
- **Temporal hold.** A pixel keeps its colour from the previous frame while
  the new colour is close to it (0.02 in OKLab), so shade boundaries do not
  blink.
- **Model, LoRA, engine.** As in limgen: a model is a set of files plus
  settings in the catalogue; a LoRA is a small adapter for one base model,
  with its own licence and strength; the engine is `sd-cli`, one build per
  GPU backend.
- **Licence class.** Every catalogue entry is `sellable` (outputs may go
  into a game that is sold), `restricted` (conditions apply, shown in full)
  or `non-commercial`. Only `sellable` entries are installed or chosen by
  default.

## 7. User workflows

### 7.1 First run

As in limgen: a hardware check (GPU, backend, video memory, RAM, disk), the
default model set proposed with sizes and licences (FLUX.2 klein 4B, its
encoder, the pixel LoRAs: about 6 GB, or only the LoRAs when limgen already
has klein), and the animation models offered separately, with the RAM they need
and whether this machine has it.

### 7.2 A single sprite

1. The user types what the sprite shows ("knight with a lantern") and picks
   a size (16, 24, 32, 48, 64, 96, 128) and a palette.
2. Space makes four raw images on the key colour, shown finished, each with
   its raw image a key press away.
3. Arrows choose, K keeps one into the library; exporting it comes with
   P7.
4. A different palette or finish setting re-finishes the same raw images at
   once, without the GPU.

### 7.3 A character

1. Keeping a sprite with C makes it a character: its palette is locked and
   its raw image becomes the reference.
2. From a character: new directions (front, back, left, right) and poses
   (standing, walking, arms raised, jumping, lying) from the built-in pose
   templates or one the user supplies, four candidates at a time with
   near-copies of the reference ranked last; a 4x4 walk sheet (humanoids),
   about two and a half minutes, whose cells can be swapped for other
   candidates;
   and, when this machine can run the video model, an animation. The four
   diagonals need three-quarter templates and wait for a later milestone.

### 7.4 An animation

1. The user picks a character sprite, a motion (walk, idle, bounce,
   attack) and a frame count. Walks loop on their own start; an idle or a
   bounce is drawn towards an end frame pixgen makes from the sprite (one
   pixel lower, or squashed) and plays forward and back.
2. pixgen shows the estimate ("about 2 minutes, needs 18 GB of RAM, 23 GB
   available") and starts on Space.
3. The clip arrives as a strip of frames with the picked cycle marked and
   playing at the chosen frame rate; the user can move the cycle's start and
   length, and the frames re-finish at once.
4. K keeps the cycle; export writes the sheet, the atlas and a GIF.

If the machine cannot run the video model, the animation entry says why and
what would change it (more RAM, closing programs), and walk sheets from the
image model remain.

### 7.5 From scripts and agents

```
pixgen sprite "knight with a lantern" --size 32 --palette game.gpl --count 4 --json
pixgen pixelate raw.png --cell 8 --palette game.gpl --output knight.png
pixgen refinish <sprite-id> --size 32 --palette other.gpl --json
pixgen pose <character> --direction left --json
pixgen sheet <character> --json
pixgen animate <sprite-id> --motion walk --frames 6 --json
pixgen export <id> --format sheet --output knight-walk.png
```

## 8. Interface

One window, dark Material style, the theme accent, Hyprland's rounding.
Three screens reached from the top bar and by number keys: Sprites (the
description, size, palette and the four drafts), Characters (each character
with its sprites, sheets and cycles, its poses and its walk sheet) and
Animation (the sprite to move, the motion, the clip strip and the cycle
playing). Export, the fourth screen, comes with the export formats in P7.
Pixel images are always shown scaled by whole numbers with nearest
neighbour, on a checkerboard so transparency shows; only a raw image too
large for its place is shown smaller.

What the window makes is a draft until it is kept. Drafts live beside the
library, not in it; K moves one into the library with everything it rests
on (a sprite's raw image, a sheet's sprites). Quitting with drafts that were
not kept asks first. A character, a pose and an animation are made from
kept sprites, so C and N keep the sprite first.

The GPU runs one job at a time. While a sprite batch, a pose, a walk sheet,
an animation or a download runs, the other screens can still be looked at,
and re-finishing (a new size, palette, loop) still works, since it needs no
GPU; Space on another screen says what it waits for.

When the engine or the default image model is missing, the Sprites and
Characters screens show what to do: the GPU, its video memory, the RAM and
the disk; the files to download with each licence and its class; and a
Download button. The Animation screen does the same for the video model,
with the RAM it needs and what this machine has.

Shortcuts (`?` shows those of the screen shown):

| Key | Everywhere |
|---|---|
| `1` `2` `3` | Sprites, Characters, Animation |
| Space | The screen's main action: draw four sprites, four poses, or animate |
| R | The last job of the screen again, with new seeds |
| ← → ↑ ↓ | Move between drafts, or between a sheet's cells |
| K | Keep the selected draft in the library |
| F | Show the selected draft full size; again or Esc to close |
| O | Show the raw image, as the model drew it, instead of the sprite |
| Esc | Close what is open, leave a text field, or stop the running job |
| `?` | Show or hide the shortcuts |
| Q | Quit; asks first while a job or a download runs, or drafts were not kept |

| Key | Sprites |
|---|---|
| E | Edit the description; Enter in it draws, Esc leaves it |
| `-` `=` | A smaller or larger sprite (16, 24, 32, 48, 64, 96, 128); the drafts not kept are finished again at once |
| P, Shift+P | The next or previous palette; the drafts not kept are finished again at once |
| B | Draw on green instead of magenta, or back (for magenta and pink subjects) |
| C | Keep the selected sprite and make it a character |
| N | Keep the selected sprite and animate it |

| Key | Characters |
|---|---|
| Page Up, Page Down | The previous or next character |
| D, Shift+D | The next or previous direction |
| P, Shift+P | The next or previous pose the direction has |
| Space | Draw four candidates of the pose, best first |
| W | Draw the 4x4 walk sheet (about two and a half minutes) |
| `[` `]` | Put the previous or next candidate in the selected cell of the sheet |
| N | Keep the selected pose and animate it |

| Key | Animation |
|---|---|
| Page Up, Page Down | The previous or next sprite |
| M, Shift+M | The next or previous motion |
| Space | Animate: a clip and a cycle, after the estimate and the memory shown |
| `[` `]` | Move the cycle's first frame |
| `-` `=` | A shorter or longer loop |
| `,` `.` | Fewer or more frames kept |
| B | Play forward only, or forward and back |

## 9. Licences

pixgen is for people who will sell their games, so licence handling is a
feature:

- The catalogue records each file's licence and class (section 6). The
  window shows it before a download and on every model and LoRA choice.
- Defaults are `sellable` only: FLUX.2 klein 4B (base and distilled), the
  Apache 2.0 klein LoRAs, Wan 2.2, the MIT walk LoRA, the lightx2v LoRAs,
  and pixgen's own MIT code.
- `restricted` and `non-commercial` entries (RD Flow 64, the Wan attack LoRA
  whose Civitai terms do not allow selling images, anything for klein 9B or
  FLUX.1 dev) are opt-in extras: installed only when the user asks, marked
  wherever they are chosen, and named in the sidecar of every sprite they
  touch.
- A LoRA is never added for a base model that is not itself allowed.
- The sidecar of every sprite lists each model, LoRA, pose template and its
  licence, and `pixgen licences <id>` prints them.

## 10. Decisions

- Name `pixgen`: binary, package, desktop file, icon and Wayland app id.
- A separate app from limgen. limgen's design excludes video, editing and
  LoRAs, and a sprite tool needs all three (research report, last section).
- Qt 6 Quick in C++ with qmake, as limgen and Omarchy's apps.
- The engine is limgen's: the same pinned `sd-cli` release, from the
  `limgen-engine-vulkan` (or `-cuda`) package. pixgen does not build its own,
  so the two apps never disagree about engine options, and a pin change is
  made in both at once. (Chosen at step 0; revisit if the apps need
  different pins.)
- Model files limgen already downloaded (klein 4B, its VAE, the Qwen3-4B
  encoder) are used from limgen's model folder when their checksums match,
  instead of a second copy (about 5 GB saved).
- limgen's engine layer is copied, not shared as a library, until both apps
  have settled (step 0 decision).
- The finish is native C++, not Python, so no Python runtime ships. The
  research found MIT reference implementations for every step (k-centroid,
  proper-pixel-art, unfake, Pixel Snapper).
- Optional extras that only exist as Python (RD Flow 64, the Girona
  inbetweener, BiRefNet matting) run as separate processes in P8, each
  installed only on request.
- FLUX.2 klein 4B is the image model: Apache 2.0, the fastest and the
  closest to a palette in limgen's benchmark, and it edits from reference
  images. Settled further by P0.
- Motion comes from Wan 2.2 I2V A14B if P0 shows it runs on this card, with
  TI2V 5B as the fallback to measure. Image models alone do not animate well
  (research report, "Image models keep a character's look").
- Raw images at 512x512 with grid detection in the finish. The step 0 plan
  was a fixed 8x factor so no detection would be needed, but neither pixel
  LoRA draws on an exact grid, and the block size varies with the subject
  (`models.md` section 5), so the cell size is detected unless the user
  gives the sprite size or the cell size.
- Animation runs locally with Wan 2.2 I2V A14B (P0: about 90 s for 33
  frames at 384x384, 7.6 GB of video memory, about 18 GB of available RAM).
  TI2V 5B was tried and ruled out.
- The default pixel LoRA is adirik's at 1.0; Limbicnation's is the second
  style, on distilled klein only (P0).
- Clips start from the finished sprite, enlarged by a whole factor, so the
  frames reduce onto its pixels; the end frame steers the motion; frames
  are reduced directly, without being redrawn (P5).

## 11. Open questions

Settled in P0 (`models.md` section 5): LoRA strengths in `sd-cli`; the
sheet LoRA needs klein base; Wan 2.2 I2V A14B runs here; start = end gives
a clean loop for a walk. Settled in P5: idle and monster motion come from
an end frame made from the sprite; front walks work; frames are reduced
directly.

Still open:

- Attacks: swung props blur into the key's hue and are keyed out.
- Back walks, effects and quadrupeds with Wan.
- Machines with less RAM: a Wan clip needs about 18 GB available, so a
  16 GB machine cannot animate locally.
- Diagonal directions: templates for a three-quarter view, and whether klein
  follows them.
- A walk sheet drawn frame by frame keeps the character but not its frames
  in step: whether a Wan walk (P5) makes better side rows.
