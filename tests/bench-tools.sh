#!/usr/bin/env bash
# Tests for the P0 bench scripts: no GPU, no network, no real model files.
# Usage: tests/bench-tools.sh [name]   (runs every test, or the one named)
set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failures=0

fail() { echo "FAIL $test: $*"; failures=$((failures + 1)); }

# A stand-in for sd-cli: writes a line per argument to a file named by
# FAKE_ARGS, prints the timing lines bench/run reads, and behaves as
# FAKE_MODE says (ok, error-exit0, exit1).
fake=$work/fake-sd-cli
cat >"$fake" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$@" >"${FAKE_ARGS:-/dev/null}"
echo "[I] loading tensors completed, taking 1.50s (read: 1.00s) --- model_loader.cpp:1"
echo "[I] sampling completed, taking 2.25s --- request.cpp:1"
echo "[I] decode_first_stage completed, taking 0.50s --- request.cpp:1"
case ${FAKE_MODE:-ok} in
  error-exit0) echo "[E] generate failed --- main.cpp:1"; exit 0 ;;
  exit1) exit 1 ;;
esac
EOF
chmod +x "$fake"

# A stand-in for nvidia-smi: 8000 MiB total, 1000 used; with -lms it keeps
# printing until killed, as the real one does.
smi=$work/fake-nvidia-smi
printf '%s\n' '#!/usr/bin/env bash' 'case "$*" in' \
  '  *memory.total*) echo 8000 ;;' \
  '  *-lms*) while true; do echo 1000; sleep 0.1; done ;;' \
  '  *) echo 1000 ;;' 'esac' >"$smi"
chmod +x "$smi"
export PIXGEN_NVIDIA_SMI=$smi

# Writes a minimal safetensors file with the tensor names given: an 8-byte
# header length, the JSON header, then 4 bytes of data per tensor.
make_safetensors() {
  python3 -I - "$@" <<'EOF'
import json, struct, sys
out, names = sys.argv[1], sys.argv[2:]
header = {"__metadata__": {"format": "pt"}}
for i, n in enumerate(names):
    header[n] = {"dtype": "F32", "shape": [1], "data_offsets": [4 * i, 4 * i + 4]}
blob = json.dumps(header).encode()
with open(out, "wb") as f:
    f.write(struct.pack("<Q", len(blob)) + blob + bytes(range(4 * len(names))))
EOF
}

# Prints the tensor names of a safetensors file, sorted, and the data bytes'
# SHA-256 last.
read_safetensors() {
  python3 -I - "$1" <<'EOF'
import hashlib, json, struct, sys
with open(sys.argv[1], "rb") as f:
    n = struct.unpack("<Q", f.read(8))[0]
    header = json.loads(f.read(n))
    data = f.read()
for k in sorted(k for k in header if k != "__metadata__"):
    print(k)
print(hashlib.sha256(data).hexdigest())
EOF
}

test_rename_lora_maps_unmapped_names() {
  make_safetensors "$work/in.safetensors" \
    transformer_blocks.0.attn.to_q.lora_A.weight \
    transformer_blocks.0.ff.linear_in.lora_A.weight \
    transformer_blocks.4.ff_context.linear_out.lora_B.weight \
    single_transformer_blocks.19.attn.to_qkv_mlp_proj.lora_A.weight \
    single_stream_modulation.linear.lora_B.weight
  python3 -I "$root/bench/rename-lora" "$work/in.safetensors" "$work/out.safetensors" >/dev/null ||
    { fail "rename-lora exited non-zero"; return; }
  local got
  got=$(read_safetensors "$work/out.safetensors")
  for want in \
    transformer_blocks.0.attn.to_q.lora_A.weight \
    diffusion_model.double_blocks.0.img_mlp.0.lora_A.weight \
    diffusion_model.double_blocks.4.txt_mlp.2.lora_B.weight \
    diffusion_model.single_blocks.19.linear1.lora_A.weight \
    diffusion_model.single_stream_modulation.lin.lora_B.weight; do
    grep -qx "$want" <<<"$got" || fail "missing $want in: $got"
  done
  [[ $(tail -1 <<<"$got") == $(read_safetensors "$work/in.safetensors" | tail -1) ]] ||
    fail "tensor bytes changed"
  [[ ! -e $work/out.safetensors.part ]] || fail "left a .part file"
}

test_run_records_a_row() {
  local out=$work/bench
  PIXGEN_BENCH_OUT=$out PIXGEN_SD_CLI=$fake FAKE_ARGS=$work/args \
    "$root/bench/run" one -- -p "a prompt" -o "@OUT@/img.png" >/dev/null ||
    { fail "bench/run failed"; return; }
  grep -qx -- "$out/one/img.png" "$work/args" || fail "@OUT@ not replaced: $(cat "$work/args")"
  local row
  row=$(tail -1 "$out/runs.tsv")
  [[ $(cut -f1,3 <<<"$row") == $'one\t0' ]] || fail "row: $row"
  [[ $(cut -f5,6,7 <<<"$row") == $'1.50\t2.25\t0.50' ]] || fail "timings: $row"
  [[ $(head -1 "$out/runs.tsv" | cut -f1) == run ]] || fail "no header"
}

test_run_counts_logged_error_as_failure() {
  local out=$work/bench2 status=0
  PIXGEN_BENCH_OUT=$out PIXGEN_SD_CLI=$fake FAKE_MODE=error-exit0 \
    "$root/bench/run" two -- -p x >/dev/null || status=$?
  [[ $status == 1 ]] || fail "exit $status, want 1"
  [[ $(tail -1 "$out/runs.tsv" | cut -f3) == 1 ]] || fail "row not marked failed"
}

test_run_passes_engine_exit_status() {
  local out=$work/bench3 status=0
  PIXGEN_BENCH_OUT=$out PIXGEN_SD_CLI=$fake FAKE_MODE=exit1 \
    "$root/bench/run" three -- -p x >/dev/null || status=$?
  [[ $status == 1 ]] || fail "exit $status, want 1"
}

test_run_refuses_missing_engine() {
  local status=0
  PIXGEN_BENCH_OUT=$work/bench4 PIXGEN_SD_CLI=$work/nothing-here \
    "$root/bench/run" four -- -p x >/dev/null 2>&1 || status=$?
  [[ $status == 3 ]] || fail "exit $status, want 3"
}

test_models_list_is_well_formed() {
  local line n=0
  while IFS= read -r line; do
    [[ -z $line || $line == \#* ]] && continue
    n=$((n + 1))
    IFS=$'\t' read -r folder name size sha url <<<"$line"
    [[ -n $folder && -n $name ]] || fail "empty folder or name: $line"
    [[ $size =~ ^[0-9]+$ ]] || fail "size not a number: $line"
    [[ $sha =~ ^[0-9a-f]{64}$ ]] || fail "bad sha256: $line"
    [[ $url =~ ^https://huggingface\.co/[^/]+/[^/]+/resolve/[0-9a-f]{40}/ ]] || fail "url not pinned: $line"
  done <"$root/bench/models.tsv"
  [[ $n -gt 0 ]] || fail "no entries"
}

for test in $(declare -F | awk '{print $3}' | grep '^test_'); do
  [[ $# -gt 0 && $test != *"$1"* ]] && continue
  before=$failures
  $test
  [[ $failures == "$before" ]] && echo "ok   $test"
done
[[ $failures == 0 ]] || { echo "$failures failure(s)"; exit 1; }
