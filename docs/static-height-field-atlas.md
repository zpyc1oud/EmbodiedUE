# Prepare the static height-field Atlas

The commandlet uses the same collision baker as [manual map authoring](static-height-fields.md). It never rewrites collision meshes, transforms the ground, changes the original ray input, or makes a copy of the map.

From the repository root, fetch the real Unreal assets, build the Editor target, then run the bake with your normal host configuration:

```powershell
git lfs pull
uv run python scripts/build_tools/build_editor.py
uv run python scripts/build_tools/bake_height_fields.py --map /Game/Go2Rough/L_Go2Rough --atlas
```

This command loads the official 10-row, 20-column map and checks its adjacent `.atlas` sidecar. For each column tag C00–C19, it places one non-colliding baker over the entire 80 m by 8 m column at 5 cm pitch. Each column stores 1600 × 160 cells. The 20 assets are named `L_Go2Rough_HeightField_C00` through `L_Go2Rough_HeightField_C19`. The separate border actor is not baked. The command validates the original atlas spawn-point collision and checks that each tile centre lies in exactly one valid baked field; it does not use spawn-point Z as the height-field data. Existing matching bindings and assets are reused; conflicting bindings are rejected rather than overwritten.

All column bakes must succeed before any package is saved. Package saves are not a multi-file transaction, so after a write failure re-run the command and check any partial changes before publishing. The command also reopens the saved map in a new Editor process and runs data validation on all bindings. Any failure returns a nonzero exit code. The on-disk recheck alone is:

```powershell
uv run python scripts/build_tools/bake_height_fields.py --map /Game/Go2Rough/L_Go2Rough --atlas --verify-only
```

For a standalone game map, place and configure baker actors and individual data assets as in the manual workflow; use the same command without `--atlas` to bake/reopen every placed binding. An ordinary map does not require an Atlas sidecar or column tags. The persistent map hard-references the data assets, so cooking the map can discover them without importing training content. This workflow rejects world-partitioned or streaming maps.

The script bakes local files; it does not check them into Git. These instructions are not evidence that an Atlas binary or a cooked build has already been created. Windows UE 5.8 execution, collision validation of the official mesh assets, and cooked-game map/asset loading must be verified separately. Do not interpret cell-centre raster correctness as sub-cell terrain fidelity.
