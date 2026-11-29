# Test data

Output captured from the real engine during P0, for the argument-builder and
progress-parser tests of P2. Home folders are replaced by `/home/user` and
the job folder by `/tmp/pixgen-job`; nothing else is changed.

| File | What it is |
|---|---|
| `sd-cli-help.txt` | `sd-cli -h` of the pinned release, `master-1106-532d2c1` (the same file as limgen's) |
| `sd-cli-klein-lora-batch4.log` | FLUX.2 klein 4B Q8_0 with the adirik LoRA at 1.0, four images at 512x512, `-v`; includes `(160 / 160) LoRA tensors have been applied` |
| `sd-cli-klein-lora-partial.log` | The same model with Limbicnation's original LoRA file: 86 `unused lora tensor` warnings and `Only (86 / 172) LoRA tensors have been applied` |
| `sd-cli-klein-two-refs-batch4.log` | klein with two `-r` references and `--increase-ref-index` (a character and a pose template), four images |
| `sd-cli-wan-a14b-i2v-33f.log` | Wan 2.2 I2V A14B Q3_K_M, `-M vid_gen`, 33 frames at 384x384, start and end image, VAE tiling, lightx2v and walk LoRAs on both experts: encode, text, high-noise and low-noise sampling, decode, frame saving |
| `sd-cli-klein-missing-lora.log` | klein with a LoRA tag naming a file that is not there: the pinned release only warns (`[W] can not found lora ...`), draws without it and exits 0 |
| `sd-cli-wan-decode-retry.log` | Wan 2.2 I2V A14B, 33 frames at 384x384 from a pixgen sprite (P5): the VAE decode runs out of video memory, logs `[E]` lines, retries with smaller spatial and temporal tiles on its own, and saves all 33 frames |
