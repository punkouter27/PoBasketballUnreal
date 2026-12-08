#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Stats/Stats.h"

POBASKETBALLUNREAL_API DECLARE_LOG_CATEGORY_EXTERN(LogStreetball, Log, All);
DECLARE_STATS_GROUP(TEXT("Streetball"), STATGROUP_Streetball, STATCAT_Advanced);

/** Paths to the sim assets shipped in Content/Project/RL_Policies (copied from sim/assets and shared/ by Phase B). */
namespace Streetball
{
	POBASKETBALLUNREAL_API FString SimDir();                 // <Project>/Content/Project/RL_Policies
	POBASKETBALLUNREAL_API FString SceneXmlPath();           // .../scene.xml
	POBASKETBALLUNREAL_API FString ObsSpecPath();            // .../obs_spec.json
	POBASKETBALLUNREAL_API FString HumanoidSpecPath();       // .../humanoid_spec.json
	POBASKETBALLUNREAL_API FString RepoSharedDir();          // <repo>/shared (dev only; used by tests)
	POBASKETBALLUNREAL_API FString RepoRootDir();            // <repo> (parent of unreal/)
	POBASKETBALLUNREAL_API FString ContractsLockPath();      // <repo>/contracts.lock.json
	POBASKETBALLUNREAL_API FString UniteR1CreatureDir();     // <workspace>/PoPunkouterSoftware/docs/unite/creatures/unitree_r1_a5
	POBASKETBALLUNREAL_API FString UniteCreatureDir(const FString& CreatureId); // <workspace>/PoPunkouterSoftware/docs/unite/creatures/<id>
	POBASKETBALLUNREAL_API FString UniteBrainDir();          // <repo>/unite/brains
}
