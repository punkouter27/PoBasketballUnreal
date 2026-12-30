#include "PoBasketballUnreal.h"
#include "Misc/Paths.h"

DEFINE_LOG_CATEGORY(LogStreetball);

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, PoBasketballUnreal, "PoBasketballUnreal");

namespace Streetball
{
	FString SimDir() { return FPaths::Combine(FPaths::ProjectContentDir(), TEXT("Project/RL_Policies")); }
	FString SceneXmlPath() { return FPaths::Combine(SimDir(), TEXT("scene.xml")); }
	FString ObsSpecPath() { return FPaths::Combine(SimDir(), TEXT("obs_spec.json")); }
	FString HumanoidSpecPath() { return FPaths::Combine(SimDir(), TEXT("humanoid_spec.json")); }
	FString RepoSharedDir() { return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("../../shared"))); }
	FString RepoRootDir() { return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("../.."))); }
	FString ContractsLockPath() { return FPaths::Combine(RepoRootDir(), TEXT("contracts.lock.json")); }
	FString UniteR1CreatureDir()
	{
		return UniteCreatureDir(TEXT("unitree_r1_a5"));
	}
	FString UniteCreatureDir(const FString& CreatureId)
	{
		// UNITE R26/R27: run strictly from this repo's deployed unite/models copy (no sibling repo reads).
		return FPaths::ConvertRelativePathToFull(
			FPaths::Combine(RepoRootDir(), TEXT("unite/models"), CreatureId));
	}
	FString UniteBrainDir() { return FPaths::Combine(RepoRootDir(), TEXT("unite/brains")); }
}
