"""Build /Game/BossDemo/Maps/L_BossArena with OvergrownFactoryENV via @runreal/unreal-mcp."""
# ruff: noqa: E501

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from unreal_mcp_client import UnrealMCPClient

REMOTE_BUILD_SCRIPT = r'''
import json
import math
import unreal

MAP_PATH = "/Game/BossDemo/Maps/L_BossArena"

editor_actor_sub = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
level_editor_sub = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
unreal_editor_sub = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)

# Load L_BossArena cleanly
if unreal_editor_sub.get_editor_world().get_outermost().get_name() != MAP_PATH:
    unreal.EditorLoadingAndSavingUtils.load_map(MAP_PATH)

world = unreal_editor_sub.get_editor_world()

# Preserve WorldSettings / DefaultBrush; delete everything else cleanly
KEEP_CLASSES = (
    "WorldSettings",
    "Brush",
    "AbstractNavData",
)
for actor in list(editor_actor_sub.get_all_level_actors()):
    cls_name = actor.get_class().get_name()
    if cls_name in KEEP_CLASSES or actor.get_name().startswith("Brush"):
        continue
    try:
        editor_actor_sub.destroy_actor(actor)
    except Exception:
        pass

mesh_cache = {}
def load_mesh(path):
    if path not in mesh_cache:
        asset = unreal.EditorAssetLibrary.load_asset(path)
        if not asset:
            raise RuntimeError(f"Missing StaticMesh asset: {path}")
        mesh_cache[path] = asset
    return mesh_cache[path]

mat_cache = {}
def load_mat(path):
    if path not in mat_cache:
        mat_cache[path] = unreal.EditorAssetLibrary.load_asset(path)
    return mat_cache[path]

def spawn_sm(
    label,
    mesh_path,
    loc,
    rot=(0.0, 0.0, 0.0),
    scale=(1.0, 1.0, 1.0),
    *,
    collision="BlockAll",
    material_path=None,
    visible=True,
    cast_shadow=True,
    folder="Arena",
):
    # rot tuple convention is (roll, pitch, yaw)
    actor = editor_actor_sub.spawn_actor_from_class(
        unreal.StaticMeshActor,
        unreal.Vector(*loc),
        unreal.Rotator(roll=rot[0], pitch=rot[1], yaw=rot[2]),
    )
    actor.set_actor_label(label)
    actor.set_folder_path(folder)
    actor.set_actor_scale3d(unreal.Vector(*scale))
    smc = actor.static_mesh_component
    smc.set_static_mesh(load_mesh(mesh_path))
    smc.set_mobility(unreal.ComponentMobility.STATIC)
    smc.set_cast_shadow(cast_shadow)
    if material_path:
        mat = load_mat(material_path)
        if mat:
            smc.set_material(0, mat)
    if collision == "NoCollision":
        smc.set_collision_profile_name("NoCollision")
        smc.set_collision_enabled(unreal.CollisionEnabled.NO_COLLISION)
    else:
        smc.set_collision_profile_name("BlockAll")
        smc.set_collision_enabled(unreal.CollisionEnabled.QUERY_AND_PHYSICS)
        smc.set_collision_object_type(unreal.CollisionChannel.ECC_WORLD_STATIC)
        smc.set_collision_response_to_all_channels(unreal.CollisionResponseType.ECR_BLOCK)
    if not visible:
        smc.set_visibility(False, True)
        actor.set_actor_hidden_in_game(True)
    return actor

# 1. Seamless invisible physics floor slab (110m x 110m, top flush at Z=0.0)
spawn_sm(
    "Arena_PhysicsGroundSlab",
    "/Engine/BasicShapes/Cube",
    (0.0, 0.0, -50.0),
    scale=(110.0, 110.0, 1.0),
    collision="BlockAll",
    visible=False,
    cast_shadow=False,
    folder="Arena/Ground",
)

# Visual tiled OvergrownFactoryENV concrete floor grid (100m x 100m, NoCollision so zero seam snags)
tile_idx = 0
for ix in range(-4500, 5500, 1000):
    for iy in range(-4500, 5500, 1000):
        # Alternate subtle yaw rotation for visual variety; top surface at Z = -0.2 cm
        yaw = 90.0 * ((abs(ix // 1000) + abs(iy // 1000)) % 4)
        spawn_sm(
            f"Floor_Concrete_{tile_idx:03d}",
            "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_ConcreteFloor_01",
            (float(ix), float(iy), -14.45),
            rot=(0.0, 0.0, yaw),
            scale=(2.5, 2.5, 0.5),
            collision="NoCollision",
            cast_shadow=False,
            folder="Arena/Ground",
        )
        tile_idx += 1

# Decorative industrial lane tiles along outer approaches (NoCollision, Z=+0.15 cm above concrete)
lane_idx = 0
for x_pos in range(-3600, 4200, 600):
    for y_pos in (-2100.0, 2100.0):
        spawn_sm(
            f"LaneTile_EW_{lane_idx:03d}",
            "/Game/OvergrownFactoryENV/Meshes/Props/SM_TileFloorFactory_01",
            (float(x_pos) - 300.0, y_pos - 300.0, -9.85),
            scale=(2.0, 2.0, 1.0),
            collision="NoCollision",
            cast_shadow=False,
            folder="Arena/Ground",
        )
        lane_idx += 1

# Outer surrounding ground apron beyond perimeter walls so no empty horizon shows through windows (NoCollision)
apron_offsets = [
    (-9000.0, 0.0), (9000.0, 0.0), (0.0, -9000.0), (0.0, 9000.0),
    (-9000.0, -9000.0), (9000.0, -9000.0), (-9000.0, 9000.0), (9000.0, 9000.0),
]
for a_idx, (ax, ay) in enumerate(apron_offsets):
    spawn_sm(
        f"OuterGroundApron_{a_idx:02d}",
        "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_ConcreteFloor_01",
        (ax, ay, -45.0),
        scale=(25.0, 25.0, 0.5),
        collision="NoCollision",
        material_path="/Game/OvergrownFactoryENV/Material/MI_ConcreteGrunge_Moss",
        cast_shadow=False,
        folder="Arena/Ground",
    )

# 2. Central Raised Industrial Loading Platform (12m x 12m, top at Z=+80 cm) + 4 Broad Ramps
spawn_sm(
    "Central_Dock_Platform",
    "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_ConcreteFloor_01",
    (0.0, 0.0, 40.0),
    scale=(3.0, 3.0, 1.4035),
    collision="BlockAll",
    material_path="/Game/OvergrownFactoryENV/Material/MI_ConcreteGrunge_Moss",
    folder="Arena/TerrainCore",
)

# 4 corner steel bumper trims around the platform (leave center 850 cm on each edge clear for ramps!)
corner_trims = [
    ("PlatformTrim_NE_X", (510.0, 588.0, 80.0), (0.0, 0.0, 0.0)),
    ("PlatformTrim_SE_X", (510.0, -588.0, 80.0), (0.0, 0.0, 0.0)),
    ("PlatformTrim_NW_X", (-110.0, 588.0, 80.0), (0.0, 0.0, 0.0)),
    ("PlatformTrim_SW_X", (-110.0, -588.0, 80.0), (0.0, 0.0, 0.0)),
]
for name, loc, rot in corner_trims:
    spawn_sm(
        name,
        "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_SteelBeam_01",
        loc,
        rot=rot,
        scale=(0.55, 1.4, 1.2),
        collision="BlockAll",
        folder="Arena/TerrainCore",
    )

# 4 Broad Cardinal Ramps (8.5m wide, ~8 deg slope descending from X/Y=+-600 Z=+80 to X/Y=+-1191 Z=0)
ramps = [
    ("Central_Ramp_East", (600.0, 0.0, 72.7), (0.0, 0.0, -90.0)),
    ("Central_Ramp_West", (-600.0, 0.0, 72.7), (0.0, 0.0, 90.0)),
    ("Central_Ramp_North", (0.0, 600.0, 72.7), (0.0, 0.0, 0.0)),
    ("Central_Ramp_South", (0.0, -600.0, 72.7), (0.0, 0.0, 180.0)),
]
for name, loc, rot in ramps:
    spawn_sm(
        name,
        "/Game/OvergrownFactoryENV/Meshes/Props/SM_RampPanel_02",
        loc,
        rot=rot,
        scale=(2.05, 1.0, 1.0),
        collision="BlockAll",
        folder="Arena/TerrainCore",
    )

# Verify all 4 ramp surfaces with physics line traces!
ramp_probes = [
    ("East_Top", (640.0, 0.0)), ("East_Bottom", (1130.0, 0.0)),
    ("West_Top", (-640.0, 0.0)), ("West_Bottom", (-1130.0, 0.0)),
    ("North_Top", (0.0, 640.0)), ("North_Bottom", (0.0, 1130.0)),
    ("South_Top", (0.0, -640.0)), ("South_Bottom", (0.0, -1130.0)),
]
ramp_heights = {}
for pname, (px, py) in ramp_probes:
    res = unreal.SystemLibrary.line_trace_single(
        world,
        unreal.Vector(px, py, 500.0),
        unreal.Vector(px, py, -100.0),
        unreal.TraceTypeQuery.TRACE_TYPE_QUERY1,
        False,
        [],
        unreal.DrawDebugTrace.NONE,
        True,
    )
    ramp_heights[pname] = round(res.to_tuple()[5].z, 1) if res else None

# 3. Inner Complex Terrain Slabs, Ramps & Curbs (within [-1800, +1800] cm, low Z<=45 cm so 64 training slots stay clean)
rubble_slabs = [
    # Quadrant rough slabs (18-38 cm high, 3.6-5.2m wide pads with subtle pitch/roll)
    ("RubblePad_NE_1", (1050.0, 1050.0, 14.0), (2.2, 0.0, 22.0), (1.1, 0.9, 0.55)),
    ("RubblePad_NE_2", (1480.0, 720.0, 20.0), (-2.0, 1.5, -15.0), (0.95, 1.05, 0.70)),
    ("RubblePad_NW_1", (-1050.0, 1050.0, 16.0), (-2.5, 1.0, -28.0), (1.15, 0.9, 0.60)),
    ("RubblePad_NW_2", (-1460.0, 760.0, 18.0), (1.8, -1.8, 12.0), (0.95, 1.0, 0.65)),
    ("RubblePad_SE_1", (1050.0, -1050.0, 18.0), (1.5, 2.2, -32.0), (1.1, 0.95, 0.65)),
    ("RubblePad_SE_2", (1460.0, -760.0, 15.0), (-1.5, -2.0, 18.0), (1.0, 0.9, 0.55)),
    ("RubblePad_SW_1", (-1050.0, -1050.0, 17.0), (-2.2, -1.2, 26.0), (1.1, 1.0, 0.62)),
    ("RubblePad_SW_2", (-1480.0, -740.0, 19.0), (2.0, 1.5, -19.0), (0.95, 1.05, 0.68)),
    # Secondary low ramps flanking diagonal approaches
    ("InnerSideRamp_NE", (1350.0, 1450.0, 40.0), (0.0, 0.0, -45.0), (1.2, 0.9, 0.85)),
    ("InnerSideRamp_SW", (-1350.0, -1450.0, 40.0), (0.0, 0.0, 135.0), (1.2, 0.9, 0.85)),
]
for name, loc, rot, scale in rubble_slabs:
    is_ramp = "Ramp" in name
    mesh = (
        "/Game/OvergrownFactoryENV/Meshes/Props/SM_RampPanel_01"
        if is_ramp
        else "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_ConcreteFloor_01"
    )
    mat = None if is_ramp else "/Game/OvergrownFactoryENV/Material/MI_ConcreteGrunge_Moss"
    spawn_sm(name, mesh, loc, rot=rot, scale=scale, collision="BlockAll", material_path=mat, folder="Arena/InnerRubble")

# Low steel beam hurdles inside mid ring (height ~22-35 cm — Boss steps cleanly over!)
beams = [
    ("InnerBeam_N", (-350.0, 1520.0, 16.0), (0.0, 0.0, 14.0), (1.6, 1.6, 1.6)),
    ("InnerBeam_S", (420.0, -1520.0, 16.0), (0.0, 0.0, -16.0), (1.6, 1.6, 1.6)),
]
for name, loc, rot, scale in beams:
    spawn_sm(
        name,
        "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_SteelBeam_01",
        loc,
        rot=rot,
        scale=scale,
        collision="BlockAll",
        folder="Arena/InnerRubble",
    )

# 4. Outer Tactical Industrial Cover Ring (radius 23-38m, wide 12-18m Boss flanking alleys)
container_meshes = [
    "/Game/OvergrownFactoryENV/Meshes/Props/SM_ShippingContainer_01",
    "/Game/OvergrownFactoryENV/Meshes/Props/SM_ShippingContainer_02",
    "/Game/OvergrownFactoryENV/Meshes/Props/SM_ShippingContainer_03",
]
# Containers scaled 1.4x (~854 x 355 x 350 cm) -> Z=6.2 flush with ground, upper stack Z=356.2
containers = [
    ("Container_NW_Low", container_meshes[0], (-2350.0, 1750.0, 6.2), (0.0, 0.0, 28.0), (1.4, 1.4, 1.4)),
    ("Container_NW_Top", container_meshes[1], (-2320.0, 1780.0, 356.2), (0.0, 0.0, 33.0), (1.4, 1.4, 1.4)),
    ("Container_NE_Low", container_meshes[2], (2350.0, 1850.0, 6.2), (0.0, 0.0, -32.0), (1.4, 1.4, 1.4)),
    ("Container_SW_Low", container_meshes[1], (-2400.0, -1850.0, 6.2), (0.0, 0.0, -24.0), (1.4, 1.4, 1.4)),
    ("Container_SE_Low", container_meshes[0], (2400.0, -1750.0, 6.2), (0.0, 0.0, 24.0), (1.4, 1.4, 1.4)),
    ("Container_SE_Top", container_meshes[2], (2430.0, -1720.0, 356.2), (0.0, 0.0, 18.0), (1.4, 1.4, 1.4)),
    ("Container_North_Gate", container_meshes[0], (-750.0, 2950.0, 6.2), (0.0, 0.0, 6.0), (1.4, 1.4, 1.4)),
    ("Container_South_Gate", container_meshes[1], (750.0, -2950.0, 6.2), (0.0, 0.0, -8.0), (1.4, 1.4, 1.4)),
    ("Container_East_Back", container_meshes[2], (3450.0, -700.0, 6.2), (0.0, 0.0, 86.0), (1.4, 1.4, 1.4)),
    ("Container_West_Back", container_meshes[0], (-3550.0, 650.0, 6.2), (0.0, 0.0, 94.0), (1.4, 1.4, 1.4)),
]
for name, mesh, loc, rot, scale in containers:
    spawn_sm(name, mesh, loc, rot=rot, scale=scale, collision="BlockAll", folder="Arena/Cover")

# Raised perimeter wall loading docks (tucked cleanly along north/south industrial bays)
side_docks = [
    ("SideDock_North", (0.0, 4150.0, 0.0), (0.0, 0.0, 0.0), (2.5, 2.0, 1.5)),
    ("SideDock_South", (0.0, -4150.0, 0.0), (0.0, 0.0, 180.0), (2.5, 2.0, 1.5)),
]
for name, loc, rot, scale in side_docks:
    spawn_sm(
        name,
        "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_LoadingDock_01",
        loc,
        rot=rot,
        scale=scale,
        collision="BlockAll",
        folder="Arena/Cover",
    )

# Heavy industrial props in cover ring (scaled 1.3-1.5x so they match giant 10x Boss scale)
props = [
    ("Cover_Truck_NW", "/Game/OvergrownFactoryENV/Meshes/Props/SM_LightTruck_01", (-1850.0, 2650.0, 3.0), (0.0, 0.0, -52.0), (1.35, 1.35, 1.35)),
    ("Cover_Truck_SE", "/Game/OvergrownFactoryENV/Meshes/Props/SM_LightTruck_01", (2950.0, -2600.0, 3.0), (0.0, 0.0, 128.0), (1.35, 1.35, 1.35)),
    ("Cover_Forklift_W", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Forklift_Diesel_01", (-2550.0, -650.0, 3.5), (0.0, 0.0, 38.0), (1.6, 1.6, 1.6)),
    ("Cover_Forklift_E", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Forklift_Diesel_02", (2600.0, 720.0, 3.5), (0.0, 0.0, -140.0), (1.6, 1.6, 1.6)),
    ("Cover_Lathe_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_MetalLathe_Machinery_01", (-1650.0, -2350.0, 2.5), (0.0, 0.0, 18.0), (1.45, 1.45, 1.45)),
    ("Cover_Lathe_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_MetalLathe_Machinery_01", (1650.0, 2450.0, 2.5), (0.0, 0.0, -162.0), (1.45, 1.45, 1.45)),
    ("Cover_Generator_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_DieselGenerator_01", (2750.0, 2850.0, 0.0), (0.0, 0.0, 45.0), (1.5, 1.5, 1.5)),
    ("Cover_Generator_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_DieselGenerator_01", (-2850.0, -2850.0, 0.0), (0.0, 0.0, -45.0), (1.5, 1.5, 1.5)),
    ("Cover_Drum_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WoodenCableDrum_01", (-1700.0, 1650.0, 112.0), (0.0, 0.0, 25.0), (1.3, 1.3, 1.3)),
    ("Cover_Drum_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WoodenCableDrum_02", (1850.0, -2300.0, 113.0), (0.0, 0.0, -65.0), (1.3, 1.3, 1.3)),
    ("Cover_Crate_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WoodenCrate_01", (-2150.0, 580.0, 6.0), (0.0, 0.0, 14.0), (1.6, 1.6, 1.6)),
    ("Cover_Crate_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WoodenCrate_01", (-2150.0, -520.0, 6.0), (0.0, 0.0, -18.0), (1.6, 1.6, 1.6)),
    ("Cover_Crate_3", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WoodenCrate_01", (2150.0, 580.0, 6.0), (0.0, 0.0, 32.0), (1.6, 1.6, 1.6)),
    ("Cover_WaterTank_NW", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WaterTank", (-3100.0, 2900.0, 0.0), (0.0, 0.0, 0.0), (2.2, 2.2, 2.2)),
    ("Cover_WaterTank_SE", "/Game/OvergrownFactoryENV/Meshes/Props/SM_WaterTank", (3100.0, -2900.0, 0.0), (0.0, 0.0, 90.0), (2.2, 2.2, 2.2)),
]
for name, mesh, loc, rot, scale in props:
    spawn_sm(name, mesh, loc, rot=rot, scale=scale, collision="BlockAll", folder="Arena/Props")

# Heavy industrial concrete pillars framing outer combat arena (outside [-18m, +18m], clear of containers)
pillars = [
    (-2950.0, -2100.0), (-2950.0, 2100.0), (2950.0, -2100.0), (2950.0, 2100.0),
    (-3650.0, -1400.0), (-3650.0, 1400.0), (3650.0, -1400.0), (3650.0, 1400.0),
]
for idx, (px, py) in enumerate(pillars):
    spawn_sm(
        f"Industrial_Pillar_{idx:02d}",
        "/Game/OvergrownFactoryENV/Meshes/Props/SM_PillerBig_400CM",
        (px, py, 0.0),
        scale=(2.4, 2.4, 2.0),
        collision="BlockAll",
        folder="Arena/Pillars",
    )

# 5. Perimeter Factory Compound Walls, Bays & Overgrown Dressing (at +-46m, seamless [-5000..+5000])
# Wall meshes span local X in [-400, 0] -> at scale (2.5, 2.0, 2.2), each segment spans 1000 cm along local -X.
wall_meshes = [
    "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_Wall_01_400CM",
    "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_Wall_Windows_01",
    "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_Wall_Windows_02",
    "/Game/OvergrownFactoryENV/Meshes/Architecture/SM_Wall_GroundDoor_Frame_02",
]
w_idx = 0
for seg in range(-5, 5):
    m = wall_meshes[abs(seg) % len(wall_meshes)]
    # North (+Y=4600, Yaw=0 -> local [-1000,0] in World X): pivot at (seg+1)*1000 covers [seg*1000, (seg+1)*1000]
    spawn_sm(f"PerimWall_N_{w_idx:02d}", m, (float((seg + 1) * 1000), 4600.0, 0.0), rot=(0.0, 0.0, 0.0), scale=(2.5, 2.0, 2.2), collision="BlockAll", folder="Arena/Perimeter")
    # South (-Y=-4600, Yaw=180 -> local [-1000,0] becomes [0,+1000] in World X): pivot at seg*1000
    spawn_sm(f"PerimWall_S_{w_idx:02d}", m, (float(seg * 1000), -4600.0, 0.0), rot=(0.0, 0.0, 180.0), scale=(2.5, 2.0, 2.2), collision="BlockAll", folder="Arena/Perimeter")
    # East (+X=4600, Yaw=90 -> local [-1000,0] becomes [-1000,0] in World Y): pivot at (seg+1)*1000
    spawn_sm(f"PerimWall_E_{w_idx:02d}", m, (4600.0, float((seg + 1) * 1000), 0.0), rot=(0.0, 0.0, 90.0), scale=(2.5, 2.0, 2.2), collision="BlockAll", folder="Arena/Perimeter")
    # West (-X=-4600, Yaw=-90 -> local [-1000,0] becomes [0,+1000] in World Y): pivot at seg*1000
    spawn_sm(f"PerimWall_W_{w_idx:02d}", m, (-4600.0, float(seg * 1000), 0.0), rot=(0.0, 0.0, -90.0), scale=(2.5, 2.0, 2.2), collision="BlockAll", folder="Arena/Perimeter")
    w_idx += 1

# Crane towers / warehouse shelves along outer industrial wings
wings = [
    ("Crane_NW", "/Game/OvergrownFactoryENV/Meshes/Props/SM_CraneTower_01", (-3900.0, 3900.0, 0.0), (0.0, 0.0, -45.0), (2.2, 2.2, 2.2)),
    ("Crane_NE", "/Game/OvergrownFactoryENV/Meshes/Props/SM_CraneTower_01", (3900.0, 3900.0, 0.0), (0.0, 0.0, -135.0), (2.2, 2.2, 2.2)),
    ("Shelf_N_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Wearhouse_Shelf_01", (-1800.0, 4150.0, 0.0), (0.0, 0.0, -90.0), (1.8, 1.8, 1.8)),
    ("Shelf_N_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Wearhouse_Shelf_02", (1800.0, 4150.0, 0.0), (0.0, 0.0, -90.0), (1.8, 1.8, 1.8)),
    ("Shelf_S_1", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Wearhouse_Shelf_01", (-1800.0, -4150.0, 0.0), (0.0, 0.0, 90.0), (1.8, 1.8, 1.8)),
    ("Shelf_S_2", "/Game/OvergrownFactoryENV/Meshes/Props/SM_Wearhouse_Shelf_02", (1800.0, -4150.0, 0.0), (0.0, 0.0, 90.0), (1.8, 1.8, 1.8)),
]
for name, mesh, loc, rot, scale in wings:
    spawn_sm(name, mesh, loc, rot=rot, scale=scale, collision="BlockAll", folder="Arena/Perimeter")

# Outer industrial complex silhouettes beyond perimeter walls (visual backdrop, NoCollision)
outer_silhouettes = [
    ("/Game/OvergrownFactoryENV/PLA/BPP_SM_FactoryShed_01", (0.0, 6300.0, 0.0), (0.0, 0.0, 0.0), (2.4, 2.4, 2.2)),
    ("/Game/OvergrownFactoryENV/PLA/BPP_SM_FactoryShed_01", (0.0, -6300.0, 0.0), (0.0, 0.0, 180.0), (2.4, 2.4, 2.2)),
    ("/Game/OvergrownFactoryENV/PLA/BPP_SM_FactoryShed_01", (6300.0, 0.0, 0.0), (0.0, 0.0, 90.0), (2.4, 2.4, 2.2)),
    ("/Game/OvergrownFactoryENV/PLA/BPP_SM_FactoryShed_01", (-6300.0, 0.0, 0.0), (0.0, 0.0, -90.0), (2.4, 2.4, 2.2)),
    ("/Game/OvergrownFactoryENV/PLA/BPP_PLA_Gateway_01", (-2800.0, 5600.0, 0.0), (0.0, 0.0, 0.0), (2.2, 2.2, 2.2)),
    ("/Game/OvergrownFactoryENV/PLA/BPP_PLA_Gateway_01", (2800.0, -5600.0, 0.0), (0.0, 0.0, 180.0), (2.2, 2.2, 2.2)),
]
for idx, (bp_path, loc, rot, scale) in enumerate(outer_silhouettes):
    bp_cls = unreal.EditorAssetLibrary.load_blueprint_class(bp_path)
    if bp_cls:
        a = editor_actor_sub.spawn_actor_from_class(
            bp_cls, unreal.Vector(*loc), unreal.Rotator(roll=rot[0], pitch=rot[1], yaw=rot[2])
        )
        a.set_actor_label(f"OuterIndustrialBackdrop_{idx:02d}")
        a.set_folder_path("Arena/Backdrop")
        a.set_actor_scale3d(unreal.Vector(*scale))

# Overgrown foliage & ivy (NoCollision so grass/trees never snag physics or terrain rays)
trees = [
    (-4150.0, 3400.0, 1.15), (4150.0, 3400.0, 1.25), (-4150.0, -3400.0, 1.10), (4150.0, -3400.0, 1.20),
    (-2600.0, 4200.0, 0.95), (2700.0, -4200.0, 1.05),
    (-5600.0, -2400.0, 1.35), (5600.0, 2400.0, 1.35), (-5600.0, 4800.0, 1.40), (5600.0, -4800.0, 1.40),
]
for idx, (tx, ty, ts) in enumerate(trees):
    spawn_sm(
        f"OvergrownTree_{idx:02d}",
        "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_OakTrees_01",
        (tx, ty, 35.0),
        rot=(0.0, 0.0, idx * 67.0),
        scale=(ts, ts, ts),
        collision="NoCollision",
        folder="Arena/Foliage",
    )

foliage_clusters = [
    (-2100.0, 1950.0), (-2550.0, 1550.0), (2100.0, 1950.0), (2600.0, -1550.0),
    (-2150.0, -1950.0), (2200.0, -1950.0), (-1150.0, 1180.0), (1180.0, -1150.0),
    (-1180.0, -1150.0), (1150.0, 1180.0), (-3400.0, 400.0), (3400.0, -400.0),
    (-800.0, 4300.0), (800.0, 4300.0), (-800.0, -4300.0), (800.0, -4300.0),
]
foliage_meshes = [
    "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_Plant_A_01",
    "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_Plant_A_02",
    "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_B_Grass_01",
    "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_B_Grass_02",
]
f_idx = 0
for cx, cy in foliage_clusters:
    for k in range(3):
        ang = (f_idx * 47.0 + k * 120.0) * math.pi / 180.0
        ox = cx + math.cos(ang) * 140.0
        oy = cy + math.sin(ang) * 140.0
        s = 2.4 if k == 0 else 2.8
        spawn_sm(
            f"OvergrownFoliage_{f_idx:03d}",
            foliage_meshes[(f_idx + k) % len(foliage_meshes)],
            (ox, oy, 0.0),
            rot=(0.0, 0.0, f_idx * 39.0),
            scale=(s, s, s),
            collision="NoCollision",
            cast_shadow=False,
            folder="Arena/Foliage",
        )
        f_idx += 1

# Ivy attached flush to containers and solid concrete pillars (rot = (roll, pitch, yaw))
ivy_spots = [
    ("Ivy_Cont_NW", (-2140.0, 1620.0, 320.0), (0.0, 0.0, 28.0), (2.4, 2.4, 2.4)),
    ("Ivy_Cont_SE", (2220.0, -1620.0, 320.0), (0.0, 0.0, -155.0), (2.4, 2.4, 2.4)),
    ("Ivy_Pillar_1", (-2950.0, -2030.0, 520.0), (0.0, 0.0, 0.0), (2.2, 2.2, 2.2)),
    ("Ivy_Pillar_2", (2950.0, 2030.0, 520.0), (0.0, 0.0, 180.0), (2.2, 2.2, 2.2)),
]
for idx, (name, loc, rot, scale) in enumerate(ivy_spots):
    spawn_sm(
        name,
        "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_Ivy_01" if idx % 2 == 0 else "/Game/OvergrownFactoryENV/Meshes/Foliage/SM_Ivy_02",
        loc,
        rot=rot,
        scale=scale,
        collision="NoCollision",
        folder="Arena/Foliage",
    )

# 6. Lighting, Atmosphere & PostProcess Exposure
sun = editor_actor_sub.spawn_actor_from_class(
    unreal.DirectionalLight,
    unreal.Vector(0.0, 0.0, 2500.0),
    unreal.Rotator(roll=0.0, pitch=-34.0, yaw=-42.0),
)
sun.set_actor_label("Sun_GoldenIndustrial")
sun.set_folder_path("Arena/Lighting")
sun_comp = sun.light_component
sun_comp.set_intensity(6.5)
sun_comp.set_atmosphere_sun_light(True)
sun_comp.set_light_color(unreal.LinearColor(1.0, 0.89, 0.74, 1.0))

skylight = editor_actor_sub.spawn_actor_from_class(
    unreal.SkyLight, unreal.Vector(0.0, 0.0, 1200.0), unreal.Rotator(0.0, 0.0, 0.0)
)
skylight.set_actor_label("SkyLight_Courtyard")
skylight.set_folder_path("Arena/Lighting")
skylight.light_component.set_real_time_capture(True)
skylight.light_component.set_intensity(1.15)

atmo = editor_actor_sub.spawn_actor_from_class(
    unreal.SkyAtmosphere, unreal.Vector(0.0, 0.0, 0.0), unreal.Rotator(0.0, 0.0, 0.0)
)
atmo.set_actor_label("SkyAtmosphere")
atmo.set_folder_path("Arena/Lighting")

fog = editor_actor_sub.spawn_actor_from_class(
    unreal.ExponentialHeightFog, unreal.Vector(0.0, 0.0, 300.0), unreal.Rotator(0.0, 0.0, 0.0)
)
fog.set_actor_label("ExponentialHeightFog")
fog.set_folder_path("Arena/Lighting")
fog.component.set_fog_density(0.0035)
fog.component.set_fog_inscattering_color(unreal.LinearColor(0.55, 0.62, 0.68, 1.0))

pp = editor_actor_sub.spawn_actor_from_class(
    unreal.PostProcessVolume, unreal.Vector(0.0, 0.0, 0.0), unreal.Rotator(0.0, 0.0, 0.0)
)
pp.set_actor_label("PostProcess_BalancedExposure")
pp.set_folder_path("Arena/Lighting")
pp.set_editor_property("unbound", True)
settings = pp.get_editor_property("settings")
settings.set_editor_property("override_auto_exposure_bias", True)
settings.set_editor_property("auto_exposure_bias", 0.35)
settings.set_editor_property("override_auto_exposure_min_brightness", True)
settings.set_editor_property("auto_exposure_min_brightness", 0.35)
settings.set_editor_property("override_auto_exposure_max_brightness", True)
settings.set_editor_property("auto_exposure_max_brightness", 2.2)

# 7. Navigation Bounds + 10x RecastNavMesh Config + Gameplay Actors
nav_bounds = editor_actor_sub.spawn_actor_from_class(
    unreal.NavMeshBoundsVolume, unreal.Vector(0.0, 0.0, 400.0), unreal.Rotator(0.0, 0.0, 0.0)
)
if nav_bounds:
    nav_bounds.set_actor_label("BossArena_NavMeshBounds")
    nav_bounds.set_folder_path("Arena/Navigation")
    nav_bounds.set_actor_scale3d(unreal.Vector(46.0, 46.0, 8.0))

nav_sys = unreal.NavigationSystemV1.get_navigation_system(world)
if nav_sys:
    for actor in editor_actor_sub.get_all_level_actors():
        if actor.get_class().get_name() == "RecastNavMesh":
            actor.set_editor_property("agent_radius", 310.0)
            actor.set_editor_property("agent_height", 260.0)
            actor.set_editor_property("agent_max_slope", 38.0)
            actor.set_editor_property("agent_max_step_height", 55.0)
            actor.set_editor_property("cell_size", 25.0)
    if nav_bounds:
        nav_sys.on_navigation_bounds_updated(nav_bounds)
    unreal.SystemLibrary.execute_console_command(world, "RebuildNavigation")

ws = world.get_world_settings()
gm_cls = unreal.load_class(None, "/Script/BossArena.BossDemoGameMode")
if ws and gm_cls:
    ws.set_editor_property("default_game_mode", gm_cls)

ps = editor_actor_sub.spawn_actor_from_class(
    unreal.PlayerStart, unreal.Vector(-2800.0, 0.0, 110.0), unreal.Rotator(roll=0.0, pitch=0.0, yaw=0.0)
)
ps.set_actor_label("PlayerStart_WestLane")
ps.set_folder_path("Arena/Gameplay")

boss_cls = unreal.load_class(None, "/Script/BossArena.BossDemoSpiderActor")
boss = editor_actor_sub.spawn_actor_from_class(
    boss_cls, unreal.Vector(1900.0, 0.0, 185.0), unreal.Rotator(roll=0.0, pitch=0.0, yaw=180.0)
)
boss.set_actor_label("PhantomX_Boss10x")
boss.set_folder_path("Arena/Gameplay")

# Save L_BossArena
saved = unreal.EditorLoadingAndSavingUtils.save_current_level()

# Capture 4 deterministic 1280x720 showcase views via SceneCapture2D
out_dir = r"E:\EmbodiedUE\demos\BossArena\artifacts\showcase"
rt = unreal.RenderingLibrary.create_render_target2d(
    world, 1280, 720, unreal.TextureRenderTargetFormat.RTF_RGBA8_SRGB
)
cap = editor_actor_sub.spawn_actor_from_class(
    unreal.SceneCapture2D, unreal.Vector(0.0, 0.0, 1000.0), unreal.Rotator()
)
cc = cap.capture_component2d
cc.set_editor_property("texture_target", rt)
cc.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_COLOR_LDR)
cc.set_editor_property("capture_every_frame", False)

shots = [
    ("scene_01_overview.png", (-4200.0, -4000.0, 2850.0), (0.0, -31.0, 43.0)),
    ("scene_02_boss_scale_fps.png", (620.0, -520.0, 260.0), (0.0, -6.0, 22.0)),
    ("scene_03_terrain_ramps.png", (1750.0, 1500.0, 820.0), (0.0, -24.0, -140.0)),
    ("scene_04_cover_alleys.png", (-2100.0, 3150.0, 620.0), (0.0, -14.0, -48.0)),
]
for fname, loc, (roll, pitch, yaw) in shots:
    cap.set_actor_location_and_rotation(
        unreal.Vector(*loc), unreal.Rotator(roll=roll, pitch=pitch, yaw=yaw), False, True
    )
    cc.capture_scene()
    unreal.RenderingLibrary.export_render_target(world, rt, out_dir, fname)

cap.destroy_actor()

print("BUILD_ARENA_RESULT:", json.dumps({
    "saved": bool(saved),
    "ramp_heights": ramp_heights,
    "actor_count": len(editor_actor_sub.get_all_level_actors()),
    "screenshots": [s[0] for s in shots],
}))
'''


