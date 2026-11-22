# Snapdragon image generation: Turbo feasibility

The target is native Windows-on-Snapdragon text-to-image generation using
[Qwen-Image-2.1-Turbo](https://huggingface.co/Qwen/Qwen-Image-2.1-Turbo)
at revision `fc13ba1986fcb905854dc8de2f52eee395f49b5b`. Use is limited
to non-commercial research/evaluation under the
[Qwen Research License](https://huggingface.co/Qwen/Qwen-Image-2.1-Turbo/blob/fc13ba1986fcb905854dc8de2f52eee395f49b5b/LICENSE)
unless separately licensed. Model assets are not part of the repository or
the Snapdragon distributions.

Turbo has the same 7B, 32-layer image transformer but ships a distilled
eight-step schedule and defaults to CFG=1. The original 2.1 example uses
40 denoising steps. Eight instead of 40 means five times fewer denoising
iterations, not a measured five-fold end-to-end speedup. The transformer
weights alone occupy about 14.23 GB in BF16; the text encoder, VAE and work
buffers are additional. A fully resident BF16 pipeline is not a sensible
target for this 16-GB Surface. Community GGUF checkpoints are not HTP
contexts and do not establish NPU placement.

## Verified on the Surface

The native diagnostic loads block 0's actual BF16 query matrix, quantizes it
to per-output-channel signed W8 and executes FP16 activation MatMul through
the installed QAIRT 2.50.0.260828 HTP provider. Synthetic deterministic
activations have the image-only shapes at 256 and 512 square: the VAE
stride is 16, so the latent grids have 256 and 1024 rows respectively.
Prompt/prefix tokens, normalization, attention, and other layers are not
in this test.

Ordinary and registered RPC I/O alternate on the same graph. Each mode has
four warmups and fifteen timings; graph construction is excluded:

| Image-equivalent grid | Raw I/O median / p95 | Registered I/O median / p95 |
| --- | ---: | ---: |
| 256 x 256 (256 latent rows) | 6.882 / 7.024 ms | 6.656 / 6.736 ms |
| 512 x 512 (1024 latent rows) | 30.946 / 32.211 ms | 29.815 / 30.008 ms |

All 5,242,880 outputs are bit-identical across I/O modes. A CPU dot-product
oracle checks 256 outputs per shape against the packed weights. Relative
squared error is below 1.4e-7 for HTP versus the packed reference, and
below 1.3e-4 for packed versus original BF16 weights on these inputs.
This is neither a full-block quality check nor an image-generation
benchmark. It does not measure HMX occupancy or CPU fallback in another
runtime. No CPU or GPU inference backend is loaded by this probe.

## Reproduce

From the repository root on native Windows ARM64, with the pinned QNN
runtime already staged in the normal Snapdragon build directory:

```powershell
python -B .\experimental\snapdragon\tools\image-gen\fetch-projection.py --research-license-accepted
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --build experimental\snapdragon\build\image-gen-mapped
```

The fetcher verifies range handling, Safetensors metadata, shard identity
and the pinned tensor SHA-256. It downloads only 32 MiB into
`D:\newos-data\image-gen` by default. The build audits the executable for
ARM64, Kernel32-only static imports and no CRT. It uses Clang, the existing
QNN ABI and the OEM cDSP transport, with no Python dependency in the
executable. The runner applies a 180-second hardware timeout; select a
fresh `--build` to preserve earlier logs.

## Next performance gates

### Complete target-token block

Block 0 now runs as one HTP graph: normalization and modulation,
Q/K/V and rotary embedding, attention over the target grid and a 32-row
cached prefix, output projection, SwiGLU with a 12288-wide hidden
dimension, and both residuals. All seven learned matrices are W8.
The latent input is seeded noise projected with the actual `img_in` matrix.
The timestep modulation uses the actual checkpoint weights at sigma 1.
The cached prefix comes from **synthetic text hidden states**, not the
Qwen3-VL encoder or a real prompt. This is the target decode phase, not
prefix prefill or the entire model.

All activations, cache I/O, and timestep modulation use registered buffers.
Modulation is a runtime input, so its value can change without rebuilding
the graph. The controls zero and then restore prefix values and a
timestep gate independently, and verify that the output responds and
restores exactly. The graph checks against an independent NumPy W8 oracle
for every output: 4,194,304 values at the 512-equivalent shape, relative
squared error **6.69e-6**, and 1,049 values outside `0.125 + 0.02 * |ref|`
(0.025%). The test also enforces a peak-relative error cap. This is not
BF16 image-quality parity. Both power modes produced identical output
fingerprints.

Each power setting has sixteen timed calls in alternating groups; timing
excludes graph construction, input checks and output comparison:

| Image-equivalent grid | Default median / p95 | Performance vote median / p95 |
| --- | ---: | ---: |
| 256 x 256 | 102.45 / 103.65 ms | 32.92 / 33.78 ms |
| 512 x 512 | 437.49 / 444.42 ms | 204.13 / 206.50 ms |

At 512 square the request-scoped vote is **2.14x faster**. The native
process recorded **15.6 ms of total CPU time over sixteen performance-mode
calls** (about 3.27 s wall). Windows CPU accounting is coarse on this
machine; this excludes the driver, offline tools, graph construction and
validation. It is not an HMX occupancy or power estimate. Initial
512-equivalent finalization took about 19.5 s, so production should
serialize contexts rather than compile them per request.

Fetch the bounded official slice to D:, prepare the reference using an
existing development Python with NumPy, and run the native audit:

```powershell
python -B .\experimental\snapdragon\tools\image-gen\fetch-block.py --research-license-accepted
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\block-reference.py --side 32
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --build experimental\snapdragon\build\image-gen-block-trial
```

The first command fetches at most 579 MiB and reuses the pinned projection
if present. NumPy is for offline fixtures only. Use `16` instead of `32`
for the smaller shape, and choose a fresh build path for subsequent logs.

### Serialized two-block target partition

The diagnostic chains real Turbo blocks 0 and 1 in one W8/FP16 HTP graph
at the 512-square grid. Only the final 1024-by-4096 result is an application
output; block 0's intermediate is a native graph tensor and is not read
back or copied by the host. The reference runs the 32-row causal prefix
through both layers at `t=0`, retaining distinct key/value inputs for
each layer. The same prefix remains mapped as the graph switches between
the checkpoint's first and last published sigma settings (1.0 and 0.414568).
These are two fixed-latent forward passes, not Euler updates or an eight-step
trajectory.

In the first serialized run, 512-equivalent graph finalization took
41.21 s; a fresh process loaded and restored the 450,805,176-byte context
payload in **0.65 s** without compiling or ingesting the BF16/W8 weights.
Its request-scoped performance mode measured **358.63 ms median /
361.03 ms p95** over sixteen timed partition calls, versus **864.13 ms
median** without the power vote. Host process CPU over those sixteen
performance-mode calls was 15.625 ms, one Windows accounting tick.
This is too coarse to infer exact CPU work per call and excludes QNN
driver work, hashing, input copies outside the timed loop and validation.

Build and restore produced identical output fingerprints at both sigmas.
The independent NumPy reference checked all 4,194,304 final FP16 values
at each sigma; relative squared error reached no more than **2.69e-6**
on the seeded fixture. Changing either layer's cached values affected
the output, and restoring those values and the original timestep restored
the initial fingerprint. No full-image quality or HMX-occupancy claim is
made.

```powershell
python -B .\experimental\snapdragon\tools\image-gen\fetch-block.py --block 1 --research-license-accepted
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\block-reference.py --side 32 --blocks 2
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --build D:\newos-data\image-gen\partition-build
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --build D:\newos-data\image-gen\partition-restore --restore-from D:\newos-data\image-gen\partition-build\partition.qnnctx
```

The second official weight slice is 416 MiB. The context receipt binds
the SHA-256 of the serialized binary, the pinned QNN runtime files, and
only the graph's static tensors and shape. A different prompt cache or
modulation does not invalidate it. All paths are isolated from the normal
Snapdragon build and distribution.

### External prompt fixture

On a machine with the official Turbo text encoder and a matching Diffusers
installation, export a single text-only prompt using `encode_prompt`. Save
the encoder output **after removing masked/padded rows and before the
DiT `txt_in` projection** using `numpy.save`. The current graph accepts
exactly 32 valid tokens at width 4096; do not pad or truncate a different
length to fit. No generated or user prompt is sent to a service by the
repository tools. The native runtime does not need NumPy, Diffusers or a
text encoder to replay such a fixture.

For an already loaded official Turbo pipeline, the export is:

```python
import numpy as np
import torch

with torch.inference_mode():
    embeds, valid, _ = pipe.encode_prompt(prompt=prompt)
tokens = embeds[0, valid[0].bool()].float().cpu().numpy()
if tokens.shape != (32, 4096):
    raise ValueError(f"Choose a prompt with exactly 32 valid encoder tokens; got {tokens.shape}")
np.save("prompt.npy", tokens, allow_pickle=False)
```

```powershell
python -B .\experimental\snapdragon\tools\image-gen\fetch-block.py --text-projection --research-license-accepted
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\block-reference.py --side 32 --blocks 2 --prompt-embeds D:\newos-data\image-gen\prompt.npy --output D:\newos-data\image-gen\prompt-partition.bin
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --fixture D:\newos-data\image-gen\prompt-partition.bin --build D:\newos-data\image-gen\prompt-replay --restore-from D:\newos-data\image-gen\partition-build\partition.qnnctx
```

The data path checks the encoder array shape and finiteness, applies
the official DiT text normalization and projections, and fingerprints
the external fixture. Local tests use a second synthetic encoder array
to check the interface and restore reuse. The same compiled graph
restored in **0.61 s**, produced different outputs at both sigmas and
passed their separate NumPy references; median performance timing was
**360.50 ms**. The native prefix follow-up below also verifies a prompt
encoded from the official Qwen3-VL text weights.

### Native causal prefix graph

The two-block partition can now use a second HTP graph to generate its
32-token prompt cache at `t=0`. It applies a causal mask, runs the first
prefix block in full, and computes only the second block's K and V (its
remaining operations cannot affect the two-block partition's cache).
The prefix and target graphs live in one serialized weight-sharing context.
The four prefix outputs use the **same registered RPC memory handles** as
the target graph's KV inputs. No host KV copy or CPU model calculation runs
between those calls.

On the seeded synthetic fixture, a fresh-process restore took **0.65 s**.
The first native prefix call took **21.84 ms** with the HTP performance vote.
All four caches passed the independent NumPy reference, with maximum
relative squared error **3.90e-6**. Negating the last prompt row changed
the last cache row without changing any earlier row. Restoring it reproduced
all four cache hashes; the target graph then passed both sigma checks.
The serialized context grows by about 0.7 MiB over the two-block
target-only probe rather than duplicating the weights.

To reproduce with the existing official denoiser slices:

```powershell
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\block-reference.py --side 32 --blocks 2 --htp-prefill
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --htp-prefill --build D:\newos-data\image-gen\prefill-native
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --htp-prefill --build D:\newos-data\image-gen\prefill-restore --restore-from D:\newos-data\image-gen\prefill-native\partition.qnnctx
```

`capture-prompt.py` is a separate offline reference tool. It uses the pinned
Turbo tokenizer and downloads the 36 official Qwen3-VL text layers only
(about 13 GiB cached on D:), plus the embedding rows actually needed. It
processes layers in order with NumPy BF16 rounding, does not load the
vision encoder or LM head, and does not need PyTorch. The prompt text stays
local. `--tokens-only` checks the exact 46-token input / 14-token system prefix /
32 retained rows without fetching model layers. This CPU reference is not the
native production encoder.

The real prompt was captured on the Surface from all 36 official BF16 text
layers with the independent NumPy implementation and the pinned tokenizer.
The portable checkpoint slices occupy **12.94 GiB on D:**. The capture is a
real-weight reference; equivalence to the optimized PyTorch/Diffusers
encoder was not measured. The **same** HTP context used for the synthetic
test restored in **0.79 s**, computed the new causal cache in **22.13 ms**,
and passed all four cache checks (worst relative squared error **1.66e-6**).
Its 512-equivalent target decode measured **364.72 ms median / 370.72 ms p95**
with the performance vote versus **864.80 ms median** by default. Over 16
performance-mode calls the host process recorded **15.625 ms CPU**; this
coarse sample excludes driver CPU time and offline text embedding.
Both sigma outputs passed the independent denoiser oracle with relative
squared error below **5.5e-7**. Last-token causal isolation also passed.

```powershell
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\capture-prompt.py --research-license-accepted
.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe -B .\experimental\snapdragon\tools\image-gen\block-reference.py --side 32 --blocks 2 --htp-prefill --prompt-embeds D:\newos-data\image-gen\official-prompt.npy --output D:\newos-data\image-gen\official-prefill-32.bin
python -B .\experimental\snapdragon\tools\image-gen\run-projection.py --block 32 --partition --htp-prefill --fixture D:\newos-data\image-gen\official-prefill-32.bin --build D:\newos-data\image-gen\official-prefill-restore --restore-from D:\newos-data\image-gen\prefill-native\partition.qnnctx
```

## Complete-image driver

`generate-image.py` accepts a verified 32-row prompt capture and seeded noise.
By default it stages all 32 image-transformer layers in eight four-layer HTP contexts.
Each context has one causal prefix and one target graph with shared weights.
The first and last target contexts include the latent input and output
projections. The native runner computes prefix KV once and passes both
image and prefix hidden states between graph partitions in shared RPC
buffers, without copying these states through the CPU. The host applies
only the 64-channel Euler update for each of the eight published Turbo
sigma deltas. Prefix projection, timestep conditioning, and final
modulation vectors are prepared before native execution.

For the fastest path, pass `--vae-build` with a compiled FP16 HTP VAE. A
single graph runs the official post-quant convolution, residual and
attention blocks, spatial upsampling and four-channel pixel projection.
The host denormalizes the small input latent, converts the returned FP16
pixels to RGBA bytes, and encodes PNG. The native decoder is ARM64/no-CRT,
using the same QNN HTP and OEM transport as the denoiser. If the option is
omitted, the decoder remains the independent NumPy FP32 reference.
`--cpu-reference` selects both the CPU denoiser and CPU VAE. There is no
automatic CPU fallback on HTP failure. No image-editing or video is implied.

From the repository root, after the real-prompt capture and the two
initial source slices exist:

```powershell
python -B .\experimental\snapdragon\tools\image-gen\fetch-image.py --research-license-accepted
$py = '.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe'
& $py -B .\experimental\snapdragon\tools\image-gen\generate-image.py --side 16 --compile
$vae = 'D:\newos-data\image-gen\vae-fp16-256'
& $py -B .\experimental\snapdragon\tools\image-gen\native-vae.py --side 16 --compile --build $vae
& $py -B .\experimental\snapdragon\tools\image-gen\generate-image.py --side 16 --vae-build $vae --output D:\newos-data\image-gen\surface-htp-full.png
& $py -B .\experimental\snapdragon\tools\image-gen\test-image.py --image D:\newos-data\image-gen\surface-htp-full.png
```

For more than one image from the same prompt, pass one `--seed` and one
`--output` per image in a single invocation (up to 16); use a VAE context
compiled with the current runner:

```powershell
& $py -B .\experimental\snapdragon\tools\image-gen\generate-image.py --side 16 --vae-build $vae `
  --seed 20261122 --output D:\newos-data\image-gen\resident-cold.png `
  --seed 20261123 --output D:\newos-data\image-gen\resident-warm.png
```

The command verifies assets and prepares conditioning once. Both native
processes stay open across the batch, and the denoiser reuses the prompt
prefix KV in registered RPC buffers. It writes each PNG before starting
the next image. This is a bounded CLI batch, not a daemon; a new command
revalidates and reloads the assets. It cannot mix prompts or use `--stream`
or `--cpu-reference`. Previously compiled denoiser contexts can be reused
by rerunning `--compile` to rebuild their runner; use a fresh VAE build
directory to install the session-capable VAE runner.

The first output's `.session.json` breaks down startup, shutdown, and
per-image wall time. Each image's receipt includes a step-by-partition
matrix of host-observed graph execution times in microseconds and the
logical W8 payload divided by those times. The latter is **not** a
measurement of physical DDR traffic or NPU utilization.

To isolate graph-boundary cost without compiling the entire eight-layer
layout, compile just its first context and compare the first eight layers
in 4/8/8/4 order. The benchmark uses the same prompt, latent, weights and
step conditioning on both layouts. It compares the last hidden activation
and reports the median excluding the first execution of each process.

```powershell
& $py -B .\experimental\snapdragon\tools\image-gen\generate-image.py --side 16 --compile --layers-per-partition 8 --first-eight
& $py -B .\experimental\snapdragon\tools\image-gen\test-image.py --benchmark-layouts `
  D:\newos-data\image-gen\image-native-16 D:\newos-data\image-gen\image-native-16-8layer `
  --benchmark-report D:\newos-data\image-gen\layout-abba.json
```

`--side 16` is a 256-square image; use `--side 32` for a separate 512-square
context set. These small sizes are bring-up targets, not claims of quality
at the model's published 2K resolution. The driver also saves the final
latent, a PNG checksum and model-placement receipt, and an NPU log.
If resident context loading is too large, `--stream` reopens partitions
as needed while keeping the accelerator math on HTP; it will be slower.
No image or compiled contexts are added to the release distribution.

### First image on the Surface (2026-11-22)

The saved Qwen3-VL sailboat prompt and seed `20261122` generated
`D:\newos-data\image-gen\first-surface.png` at **256 x 256 RGBA**.
All eight four-layer contexts restored once and remained resident.
All eight Euler updates completed with finite latents; the official
VAE reference produced a nondegenerate, checksum-verified PNG.

| Phase | Wall time |
| --- | ---: |
| Restore and bind eight resident contexts inside the native process | 10.03 s |
| Compute all 32 layers' prefix KV on HTP | 1.06 s |
| Eight denoiser steps on HTP, including host Euler updates | 30.64 s |
| Reference VAE and PNG output on CPU | 17.02 s |
| Entire generation command, including validation, setup, and teardown | 96.71 s |

The native process used **31.25 ms of CPU time during the eight
denoising steps** (two Windows accounting ticks), excluding driver
work and offline prompt embedding. This is not a measurement of NPU
occupancy. The complete 512-square context set is not yet measured.
The first-image result is not a claim of parity with BF16 Diffusers.

### FP16 HTP VAE on the Surface

For the same 256-square latent, five executions in one restored context
had a median of **238 ms**. The integrated run took **1.58 s** to restore
the VAE, run it once, and write the PNG. SHA-256 verification of the
488 MiB context, executable, config and staged libraries added **2.38 s**.
This compares with **17.02 s** for the CPU VAE and PNG in the original run.
In two later paired replays, HTP including verification and PNG took
**3.92 s** and **7.86 s**, versus **73.81 s** and **34.48 s** on CPU.
Windows charged no CPU accounting ticks during the five HTP executions;
that does not include context restore, hashing, PNG encoding or driver work.

The integrated HTP run produced the same latent as the original run and
the same PNG as the standalone HTP replay. Against the CPU PNG it measured
**34.29 dB RGB PSNR**, with mean RGB errors of **3.49 / 2.99 / 2.35**
8-bit levels and mean alpha error of **0.20** (maximum **4**).
The fast path is not pixel-identical to FP32. Check another replay against
its own CPU reference with `test-image.py --compare-vae HTP_PNG CPU_PNG`.

The integrated command took **106.40 s** in that run. This is not a
whole-command speedup over the first run: timing outside the VAE varied.
The 512-square VAE also compiled and produced nondegenerate RGBA on a
tiled saved latent: **0.83 s** restore/bind and **1.59 s** median HTP
execution over three runs. That is a decoder smoke test, not a
512-square generation or FP32 parity result.

### Resident batch and startup profile

A 256-square resident batch used seeds `20261122`, `20261123`, and
`20261122`. The first PNG appeared at **83.61 s**; the next two took
**12.56 s** and **12.64 s**. The full batch, including shutdown, took
**113.91 s**. The repeated seed reproduced both the FP16 latent and PNG
byte-for-byte, including against the previous independent one-shot output.
The changed seed produced a different latent and PNG, then matched its
own independent cold run byte-for-byte. That run took **81.80 s** to
write the PNG, versus **12.56 s** for the same seed inside the batch.

| Cold phase | Wall time |
| --- | ---: |
| Runtime staging and verification | 0.78 s |
| Verify SHA-256 of 6.55 GiB of denoiser contexts | 25.67 s |
| Prepare timestep conditioning and project saved prompt | 3.44 s |
| Verify VAE assets | 2.31 s |
| Read denoiser contexts / hydrate QNN / bind tensors | 4.64 / 6.13 / 0.02 s |
| Compute prompt prefix | 0.87 s |
| Denoise first image | 32.90 s |
| First HTP VAE request and image output | 1.83 s |
| Final native shutdown after all three images | 5.09 s |

The table lists selected phases, not a sum of first-image wall time.
Warm denoising took **12.23–12.29 s**, with four-layer partition
medians around **190–192 ms** and about **0.24 s** for the VAE graph.
The native denoiser process accrued one Windows accounting tick
(15.6 ms CPU time) during each warm denoising loop. First-image
denoising was substantially slower on three partitions; the measurements
do not establish the cause of that cold-versus-warm execution gap.
Hash verification was the largest measured startup cost outside
denoising. The independent cold run attributed another **2.24 s** to
setting up the first HTP performance vote. Native text encoding and full 512-square generation are
separate gates.

In a separate 4/8/8/4 hardware comparison of the first eight layers,
two four-layer calls took **381.79 ms** versus **380.82 ms** for one
eight-layer call (warm medians over 14 samples per layout).
The final hidden activation matched byte-for-byte. The roughly **0.3%**
difference was smaller than the run-to-run spread; four layers remain
the default. The eight-layer context was roughly twice the size of a
four-layer context, and the full 32-layer eight-layer layout was not
benchmarked. Warm full-model denoising processed a logical W8 payload
at about **4.55 GB/s**; this is not an on-chip memory-traffic counter.

### Verify context buffers during restore

The resident runner now reads each context once, hashes its header and
payload using the shared ARMv8 SHA-256 implementation, and passes the
same verified payload buffer to QNN. Python still validates the model,
shape and runtime receipts. A SHA-256 mismatch stops the load before
that partition reaches QNN. Streaming retains its initial Python
verification pass rather than rehashing every partition on every step.
Rebuild the denoiser runner with `--compile` to use this protocol;
the existing compiled context files do not need to be regenerated.

For seed `20261123`, the time to first PNG fell from **81.80 s to
62.01 s**, with byte-identical latent and PNG. Verification took
**3.59 s** inside the loader, down from **25.04 s** in Python.
Total read, verify, restore and bind took **14.59 s**. The second image
took **12.63 s**, and the first-image denoising loop still took
**33.31 s**. Eight-way Python hashing took about **3.00 s** in an
isolated cached-file test but used **23.47 CPU-seconds** and would
still require a separate read for QNN; the fused native loader avoids
the extra pass. The fused resident load as a whole used **9.56
native-process CPU-seconds**.

`--profile-first-step` records QNN timing events for the first denoising
step of each resident image. In the diagnostic run, accelerator time was
**189–190 ms** across all eight partitions, but host RPC time for
partitions 1, 4 and 7 was **1.47 s**, **0.80 s** and **0.47 s** in the
first step. A denoiser-only run (without a VAE process) also stayed
slow on its second request. This places the extra time on the host/RPC
side rather than in the model's NPU compute. Do not use profiling mode
for ordinary throughput measurements.

### Experimental VAE pulse after the first step

Restoring the VAE early, or executing it before the first denoising
step, did not clear the stalls. In the verified configuration, finishing
one real denoising step, releasing its vote, and executing a zero-latent
VAE call before resuming cleared them for the remaining seven steps.
The priming image is discarded; the real sampler keeps its latent,
prefix, and eight-step schedule. No graphs execute concurrently.

Add `--vae-prime` to a 256-square, four-layer resident run with
`--vae-build` to try this. It uses one slot in the VAE session, so a
primed batch can contain at most 15 actual images. The option remains
off by default because the behavior depends on the measured QNN/Windows
transport and is not verified at other sizes or on other systems.

With `--vae-prime`, the same first PNG took **42.59 s**, down from
**62.01 s** with fused verification alone, and **81.80 s** before both
changes. Step one took **3.88 s**, the pause cost **3.77 s**, and steps
two through eight took **1.53 s each**. The second PNG took **12.61 s**.
Both latents and PNGs exactly matched independent non-primed outputs for
their respective seeds.

### Native Windows viewer

The ARM64 Win32 GUI shows the prepared prompt, elapsed time and sampler
step, a noisy preview after step 1, and the completed image side by side.
It uses the first preview in place of the CLI's dummy VAE prime. **Cancel**
stops both native workers. Successful runs save `step-1.png`, `image.png`
and the two native logs under `runs\` beside the viewer. **Save copy**
copies the final RGBA PNG to a chosen location.

Build the eight four-layer 256px denoiser contexts and a session-capable
256px VAE first. Then, from the repository root:

```powershell
$py = '.\experimental\snapdragon\build\calibration-venv\Scripts\python.exe'
& $py -B .\experimental\snapdragon\tools\image-gen\prepare-gui.py --vae-build D:\newos-data\image-gen\vae-session-256
& D:\newos-data\image-gen\image-gui\image-gui.exe
```

Preparation rebuilds the denoiser runner and creates `default.qip` with
the sailboat prompt's projected embeddings, the fixed time conditioning,
the reference seed's noise, and the local installation's digests. This
step uses Python/NumPy, but the GUI and both inference workers have no
CRT or Python dependency. They still require the compiled model contexts,
QAIRT HTP libraries, and the Surface's OEM cDSP transport.

Use `--prompt path\to\capture.npy --label "Prompt text" --bundle path\to\prompt.qip`
with the preparation command to add another already captured prompt.
Only bundles matching the trusted local `default.qip` installation can
be opened. The viewer is not a text encoder. Editing the seed uses a
native Gaussian generator; the stored seed uses the prepared NumPy
noise for exact CLI replay. Each Generate click currently starts a fresh
native session. The viewer is verified at **256×256**, not 512×512.

The Surface integration test drove the actual window, cancelled a
started run, observed live step progress, and verified that the final
PNG's RGBA pixels exactly matched the CLI reference. The native GUI
executable was 64,000 bytes and imported only Windows system DLLs.
