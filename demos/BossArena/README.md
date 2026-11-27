# BossArena — 3.0x Giant PhantomX Boss Physics Combat Demo

Standalone Unreal Engine 5.8 playable FPS showcase demonstrating zero-Python `UERLEngine` deployment of a custom-trained **3.0x Giant PhantomX Boss** (`~42.2 kg`, `~1.80 m` span, `~1.25 Hz` tripod gait) with real Chaos ballistic projectile impacts.

Zero demo C++ or `.uasset` files touch `engine/`.

## Quick Launch in UE 5.8 Editor (PIE)

1. Sync repo plugins into the local project (first time or after pulling plugin changes):
   ```powershell
   uv run python demos/BossArena/setup_plugins.py
   ```
2. Build `BossArenaEditor` (if not already built) and open `demos/BossArena/BossArena.uproject` in Unreal Engine 5.8.
3. Open `/Game/BossDemo/Maps/L_BossArena` (also set as `EditorStartupMap`) and press **Play (Alt+P)**.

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

## Retrain or Re-import the Boss Policy

The external training task lives cleanly under `demos/BossArena/training/` (`UERL-BossArena-PhantomX3x-v0`):

```powershell
uv pip install --no-deps -e demos/BossArena/training
$env:UERL_TASK_PLUGINS = "boss-arena-phantomx3x"
uv run --no-sync uerl train --task UERL-BossArena-PhantomX3x-v0 --project demos/BossArena/BossArena.uproject
uv run --no-sync uerl export --checkpoint <run_dir>/model_final.pt --output runs/phantomx_boss_3x.uerlpol
UnrealEditor-Cmd.exe demos/BossArena/BossArena.uproject -run=UERLPolicyImport -artifact=runs/phantomx_boss_3x.uerlpol -asset=/Game/BossDemo/DA_PhantomX_Boss3x -robotmesh=/Game/BossDemo/Robot/SK_PhantomX_Boss -replaceexisting -unattended -nop4 -nosplash -nullrhi
```
