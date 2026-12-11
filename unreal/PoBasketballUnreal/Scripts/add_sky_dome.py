"""Add (or refresh) the SkyDome in /Game/Project/Environments/Maps/Court headlessly.

    pwsh Scripts/run_headless.ps1 -TimeoutSec 600 -- -run=pythonscript -script="<this file>"

On phones (the mobile renderer) a SkyAtmosphere draws nothing by itself: it needs a mesh whose material
is tagged IsSky. Without it the sky renders black (the engine prints a red on-screen warning) and the
real-time SkyLight captures that black sky, so the shaded side of the court goes black too. The engine's
SkyAtmosphere_MaterialSkyDome is that material. On desktop the dome draws the same atmosphere.
Idempotent: an existing "SkyDome" actor is reused.
"""
import unreal

LEVEL = "/Game/Project/Environments/Maps/Court"
MESH = "/Engine/EngineSky/SM_SkySphere.SM_SkySphere"
MATERIAL = "/Engine/EngineSky/SkyAtmosphere/SkyAtmosphere_MaterialSkyDome.SkyAtmosphere_MaterialSkyDome"
RADIUS_CM = 500000.0  # 5 km: well past the 400 m apron and the buildings


def add_sky_dome():
    mesh = unreal.load_asset(MESH)
    mat = unreal.load_asset(MATERIAL)
    if not mesh or not mat:
        raise SystemExit(f"missing engine sky assets: mesh={mesh} material={mat}")

    dome = next((a for a in unreal.EditorLevelLibrary.get_all_level_actors() if a.get_actor_label() == "SkyDome"), None)
    if dome is None:
        dome = unreal.EditorLevelLibrary.spawn_actor_from_class(unreal.StaticMeshActor, unreal.Vector(0, 0, 0))
        dome.set_actor_label("SkyDome")
    comp = dome.static_mesh_component
    comp.set_mobility(unreal.ComponentMobility.MOVABLE)
    comp.set_static_mesh(mesh)
    comp.set_material(0, mat)
    comp.set_collision_enabled(unreal.CollisionEnabled.NO_COLLISION)
    comp.set_editor_property("cast_shadow", False)
    comp.set_editor_property("affect_distance_field_lighting", False)
    radius = mesh.get_bounds().sphere_radius or 1.0
    s = RADIUS_CM / radius
    dome.set_actor_location(unreal.Vector(0, 0, 0), False, False)
    dome.set_actor_scale3d(unreal.Vector(s, s, s))
    unreal.log(f"SkyDome: SM_SkySphere radius {radius:.0f} cm scaled x{s:.1f} -> {RADIUS_CM / 100:.0f} m, IsSky material")
    return dome


if __name__ == "__main__":
    if not unreal.EditorLoadingAndSavingUtils.load_map(LEVEL):
        raise SystemExit(f"could not load {LEVEL}")
    add_sky_dome()
    unreal.log(f"saved {LEVEL}: {unreal.EditorLevelLibrary.save_current_level()}")