def main() -> int:
    showcase_dir = Path(r"E:\EmbodiedUE\demos\BossArena\artifacts\showcase")
    showcase_dir.mkdir(parents=True, exist_ok=True)
    probe = showcase_dir / "_probe.png"
    if probe.exists():
        probe.unlink()
    with UnrealMCPClient() as mcp:
        map_info = mcp.ensure_editor_connected()
        print("Initial map:", map_info.get("map_name"))
        out = mcp.run_python(REMOTE_BUILD_SCRIPT, timeout=240.0)
        print(out)
        # Also sync editor viewport camera to overview via MCP tool
        mcp.call_tool(
            "editor_move_camera",
            {
                "location": {"x": -4200.0, "y": -4000.0, "z": 2850.0},
                "rotation": {"pitch": -31.0, "yaw": 43.0, "roll": 0.0},
            },
            timeout=30.0,
        )
        for fname in [
            "scene_01_overview.png",
            "scene_02_boss_scale_fps.png",
            "scene_03_terrain_ramps.png",
            "scene_04_cover_alleys.png",
        ]:
            shot_path = showcase_dir / fname
            if not shot_path.is_file() or shot_path.stat().st_size == 0:
                raise RuntimeError(f"Missing screenshot: {shot_path}")
            print(f"[PASS] Verified screenshot -> {shot_path} ({shot_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
