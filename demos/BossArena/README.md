# BossArena — Giant PhantomX Physics Combat Demo

BossArena is a standalone Unreal Engine 5.8 project with physical projectile impacts.
The current development map uses Overgrown Factory assets.
The playable Boss uses the 3x policy and its matching mesh and physics asset.
The 10x training tasks use a separate robot asset in the same map.

## Quick Launch in UE 5.8 Editor (PIE)

1. Sync repo plugins into the local project (first time or after pulling plugin changes):
   ```powershell
   uv run python demos/BossArena/setup_plugins.py
   ```
2. Build `BossArenaEditor` (if not already built) and open `demos/BossArena/BossArena.uproject` in Unreal Engine 5.8.
3. Open `/Game/BossDemo/Maps/L_BossArena` (also set as `EditorStartupMap`) and press **Play (Alt+P)**.

Use `-run=BossDemoBuildAssets -buildplayablerobot` to regenerate the playable robot assets and `-run=BossDemoBuildAssets -buildrobot` for the 10x training assets.

## Controls

- `WASD` / `Shift` / `Space` / `Mouse`: First-person movement, sprint, jump, look
- `Left Mouse`: Fire active physical Chaos projectile
  - `1`: **Autocannon** (`0.35 kg`, rapid fire, `38 N*s` bone jolt)
  - `2`: **Concussion Rail-Slug** (`2.20 kg`, `140 N*s` heavy stagger shot)
  - `3`: **Impact Canister** (`3 x 1.45 kg` bouncy high-restitution steel spheres)
- `RMB` / `Q` / `Mouse Wheel`: Cycle weapons
- `T`: Toggle Boss AI between **Hunting / Predator Charge** and **Hold (Impact Test)**
- `R`: Reset Boss & Player positions
- `F1`: Toggle live `UERLEngine` telemetry HUD (FPS, dynamic decimation, inference latency, Cmd vs Act velocity, 6-foot contact LEDs)
- `F2 / F3 / F4`: Lock FPS cap to `30 / 60 / Uncapped`

## Train and inspect a 10x policy

Run from the repository root. Each task uses the authored `/Game/BossDemo/Maps/L_BossArena` and the same 99-point terrain scan.

```powershell
uv pip install --no-deps -e demos/BossArena/training
$env:UERL_TASK_PLUGINS = "boss-arena-boss10x-pursuit,boss-arena-boss10x-melee,boss-arena-boss10x-pounce"
$project = "demos/BossArena/BossArena.uproject"
uv run --no-sync uerl train --task UERL-BossArena-Boss10x-Pursuit-v0 --project $project
```

Use `UERL-BossArena-Boss10x-Melee-v0` or `UERL-BossArena-Boss10x-Pounce-v0` to train the other skills. For pursuit, replay a specific Run with a fixed velocity to check how much the robot actually moves.

```powershell
$run = '<run-directory-printed-by-train>'
uv run --no-sync uerl play --run $run --project $project --steps 500 `
  --controller fixed --fixed-velocity 1.3,0,0 --record demos/BossArena/artifacts/pursuit.mp4
uv run --no-sync uerl export --run $run --output runs/phantomx_boss10x_pursuit.uerlpol
```
