# Release Checkpoints

These Go2 and PhantomX policies were trained in Unreal Engine 5.8 Chaos on `/Game/Go2Rough/L_Go2Rough`.
Each checkpoint comes from one uninterrupted CPU training run. Both manifests record local changes at training time.
The commands below repeat the training settings. Exact weights can vary.

## Layout

```text
checkpoints/
├── README.md
├── kinegen-phantomx-rough/
│   ├── model_final.pt         # RSL-RL checkpoint
│   ├── policy.onnx            # Exported self-contained UE 5.8 NNE policy
│   ├── resolved_config.yaml   # Complete frozen training configuration
│   ├── manifest.yaml          # Git identity, build details and schema hashes
│   ├── export_contract.yaml   # Observation, action, and actuator contract
│   ├── command.txt            # Example `kinegen train` command
│   └── eval_report.json       # Level-locked multi-terrain evaluation metrics
└── kinegen-go2-rough/
    └── (same bundle structure)
```

Binary weights (`*.pt`, `*.onnx`) are tracked via Git LFS (see `.gitattributes`).

## Included Bundles

| Bundle | Task ID | Policy I/O | Training Run (CPU, single-shot) | `model_final.pt` | `policy.onnx` |
| --- | --- | --- | --- | ---: | ---: |
| `kinegen-phantomx-rough` | `KineGen-PhantomX-Rough` | `259 -> 18` (`512-256-128` ELU) | `1024` envs, `400` iters, seed `114107`, `1:07:55` | `7,223,424` B | `1,272,036` B |
| `kinegen-go2-rough` | `KineGen-Go2-Rough` | `235 -> 12` (`512-256-128` ELU) | `1024` envs, `500` iters, seed `42`, `1:16:45` | `6,914,304` B | `1,202,625` B |

### Training Progression

`KineGen-PhantomX-Rough` (`iter 0 -> 399`, `0` NaNs):

| Iter | Mean Reward | Mean Ep Len | `next_level` | `promoted` | `demoted` |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0.05 | 12.79 | 2.5111 | 0.0000 | 0.7917 |
| 50 | 14.61 | 802.33 | 1.9030 | 0.8333 | 0.3750 |
| 100 | 16.77 | 644.01 | 3.2574 | 1.2500 | 0.0000 |
| 200 | 19.54 | 664.27 | 5.8249 | 1.4583 | 0.1250 |
| 300 | 21.44 | 714.68 | 5.8267 | 1.2083 | 0.0833 |
| 399 | 22.50 | 739.19 | 6.1646 | 1.1667 | 0.2083 |

`KineGen-Go2-Rough` (`iter 0 -> 499`, `0` NaNs):

| Iter | Mean Reward | Mean Ep Len | `next_level` | `promoted` | `demoted` |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | -0.46 | 13.28 | 2.5982 | 0.0000 | 1.4167 |
| 100 | 5.93 | 627.08 | 0.3672 | 0.1250 | 1.4583 |
| 200 | 7.81 | 587.68 | 0.4891 | 0.6250 | 1.1250 |
| 300 | 5.83 | 402.25 | 1.3682 | 1.2083 | 1.0000 |
| 400 | 6.33 | 421.76 | 3.1661 | 1.5833 | 0.6250 |
| 499 | 7.14 | 462.61 | 4.1789 | 1.8750 | 0.6250 |

## Multi-Terrain Evaluation (`L_Go2Rough`)

Evaluated headless with `terrain_level` locked to `1`, `4`, `7`, and `9` across all 6 terrain families (`col=1` Stairs Up, `col=5` Stairs Down, `col=9` Discrete Blocks, `col=13` Random Rough, `col=16` Slope Up, `col=18` Slope Down) for `400` control steps (`8.0 s`) per tile. Raw per-tile records live in each bundle's `eval_report.json`.

| Bundle | `cmd_vx` | Level | Clean (survived / crossed tile) | Base-Contact Falls | Mean Steps | Mean `vx` (m/s) | Mean Planar Err (m/s) |
| --- | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| `kinegen-phantomx-rough` | `0.40 m/s` | L1 | 6 / 6 (6 survived) | 0 | 400.0 | 0.339 | 0.098 |
| `kinegen-phantomx-rough` | `0.40 m/s` | L4 | 6 / 6 (6 survived) | 0 | 400.0 | 0.334 | 0.110 |
| `kinegen-phantomx-rough` | `0.40 m/s` | L7 | 6 / 6 (6 survived) | 0 | 400.0 | 0.320 | 0.123 |
| `kinegen-phantomx-rough` | `0.40 m/s` | L9 | 6 / 6 (6 survived) | 0 | 400.0 | 0.306 | 0.133 |
| `kinegen-go2-rough` | `0.50 m/s` | L1 | 6 / 6 (3 survived, 3 crossed) | 0 | 390.3 | 0.384 | 0.182 |
| `kinegen-go2-rough` | `0.50 m/s` | L4 | 6 / 6 (4 survived, 2 crossed) | 0 | 393.0 | 0.351 | 0.211 |
| `kinegen-go2-rough` | `0.50 m/s` | L7 | 5 / 6 (3 survived, 2 crossed) | 1 | 360.5 | 0.336 | 0.217 |
| `kinegen-go2-rough` | `0.50 m/s` | L9 | 5 / 6 (5 survived) | 1 | 358.2 | 0.303 | 0.243 |

Go2's mean terrain level was still rising at iteration 499. It fell on discrete blocks at levels 7 and 9 and averaged 0.137 m/s on descending stairs. A crossing means the robot reached the tile boundary (estimated distance ≥ 3.92 m) without a base-contact fall.

In a resumed Go2 run, the policy fell on 7 of 24 tiles at iteration 850 and 12 of 24 at iteration 999. The included 500-iteration policy fell on 2 of 24 tiles.

## Reproduce, Play, or Export

Run from the repository root after completing the QuickStart setup in [README.md](../README.md):

```powershell
# Reproduce PhantomX rough terrain from scratch (single-shot)
uv run kinegen train --task KineGen-PhantomX-Rough --num-envs 1024 --max-iterations 400 --seed 114107 --device cpu --presentation none --run-dir runs/repro-kinegen-phantomx-rough

# Reproduce Go2 rough terrain from scratch (single-shot)
uv run kinegen train --task KineGen-Go2-Rough --num-envs 1024 --max-iterations 500 --seed 42 --device cpu --presentation none --run-dir runs/repro-kinegen-go2-rough

# Evaluate a bundled checkpoint on a specific terrain level and column
uv run kinegen play --checkpoint checkpoints/kinegen-phantomx-rough/model_final.pt --terrain-level 4 --terrain-column 0 --device cpu

# Re-export ONNX from a bundled checkpoint
uv run kinegen export --run checkpoints/kinegen-phantomx-rough --output runs/phantomx_rough.onnx --device cpu
```
