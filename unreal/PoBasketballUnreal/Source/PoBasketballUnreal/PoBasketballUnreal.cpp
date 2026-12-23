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
		const FString LocalModel = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(RepoRootDir(), TEXT("unite/models"), CreatureId));
		if (FPaths::FileExists(FPaths::Combine(LocalModel, TEXT("contract.json"))))
		{
			return LocalModel;
		}
		const FString SiblingCreature = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(RepoRootDir(), TEXT("../PoPunkouterSoftware/unite/creatures"), CreatureId));
		if (FPaths::FileExists(FPaths::Combine(SiblingCreature, TEXT("contract.json"))))
		{
			return SiblingCreature;
		}
		return FPaths::ConvertRelativePathToFull(
			FPaths::Combine(RepoRootDir(), TEXT("../PoPunkouterSoftware/docs/unite/creatures"), CreatureId));
	}
	FString UniteBrainDir() { return FPaths::Combine(RepoRootDir(), TEXT("unite/brains")); }
}
