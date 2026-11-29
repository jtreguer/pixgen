# Shared by the bench scripts: where the engine and the model files are.
# Source it; it defines no commands.

limgen_dir=${LIMGEN_DIR:-$HOME/Work/dev/limgen}
models=${PIXGEN_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/pixgen/models}
# FLUX.2 klein 4B (distilled), its VAE and the Qwen3-4B encoder are read from
# limgen's model folder, where limgen's own benchmark put them.
limgen_models=${LIMGEN_MODELS:-${XDG_DATA_HOME:-$HOME/.local/share}/limgen/models}
loras=$models/loras

klein=$limgen_models/flux2-klein-4b/flux-2-klein-4b-Q8_0.gguf
klein_q4=$limgen_models/flux2-klein-4b/flux-2-klein-4b-Q4_0.gguf
klein_base=$models/flux2-klein-base-4b/flux-2-klein-base-4b-Q8_0.gguf
klein_vae=$limgen_models/flux2-klein-4b/flux2-vae.safetensors
qwen=$limgen_models/qwen3-4b/Qwen3-4B-Q8_0.gguf
qwen_q4=$limgen_models/qwen3-4b/Qwen3-4B-Q4_K_M.gguf

wan_high=$models/wan22-i2v-a14b/Wan2.2-I2V-A14B-HighNoise-Q3_K_M.gguf
wan_low=$models/wan22-i2v-a14b/Wan2.2-I2V-A14B-LowNoise-Q3_K_M.gguf
wan_vae=$models/wan22-i2v-a14b/wan_2.1_vae.safetensors
umt5=$models/umt5-xxl/umt5-xxl-encoder-Q4_K_M.gguf
ti2v=$models/wan22-ti2v-5b/Wan2.2-TI2V-5B-Q6_K.gguf
ti2v_vae=$models/wan22-ti2v-5b/wan2.2_vae.safetensors

# sd_cli_for <backend> prints the engine build for a backend.
sd_cli_for() {
  echo "${PIXGEN_SD_CLI:-$limgen_dir/build/engine/$1/bin/sd-cli}"
}

# need <file>... fails with a message naming the first missing file.
need() {
  local f
  for f in "$@"; do
    if [[ ! -f $f ]]; then
      echo "missing $f; run bench/fetch" >&2
      return 3
    fi
  done
}
