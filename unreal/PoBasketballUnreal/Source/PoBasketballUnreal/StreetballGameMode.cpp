#include "StreetballGameMode.h"
#include "StreetballWorld.h"
#include "UniteR1Court.h"
#include "UnitePrimitiveCourt.h"
#include "PoBasketballUnreal.h"
#include "EngineUtils.h"
#include "GameFramework/SpectatorPawn.h"
#include "Misc/CommandLine.h"

AStreetballGameMode::AStreetballGameMode()
{
	DefaultPawnClass = ASpectatorPawn::StaticClass();   // a camera only; no gameplay input is wired
	bStartPlayersAsSpectators = true;
}

void AStreetballGameMode::BeginPlay()
{
	Super::BeginPlay();
	if (FParse::Param(FCommandLine::Get(), TEXT("StreetballPrimitive"))
		|| FParse::Param(FCommandLine::Get(), TEXT("StreetballPrimitiveSelfTest"))
		|| FString(FCommandLine::Get()).Contains(TEXT("-StreetballPrimitive=")))
	{
		// UNITE v3 non-skinned primitive creature/object mode on the streetball court.
		for (TActorIterator<AStreetballWorld> It(GetWorld()); It; ++It)
		{
			It->SetActorTickEnabled(false);
		}
		GetWorld()->SpawnActor<AUnitePrimitiveCourtWorld>(AUnitePrimitiveCourtWorld::StaticClass(), FTransform::Identity);
		UE_LOG(LogStreetball, Log, TEXT("Spawned AUnitePrimitiveCourtWorld (-StreetballPrimitive mode)"));
		return;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("StreetballR1"))
		|| FParse::Param(FCommandLine::Get(), TEXT("StreetballR1SelfTest")))
	{
		// UNITE v3.2 virtual Unitree R1 locomotion mode on the streetball court.
		for (TActorIterator<AStreetballWorld> It(GetWorld()); It; ++It)
		{
			It->SetActorTickEnabled(false);
		}
		GetWorld()->SpawnActor<AUniteR1CourtWorld>(AUniteR1CourtWorld::StaticClass(), FTransform::Identity);
		UE_LOG(LogStreetball, Log, TEXT("Spawned AUniteR1CourtWorld (-StreetballR1 mode)"));
		return;
	}
	for (TActorIterator<AStreetballWorld> It(GetWorld()); It; ++It)
	{
		World = *It;
		break;
	}
	if (!World)
	{
		// Only allowed spawn outside of AStreetballWorld::BeginPlay: the world actor itself,
		// and only when the level author did not place one.
		World = GetWorld()->SpawnActor<AStreetballWorld>(AStreetballWorld::StaticClass(), FTransform::Identity);
		UE_LOG(LogStreetball, Log, TEXT("Spawned AStreetballWorld (none placed in level)"));
	}
}
