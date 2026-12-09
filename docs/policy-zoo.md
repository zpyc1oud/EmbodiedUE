# Pretrained Robot Policy Zoo & 5-Minute UE 5.8 Quickstart

[Project home](../README.md) · [Deployment Guide](deployment.md) · [Catalog (`policy_zoo/catalog.yaml`)](../policy_zoo/catalog.yaml)

Try a physical RL robot in **Unreal Engine 5.8** with **zero Python runtime dependency** and **no `UERLTraining` plugin required**.

## Try a Pretrained Robot in Under 5 Minutes

### Option A: Use a Prebuilt `UERLEngine` Plugin Archive

1. **Install the plugin**: Extract `UERLEngine.zip` into `<YourUE58Project>/Plugins/` (the archive already includes the top-level `UERLEngine/` folder, resulting in `<YourUE58Project>/Plugins/UERLEngine/UERLEngine.uplugin`).
2. **Enable & open**: Launch your UE 5.8 project and enable the **UERLEngine** plugin if prompted.
3. **Configure 200 Hz Chaos physics**: In *Project Settings → Engine → Physics*, enable **Async Fixed Time Step** (`0.005 s`) — or enable **Substepping** (`MaxSubstepDeltaTime = 0.005`, `MaxSubsteps >= 7`) — so `DA_PhantomX_FlatWalk` matches its 200 Hz training physics cadence.
4. **Open the bundled sample map**: In the Content Browser (enable *Show Plugin Content*), open:
   - `/UERLEngine/Maps/L_UERLQuickStart`
5. **Press Play (PIE)**: The bundled PhantomX hexapod (`DA_PhantomX_FlatWalk`, `SK_PhantomX`, `PA_PhantomX`) runs live Chaos physics + UE NNE inference immediately with zero Python installed.

### Option B: Build a Self-Contained `UERLEngine` Package from This Repo

Package `UERLEngine` cleanly for external UE 5.8 projects (runs the `PLUGIN_GAME_REF` boundary check automatically and strips `Intermediate`/`Saved`):

```powershell
# Preview the UAT BuildPlugin command without running it
python scripts/package_plugin.py --output D:\dist\UERLEngine --dry-run

# Build Win64 plugin package and emit D:\dist\UERLEngine.zip
python scripts/package_plugin.py --output D:\dist\UERLEngine --zip
```

You can also run a read-only compatibility preflight against any external UE 5.8 project before installing:

```powershell
uv run uerl deploy --project "D:\path\to\MyGame.uproject" --check
```

## Policy Zoo Catalog

All curated baselines and standardized evaluation cards live in [`policy_zoo/catalog.yaml`](../policy_zoo/catalog.yaml).

| Policy ID | Robot | Status | Control Rate | Bundled UE Asset |
|---|---|---|---|---|
| `phantomx-flat-walk-v0.1` | `phantomx` | `bundled` | 50 Hz | `/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk` |
| `phantomx-terrain-walk-v0.1` | `phantomx` | `planned` | 50 Hz | *(reserved for RC checkpoint)* |
| `phantomx-pursuit-v0.1` | `phantomx` | `planned` | 50 Hz | *(reserved for RC checkpoint)* |

### Validating Catalog Updates

When adding a new pretrained `.uerlpol` or UE sample asset to `policy_zoo/catalog.yaml`, run:

```powershell
python scripts/validate_policy_zoo.py
```

Every `bundled` entry must declare its repository file paths, control frequency, target FPS cadence, command channels, and evaluation card fields (`tracking_rmse_mps`, `survival_rate`, `terrain`).
