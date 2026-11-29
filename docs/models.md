# pixgen: models

Which models and LoRAs pixgen runs, why, and how they perform on the
reference machine. Read with `design.md` and `technical.md`. The research
behind this (November 2026) is in `reports/Pixel art sprite generation
models.md` and `research_notes/`; this document keeps what was decided and
what was measured.

Status: P0 (the engine spike) done on 27 November 2026. Section 5 holds its
results, the decisions they led to, the catalogue P2 built from them, P2's
check against the real engine, P3's comparison of klein at Q4_0 and
Q8_0, P4's poses from templates, and P5's animation of pixgen's sprites.

## 1. Requirements

- **Runs on the reference machine with other programs open:** an NVIDIA
  RTX 3070 Ti with 8 GB (5.5 to 7 GB typically free), 31 GiB of RAM (about
  19 GiB available on a normal desktop), Linux, the Vulkan engine by
  default.
- **Runs in the pinned `sd-cli`** (`master-1106-532d2c1`, limgen's pin),
  from GGUF or safetensors files, with LoRAs.
- **Licence lets a game developer sell what it makes**, and the weights
  download without an account. Anything else is an opt-in extra
  (`design.md` section 9).
- **Draws sprites:** a readable figure at small sizes, a flat background
  that keys out, blocks of even size that reduce onto a grid.

## 2. Shortlist

| Role | Model or LoRA | Licence | Notes |
|---|---|---|---|
| Image model | FLUX.2 klein 4B, distilled (4 steps, cfg 1) | Apache 2.0 | Shared with limgen; 4.6 s per 1344x768 image in limgen's L0. Reference edits with `-r` |
| Image model for the sheet LoRA | FLUX.2 klein base 4B (20 steps, cfg 4) | Apache 2.0 | About ten times the sampling work of the distilled model |
| Pixel LoRA | Limbicnation/pixel-art-lora (rank 64 rsLoRA) | Apache 2.0 | Character sprites; needs its tensors renamed for `sd-cli` (section 5) |
| Pixel LoRA | adirik/pixel-art-lora-flux.2-klein-4B (`PXART4`, rank 128 rsLoRA) | Apache 2.0 | Trained on 64x64 art enlarged 8x |
| Sheet LoRA | svntax-dev/pixel_spritesheet_4walk_small_lora_v1 | Apache 2.0 (data from a CC BY 4.0 template) | 4x4 walk sheet of 32x32 characters at 512x512, on klein base |
| Video model | Wan 2.2 I2V A14B, Q3_K_M experts (7.2 GB each) | Apache 2.0 | The motion source of every working open sprite pipeline |
| ~~Video model, small~~ | Wan 2.2 TI2V 5B, Q6_K (4.2 GB) | Apache 2.0 | Ruled out in P0: little motion and block artefacts on sprites |
| Video text encoder | umt5-xxl encoder, Q4_K_M (3.7 GB) | Apache 2.0 | Q4 rather than the documented Q8_0 to save 2.4 GB of RAM |
| Walk LoRA (option) | theamusing/wan2.2_pixel_walk_lora (high and low noise) | MIT on Hugging Face; Civitai permissions include selling images | `pix3lwalk, side view character walk animation`, 0.7 to 0.9; added little in P0, off by default |
| Speed LoRA | lightx2v Wan 2.2 I2V 4-step (high and low noise), Comfy-Org repackage | Apache 2.0 | 4+4 steps at cfg 1 |

## 3. Considered and left out

| Model or LoRA | Why not (for now) |
|---|---|
| Z-Image Turbo with tarn59's pixel LoRA | Apache 2.0 and good from text, but no edit path, which character consistency needs. P8 extra as a second style |
| RD Flow 64 | The only model that draws a real 64x64 indexed sprite, but non-commercial weights, PyTorch only, 64x64 only. P8 opt-in extra |
| Qwen-Image-Edit-2511 | Apache 2.0 and best in blind picks for directions, but 20B; its smallest GGUF (7.7 GB) does not fit beside anything |
| FLUX.2 klein 9B and its LoRAs, FLUX.1 Kontext dev, FLUX.3 Image Klein, Qwen Image 2.1 | Non-commercial or capped licences |
| SDXL with nerijs/pixel-art-xl | OpenRAIL; slower (21.9 s per image in limgen's L0); only better for converting existing art |
| Wan pixel attack LoRA (Civitai 2085866) | Its Civitai permissions do not include selling images. Opt-in only if the author grants it |
| styly-agents/Wan2-2-pixel-animate | Rank 256, 2.45 GB, a single file whose expert is not stated, no sample outputs. Possible later test |
| Wan 2.2 Animate, ToonComposer, HunyuanVideo 1.5, LTX-2.5 | Not runnable in `sd-cli`, too large for this machine, or licence-capped |
| Alonso and Patow's inbetweener (arXiv 2610.27253) | Needs two existing frames and weights the user trains. P8 extra |

## 4. Notes that shape the engine

- `sd-cli` applies LoRAs to quantised weights at run time
  (`--lora-apply-mode auto` picks `at_runtime`) and reports how many of a
  LoRA's tensors it applied: `(N / M) LoRA tensors have been applied`. A
  LoRA whose count is short is only partly working; pixgen checks that line
  and treats a short count as an error (P2).
- Wan 2.2 A14B takes the high-noise expert through
  `--high-noise-diffusion-model` and its LoRAs through the
  `<lora:|high_noise|NAME:S>` tag.
- `-M vid_gen` is required for any Wan run; `-o dir/f_%03d.png` writes one
  lossless PNG per frame.

## 5. P0 spike

Method:

- Engine: limgen's `sd-cli` build at `master-1106-532d2c1`, Vulkan unless
  noted.
- Files: `bench/models.tsv`, pinned to publisher commits and SHA-256,
  fetched by `bench/fetch` (32 GB) into `~/.local/share/pixgen/models/`.
  klein 4B distilled, its VAE and the Qwen3-4B encoder (Q8_0) come from
  limgen's model folder.
- Runner: `bench/run` measures wall time, sampling and decode time from the
  log, peak video memory (nvidia-smi every 0.2 s), the engine's peak
  resident memory and the lowest `MemAvailable` (every 0.5 s), and swap
  growth. One row per run in `build/bench/runs.tsv`.
- Stills: `bench/stills` runs one configuration over four made-up subjects
  (`bench/subjects.tsv`: a knight with a lantern, a green slime, a grey wolf
  side view, a red potion), four images each at 512x512, seed 42, asked for
  on a flat magenta background, and builds a contact sheet.
- Video: `bench/video` runs one Wan clip from a start image and makes a GIF
  and a frame sheet.
- Judged by eye from the contact sheets. A grid-fit score (share of colour
  variance explained by 4 or 8 px cells) was tried and dropped: these LoRAs
  do not draw on a fixed 4 or 8 px grid, so the score did not separate
  configurations that differ clearly by eye. Cell-size detection belongs to
  P1.

### Results

Measured 26 November 2026 on the reference machine, Vulkan engine. "Video
memory" is the card's total use at its peak, including about 1.2 GB held by
the desktop; "resident" is the engine process's peak resident memory.

#### LoRA loading in `sd-cli`

| LoRA | Tensors applied | Why |
|---|---|---|
| Limbicnation `pytorch_lora_weights.safetensors` | 86 of 172 | diffusers names; the pinned release maps the attention projections but not the feed-forward, single-block and modulation layers |
| Limbicnation `pytorch_lora_weights.comfyui.safetensors` | 80 of 160 | the same names without the `transformer.` prefix, same gap |
| Limbicnation, renamed by `bench/rename-lora` | 166 of 166 | the 86 unmapped tensors renamed to Black Forest Labs names (`double_blocks.N.img_mlp.0`, `single_blocks.N.linear1`, ...); tensor bytes unchanged |
| adirik `pixelart_lora.safetensors` | 160 of 160 | ai-toolkit export, already in Black Forest Labs names |
| svntax-dev `pixel_4walk_small_flux2_klein_base_4b_v1.safetensors` | 160 of 160 | as adirik |

The half-applied Limbicnation LoRA misses 20 of klein's 25 blocks (the
single blocks), which may explain the reports elsewhere that its strength
behaves strangely. pixgen therefore needs either the rename at download time
(the Apache 2.0 licence allows the modified copy, with a notice) or a fix in
sd.cpp's name conversion. The rename is a P2 task for ModelStore, and the
engine's `(N / M) LoRA tensors have been applied` line is checked after
every run.

#### Still sprites: 512x512, seed 42, four subjects, four images each

| Run | Model | LoRA, strength | s per image (sampling) | Video memory peak | Resident peak | Verdict |
|---|---|---|---|---|---|---|
| limb-0 | klein distilled Q8_0 | none | 1.96 | 6.0 GB | 15.1 GB | Already clean pixel-art sprites, smooth shading inside small blocks; magenta with some gradients and drop shadows |
| limb-0.25 to 0.5 | klein distilled | Limbicnation renamed, 0.25 to 0.5 | 2.2 to 2.3 | 6.4 GB | 15.7 GB | Little change from no LoRA |
| limb-0.75 | klein distilled | Limbicnation renamed, 0.75 | 2.19 | 6.4 GB | 15.7 GB | Flat blocks of about 5 px, crisper outlines |
| limb-1.0 | klein distilled | Limbicnation renamed, 1.0 | 2.15 | 6.4 GB | 15.7 GB | As 0.75, a little more stylised; details (a visor) start to go |
| limb-1.4 | klein distilled | Limbicnation renamed, 1.4 | 2.15 | 6.4 GB | 15.7 GB | Sprites still fine; background drifts from magenta to crimson, vignettes |
| adirik-0.5 to 1.25 | klein distilled | adirik, `PXART4` | 2.20 | 6.4 GB | 15.8 GB | The flattest, most even blocks (7 to 8 px at 1.0), stable magenta over the whole range, simpler figures; little variety between seeds |
| base-0 | klein base Q8_0, 20 steps, cfg 4 | none | 10.4 | 5.8 GB | 15.1 GB | Clean sprites, the flattest pure magenta of all runs |
| adirik-base-1.0 | klein base | adirik 1.0 | 14.6 | 7.0 GB | 15.9 GB | Much more variety between seeds (slimes differ in shape, not just face); more detail |
| limb-base-1.0 | klein base | Limbicnation renamed 1.0 | 13.9 | 6.2 GB | 15.8 GB | Noise: this LoRA only works on the distilled model |

Findings:

- **Strengths in `sd-cli`:** Limbicnation 0.75 to 1.0 once renamed (default
  0.85), adirik 0.75 to 1.25 (default 1.0). The 0.05 a diffusers user
  reported does not carry over.
- **A LoRA belongs to one base.** Limbicnation works only on distilled
  klein; adirik works on both. The catalogue records the base each LoRA was
  checked on and offers it only there.
- **Cost of a LoRA:** about 10% slower and 0.4 GB more video memory on the
  distilled model; about 40% slower on the base model.
- **Base against distilled:** base is 5 to 7 times slower per image (10 to
  15 s against 2.2 s at 512x512) and gives far more variety between seeds,
  where the distilled model repeats one design with small changes (as limgen
  found).
- **Background:** magenta holds in every run except Limbicnation at 1.4, but
  gradients, vignettes and soft drop shadows under the figure are common.
  Keying must be by hue from the border inwards, and must treat a shadow of
  the key hue as background.
- **Grid:** neither LoRA draws on an exact grid at 512x512, and a plain box
  reduction by 8 blurs the sprites and loses the dark outlines, so P1's grid
  detection and k-centroid reduction are needed. *Corrected in P1:* the
  estimate here of 8 px blocks for adirik (64 px sprites), made by eye, was
  wrong. Measured by P1's detection, the blocks are smaller and depend on
  the subject as much as on the LoRA:

  | Raw image | Detected cell | Native sprite |
  |---|---|---|
  | adirik 1.0 knight | 4.4 px | 117 px |
  | adirik 1.0 slime | 6.3 px | 82 px |
  | adirik 1.0 wolf | 7.6 px | 67 px |
  | adirik base 1.0 wolf | 5.2 px | 98 px |
  | Limbicnation 0.75 knight | 3.3 px | 154 px |
  | Limbicnation 1.4 potion | 7.8 px | 66 px |
  | klein base, no LoRA, knight | 3.1 px | 168 px |
  | svntax sheet (base) | 3.96 px | 129 px (the author's 4x: 128) |
  | Wan walk frame (384 px) | 2.9 px | 131 px |

  The models draw detailed pixel art of 65 to 170 px from a 512 image. A
  game sprite of 32 or 64 px is a further reduction by `--size`, where
  k-centroid takes each cell's main colour.
- **Resident memory** is about 15 to 16 GB for any klein run with the Q8_0
  encoder, well above the 8.3 GB of weights the engine reports. It matters
  for running anything beside a Wan job.

#### Walk sheets and reference edits

The reference was the first adirik knight (distilled klein, 1.0). Edits on
distilled klein at 4 steps, four images each; sheets at 512x512.

| Run | Setup | s per image | Verdict |
|---|---|---|---|
| sheet-base-1.0 | klein base, svntax sheet LoRA 1.0, the card's sheet prompt, 20 steps cfg 4 | 14.2 | Correct 4x4 layout (three walk frames per direction, arms raised, jump, lying) for all four subjects and seeds. The subject is generalised: the knight becomes a generic hooded figure without his lantern, the wolf stands upright like a person |
| sheet-klein-1.0 | distilled klein, same LoRA and prompt | 2.3 | The layout breaks: empty cells, the wolf drawn as a quadruped across two columns. The LoRA author is right: base only |
| sheet-base-ref | klein base, sheet LoRA, the knight as `-r` | 36 | Identity lost entirely: every cell a pale, featureless figure. A sheet of a given character cannot come from this LoRA with a reference |
| ref-side | `-r` knight, "the same knight ... seen from the side, facing right", adirik 1.0 | 3.1 | 3 of 4 are side views with the same armour, colours and proportions; the lantern goes. The fourth is a near-copy of the reference |
| ref-back | as above, "seen from behind, back view" | 3.1 | Weak: 3 of 4 still face the front |
| ref-pose | `-r` knight, `-r` the stick-figure stride (`bench/templates/stride-right.png`), `--increase-ref-index`, adirik 1.0 | 4.1 | 3 of 4 are clean side-view walking poses that follow the stride, same armour and colours |
| ref-pose-nolora | as ref-pose without the LoRA | 3.1 | As ref-pose; the reference carries the pixel style |

Findings:

- **Poses come from a template.** Character plus a stick-figure template
  gives the pose asked for in 3 of 4 images at about 3 to 4 s each; a
  direction asked for in words works for side views and mostly fails for
  back views. pixgen ships pose templates for each direction and walk phase
  (made for pixgen, CC0) and draws about four candidates per frame.
- **One candidate in four copies the reference** (the first of each batch
  here). Candidates too close to the reference should be dropped or ranked
  last (P4).
- **The sheet LoRA makes generic characters only.** It is the fastest way to
  a consistent 4x4 walk sheet for a character described in words, but not
  for a character already drawn. For those, a sheet is assembled frame by
  frame from pose templates, or from a Wan walk (below). A sheet LoRA
  output can also serve as a set of pose templates (to try in P4).
- Extra cost of references: one reference adds about 0.9 s per image at
  512x512, two add about 1.9 s.

#### Video: Wan 2.2 I2V A14B on the 8 GB card

Start image: the best ref-pose knight (side view, mid-stride), enlarged from
512 to 384 px with nearest neighbour. 33 frames at 384x384, seed 42, flow
shift 3, Euler, `--video-frames 33`, start image also given as `--end-img`
(a loop). Experts Q3_K_M, umt5-xxl Q4_K_M, the engine's own placement (no
`--offload-to-cpu`).

- **Without VAE tiling it fails at once**: the Wan VAE asks for 9.2 GB of
  video memory to encode the 33 conditioning frames at 384x384 ("execution
  engine cannot make enough memory available on Vulkan0: need 9213.78 MB"),
  logs `failed to encode video conditioning frames` and exits 1 after
  1.5 s. With `--vae-tiling --temporal-tiling` it runs. pixgen always passes
  both for Wan.
- The weights are memory-mapped, so loading takes seconds; reading happens
  during sampling.

| Run | Setup | Total | Encode | Text | High-noise sampling | Low-noise sampling | Decode | Video memory peak | Lowest RAM available (from) | Swap growth |
|---|---|---|---|---|---|---|---|---|---|---|
| wan-a14b-l2v-walk | lightx2v 4-step on both experts (4+4 steps, cfg 1), walk LoRA 0.8 on both | 132 s | 21 s | 4 s | 36 s | 53 s | 13 s | 7.6 GB | 4.4 GB (22.4 GB) | 3.7 GB |
| wan-a14b-lowonly-walk | lightx2v on the low-noise expert only; high-noise 6 steps at cfg 3.5; walk LoRA 0.8 on both | 113 s | 9 s | 3 s | 34 s | 49 s | 14 s | 7.6 GB | 3.8 GB (23.6 GB) | 0 |
| wan-a14b-l2v-nowalk | lightx2v on both, no walk LoRA, prompt without the trigger | 91 s | 8 s | 3 s | 25 s | 36 s | 15 s | 7.6 GB | 3.7 GB (23.2 GB) | 0 |
| wan-a14b-l2v-slime | as nowalk, the adirik slime, "bouncing up and down in place, idle animation" | 93 s | 9 s | 3 s | 25 s | 37 s | 15 s | 7.6 GB | 3.8 GB (22.8 GB) | 0.2 GB |
| wan-ti2v-walk | TI2V 5B Q6_K, 20 steps, cfg 5, VAE and temporal tiling | 63 s | 9 s | 3 s | | 20 s | 30 s | 7.2 GB | 12.8 GB (22.9 GB) | 0 |
| wan-ti2v-walk-notemporal | as above without temporal tiling | 33 s | | | | | | | | |
| wan-ti2v-walk-512 | as above at 512x512 | 73 s | | | | | | | | |

The first run read the weights from disk; the later ones found them in the
page cache, which is why their encode stage and totals are shorter. A first
clip after a reboot costs about 40 s more.

Result: **a real walk cycle**, the first published on an 8 GB card as far as
the research found. The legs alternate through a full stride, the knight
walks on the spot, the magenta background holds across all 33 frames, the
armour and colours stay, and the last frame matches the first. Frames in
mid-cycle are softer (legs and the lantern smudge), which the grid and
palette finish should absorb. The engine prints the applied-tensor count
for low-noise LoRAs only; the high-noise LoRAs were loaded with the
`model.high_noise_` prefix, and the motion shows the walk LoRA at work.

Memory is the limit, as the research expected: the run took available RAM
from 22.4 GB down to 4.4 GB and pushed 3.7 GB to swap, with a normal desktop
open. The engine's resident peak reads 38 GB because mapped weight pages
count. pixgen's check before a Wan run uses `MemAvailable`; about 18 GB is
the measured need with these files.

The other runs:

- **lightx2v on the high-noise expert does not damp the walk here**, unlike
  pixel-video-sprites' report. Without it (6 steps at cfg 3.5) the legs
  still move, but the background turns hot pink, the armour washes out and
  some mid-cycle frames break into coloured noise. pixgen uses lightx2v on
  both experts, as comfy-sprite-lab does.
- **The walk LoRA adds little for a side-view humanoid.** Without it the
  clip has the same stride; the two clips differ frame for frame about as
  much as two neighbouring frames of one clip (RMSE 0.09 against 0.11).
  The mid-stride start frame, start = end, and the prompt do the work. It
  stays in the catalogue as an option, to be tested on front and back views
  and other bodies in P5, and is not on by default.
- **An idle loop from a standing pose hardly moves.** The slime blinks once
  and does not bounce. Start = end with lightx2v pulls every frame toward
  the start; idle, attack and monster motion need a different start or end
  frame (an off-balance pose drawn with a template), or fewer constraints.
  This is P5's main open question.
- **TI2V 5B is not usable for sprites.** It is fast (33 to 73 s) and needs
  far less RAM (available memory stayed at 12.8 GB), but the knight barely
  steps and the background fills with white and red blocks and dotted lines
  at 384 and at 512. The blocks are the same without temporal tiling, so
  they come from the model, not the decode.

#### Decisions from P0

1. **Animation is a local feature now.** Wan 2.2 I2V A14B Q3_K_M runs on
   the reference machine: 33 frames at 384x384 in about 90 s warm and 130 s
   cold, using 7.6 GB of video memory and about 18 GB of available RAM.
   P5 goes ahead. pixgen refuses a Wan run when `MemAvailable` is under
   18 GB (`minFreeRamMiB` 18000), with the figures, and says what to close.
2. **Wan settings:** lightx2v 4-step on both experts, 4+4 steps, cfg 1,
   Euler, flow shift 3, `--vae-tiling --temporal-tiling` always, start image
   enlarged by nearest neighbour to 384 px, start = end for loops, 33 frames.
   No walk LoRA by default.
3. **Image model:** distilled klein 4B for single sprites, poses and
   directions (2 to 4 s an image at 512x512), klein base 4B for walk sheets
   of characters described in words and when the user wants more variety
   (10 to 15 s an image). Both run at Q8_0 in the spike; Q4_0 is to be
   compared in P3 before the catalogue level is fixed.
4. **Default pixel LoRA: adirik at 1.0** on both models: the most even
   blocks (4 to 8 px at 512x512 by subject, measured in P1), stable magenta,
   full tensor match with no conversion. Limbicnation, renamed, at 0.85 on
   distilled klein only, as the second style, with finer blocks (about
   3.3 px). The svntax sheet LoRA at 1.0 on klein base only.
5. **Poses from templates.** Character reference plus a pose template, about
   four candidates per frame; back views need a template, words are not
   enough.
6. **Keying** by hue from the border, tolerant of gradients, vignettes and
   shadows of the key hue. Reduction needs grid detection and k-centroid
   (P1); a plain box reduction loses the outlines.
7. **TI2V 5B and the Wan walk LoRA leave the default catalogue.** TI2V is
   out; the walk LoRA stays as an option.

#### The catalogue (P2)

`src/models.json` holds what P0 chose, with these limits for `pixgen doctor`
and later jobs:

| Model, level | Files | Free video memory | Available RAM |
|---|---|---|---|
| FLUX.2 klein 4B, q4_0 (default image, from P3) | Q4_0 weights, Qwen3-4B Q4_K_M, FLUX.2 VAE, taef2 | 5000 MiB | 4000 MiB |
| FLUX.2 klein 4B, q8_0 | Q8_0 weights, Qwen3-4B Q8_0, FLUX.2 VAE, taef2 | 5000 MiB | 9000 MiB |
| FLUX.2 klein base 4B, q8_0 | Q8_0 weights and the same encoder, VAE and taef2 | 5000 MiB | 9000 MiB |
| Wan 2.2 I2V A14B, q3_k_m (default video) | both Q3_K_M experts, umt5-xxl Q4_K_M, Wan 2.1 VAE | 6000 MiB | 18000 MiB |

- Video memory: klein's 5000 MiB is limgen's L0 figure (every candidate ran
  with 5.1 GB free on this engine and card); pixgen never ran klein with
  less than 6.9 GB free. Wan's 6000 MiB comes from P2's real clip, which ran
  with about 6.2 GB free (P0's clips all started with 7.1 GB free).
- RAM: a klein run took up to 8.7 GB of `MemAvailable` in P0; a Wan clip
  took 19.8 GB (3.7 GB of it from swap). 18000 lets a clip run with some
  swapping on a 32 GB machine.
- klein, its VAE, taef2 and the Qwen3-4B encoder are marked shared: they
  are looked for at the same path in limgen's folder (limgen's own
  catalogue lists the Q4 files; its benchmark put the Q8_0 ones there too)
  and used from there when pixgen has no copy.
- The klein Q4_0 level limgen uses was left out until P3 compared it with
  Q8_0 for sprites; it is now klein's first level (below).
- The Limbicnation LoRA is downloaded as its ComfyUI file and renamed by
  pixgen into `limbicnation-pixel-art-flux2.safetensors` (the transform is
  `src/lorafile.cpp`; its output differs in bytes from P0's Python script,
  whose header layout differs, and is checked by its own SHA-256).
- Default LoRAs: adirik's for both klein models, lightx2v's pair for Wan.

#### Real-engine check (P2)

Run through `SdCppEngine` itself, not the bench scripts, on 28 November 2026:

- An edit with klein 4B Q8_0, two references (the knight and the stride
  template), `--increase-ref-index`, adirik's LoRA, two images, VAE tiling
  on (so reference tiles and steps both count 4) and previews: 20 s; the
  progress parser counted 4 steps per image and nothing else; both images
  show the knight in the stride; 4 previews.
- The renamed Limbicnation file from `pixgen models pull`: `(166 / 166)
  LoRA tensors have been applied`.
- A Wan clip of 17 frames at 384x384 with lightx2v on both experts, start
  = end, tiling on: 73 s with 16.6 GB of RAM available (it swapped) and
  about 6.2 GB of video memory free, stages
  reported in order. It found a parser bug, now fixed and tested: the
  closing line `generate_video completed in ...` was taken for a new start.

#### klein 4B at Q4_0 against Q8_0 (P3)

Measured 29 November 2026 with `bench/stills` as in P0: the four subjects,
four images each at 512x512, seed 42, adirik's LoRA at 1.0, the P0 prompt,
the Vulkan engine.

| Run | Weights, encoder | s per image (sampling) | Video memory peak | Resident peak | RAM taken (`MemAvailable`) |
|---|---|---|---|---|---|
| adirik-1.0 (P0) | Q8_0, Qwen3-4B Q8_0 | 2.20 | 6.4 GB | 15.8 GB | about 8 GB |
| adirik-q4-1.0 | Q4_0, Qwen3-4B Q8_0 | 1.55 to 1.85 | 5.6 GB | 7.6 GB | about 4 GB |
| adirik-q4q4-1.0 | Q4_0, Qwen3-4B Q4_K_M (limgen's level) | 1.55 to 1.60 | 5.6 GB | 4.9 GB | about 2.7 GB |

Judged by eye on the contact sheets and on the sprites finished at 64 px:
the three draw the same design for each seed, with blocks as even and the
magenta as steady; the grid found differs by less than it differs between
seeds (adirik knight 4.4 px at Q8_0, 4.2 px at Q4_0). No loss was visible at
Q4_0, and Q8_0 drew a two-headed wolf at seed 43 where Q4_0 did not.

Decision: klein 4B's first level is `q4_0` with the Q4_K_M encoder, the
files and level limgen already uses, so a machine with limgen downloads
nothing new for it. It is about 28% faster and leaves more memory for
other programs. `q8_0` stays as the second level. klein base keeps Q8_0
only; its Q4 files were not measured. `pixgen sprite` on the reference
machine: 9.7 s for four 512x512 images with the weights in the page
cache, 38 s for the first run after loading them from disk.

#### Poses and directions from templates (P4)

Measured 29 November 2026 with `bench/poses`: a character's raw image and a
pose template as two references (`--increase-ref-index`), four candidates
at 512x512, seed 42, distilled klein at Q4_0 with adirik's LoRA at 1.0, the
Vulkan engine. Two made-up characters: P0's knight (adirik, Q8_0) and a
wizard drawn by `pixgen sprite` ("a young wizard in a purple robe holding a
wooden staff"). Two template sets: stick figures drawn by
`bench/draw-templates`, with a cue for the facing (a face from the front, a
filled head from behind, a nose in profile), and cells cut from a sheet the
svntax LoRA drew in P0. A run of four takes 18 to 24 s (13.5 to 18.7 s of
sampling, about 4.2 s an image) with about 6.3 GB of video memory at the
peak.

The prompt: `PXART4. The <character> from image 1, drawn in the pose of the
figure in image 2, <action>, <view>, full body, same pixel art style, same
colours, flat solid magenta background`. Candidates in the pose asked for,
out of four:

| Pose | Action words | Knight, stick | Knight, sheet cell | Wizard, stick | Wizard, sheet cell |
|---|---|---|---|---|---|
| back, standing | none | 2 | 3 | 4 | 4 |
| side right, stride | none | 3, standing | 4, standing | 2, standing | 2, standing |
| side left, stride | none | 4, standing | 4, standing | 3, standing | 3, standing |
| side right, stride | walking, mid-stride with the legs wide apart | 3 | 3 | 4 | 4 |
| side right, passing | walking, the legs passing each other | 3, as strides | 3, as strides | 4, as strides | 4, as strides |
| front, one foot lifted | walking towards the viewer, one foot lifted | 4 | 4 | 4 | 4 |
| back, one foot lifted | walking away from the viewer, one foot lifted | 3 | 3 | 4 | 4 |

With the wizard's whole description instead of "wizard", and the stick
figures: stride 4 of 4, back walk 4 of 4, standing in profile 3 of 4 (the
knight too), arms raised above the head 4 of 4, a jump 4 of 4, lying on the
floor 4 of 4, for both characters.

Findings:

- **The action must be in words.** Without them the template's direction is
  followed but its pose is not: every side view stands. P0's stride worked
  because its prompt said "the walking pose".
- **The stick figures do as well as the sheet cells**, so pixgen ships its
  own (CC0, `src/templates/`), and no model output is needed to make them.
- **The model draws a stride for any side walk pose.** The passing pose is
  not followed, so a three-frame side walk is stride, standing, stride, as
  most RPG sheets have it.
- **The whole description keeps props.** With "wizard" alone the staff went
  from every pose; with the description it stayed in every one.
- **Near-copies** of the reference (front-facing, in the reference's pose)
  were about one in four without action words and rare with them. The
  distance between a candidate's raw image and the reference (RMSE over
  RGB, 0 to 1) is 0.035 to 0.073 for a clear copy and 0.11 to 0.24 for a
  side or back view, but a back view of a symmetric figure can be as close
  as a weak copy (0.08 to 0.12), so no fixed threshold separates them.
  Within one run a clear copy stands out: under half the run's median
  distance. pixgen ranks candidates furthest from the reference first and
  marks those clear copies.
- Diagonal directions were not tried; stick figures for them would need a
  three-quarter view.
- **A whole walk sheet** by `pixgen sheet` (fourteen runs of two
  candidates, seed 42) for the wizard: 2 min 29 s. All sixteen cells show
  the pose and direction asked for, with the staff, hat and palette kept;
  no candidate was marked a near-copy. Frames of one row are drawn apart,
  so they do not line up exactly (the figure's height and the staff's place
  shift by a few pixels), which a game can live with for a three-frame walk
  but which a Wan walk (P5) may do better.

#### Animation from pixgen's sprites (P5)

Measured 29 November 2026 with `bench/video`: Wan 2.2 I2V A14B Q3_K_M,
lightx2v 4-step on both experts, 33 frames, seed 42, `--vae-tiling
--temporal-tiling`, the Vulkan engine. The start images are pixgen sprites,
not raw images: the wizard of P4 and a slime from `pixgen sprite`, 64x64,
on magenta and enlarged six times to 384x384. The prompt: `<description>
<motion words>, pixel art, flat solid magenta background, fixed camera`.

| Run | Start, end | Motion words | Result |
|---|---|---|---|
| p5-walk-side | side stride, the same | walking to the right, side view, walking in place | A full walk: stride, passing, stride; the loop finder takes 20 frames |
| p5-walk-front | front, one foot lifted, the same | walking towards the viewer, front view, walking in place | The feet alternate, gently; no shorter loop is found, so the cycle spans the clip |
| p5-idle-free | side standing, none | standing, idle animation, breathing, the robe swaying gently | Hardly moves, as P0's slime with start = end |
| p5-attack-loop | side standing, the same | swinging the wooden staff forward in an attack and returning to the stance | The body moves, but the swung staff blurs into streaks of the key's hue, which the finish removes |
| p5-slime-free | slime, none | bouncing up and down in place, squash and stretch | Only the mouth moves |
| p5-idle-bob | side standing, the sprite one pixel lower | standing, idle animation, breathing, bobbing gently up and down | A slight bob, as pixel-art idles are; played forward and back it loops |
| p5-slime-squash | slime, the sprite 1/8 wider and 1/8 shorter | squashing down and bouncing, squash and stretch | A clear squash with a blink; played forward and back it bounces |

Each clip took 103 to 108 s (39 to 43 s of sampling, 22 to 23 s of
decoding), with 7.4 to 7.6 GB of video memory at the peak, and took
`MemAvailable` from 17.7 to 22 GB down to 0.5 to 2.8 GB. The decode ran out
of video memory with 256-pixel tiles, logged `[E]` lines, and finished by
itself with 128-pixel tiles (`tests/data/sd-cli-wan-decode-retry.log`):
P2's engine layer took those lines for a failure, which P5 fixed.

Finished with the wizard's locked palette at its own grid (one cell per
six pixels), the side walk's 33 frames gave 4.4% flicker before the hold
and 0.6% after; eight frames from the 20-frame loop make a clean walk.

Decisions:

1. **The start frame is the finished sprite**, on its key colour, enlarged
   by a whole factor to about 384 px and padded to a multiple of 16, as
   `technical.md` section 4 planned. Its cells are the clip's grid, so the
   frames reduce onto the sprite's pixels exactly.
2. **The end frame steers the motion.** A walk and an attack end where they
   start (a loop). An idle ends on the sprite one pixel lower, a bounce on
   the sprite squashed; the model moves between the two, and the cycle is
   played forward and back. P0's open question, how to get idle and
   monster motion, is answered for those two; P5 does not try harder
   motions.
3. **Attacks lose swung props**: the blur takes the key's hue and is keyed
   out. The attack motion stays, with that limit stated; a green key for
   magenta-free props, or a template-drawn end pose, are for later.
4. **Defaults**: 33 frames; eight frames kept for a walk, four for an
   idle, six for a bounce or an attack. The shipped words are the measured
   ones made general (no staff or robe): an idle is "standing, idle
   animation, breathing, bobbing gently up and down", an attack "attacking,
   striking forward and returning to the stance", a bounce "squashing down
   and bouncing, idle animation, squash and stretch".
5. Frames are reduced directly, not redrawn first: with the locked palette
   and the hold, the walk is clean without it, so P5 keeps the simpler way.

#### Not measured yet

- The CUDA engine for Wan; the Vulkan engine did everything here.
- 49 and 81 frames, and sizes other than 384 for A14B.
- Back walks, effects and quadrupeds with A14B (front and side walks,
  idle, bounce and attack were tried in P5).
- 17-frame and 256 px clips, which would need less time and memory.
- The styly-agents rank-256 Wan LoRA.
- Running klein while a Wan clip runs (it would not fit in RAM).
