# Generating 2D sprite animation frames: research papers and open-source projects, 2024 to November 2026

Scope: work that generates animation frames or sprite sheets (walk, run, idle, attack, jump, hurt) for 2D game characters and monsters, with a pixel-art focus. Target hardware: one RTX 3070 Ti with 8 GB on Linux. Research done 26 November 2026. Citations are in parentheses after each finding.

## 1. Which 2026 papers address generating 2D animation frames or sprite sheets?

### Takeaway
The only 2026 papers I found that generate sprite animation frames are two arXiv preprints by Kenneth Alonso and Gustavo Patow (Universitat de Girona), posted in October 2026. One interpolates between keyframes (arXiv 2610.16423). The other, probably the one the user heard about, generates the previous, middle or next frame of a sprite sequence (arXiv 2610.27253). Both use small deterministic U-Nets rather than diffusion. They fill in or extend existing frames and cannot animate a single still. The other 2026-dated candidate is ToonComposer (listed as ICLR 2026), a cartoon inbetweening model built on the 14B Wan 2.1 video model, which needs about 57 GB of VRAM.

### Cited Findings

**Alonso and Patow, "Neural Controlled Directional Frame Generation for Sprite Animation", arXiv 2610.27253**
- Submitted 19 October 2026 under cs.GR. No journal or conference is listed. ([arXiv abs](https://arxiv.org/abs/2610.27253))
- Authors are at GILAB, Universitat de Girona, Spain. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Method: three expert models share one U-Net encoder-decoder with RGBA-aware processing, multi-scale flow refinement, pixel-shuffle upsampling and alpha-gated blending. Each is trained on a different ordering of frame triplets. "Previous" predicts frame 1 from frames 2 and 3, "middle" predicts frame 2 from frames 1 and 3, and "next" predicts frame 3 from frames 1 and 2. Generation is deterministic and single pass. The authors argue that stochastic diffusion sampling conflicts with frame-level reproducibility. ([arXiv abs](https://arxiv.org/abs/2610.27253))
- Inputs: two existing RGBA frames. There is no reference image, pose or action label. "Directional" refers to the temporal direction, chosen by picking which of the three models to run. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Resolution: source sprites range from 32×32 to 256×256 and are normalised to 128×128 for training and evaluation. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Data: 280 curated triplets from publicly available game art and open-source projects across 18 games, plus 42 test triplets. The dataset is not released because of intellectual-property constraints. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Training: 125 epochs per model on one Tesla T4 (16 GB), about 4 to 6 hours, about 2.1 GB peak memory, TensorFlow/Keras with CUDA 11.7, Adam at learning rate 1e-4, batch size 32. Each model has about 10M trainable parameters. A checkpoint with optimiser state is about 206 MB, or 618 MB for all three. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Inference: about 8 to 10 seconds per frame on a T4 at batch size 1. The paper lists ToonCrafter at 8 to 12 seconds. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Results on FLIP (lower is better), 42 test triplets: previous 0.265 ± 0.168, middle 0.258 ± 0.156, next 0.271 ± 0.152, RIFE 0.313 ± 0.214 (interpolation only), Lucas-Kanade optical flow 0.449 ± 0.261 (interpolation only). Extrapolation (previous or next) is barely worse than interpolation. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Inconsistency: the abstract claims a 17 to 57% advantage over baselines, while the body's figures give 21.3% over RIFE and 74.0% over Lucas-Kanade relative to the middle model. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Stated limitations: poor coverage of rotations over 45°, particle effects and heavy occlusion (FLIP 0.45 to 0.62 there); the deterministic MSE formulation cannot represent ambiguous motion; tuned for 32 to 256 px sprites; no temporal consistency across longer sequences; baselines were not retrained on sprites; no user study; no comparison against diffusion methods such as ToonCrafter; three separate models to store. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Code: the paper says code, scripts and weights are at github.com/NethamGH/deepinterframes_neural_sprite_inbetweening. ([arXiv HTML](https://arxiv.org/html/2610.27253)) The repository exists, is MIT licensed, has 3 stars and one commit, and provides `prepare_data.py`, `train.py` and `predict.py` working on RGBA PNG sequences. No weight files appear in the file listing. ([GitHub](https://github.com/NethamGH/deepinterframes_neural_sprite_inbetweening))

**Alonso and Patow, "Low-Cost Deep Learning for Automated Keyframe Interpolation in Sprite Animation", arXiv 2610.16423**
- Submitted 12 October 2026, cs.GR, 19 pages, preprint with no venue listed. ([arXiv abs](https://arxiv.org/abs/2610.16423))
- A U-Net with transparency-aware processing, multi-scale flow refinement and alpha-gated blending, designed to keep sprites' sharp edges and limited palettes. It argues that a small curated set of triplets suffices. Mean FLIP 0.258 on 42 test triplets, against RIFE 0.313, Lucas-Kanade 0.449 and CyclicGen 0.603. ([arXiv abs](https://arxiv.org/abs/2610.16423))
- The paper argues that diffusion tools such as DynamiCrafter and ToonCrafter have significant practical limitations for sprite workflows. ([arXiv HTML](https://arxiv.org/html/2610.16423v1))
- This is the authors' prior interpolation work that 2610.27253 builds on; 2610.27253 cites it as "under review" and its middle model matches the 0.258 score. ([arXiv HTML 2610.27253](https://arxiv.org/html/2610.27253))

**ToonComposer (Tencent ARC), arXiv 2508.10881**
- Published 14 August 2025 and listed on its model page as ICLR 2026. A finetune of Wan2.1-I2V-14B-480P that merges inbetweening and colourisation into one step. MIT licence. ([Hugging Face](https://huggingface.co/TencentARC/ToonComposer))
- Its README states that a 480p, 61-frame video needs about 57 GB of VRAM, and points users without such a GPU to the hosted demo. ([README mirror on awesome.ecosyste.ms](https://awesome.ecosyste.ms/projects/github.com%2FTencentARC%2FToonComposer))

**2026 arXiv papers that are near the topic but do not generate frames**
- SPRITETOMESH (arXiv 2602.21153, Bastien Gimbert, February 2026) converts 2D sprites into triangle meshes for skeletal animation rigging. ([arXiv search](https://arxiv.org/search/?query=sprite+animation&searchtype=all&abstracts=show&order=-announced_date_first&size=50))
- "Action Transfer Across Character Body Plans in Latent-Action World Models" (arXiv 2611.10523, November 2026) tests driving one 2D cartoon character with actions learned from another and finds a simple screen-motion baseline nearly as good as most learned models. ([arXiv search](https://arxiv.org/search/?query=sprite+animation&searchtype=all&abstracts=show&order=-announced_date_first&size=50))
- "Back to Pixels" (arXiv 2611.17336) lifts a latent video diffusion model into pixel space. It is a general video method, not a pixel-art one. ([arXiv PDF](https://arxiv.org/pdf/2611.17336))
- arXiv searches for "sprite animation", "pixel art animation" and "sprite sheet", sorted by date, returned no other 2025 or 2026 paper on generating sprite frames. ([sprite animation](https://arxiv.org/search/?query=sprite+animation&searchtype=all&abstracts=show&order=-announced_date_first&size=50), [pixel art animation](https://arxiv.org/search/?query=pixel+art+animation&searchtype=all&abstracts=show&order=-announced_date_first&size=50), [sprite sheet](https://arxiv.org/search/?query=sprite+sheet&searchtype=all&abstracts=show&order=-announced_date_first&size=50))

### Inferences
- arXiv 2610.27253 is the best match for "a 2026 paper on generating frames for 2D animations". Its companion 2610.16423 came out a week earlier and is easy to confuse with it. If the user heard of a larger generative model for cartoon frames, ToonComposer (ICLR 2026) is the other candidate.
- The Girona models are tiny (about 10M parameters, 2.1 GB peak memory while training on a T4), so inference and even training fit comfortably on an 8 GB RTX 3070 Ti. Since the dataset is not released and no weights are visible in the repository, a user will probably have to train them on their own RGBA sprite triplets.
- They are inbetweeners and extenders. They are useful for turning a 4-frame cycle into 8 frames, or for adding a frame before or after a hand-drawn pose. They cannot produce a walk cycle from one still image of a character.
- The 8 to 10 seconds per frame figure looks slow for a 10M-parameter U-Net at 128×128. It may include loading or I/O. Treat it with caution.

### Gaps
- Could not confirm that pretrained weights for 2610.27253 or 2610.16423 can actually be downloaded. The repository listing showed none; they may be in a release page I did not check.
- No visual quality comparison of the Girona models against diffusion models on pixel art exists; the authors did not run one.
- I relied on arXiv search. I did not check the SIGGRAPH 2026, SIGGRAPH Asia 2026, CVPR 2026, ICCV or game-venue programmes (FDG, AIIDE, IEEE CoG, SBGames 2026) directly, so a non-arXiv paper could have been missed.
- Which paper the user actually heard about cannot be confirmed from the sources.

## 2. Earlier relevant works and how they apply to pixel-art sprites

### Takeaway
Two sprite-specific diffusion works exist. Sprite Sheet Diffusion (December 2024) fine-tunes an SD 1.5 Animate Anyone model on game sprites and releases MIT code and weights. A 2025 University of Surrey poster extends the idea to photo-to-pixel-art sprite sheets and finds that pixelating after generation beats generating pixel art directly. General tools fall into two families. Pose-driven character animation (Animate Anyone family, MimicMotion, UniAnimate-DiT, Wan2.2-Animate) needs a human skeleton, which pose detectors often fail to extract from sprites. Cartoon inbetweening (ToonCrafter, ToonComposer) needs keyframes. None of them is trained on pixel art, so pixel-art output depends on downscaling and palette clean-up afterwards.

### Cited Findings

**Sprite Sheet Diffusion (Cheng-An Hsieh, Jing Zhang, Ava Yan), arXiv 2412.03685**
- Submitted 4 December 2024, revised 16 March 2025, cs.GR. ([arXiv search](https://arxiv.org/search/?query=sprite+sheet&searchtype=all&abstracts=show&order=-announced_date_first&size=50); [arXiv abs](https://arxiv.org/abs/2412.03685))
- Method: adapts Animate Anyone. ReferenceNet encodes the character's appearance from a reference image; a four-layer convolutional Pose Guider encodes a pose image and adds it to the noisy latent; a motion module keeps transitions smooth. Base is SD v1.5, with a CLIP image encoder driving cross-attention. Inputs are a reference image and one pose image per target frame. ([project page](https://chenganhsieh.github.io/spritesheet-diffusion))
- Code: MIT licence, built directly on Moore-AnimateAnyone, fine-tuned weights linked from the README on Google Drive. The README says the training data is based on CC0 datasets. 52 stars, 9 forks, 2 open issues. Inference VRAM, resolution and frame count are not stated. ([GitHub](https://github.com/chenganhsieh/Sprite-Sheet-Diffusion))
- A community re-host of the weights exists on Hugging Face. ([fszontagh/sprite-sheet-diffusion](https://huggingface.co/fszontagh/sprite-sheet-diffusion))
- Dataset (v2): 152 paired action sequences and 916 paired frames; 28 characters each in train, validation and in-sample test, plus 12 unseen characters for out-of-sample test; 3 to 8 frames per action; sources GameArt2D and SpriteDatabase; no licence stated in the paper. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2)) The first version described 619 pairs across 75 action sequences from 16 characters. ([arXiv HTML v1](https://arxiv.org/html/2412.03685v1))
- Pose: OpenPose and DWPose performed poorly on exaggerated or non-standard sprites, so the authors labelled hard cases by hand and drew keypoints manually for GameArt2D sprites. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2))
- Training hardware: Animate Anyone stage 1 on an L40S for 30,000 steps (about 10 hours); stage 2 on one RTX 4090 (24 GB) for 20,000 steps (about 2 hours). An SD 1.5 + ControlNet + IP-Adapter baseline (SD-IPCN) trained on an A10G (24 GB). ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2))
- Results (SSIM, PSNR, LPIPS, subject consistency): fine-tuned Animate Anyone scored 0.659 / 18.405 / 0.125 / 0.901 in-sample and 0.655 / 18.809 / 0.139 / 0.893 out-of-sample, against vanilla Animate Anyone at 0.330 / 9.786 / 0.557 and 0.236 / 8.957 / 0.694. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2))
- Weaknesses: fine details such as hairstyles and props, and stage 2 overfitting (in one example a gun disappears). The paper does not discuss pixel art specifically. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2))

**Hei Lit Wong and Marco Volino (University of Surrey, CVSSP), "Sprite Sheet Generation using a Diffusion Model", poster (2025)**
- An end-to-end pipeline from realistic human photos to 2D pixel-art sprite sheets. It adapts AnimateAnyone with SD v1.5 weights, fine-tuned on a custom dataset, driven by a pose sequence. ([poster PDF](https://marcovolino.github.io/docs/posters/2025-wong-cvmp.pdf))
- Approach A (pixelate after generation) scored SSIM 0.745, PSNR 24.84, LPIPS 0.0366, subject consistency 0.8716. Approach B (generate from pixelated photos) scored 0.7414 / 22.53 / 0.0642 / 0.8167. The Sprite Sheet Diffusion baseline scored 0.6544 / 15.74 / 0.2103 / 0.8547. The authors conclude that the best workflow generates the animation first and applies pixel-art stylisation afterwards. ([poster PDF](https://marcovolino.github.io/docs/posters/2025-wong-cvmp.pdf))
- The poster gives no code link. ([poster PDF](https://marcovolino.github.io/docs/posters/2025-wong-cvmp.pdf))

**Flávio Coutinho and Luiz Chaimowicz, "A Missing Data Imputation GAN for Character Sprite Generation", arXiv 2409.10721 (SBGames 2024)**
- Generates a pixel-art character sprite facing a missing direction from images of the same character facing the other directions. It handles directions, not animation frames. No code link on the abstract page. ([arXiv abs](https://arxiv.org/abs/2409.10721))

**ToonCrafter (SIGGRAPH Asia 2024, ACM TOG 43(6))**
- Generates up to 16 frames at 512×320 between a start and an end frame, with optional sparse sketch guidance. It uses pre-trained image-to-video diffusion priors; the checkpoint and the ComfyUI wrapper names point to DynamiCrafter. Code is Apache-2.0; the weights' licence is not stated. Weights: huggingface.co/Doubiiu/ToonCrafter. ([GitHub](https://github.com/ToonCrafter/ToonCrafter))
- Memory: about 24 GB in the official table (A100, about 24 s with 50 DDIM steps); users reported 24 to 27 GB; the README says the community lowered this to about 10 GB; a community fp16 checkpoint lists 12 GB. The authors say "the success rate is not guaranteed". ([GitHub](https://github.com/ToonCrafter/ToonCrafter))
- The ComfyUI DynamiCrafterWrapper notes say fp16 at 1024×576 uses a bit under 10 GB, 512p interpolation fits in 8 GB, and an fp8 option saves another 1 to 2 GB. ([ComfyUI-DynamiCrafterWrapper](https://www.comfyonline.app/comfyui-nodes/ComfyUI-DynamiCrafterWrapper)) A Reddit commenter says ToonCrafter's own encode/decode step uses much more VRAM and skipping it reduces quality a lot. ([r/StableDiffusion thread, mirror](https://redlib.ssps.io/r/StableDiffusion/comments/1d5pjt6/comfyui_tooncrafter_custom_node/l6njlcz/?context=3))

**AnimeGamer (Tencent ARC), arXiv 2504.01014, ICCV 2025**
- An interactive anime life simulator. A multimodal LLM predicts the next game state (a short video shot plus stamina, social and entertainment values) from language instructions; a diffusion decoder needs the CogVideoX 3D-VAE; the setup downloads Mistral-7B-Instruct-v0.1. Released weights cover models trained on *Kiki's Delivery Service* (listed as "Qiqi's") and *Ponyo*. It needs two GPUs with at least 24 GB each, or one with at least 60 GB. It does not take a reference character image as input according to the README. ([GitHub](https://github.com/TencentARC/AnimeGamer))

**MimicMotion (Tencent), ICML 2025**
- Pose-guided human video built on Stable Video Diffusion (img2vid-xt-1-1), with DWPose for poses. Checkpoint 1.1 (8 July 2024) generates up to 72 frames at 576×1024. Memory: the 16-frame U-Net needs at least 8 GB; the VAE decoder needs 16 GB or can run on the CPU; the 72-frame model ran in 16 GB on a 4060 Ti. ([GitHub](https://github.com/Tencent/MimicMotion))

**UniAnimate-DiT (Alibaba)**
- Reference image plus pose sequence, built on Wan2.1-I2V-14B-720P with LoRA modules, released 15 April 2025. About 23 GB at 480p (81 frames, 832×480) and 36 GB at 720p; with full offloading about 14 GB and 26 GB. No licence stated on the README page. ([GitHub](https://github.com/ali-vilab/UniAnimate-DiT))

**Wan2.2-Animate-14B**
- Community GGUF conversions range from Q2_K to Q8_0; the Q4_K_M file alone is 11.5 GB. ([QuantStack on Hugging Face](https://huggingface.co/QuantStack/Wan2.2-Animate-14B-GGUF/blob/main/Wan2.2-Animate-14B-Q4_K_M.gguf))
- On an RTX 3090 (24 GB) it took about 7 s per frame at 640×480, so roughly 9 to 10 minutes for an 81-frame clip. ([DEV Community guide](https://dev.to/jovan_chan_9500711396d4e6/wan-21-22-and-27-for-local-ai-video-generation-which-gpu-can-actually-run-it-2026-guide-12ka))

**Older sprite-specific work**
- SketchBetween (arXiv 2209.00185, 2022) does video-to-video synthesis for sprite animation from sketches using a VQ-VAE. ([arXiv PDF](https://arxiv.org/pdf/2209.00185))

### Inferences
- Every pose-driven method depends on a human skeleton from OpenPose or DWPose. Sprite Sheet Diffusion shows these detectors fail on exaggerated proportions, so chibi characters, monsters and quadrupeds are a poor fit. For monsters, inbetweening or image-to-video models are better suited than pose-driven ones.
- The Surrey result and the comfy-sprite-lab pipeline (section 5) agree: generate at a higher resolution, then downscale and fix the palette, rather than asking a model to produce pixel art frame by frame.
- Sprite Sheet Diffusion is the only open model trained on game sprites that takes a reference image and a pose. Because it is SD 1.5 based, it is the most likely of the diffusion methods to run on 8 GB in fp16, but no source confirms its inference memory.

### Gaps
- Moore-AnimateAnyone's licence and inference memory were not checked in this session.
- Animate-X, StableAnimator, HumanDiT, AniSora, Framer and generic keyframe interpolators (RIFE, FILM) were not examined in detail.
- No published quantitative test of any general method (MimicMotion, UniAnimate-DiT, Wan2.2-Animate, ToonCrafter) on pixel-art sprites was found.
- ToonCrafter's weight licence is not stated on its GitHub page.
- Sprite Sheet Diffusion's inference resolution and frame count are not documented.
- The Surrey poster's venue is inferred from its file name ("cvmp"); I did not find a paper or proceedings entry.

## 3. Which works release weights usable locally, and on which base models?

### Takeaway
Weights usable locally exist for Sprite Sheet Diffusion (SD 1.5), ToonCrafter (DynamiCrafter), MimicMotion (SVD), UniAnimate-DiT and ToonComposer (Wan 2.1 14B), Wan2.2-Animate and two pixel-art Wan 2.2 LoRAs (Wan 2.2 14B), and sprite-sheet LoRAs for FLUX.2 Klein. Nothing sprite-specific turned up for SDXL, CogVideoX or HunyuanVideo. On an 8 GB card the realistic options are the Girona U-Nets, Sprite Sheet Diffusion, ToonCrafter at 512p, MimicMotion at 16 frames with CPU VAE decoding, and Wan 2.2 5B; the Wan 14B pixel-art routes are borderline and slow.

### Cited Findings

| Work | Task | Base model | Weights and licence | Stated memory | Source |
|---|---|---|---|---|---|
| Alonso and Patow 2026 | inbetween and extend sprite frames | custom U-Net, ~10M params, Keras | code MIT; weights claimed, not visible in repo | 2.1 GB peak in training on T4 | [arXiv HTML](https://arxiv.org/html/2610.27253), [GitHub](https://github.com/NethamGH/deepinterframes_neural_sprite_inbetweening) |
| Sprite Sheet Diffusion | reference + pose to sprite frames | SD 1.5 (Moore-AnimateAnyone) | code MIT, weights on Google Drive | not stated; trained stage 2 on a 24 GB 4090 | [GitHub](https://github.com/chenganhsieh/Sprite-Sheet-Diffusion), [arXiv v2](https://arxiv.org/html/2412.03685v2) |
| ToonCrafter | inbetween two keyframes, 16 frames, 512×320 | DynamiCrafter (implied) | code Apache-2.0, weights licence not stated | 24 GB official, ~10 GB community | [GitHub](https://github.com/ToonCrafter/ToonCrafter) |
| ToonComposer | sketch inbetweening + colouring | Wan2.1-I2V-14B-480P | MIT | ~57 GB for 480p, 61 frames | [HF](https://huggingface.co/TencentARC/ToonComposer), [README mirror](https://awesome.ecosyste.ms/projects/github.com%2FTencentARC%2FToonComposer) |
| MimicMotion 1.1 | reference + pose video | SVD img2vid-xt-1-1 | weights on HF; licence not shown on README page | 16-frame U-Net 8 GB min; VAE 16 GB or CPU | [GitHub](https://github.com/Tencent/MimicMotion) |
| UniAnimate-DiT | reference + pose video | Wan2.1-I2V-14B-720P | weights on HF; licence not stated | 23 GB at 480p, 14 GB with offload | [GitHub](https://github.com/ali-vilab/UniAnimate-DiT) |
| AnimeGamer | anime game-state video | MLLM + CogVideoX VAE decoder | weights on HF; licence file not summarised | 2×24 GB or 60 GB | [GitHub](https://github.com/TencentARC/AnimeGamer) |
| Wan2.2-Pixel-Animate LoRA (styly-agents) | animate a static pixel sprite | Wan2.2-I2V-A14B | LoRA rank 256, ~2.3 GB; metadata says Apache-2.0, card defers to Wan 2.2 licence | not stated | [HF](https://huggingface.co/styly-agents/Wan2-2-pixel-animate) |
| Wan2.2 side-view walk LoRA | pixel-style walk cycle video | Wan 2.2 (high and low noise) | Civitai | not stated | [Civitai](https://civitai.com/models/2172038/wan22-lora-walk-animation-side-view-sprite-animation-pixel-style) |
| flux-lora-spritesheet (Mystic07) | whole sprite sheet in one image | FLUX.2-klein-base-9B | header says flux-1-dev-non-commercial-license; body says it inherits the base licence | not stated | [HF](https://huggingface.co/Mystic07/flux-lora-spritesheet) |
| Pixel Art Spritesheet 4-Walk Small | 4-frame walk sheet in one image | FLUX.2 Klein 4B base | Civitai | not stated | [Civitai](https://civitai.com/models/2356302/pixel-art-spritesheet-4-walk-small) |

Details on the community LoRAs:
- Wan2.2-Pixel-Animate: trained on 226 pixel-art sprite animation videos (character sprites, magic effects, VFX, attack cycles, idles, walk cycles) for 100 epochs. Recommended: 600×370 (training resolution), 45 frames (training buckets 8, 16, 24 and 32 frames, up to 2 s at 16 fps), DDIM, 4 steps with a distillation LoRA, shift 5.0, CFG 1.1, strength 1.0. No example outputs on the card. ([HF](https://huggingface.co/styly-agents/Wan2-2-pixel-animate))
- flux-lora-spritesheet: trained on 18,706 LPC-style (Liberated Pixel Cup) sprite sheets at 1024×1024, rank 32, 3,000 steps, about 3 hours on an A100 40 GB. Trigger word `gmsspritesheet`. Example prompts cover 4-direction sheets, walk cycles, idle and attack, spellcasting and top-down views. Recommended 30 steps, guidance 4.0, 1024 or 768 px. Samples marked "coming soon". ([HF](https://huggingface.co/Mystic07/flux-lora-spritesheet))
- The 4-Walk Small LoRA's author recommends the undistilled FLUX.2 Klein 4B base and downscaling the output 4× for pixel-perfect results. ([Civitai](https://civitai.com/models/2356302/pixel-art-spritesheet-4-walk-small))
- The Wan 2.2 walk LoRA's author recommends using both the high-noise and low-noise versions at weight 0.7 to 0.9, 24 frames, 16 fps. ([Civitai](https://civitai.com/models/2172038/wan22-lora-walk-animation-side-view-sprite-animation-pixel-style))

Wan on 8 GB cards:
- Wan 2.2 TI2V-5B runs at 480p on 8 GB with light quantisation; the guide's advice is "If your GPU is 8 GB, use Wan 2.2 5B rather than fighting the 14B." Wan 2.2 14B (I2V/T2V) on 8 GB is "technically possible with aggressive GGUF + CPU offload" at 20 to 30 minutes per 5-second clip, which the guide calls "barely usable". Wan 2.1 1.3B needs 8.19 GB without tricks and takes 4 to 6 minutes for a 5-second 480p clip on an RTX 4060 8 GB. ([DEV Community guide](https://dev.to/jovan_chan_9500711396d4e6/wan-21-22-and-27-for-local-ai-video-generation-which-gpu-can-actually-run-it-2026-guide-12ka))
- A Hugging Face forum post says the official Wan 2.2 page confirms the 5B model fits in 8 GB with native offloading. ([HF forum](https://discuss.huggingface.co/t/a-model-for-converting-photos-to-videos-with-8gb-of-vram/170034))
- The comfy-sprite-lab pipeline (Wan 2.2 I2V A14B as Q5_K_S GGUF with 4-step lightx2v LoRAs) was developed on an RTX 3080 Ti with 12 GB and takes about 3 minutes per walking direction there. ([GitHub](https://github.com/themessie/comfy-sprite-lab))

### Inferences
Verdict for one RTX 3070 Ti (8 GB), based on the figures above:

| Option | Fits 8 GB? | Note |
|---|---|---|
| Alonso and Patow U-Nets | yes, easily | must train on own data unless weights turn up; needs two input frames |
| Sprite Sheet Diffusion | probably | SD 1.5 class model; memory not documented; humanoid poses only |
| ToonCrafter | yes at 512p via ComfyUI wrapper (community report) | inbetweening only, 512×320, 16 frames |
| MimicMotion | yes for 16 frames with VAE decoding on CPU | humanoid pose only; 576×1024 output must be downscaled |
| Wan 2.2 TI2V-5B | yes at 480p | no pixel-art sprite LoRA found for 5B |
| Wan 2.2 I2V-A14B + pixel LoRA | borderline | low-bit GGUF plus CPU offload, 20 to 30 min per clip; the rank-256 LoRA adds ~2.3 GB |
| Wan2.2-Animate-14B | unlikely | Q4_K_M file alone is 11.5 GB |
| UniAnimate-DiT | no | 14 GB even with full offload |
| ToonComposer, AnimeGamer | no | 57 GB and 48 to 60 GB |
| FLUX.2 Klein 4B sheet LoRA | plausible | 4B model; no memory figure found |
| FLUX.2 Klein 9B sheet LoRA | uncertain | needs quantisation; non-commercial licence according to its card header |

- For the limgen-style stack (stable-diffusion.cpp `sd-cli`), the Wan and FLUX.2 routes are the ones most likely to be reachable, since sd.cpp is a GGUF engine. Animate Anyone style models with ReferenceNet and pose guiders are PyTorch-only code bases and would need a separate runtime.

### Gaps
- No source gives inference memory for Sprite Sheet Diffusion, the FLUX.2 Klein sprite-sheet LoRAs, or the Wan 2.2 pixel LoRA.
- No source confirms Wan2.2-Animate running on 8 GB.
- FLUX.2 Klein 4B and 9B base licences were not verified in this session; the Mystic07 card itself is contradictory.
- Whether stable-diffusion.cpp supports the Wan 2.2 LoRAs or FLUX.2 Klein was not checked here.
- MimicMotion's and UniAnimate-DiT's licences were not shown on the README pages fetched.

## 4. Datasets of sprite animations used, and their licences

### Takeaway
No large, clearly licensed public sprite-animation dataset sits behind any of these works. The papers use small curated sets (280 triplets; 152 action sequences) drawn partly from game art with unclear rights, and either do not release them or do not state licences. The community LoRAs use 18,706 LPC-style sheets and 226 pixel-art videos of unstated provenance.

### Cited Findings
- Alonso and Patow: 280 training and 42 test triplets from publicly available game art and open-source projects across 18 games, "subject to their own copyright licenses"; not released because of IP constraints. ([arXiv HTML](https://arxiv.org/html/2610.27253))
- Sprite Sheet Diffusion: GameArt2D (high quality, uniform, limited diversity) and SpriteDatabase (diverse styles, inconsistent quality); no licence stated in the paper. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2)) The repository README says the training data is based on CC0 datasets. ([GitHub](https://github.com/chenganhsieh/Sprite-Sheet-Diffusion)) No dataset download link is given. ([GitHub](https://github.com/chenganhsieh/Sprite-Sheet-Diffusion))
- Surrey poster: a "custom-built dataset" of real people with pose sequences and ground truth frames; no further detail. ([poster PDF](https://marcovolino.github.io/docs/posters/2025-wong-cvmp.pdf))
- flux-lora-spritesheet: 18,706 LPC-style sprite sheets; licence not stated on the card. ([HF](https://huggingface.co/Mystic07/flux-lora-spritesheet))
- Wan2.2-Pixel-Animate: 226 pixel-art sprite animation videos; source and licence not stated. ([HF](https://huggingface.co/styly-agents/Wan2-2-pixel-animate))
- Coutinho and Chaimowicz: datasets not named on the abstract page. ([arXiv abs](https://arxiv.org/abs/2409.10721))

### Inferences
- The README's CC0 claim for Sprite Sheet Diffusion fits GameArt2D's free assets but is hard to square with SpriteDatabase, which the paper names as a second source. Anyone building on these weights for a public project should treat the training data's licence as unresolved.
- LPC assets are the obvious open source of consistent multi-direction, multi-action sprite sheets, which explains why the FLUX.2 sprite-sheet LoRA uses them. Their attribution and share-alike terms would need checking before shipping output or a derived model.

### Gaps
- The licences of the LPC asset collection (commonly said to be CC-BY-SA 3.0 and GPL 3.0) were not verified in this session.
- I did not confirm what SpriteDatabase contains or under which terms.
- Coutinho and Chaimowicz's dataset was not identified.
- No openly licensed benchmark for sprite animation quality was found.

## 5. What practitioners actually use to get consistent multi-frame sprite animations

### Takeaway
Four routes are in use. One-image grid prompting with image models (GPT-Image, Nano Banana Pro, FLUX.2 Klein LoRAs, ComfyUI templates) is quick but misaligns frames and drifts in detail. Reference still to image-to-video (Wan 2.2), then frame picking, downscaling, palette locking and clean-up gives the most consistent open results but needs 12 GB or more for comfort. Per-frame pose ControlNet with IP-Adapter is the older route. Closed services (Retro Diffusion, PixelLab, Ludo, GodMode, Rosebud) package these steps. Every guide found still expects hand clean-up in an editor such as Aseprite.

### Cited Findings

**Grid or sprite-sheet prompting in one image**
- ComfyUI's hub "Sprite Sheet Generator" workflow takes one sprite image and outputs idle, attack, walk and jump frames; its walk prompt asks for a 4-frame pixel-art walk cycle in a 2×2 grid on a chroma-key green background. ([Comfy hub](https://comfy.org/hub/workflows/sprite-sheet-generator-fe5600667e2c/))
- Another hub workflow, "Single Image to Animated Sprite Sheet", uses a grid layout and asks for the same character, colours, scale and position in every cell, with crisp pixel edges and no text. ([Comfy hub](https://comfy.org/hub/workflows/single-image-to-animated-sprite-sheet-5cef286d4c51/))
- A newsletter shows a sprite-sheet row made with Nano Banana Pro from an uploaded 4×4 input grid, and a live previewer that turns such sheets into GIFs. ([TITAA #73](https://arnicas.substack.com/i/180305914/audio))
- SpriteForge AI, a Windows and macOS beta using a Gemini (Nano Banana) API key, makes walk, attack, idle and jump cycles from a reference image or text; its author says it "does not always work" and that individual frames can be regenerated. ([itch.io](https://lbacaj.itch.io/spriteforge-ai))
- GPT-Image 2.6 drafts a whole sheet from one prompt, but feet, size and centre shift between frames, cells are unevenly spaced so fixed-grid slicing cuts limbs, details such as a belt buckle appear and vanish, and fast actions lose anticipation and follow-through. ([AI Game Developer, updated 24 November 2026](https://ai-game.dev/blog/ai-sprite-pixel-art-generator))
- FLUX.2 Klein sprite-sheet LoRAs (Mystic07 on 9B, "4-Walk Small" on 4B) belong to this route. ([HF](https://huggingface.co/Mystic07/flux-lora-spritesheet); [Civitai](https://civitai.com/models/2356302/pixel-art-spritesheet-4-walk-small))

**Reference image to video model, then frame selection and downscaling**
- comfy-sprite-lab (MIT code) produces a 48×64, 4-direction RPG walk sheet: (1) Qwen-Image 2.1 (int8, Turbo 8-step LoRA, Qwen3-VL 8B text encoder) dresses four standing views of a base body as the character; (2) Wan 2.2 I2V A14B (Q5_K_S GGUF, lightx2v 4-step high and low noise LoRAs, UMT5-XXL fp8 encoder) makes each direction walk in place on a magenta canvas for 33 frames at 4 steps, shift 5; (3) four frames per direction are picked from the gait (leg spread for side views, foot lift for front and back); (4) frames rendered at 8× sprite size (512×640) are downscaled with a k-centroid method that keeps true colours; (5) background removal and a single 32-colour palette for the sheet; (6) clean-up thins doubled outlines to 1 px, merges specks, fixes spikes and notches, and locks the head to the standing pose. ([GitHub](https://github.com/themessie/comfy-sprite-lab))
- Its generalised `forge.py` supports any animation, 1 to 8 directions, any frame count and cell size, per-character palettes with temporal hold, palette swaps, and a skeleton-posed start mode for front and back walks. ([GitHub](https://github.com/themessie/comfy-sprite-lab))
- Its stated limits: front and back walks were the weakest and needed calm prompts, seed picking and the posed start; detailed designs give muddy faces at 48×64; downscaling darkens outlines; Wan redraws fabric slightly differently each frame, leaving colour shimmer; the Wan 2.1 Pixel Toolkit LoRA and pixelated start images gave no gain. Sizes tested: 48×64 (main), 32×48 (fine), 64×96 (more detail), 32×32 (too small for the chibi character). ([GitHub](https://github.com/themessie/comfy-sprite-lab))
- The Wan2.2-Pixel-Animate LoRA and the Civitai Wan 2.2 walk LoRA serve the same route by pushing Wan towards pixel-art motion directly. ([HF](https://huggingface.co/styly-agents/Wan2-2-pixel-animate); [Civitai](https://civitai.com/models/2172038/wan22-lora-walk-animation-side-view-sprite-animation-pixel-style))

**Pose ControlNet plus reference adapter, frame by frame**
- A 2025 guide builds walk cycles with FLUX, IP-Adapter V2 and pose ControlNet rather than a walk LoRA, then stitches the frames into a sheet. ([sprited.ai](https://blog.sprited.ai/pixel-post-levelup-your-pixel-art-walkcycle-animation-with-flux-ipadapter-v2-and-controlnet-2025-guide))
- Sprite Sheet Diffusion used SD 1.5 + ControlNet + IP-Adapter as its baseline; its outputs were stylistically similar but did not faithfully reproduce the reference character. ([arXiv HTML v2](https://arxiv.org/html/2412.03685v2))
- A 2025 ComfyUI guide says pose inconsistency between similar frames usually comes from vague prompts or too much seed variation, and recommends reusing the seed with variation for related poses. ([Apatero](https://apatero.com/blog/generate-clean-spritesheets-comfyui-guide-2025))

**Closed services**
- Retro Diffusion "Advanced Animations" turns one still into a looping sheet of 4 to 16 frames with Walking, Idle, Attack and Jump presets and transparent backgrounds, from $0.10 per animation as of November 2026; frames still need hand clean-up. ([AI Game Developer](https://ai-game.dev/blog/ai-sprite-pixel-art-generator))
- PixelLab makes walk, run, attack and custom animations from text or skeleton controls, and 4 or 8 directional views for top-down and isometric games. ([PixelLab](https://www.pixellab.ai/))
- Ludo offers a pixel-art animation model ("Forge Pixel") with ZIP export of sheets or frames; Rosebud generates one image containing the frames with view, facing and animation options; GodMode AI says its model is trained for pixel art down to 16×16. ([Ludo](https://ludo.ai/features/sprite-generator); [Rosebud](https://rosebud.ai/sprite-animations); [GodMode AI](https://www.godmodeai.co/ai-pixel-art-sprite-generator))

**Clean-up and frame counts**
- Recommended workflow: lock one clean reference sprite, generate each animation separately from it, align frames in Aseprite to a fixed cell with a feet pivot, fix the palette, and treat AI frames as keyframes to correct rather than final animation. Long or complex animations such as a 12-frame combo are rarely usable without heavy manual work. The publisher sells the tools it describes. ([AI Game Developer](https://ai-game.dev/blog/ai-sprite-pixel-art-generator))
- One guide suggests 4 frames for small sprites and 6 to 8 for 32×32 and larger, with frame 1 a contact pose. ([sprite-ai.art](https://www.sprite-ai.art/blog/sprite-animation-frames))
- An article describing ComfyUI nodes called "Sprite Anchor Grid" and "Frame Consistency LoRA" could not be matched to any standard ComfyUI nodes and should be treated as unverified. ([Alibaba product insights](https://www.alibaba.com/product-insights/how-to-generate-retro-pixel-art-sprites-using-comfyui-with-consistent-palette-and-animation-frames.html))

### Inferences
- For a local 8 GB setup, the most practical open pipeline is a hybrid: generate a clean reference sprite with the existing image model; get motion from Wan 2.2 5B, or from Wan 2.2 14B at low-bit GGUF if the user accepts 20 to 30 minute clips; pick frames by gait; downscale with a colour-preserving method (k-centroid or nearest-colour) to a fixed cell; lock a palette; then optionally use a small inbetweener such as the Girona U-Net or ToonCrafter to add frames.
- Grid prompting is the cheapest on memory and fits an sd.cpp image engine with a sheet LoRA, but it needs a post-processing step that re-centres each cell on a common feet pivot, because misalignment is the main failure every source reports.
- Monsters and non-humanoid characters are better served by the image-to-video route or by grid prompting than by any pose-driven method.

### Gaps
- No Reddit threads from r/StableDiffusion, r/gamedev or r/aigamedev came up in searches, so first-hand practitioner opinion is thin; most practice sources here are tool vendors or single-author repositories.
- No independent comparison of Retro Diffusion, PixelLab and open pipelines on the same characters was found.
- The models behind the ComfyUI hub sprite-sheet templates were not identified.
- No source reports results of these pipelines for monster or quadruped sprites specifically.
