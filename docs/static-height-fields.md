# Bake a static ground height field

This is an authoring feature. It does **not** change how current policies or Rough tasks sense terrain. The asset stores static collision heights in centimetres, not root-relative observations, actions, spawn points or robot-specific settings.

1. In the Content Browser choose **Miscellaneous → Data Asset → UERLStaticHeightField**.
2. Place a **UERLHeightFieldBaker** in the persistent level and assign the asset to **Height Field**. Put its origin at the lower XY corner of the rectangle to bake. World X/Y are the grid axes; keep rotation zero and scale one.
3. Set **Cells** (width, height in cells) and **Cell Size Cm** (map raster pitch, independent of the policy's probe spacing). Add the static mesh ground actors to **Ground Sources**. No other actors or collision channels are implicitly sampled.
4. Press **Bake Height Field**. Save **both the map and the asset**. The level now hard-references the asset for cooking; the actor does not tick. A failed bake does not overwrite a previous valid asset. After changing source collision, selection, dimensions or placement, validate the baker and rebake. Validation recomputes from the currently loaded collision, not from filenames or modification times. Do not reuse one asset from two different bakers.

For the curriculum Atlas use one baker/asset per permitted **column** collider, covering all levels in that column. Use the actual map bounds for the lower corner, not a spawn-point Z from the `.atlas` file. An independent game level uses its own selected ground and rectangle. It does not need Atlas naming or a robot blueprint. Save/load the level before baking so object paths are stable. Shipping levels which do not use this feature need no new assets. No project maps or default tasks are migrated in this PR.

### What the bake means

- Sample the vertical **collision** at each cell centre. The data stores grid origin, size, pitch, relative Z values, independent validity bits and source paths. The in-game C++ accessor returns world Z in cm (or false for a hole/outside). It uses half-open XY cells without interpolation or edge clamping; a raster may miss a narrow feature between centres. Choose a finer pitch for stairs and validate it against collision before using it for a policy.
- Supports regular, static, physics-and-query-enabled WorldStatic mesh actors in the same level. One simple box, sphere, capsule or convex shape per component is supported. Touching simple solids may form steps; a gap between solids in the same sampled column is rejected. Complex-as-simple collision may represent a single ground sheet; a second blocking layer is rejected conservatively (including some double-sided closed shells). Split unsupported compound simple collision into its actual convex ground sources; do not substitute a rendered mesh or the object's bounds for collision.
- Landscape, moving platforms, stacked walkable floors, streaming/rebasing and runtime deformation are not claimed. Use the existing real ray sensor for scenes that require those behaviors. A map-owned grid is not a complete 3-D scene query.
- Validation compares the representation **at the configured cell centres**. It does not establish sub-cell fidelity. Reactivating old policies, default changes, performance comparisons, and live input provider integration belong to later PRs.

**Unreal verification:** run the `UERL.Integration.Robot.StaticHeightField.Bake` automation test. On Windows also save and reopen a map and its asset, cook that map, load it in a packaged host, and compare actual sampled world heights and holes to the editor bake before approving runtime use.
