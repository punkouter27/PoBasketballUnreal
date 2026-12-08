#include "UnitePrimitiveCourt.h"
#include "PoBasketballUnreal.h"
#include "StreetballWorld.h"
#include "BroadcastCamera.h"
#include "MuJoCoSim.h"
#include "PolicyRunner.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "Internationalization/Regex.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include <cmath>

static_assert(mjVERSION_HEADER == 4001000, "UNITE v3 requires MuJoCo 4.1.0 (RULES.md R17)");

namespace
{
	constexpr float kPrimitiveGaitPeriodS = 0.8f;

	double PrimQuatYaw(const double* Q) noexcept
	{
		const double w = Q[0], x = Q[1], y = Q[2], z = Q[3];
		return std::atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z));
	}

	void PrimProjectedGravity(const double* Q, float OutG[3]) noexcept
	{
		const double w = Q[0], x = Q[1], y = Q[2], z = Q[3];
		const double n = w * w + x * x + y * y + z * z;
		if (n < 1e-12)
		{
			OutG[0] = 0.f; OutG[1] = 0.f; OutG[2] = -1.f;
			return;
		}
		const double s = 2.0 / n;
		OutG[0] = static_cast<float>(-(s * (x * z - y * w)));
		OutG[1] = static_cast<float>(-(s * (y * z + x * w)));
		OutG[2] = static_cast<float>(-(1.0 - s * (x * x + y * y)));
	}

	bool EnginePrimitiveForMjGeomAll(int32 GeomType, const FVector& SizeM, FString& OutMeshPath, FVector& OutScale)
	{
		switch (GeomType)
		{
		case mjGEOM_PLANE:
			OutMeshPath = TEXT("/Engine/BasicShapes/Plane.Plane");
			OutScale = FVector(SizeM.X > 0 ? SizeM.X * 2.0 : 100.0, SizeM.Y > 0 ? SizeM.Y * 2.0 : 100.0, 1.0);
			return true;
		case mjGEOM_SPHERE:
			OutMeshPath = TEXT("/Engine/BasicShapes/Sphere.Sphere");
			OutScale = FVector(SizeM.X * 2.0);
			return true;
		case mjGEOM_ELLIPSOID:
			OutMeshPath = TEXT("/Engine/BasicShapes/Sphere.Sphere");
			OutScale = FVector(SizeM.X * 2.0, SizeM.Y * 2.0, SizeM.Z * 2.0);
			return true;
		case mjGEOM_CAPSULE:
		case mjGEOM_CYLINDER:
			OutMeshPath = TEXT("/Engine/BasicShapes/Cylinder.Cylinder");
			OutScale = FVector(SizeM.X * 2.0, SizeM.X * 2.0,
				SizeM.Y * 2.0 + (GeomType == mjGEOM_CAPSULE ? SizeM.X * 2.0 : 0.0));
			return true;
		case mjGEOM_BOX:
			OutMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
			OutScale = FVector(SizeM.X * 2.0, SizeM.Y * 2.0, SizeM.Z * 2.0);
			return true;
		default:
			return false;
		}
	}
}

// ============================================================================ FUniteDynamicContract

bool FUniteDynamicContract::LoadFromFile(const FString& ContractPath, FString& OutError)
{
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *ContractPath))
	{
		OutError = FString::Printf(TEXT("cannot read contract %s"), *ContractPath);
		return false;
	}
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
	{
		OutError = FString::Printf(TEXT("invalid JSON in %s"), *ContractPath);
		return false;
	}

	Root->TryGetStringField(TEXT("creature"), CreatureId);
	Root->TryGetStringField(TEXT("kind"), Kind);

	const TSharedPtr<FJsonObject>* Phys = nullptr;
	if (Root->TryGetObjectField(TEXT("physics"), Phys) && Phys && Phys->IsValid())
	{
		double Ts = 0.005, Cdt = 0.02;
		int32 Dec = 4;
		(*Phys)->TryGetNumberField(TEXT("timestep"), Ts);
		(*Phys)->TryGetNumberField(TEXT("decimation"), Dec);
		(*Phys)->TryGetNumberField(TEXT("control_dt"), Cdt);
		Timestep = static_cast<float>(Ts);
		Decimation = FMath::Max(1, Dec);
		ControlDt = static_cast<float>(Cdt);
	}

	const TSharedPtr<FJsonObject>* Obs = nullptr;
	if (!Root->TryGetObjectField(TEXT("observation"), Obs) || !Obs || !Obs->IsValid())
	{
		OutError = TEXT("contract missing observation block");
		return false;
	}
	(*Obs)->TryGetNumberField(TEXT("n_obs"), NObs);
	Slots.Reset();
	const TArray<TSharedPtr<FJsonValue>>* SlotArr = nullptr;
	if ((*Obs)->TryGetArrayField(TEXT("slots"), SlotArr) && SlotArr)
	{
		for (const TSharedPtr<FJsonValue>& V : *SlotArr)
		{
			const TSharedPtr<FJsonObject> SO = V.IsValid() ? V->AsObject() : nullptr;
			if (!SO.IsValid()) continue;
			FString Name;
			int32 Start = 0, Size = 0;
			double Scale = 1.0;
			SO->TryGetStringField(TEXT("name"), Name);
			SO->TryGetNumberField(TEXT("start"), Start);
			SO->TryGetNumberField(TEXT("size"), Size);
			SO->TryGetNumberField(TEXT("scale"), Scale);
			Slots.Add(Name, FSlot{ Start, Size, static_cast<float>(Scale) });
		}
	}

	const TSharedPtr<FJsonObject>* Act = nullptr;
	if (!Root->TryGetObjectField(TEXT("action"), Act) || !Act || !Act->IsValid())
	{
		OutError = TEXT("contract missing action block");
		return false;
	}
	(*Act)->TryGetNumberField(TEXT("n_action"), NAction);
	double Soft = 0.9;
	if ((*Act)->TryGetNumberField(TEXT("soft_limit_factor"), Soft))
	{
		SoftLimitFactor = static_cast<float>(Soft);
	}
	const TArray<TSharedPtr<FJsonValue>>* ClipArr = nullptr;
	if ((*Act)->TryGetArrayField(TEXT("clip"), ClipArr) && ClipArr && ClipArr->Num() >= 2)
	{
		ActionClipLo = static_cast<float>((*ClipArr)[0]->AsNumber());
		ActionClipHi = static_cast<float>((*ClipArr)[1]->AsNumber());
	}

	const TSharedPtr<FJsonObject>* Loco = nullptr;
	if (Root->TryGetObjectField(TEXT("locomotion"), Loco) && Loco && Loco->IsValid())
	{
		const TSharedPtr<FJsonObject>* Term = nullptr;
		if ((*Loco)->TryGetObjectField(TEXT("termination"), Term) && Term && Term->IsValid())
		{
			double H = 0.55, U = 0.3;
			if ((*Term)->TryGetNumberField(TEXT("fall_height_frac"), H)) FallHeightFrac = static_cast<float>(H);
			if ((*Term)->TryGetNumberField(TEXT("fall_upright_min"), U)) FallUprightMin = static_cast<float>(U);
		}
	}

	const TSharedPtr<FJsonObject>* RolesObj = nullptr;
	if (!Root->TryGetObjectField(TEXT("roles"), RolesObj) || !RolesObj || !RolesObj->IsValid())
	{
		OutError = TEXT("contract missing roles block");
		return false;
	}
	const TArray<TSharedPtr<FJsonValue>>* OrderArr = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* MaskArr = nullptr;
	if (!(*RolesObj)->TryGetArrayField(TEXT("canonical_order"), OrderArr) || !OrderArr)
	{
		OutError = TEXT("contract missing roles.canonical_order");
		return false;
	}
	(*RolesObj)->TryGetArrayField(TEXT("mask"), MaskArr);

	NRoles = OrderArr->Num();
	Roles.SetNum(NRoles);
	TMap<FString, int32> RoleIndex;
	for (int32 i = 0; i < NRoles; ++i)
	{
		const FString RName = (*OrderArr)[i]->AsString();
		RoleIndex.Add(RName, i);
		Roles[i].Mask = (MaskArr && i < MaskArr->Num() && (*MaskArr)[i]->AsNumber() > 0.5) ? 1 : 0;
	}

	MorphologyDesc.Reset();
	const TArray<TSharedPtr<FJsonValue>>* DescArr = nullptr;
	if ((*RolesObj)->TryGetArrayField(TEXT("morphology_desc"), DescArr) && DescArr)
	{
		for (const TSharedPtr<FJsonValue>& V : *DescArr)
		{
			MorphologyDesc.Add(static_cast<float>(V->AsNumber()));
		}
	}

	const TSharedPtr<FJsonObject>* Morph = nullptr;
	if (!Root->TryGetObjectField(TEXT("morphology"), Morph) || !Morph || !Morph->IsValid())
	{
		OutError = TEXT("contract missing morphology block");
		return false;
	}
	(*Morph)->TryGetStringField(TEXT("root_body"), RootBody);

	const TArray<TSharedPtr<FJsonValue>>* JointsArr = nullptr;
	if ((*Morph)->TryGetArrayField(TEXT("joints"), JointsArr) && JointsArr)
	{
		for (const TSharedPtr<FJsonValue>& JV : *JointsArr)
		{
			const TSharedPtr<FJsonObject> JO = JV.IsValid() ? JV->AsObject() : nullptr;
			if (!JO.IsValid()) continue;
			FString Role;
			if (!JO->TryGetStringField(TEXT("role"), Role) || Role.IsEmpty()) continue;
			const int32* IdxPtr = RoleIndex.Find(Role);
			if (!IdxPtr) continue;
			FRoleJoint& RJ = Roles[*IdxPtr];
			JO->TryGetStringField(TEXT("name"), RJ.JointName);
			JO->TryGetStringField(TEXT("actuator"), RJ.ActuatorName);
			double Def = 0.0, Scale = 0.25;
			if (JO->TryGetNumberField(TEXT("default"), Def)) RJ.DefaultQ = static_cast<float>(Def);
			if (JO->TryGetNumberField(TEXT("action_scale"), Scale)) RJ.ActionScale = static_cast<float>(Scale);
			const TArray<TSharedPtr<FJsonValue>>* Rng = nullptr;
			if (JO->TryGetArrayField(TEXT("range"), Rng) && Rng && Rng->Num() >= 2)
			{
				const float Lo = static_cast<float>((*Rng)[0]->AsNumber());
				const float Hi = static_cast<float>((*Rng)[1]->AsNumber());
				const float Mid = 0.5f * (Lo + Hi);
				const float Half = 0.5f * (Hi - Lo) * SoftLimitFactor;
				RJ.SoftLo = Mid - Half;
				RJ.SoftHi = Mid + Half;
			}
		}
	}

	return true;
}

// ============================================================================ FUniteDynamicBinding

bool FUniteDynamicBinding::Initialize(UMuJoCoSim* InSim, const FUniteDynamicContract& InContract, FString& OutError)
{
	bInit = false;
	Contract = InContract;
	RoleQAdr.Init(-1, Contract.NRoles);
	RoleVAdr.Init(-1, Contract.NRoles);
	RoleActId.Init(-1, Contract.NRoles);

	if (!InSim || !InSim->IsLoaded())
	{
		OutError = TEXT("MuJoCoSim is not loaded");
		return false;
	}
	const mjModel* M = InSim->GetModel();
	RootBodyId = InSim->BodyId(Contract.RootBody);
	if (RootBodyId < 0)
	{
		OutError = FString::Printf(TEXT("root body '%s' not found in MuJoCo model"), *Contract.RootBody);
		return false;
	}

	// Locate the freejoint belonging to RootBodyId
	int32 RootJnt = -1;
	for (int32 j = 0; j < M->njnt; ++j)
	{
		if (M->jnt_bodyid[j] == RootBodyId && M->jnt_type[j] == mjJNT_FREE)
		{
			RootJnt = j;
			break;
		}
	}
	if (RootJnt < 0)
	{
		OutError = FString::Printf(TEXT("no freejoint found on root body '%s'"), *Contract.RootBody);
		return false;
	}
	RootQAdr = M->jnt_qposadr[RootJnt];
	RootVAdr = M->jnt_dofadr[RootJnt];
	NumActuators = M->nu;

	TMap<int32, int32> ActByJoint;
	for (int32 ai = 0; ai < M->nu; ++ai)
	{
		ActByJoint.Add(M->actuator_trnid[2 * ai], ai);
	}

	for (int32 ri = 0; ri < Contract.NRoles; ++ri)
	{
		const FUniteDynamicContract::FRoleJoint& RJ = Contract.Roles[ri];
		if (!RJ.Mask || RJ.JointName.IsEmpty()) continue;
		const int32 Jid = InSim->JointId(RJ.JointName);
		if (Jid < 0)
		{
			OutError = FString::Printf(TEXT("missing joint '%s'"), *RJ.JointName);
			return false;
		}
		RoleQAdr[ri] = M->jnt_qposadr[Jid];
		RoleVAdr[ri] = M->jnt_dofadr[Jid];
		if (const int32* Ai = ActByJoint.Find(Jid))
		{
			RoleActId[ri] = *Ai;
		}
	}

	HomeZ = (RootQAdr >= 0 && RootQAdr + 2 < M->nq) ? M->qpos0[RootQAdr + 2] : 0.45;
	bInit = true;
	return true;
}

void FUniteDynamicBinding::BuildObs(const UMuJoCoSim* InSim, const TArray<float>& PrevAction,
                                    const float Cmd[3], float GaitPhase, TArray<float>& OutObs) const
{
	OutObs.SetNumZeroed(Contract.NObs);
	if (!bInit || !InSim || !InSim->IsLoaded()) return;

	const mjData* D = InSim->GetData();
	auto Slot = [&](const TCHAR* Name) -> const FUniteDynamicContract::FSlot*
	{
		return Contract.Slots.Find(Name);
	};

	const auto* SPos = Slot(TEXT("joint_pos_rel"));
	const auto* SVel = Slot(TEXT("joint_vel"));
	const auto* SPrev = Slot(TEXT("prev_action"));
	const auto* SMask = Slot(TEXT("role_mask"));
	for (int32 i = 0; i < Contract.NRoles; ++i)
	{
		if (SMask && SMask->Start + i < OutObs.Num())
		{
			OutObs[SMask->Start + i] = static_cast<float>(Contract.Roles[i].Mask);
		}
		if (!Contract.Roles[i].Mask || RoleQAdr[i] < 0) continue;
		const float Q = static_cast<float>(D->qpos[RoleQAdr[i]]) - Contract.Roles[i].DefaultQ;
		const float Qd = static_cast<float>(D->qvel[RoleVAdr[i]]);
		const float Pa = PrevAction.IsValidIndex(i) ? PrevAction[i] : 0.f;
		if (SPos && SPos->Start + i < OutObs.Num()) OutObs[SPos->Start + i] = Q * SPos->Scale;
		if (SVel && SVel->Start + i < OutObs.Num()) OutObs[SVel->Start + i] = Qd * SVel->Scale;
		if (SPrev && SPrev->Start + i < OutObs.Num()) OutObs[SPrev->Start + i] = Pa * SPrev->Scale;
	}

	if (const auto* SAng = Slot(TEXT("base_ang_vel")))
	{
		for (int32 k = 0; k < 3 && SAng->Start + k < OutObs.Num(); ++k)
		{
			OutObs[SAng->Start + k] = static_cast<float>(D->qvel[RootVAdr + 3 + k]) * SAng->Scale;
		}
	}

	if (const auto* SGrav = Slot(TEXT("projected_gravity")))
	{
		float G[3];
		PrimProjectedGravity(D->qpos + RootQAdr + 3, G);
		for (int32 k = 0; k < 3 && SGrav->Start + k < OutObs.Num(); ++k)
		{
			OutObs[SGrav->Start + k] = G[k] * SGrav->Scale;
		}
	}

	if (const auto* SCmd = Slot(TEXT("velocity_commands")))
	{
		for (int32 k = 0; k < 3 && SCmd->Start + k < OutObs.Num(); ++k)
		{
			OutObs[SCmd->Start + k] = Cmd[k] * SCmd->Scale;
		}
	}

	if (const auto* SGait = Slot(TEXT("gait_phase")))
	{
		const float Speed = FMath::Sqrt(Cmd[0] * Cmd[0] + Cmd[1] * Cmd[1] + Cmd[2] * Cmd[2]);
		if (Speed >= 0.1f && SGait->Start + 1 < OutObs.Num())
		{
			const float Ang = 2.f * PI * GaitPhase;
			OutObs[SGait->Start + 0] = FMath::Sin(Ang);
			OutObs[SGait->Start + 1] = FMath::Cos(Ang);
		}
	}

	if (const auto* SDesc = Slot(TEXT("morphology_desc")))
	{
		for (int32 i = 0; i < Contract.MorphologyDesc.Num() && i < SDesc->Size && SDesc->Start + i < OutObs.Num(); ++i)
		{
			OutObs[SDesc->Start + i] = Contract.MorphologyDesc[i];
		}
	}
}

void FUniteDynamicBinding::ActionToCtrl(const TArray<float>& RawAction, TArray<float>& OutCtrl) const
{
	OutCtrl.SetNumZeroed(NumActuators);
	if (!bInit) return;
	for (int32 ri = 0; ri < Contract.NRoles; ++ri)
	{
		const int32 Ai = RoleActId[ri];
		if (Ai < 0 || Ai >= NumActuators) continue;
		const FUniteDynamicContract::FRoleJoint& RJ = Contract.Roles[ri];
		if (!RJ.Mask)
		{
			OutCtrl[Ai] = RJ.DefaultQ;
			continue;
		}
		const float A = RawAction.IsValidIndex(ri)
			? FMath::Clamp(RawAction[ri], Contract.ActionClipLo, Contract.ActionClipHi) : 0.f;
		OutCtrl[Ai] = FMath::Clamp(RJ.DefaultQ + A * RJ.ActionScale, RJ.SoftLo, RJ.SoftHi);
	}
}

bool FUniteDynamicBinding::IsFallen(const UMuJoCoSim* InSim) const
{
	if (!bInit || !InSim || !InSim->IsLoaded()) return false;
	if (Contract.FallHeightFrac <= 0.f && Contract.FallUprightMin <= 0.f) return false;
	const mjData* D = InSim->GetData();
	const double Z = D->qpos[RootQAdr + 2];
	float G[3];
	PrimProjectedGravity(D->qpos + RootQAdr + 3, G);
	const bool LowH = (Contract.FallHeightFrac > 0.f) && (Z < static_cast<double>(Contract.FallHeightFrac) * HomeZ);
	const bool Tilted = (Contract.FallUprightMin > 0.f) && ((-G[2]) < Contract.FallUprightMin);
	return LowH || Tilted;
}

void FUniteDynamicBinding::GetRootPoseSim(const UMuJoCoSim* InSim, FVector3d& OutPos, double& OutYaw) const
{
	OutPos = FVector3d::ZeroVector;
	OutYaw = 0.0;
	if (!bInit || !InSim || !InSim->IsLoaded()) return;
	const mjData* D = InSim->GetData();
	OutPos = FVector3d(D->qpos[RootQAdr + 0], D->qpos[RootQAdr + 1], D->qpos[RootQAdr + 2]);
	OutYaw = PrimQuatYaw(D->qpos + RootQAdr + 3);
}

// ============================================================================ AUnitePrimitiveCourtWorld

AUnitePrimitiveCourtWorld::AUnitePrimitiveCourtWorld()
{
	PrimaryActorTick.bCanEverTick = true;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
}

bool AUnitePrimitiveCourtWorld::WriteHostCourtXml(const FString& InCreatureId, const FUniteDynamicContract& Contract,
                                                  const FString& OutXmlPath, FString& OutError)
{
	const FString CourtSrc = FPaths::Combine(Streetball::SimDir(), TEXT("court.xml"));
	FString CourtText;
	if (!FFileHelper::LoadFileToString(CourtText, *CourtSrc))
	{
		OutError = FString::Printf(TEXT("cannot read %s"), *CourtSrc);
		return false;
	}
	const FString CreatureXml = FPaths::Combine(Streetball::UniteCreatureDir(InCreatureId), TEXT("creature.xml"));
	if (!FPaths::FileExists(CreatureXml))
	{
		OutError = FString::Printf(TEXT("missing UNITE creature.xml at %s (R28)"), *CreatureXml);
		return false;
	}

	// Strip streetball_humanoid palm contact pairs and court.xml's 500 Hz <option> block
	{
		FRegexPattern PalmPat(TEXT("\\s*<pair\\s+name=\"ball_palm_[lr]\"[^>]*/>"));
		FRegexMatcher M(PalmPat, CourtText);
		FString Cleaned;
		int32 Last = 0;
		while (M.FindNext())
		{
			Cleaned += CourtText.Mid(Last, M.GetMatchBeginning() - Last);
			Last = M.GetMatchEnding();
		}
		Cleaned += CourtText.Mid(Last);
		CourtText = MoveTemp(Cleaned);
	}
	{
		FRegexPattern OptPat(TEXT("\\s*<option\\s+[^>]*/>"));
		FRegexMatcher M(OptPat, CourtText);
		if (M.FindNext())
		{
			CourtText = CourtText.Left(M.GetMatchBeginning()) + CourtText.Mid(M.GetMatchEnding());
		}
	}
	CourtText.ReplaceInline(
		TEXT("<geom name=\"floor\""),
		TEXT("<geom name=\"floor\" priority=\"2\" condim=\"3\""));

	const FString FullOutPath = FPaths::ConvertRelativePathToFull(OutXmlPath);
	const FString OutDir = FPaths::GetPath(FullOutPath);
	IFileManager::Get().MakeDirectory(*OutDir, true);
	const FString GuestCourtPath = FPaths::Combine(OutDir, FString::Printf(TEXT("court_guest_%s.xml"), *InCreatureId));
	if (!FFileHelper::SaveStringToFile(CourtText, *GuestCourtPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("cannot write %s"), *GuestCourtPath);
		return false;
	}

	FString CourtInc = FPaths::ConvertRelativePathToFull(GuestCourtPath);
	FString CreatureInc = FPaths::ConvertRelativePathToFull(CreatureXml);
	CourtInc.ReplaceInline(TEXT("\\"), TEXT("/"));
	CreatureInc.ReplaceInline(TEXT("\\"), TEXT("/"));

	const FString HostXml = FString::Printf(
		TEXT("<mujoco model=\"court_with_%s\">\n")
		TEXT("  <compiler angle=\"radian\" autolimits=\"true\"/>\n")
		TEXT("  <include file=\"%s\"/>\n")
		TEXT("  <include file=\"%s\"/>\n")
		TEXT("  <option timestep=\"%.6g\" integrator=\"implicitfast\" cone=\"pyramidal\"\n")
		TEXT("    solver=\"Newton\" jacobian=\"auto\" iterations=\"10\" ls_iterations=\"20\"\n")
		TEXT("    impratio=\"1\" tolerance=\"1e-8\" gravity=\"0 0 -9.81\"/>\n")
		TEXT("</mujoco>\n"),
		*InCreatureId, *CourtInc, *CreatureInc, Contract.Timestep);

	if (!FFileHelper::SaveStringToFile(HostXml, *FullOutPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("cannot write %s"), *FullOutPath);
		return false;
	}
	return true;
}

void AUnitePrimitiveCourtWorld::BeginPlay()
{
	Super::BeginPlay();

	bSelfTest = FParse::Param(FCommandLine::Get(), TEXT("StreetballPrimitiveSelfTest"));
	const bool bAllowDev = FParse::Param(FCommandLine::Get(), TEXT("StreetballUniteAllowDev")) || bSelfTest;

	FString IdArg = TEXT("folding_chair");
	FParse::Value(FCommandLine::Get(), TEXT("StreetballPrimitive="), IdArg);
	FString BrainArg;
	FParse::Value(FCommandLine::Get(), TEXT("StreetballPrimitiveBrain="), BrainArg);

	if (!Setup(GetWorld(), IdArg, BrainArg, bAllowDev))
	{
		UE_LOG(LogStreetball, Error, TEXT("[StreetballPrimitive] Setup failed for '%s': %s"), *IdArg, *LastRefusal);
		if (bSelfTest)
		{
			UE_LOG(LogStreetball, Error, TEXT("[StreetballPrimitiveSelfTest] FAIL %s"), *LastRefusal);
			UKismetSystemLibrary::QuitGame(GetWorld(), nullptr, EQuitPreference::Quit, true);
		}
	}
}

bool AUnitePrimitiveCourtWorld::Setup(UWorld* InWorld, const FString& InCreatureId, const FString& BrainOverride,
                                      bool bAllowDev, int32 RandomSeed)
{
	bReady = false;
	LastRefusal.Reset();
	CreatureId = InCreatureId;
	Rng.Initialize(RandomSeed);
	if (!InWorld) return false;

	FUniteDynamicContract Contract;
	const FString ContractPath = FPaths::Combine(Streetball::UniteCreatureDir(CreatureId), TEXT("contract.json"));
	FString Err;
	if (!Contract.LoadFromFile(ContractPath, Err))
	{
		LastRefusal = Err;
		return false;
	}

	const FString HostXmlPath = FPaths::Combine(
		FPaths::ProjectSavedDir(), TEXT("UnitePrimitive"), FString::Printf(TEXT("court_%s.xml"), *CreatureId));
	if (!WriteHostCourtXml(CreatureId, Contract, HostXmlPath, Err))
	{
		LastRefusal = Err;
		return false;
	}

	Sim = NewObject<UMuJoCoSim>(this, TEXT("UnitePrimitiveSim"));
	if (!Sim->LoadXml(HostXmlPath))
	{
		LastRefusal = FString::Printf(TEXT("UMuJoCoSim::LoadXml failed for %s"), *HostXmlPath);
		return false;
	}
	if (!Binding.Initialize(Sim, Contract, Err))
	{
		LastRefusal = Err;
		return false;
	}

	ObsBuf.SetNumZeroed(Contract.NObs);
	ActionBuf.SetNumZeroed(Contract.NAction);
	PrevAction.SetNumZeroed(Contract.NAction);
	CtrlBuf.SetNumZeroed(Binding.NumActuators);

	ResetEpisode();

	// Spawn court + ball + all non-skinned primitive geom actors for the creature (Chaos OFF, R33).
	FActorSpawnParameters SP;
	SP.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	UMaterialInterface* ShapeMat = LoadObject<UMaterialInterface>(
		nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));

	GeomActors.Reset();
	DynamicGeomActors.Reset();
	PrimitiveGeomCount = 0;
	const int32 BallBody = Sim->BodyId(TEXT("ball"));
	for (int32 g = 0; g < Sim->NumGeoms(); ++g)
	{
		const int32 Body = Sim->GetGeomBody(g);
		FString MeshPath;
		FVector Scale;
		if (!EnginePrimitiveForMjGeomAll(Sim->GetGeomType(g), Sim->GetGeomSize(g), MeshPath, Scale)) continue;
		UStaticMesh* SM = LoadObject<UStaticMesh>(nullptr, *MeshPath);
		if (!SM) continue;

		AStreetballGeomActor* A = InWorld->SpawnActor<AStreetballGeomActor>(
			AStreetballGeomActor::StaticClass(), FTransform::Identity, SP);
		A->GeomId = g;
		A->BodyId = Body;
		A->bDynamic = Sim->IsBodyDynamic(Body);
		A->MeshScale = Scale;
		A->Mesh->SetStaticMesh(SM);
		A->Mesh->SetSimulatePhysics(false);
		A->Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		if (ShapeMat)
		{
			if (UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(ShapeMat, A))
			{
				MID->SetVectorParameterValue(TEXT("Color"), Sim->GetGeomColor(g));
				A->Mesh->SetMaterial(0, MID);
			}
		}
		const FTransform GX = Sim->GetGeomTransformUE(g);
		A->SetActorTransform(FTransform(GX.GetRotation(), GX.GetLocation(), Scale));
		if (A->bDynamic)
		{
			A->GeomInBody = GX.GetRelativeTransform(Sim->GetBodyTransformUE(Body));
			DynamicGeomActors.Add(A);
			if (Body != BallBody) ++PrimitiveGeomCount;
		}
		else
		{
			A->Mesh->SetMobility(EComponentMobility::Static);
		}
		GeomActors.Add(A);
	}

	Camera = InWorld->SpawnActor<ABroadcastCamera>(ABroadcastCamera::StaticClass(), FTransform(FVector(-200, 350, 140)), SP);
	if (APlayerController* PC = UGameplayStatics::GetPlayerController(InWorld, 0))
	{
		PC->SetViewTarget(Camera);
	}

	// Verify & load brain via FUnitePolicyGate::LoadForCreature on NNE CPU (R14/R34/R41/R46)
	const FString LockPath = Streetball::ContractsLockPath();
	const FString BrainPath = BrainOverride.IsEmpty()
		? FPaths::Combine(Streetball::UniteBrainDir(), FString::Printf(TEXT("%s_walk/policy.onnx"), *CreatureId))
		: BrainOverride;

	if (FPaths::FileExists(BrainPath))
	{
		UPolicyRunner* Loaded = nullptr;
		FString GateErr;
		if (!FUnitePolicyGate::LoadForCreature(this, CreatureId, BrainPath, LockPath, bAllowDev, Loaded, PolicyInfo, GateErr))
		{
			LastRefusal = GateErr;
			return false;
		}
		Policy = Loaded;
	}
	else
	{
		LastRefusal = FString::Printf(TEXT("brain not found at %s"), *BrainPath);
		return false;
	}

	PolicySteps = 0;
	FallCount = 0;
	bWasFallen = false;
	SimAccum = 0.0;
	SimElapsed = 0.0;
	NextCmdChangeS = 0.0;
	GaitPhase = 0.f;
	bReady = true;
	UpdateVisuals(1.f);
	return true;
}

void AUnitePrimitiveCourtWorld::ResetEpisode()
{
	if (!Sim || !Binding.IsInitialized()) return;
	Sim->ResetData();
	mjData* D = Sim->GetData();
	// Place creature on the basketball court at (-2, 0, HomeZ), facing +X.
	D->qpos[Binding.RootQAdr + 0] = -2.0;
	D->qpos[Binding.RootQAdr + 1] = 0.0;
	D->qpos[Binding.RootQAdr + 2] = Binding.HomeZ;
	D->qpos[Binding.RootQAdr + 3] = 1.0;
	D->qpos[Binding.RootQAdr + 4] = 0.0;
	D->qpos[Binding.RootQAdr + 5] = 0.0;
	D->qpos[Binding.RootQAdr + 6] = 0.0;
	for (int32 ri = 0; ri < Binding.Contract.NRoles; ++ri)
	{
		if (Binding.RoleQAdr[ri] >= 0)
		{
			D->qpos[Binding.RoleQAdr[ri]] = Binding.Contract.Roles[ri].DefaultQ;
		}
	}
	Sim->Forward();

	PrevAction.Init(0.f, Binding.Contract.NAction);
	GaitPhase = 0.f;
	bWasFallen = false;

	double Yaw = 0.0;
	Binding.GetRootPoseSim(Sim, StartPosSim, Yaw);
	PrevPosSim = StartPosSim;
	ForwardDistanceM = 0.0;
	TotalPathM = 0.0;

	const int32 NB = Sim->NumBodies();
	PrevBodyPosUE.SetNum(NB);
	PrevBodyRotUE.SetNum(NB);
	CurrBodyPosUE.SetNum(NB);
	CurrBodyRotUE.SetNum(NB);
	for (int32 b = 0; b < NB; ++b)
	{
		const FTransform T = Sim->GetBodyTransformUE(b);
		PrevBodyPosUE[b] = CurrBodyPosUE[b] = T.GetLocation();
		PrevBodyRotUE[b] = CurrBodyRotUE[b] = T.GetRotation();
	}
	UpdateVisuals(1.f);
}

void AUnitePrimitiveCourtWorld::SampleRandomForwardWalkCommand(float OutCmd[3])
{
	if (SimElapsed >= NextCmdChangeS)
	{
		FVector3d Pos;
		double Yaw = 0.0;
		Binding.GetRootPoseSim(Sim, Pos, Yaw);

		// Randomly walk forward along the basketball court; steer gently back inward near sidelines.
		const float Vx = Rng.FRandRange(0.40f, 0.75f);
		float Wz = Rng.FRandRange(-0.18f, 0.18f);
		if (FMath::Abs(Pos.X) > 10.0 || FMath::Abs(Pos.Y) > 6.0)
		{
			const double ToCenter = std::atan2(-Pos.Y, -Pos.X);
			double Err = ToCenter - Yaw;
			while (Err > PI) Err -= 2.0 * PI;
			while (Err < -PI) Err += 2.0 * PI;
			Wz = static_cast<float>(FMath::Clamp(Err * 0.8, -0.45, 0.45));
		}
		CurrentCmd[0] = Vx;
		CurrentCmd[1] = 0.f;
		CurrentCmd[2] = Wz;
		NextCmdChangeS = SimElapsed + Rng.FRandRange(1.5, 3.2);
	}
	OutCmd[0] = CurrentCmd[0];
	OutCmd[1] = CurrentCmd[1];
	OutCmd[2] = CurrentCmd[2];
}

void AUnitePrimitiveCourtWorld::StepControl()
{
	if (!bReady || !Sim) return;

	const int32 NB = Sim->NumBodies();
	for (int32 b = 0; b < NB; ++b)
	{
		PrevBodyPosUE[b] = CurrBodyPosUE[b];
		PrevBodyRotUE[b] = CurrBodyRotUE[b];
	}

	float Cmd[3];
	SampleRandomForwardWalkCommand(Cmd);

	if (Policy && Policy->IsLoaded())
	{
		Binding.BuildObs(Sim, PrevAction, Cmd, GaitPhase, ObsBuf);
		if (Policy->Run(ObsBuf, ActionBuf))
		{
			++PolicySteps;
			for (float& A : ActionBuf)
			{
				if (!FMath::IsFinite(A)) A = 0.f;
			}
			Binding.ActionToCtrl(ActionBuf, CtrlBuf);
			Sim->SetCtrl(CtrlBuf);
			PrevAction = ActionBuf;
		}
	}
	else
	{
		ActionBuf.Init(0.f, Binding.Contract.NAction);
		Binding.ActionToCtrl(ActionBuf, CtrlBuf);
		Sim->SetCtrl(CtrlBuf);
	}

	Sim->Step(Binding.Contract.Decimation);
	SimElapsed += static_cast<double>(Binding.Contract.ControlDt);
	GaitPhase = FMath::Fmod(GaitPhase + Binding.Contract.ControlDt / kPrimitiveGaitPeriodS, 1.0f);

	FVector3d CurPos;
	double Yaw = 0.0;
	Binding.GetRootPoseSim(Sim, CurPos, Yaw);
	if (FMath::IsFinite(CurPos.X) && FMath::IsFinite(CurPos.Y))
	{
		ForwardDistanceM = CurPos.X - StartPosSim.X;
		TotalPathM += FVector2d::Distance(FVector2d(CurPos.X, CurPos.Y), FVector2d(PrevPosSim.X, PrevPosSim.Y));
		PrevPosSim = CurPos;
	}

	const bool bFallen = Binding.IsFallen(Sim);
	if (bFallen && !bWasFallen) ++FallCount;
	bWasFallen = bFallen;

	for (int32 b = 0; b < NB; ++b)
	{
		const FTransform T = Sim->GetBodyTransformUE(b);
		CurrBodyPosUE[b] = T.GetLocation();
		CurrBodyRotUE[b] = T.GetRotation();
	}
}

void AUnitePrimitiveCourtWorld::UpdateVisuals(float Alpha)
{
	Alpha = FMath::Clamp(Alpha, 0.f, 1.f);
	for (AStreetballGeomActor* A : DynamicGeomActors)
	{
		if (!A || !CurrBodyPosUE.IsValidIndex(A->BodyId)) continue;
		const FVector P = FMath::Lerp(PrevBodyPosUE[A->BodyId], CurrBodyPosUE[A->BodyId], Alpha);
		const FQuat R = FQuat::Slerp(PrevBodyRotUE[A->BodyId], CurrBodyRotUE[A->BodyId], Alpha).GetNormalized();
		const FTransform BodyT(R, P);
		const FTransform GeomT = A->GeomInBody * BodyT;
		A->SetActorTransform(FTransform(GeomT.GetRotation(), GeomT.GetLocation(), A->MeshScale));
	}
}

bool AUnitePrimitiveCourtWorld::IsChaosDisabled() const
{
	for (const AStreetballGeomActor* A : DynamicGeomActors)
	{
		if (A && A->Mesh && A->Mesh->IsSimulatingPhysics()) return false;
	}
	return true;
}

void AUnitePrimitiveCourtWorld::TickSelfTest()
{
	if (!bSelfTest || !bReady) return;
	if (SimElapsed >= 6.0)
	{
		UE_LOG(LogStreetball, Log,
			TEXT("[StreetballPrimitiveSelfTest] %s policy %s, %d policy steps, %d geoms, fwd=%.3f m, path=%.3f m, falls=%d, chaos_off=%d"),
			*CreatureId, IsPolicyLoaded() ? TEXT("loaded") : TEXT("NOT loaded"),
			PolicySteps, PrimitiveGeomCount, ForwardDistanceM, TotalPathM, FallCount, IsChaosDisabled() ? 1 : 0);
		UE_LOG(LogStreetball, Log, TEXT("[StreetballPrimitiveSelfTest] done"));
		UKismetSystemLibrary::QuitGame(GetWorld(), nullptr, EQuitPreference::Quit, true);
	}
}

void AUnitePrimitiveCourtWorld::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!bReady || !Sim) return;

	const double Dt = FMath::Min(static_cast<double>(DeltaSeconds), 0.1);
	SimAccum += Dt;
	int32 Steps = 0;
	while (SimAccum >= static_cast<double>(Binding.Contract.ControlDt) && Steps < 5)
	{
		StepControl();
		SimAccum -= static_cast<double>(Binding.Contract.ControlDt);
		++Steps;
	}
	const float Alpha = bSelfTest ? 1.f : static_cast<float>(SimAccum / static_cast<double>(Binding.Contract.ControlDt));
	UpdateVisuals(Alpha);

	if (Camera)
	{
		FVector3d Pos;
		double Yaw = 0.0;
		Binding.GetRootPoseSim(Sim, Pos, Yaw);
		FBroadcastInputs CamIn;
		CamIn.Time = SimElapsed;
		CamIn.Character = Pos;
		const int32 BallBody = Sim->BodyId(TEXT("ball"));
		if (BallBody >= 0)
		{
			FQuat4d BallQ;
			Sim->GetBodyPosQuatSim(BallBody, CamIn.Ball, BallQ);
		}
		CamIn.State = EStreetballState::Roam;
		CamIn.Rim[0] = FVector3d(12.425, 0.0, 3.05);
		CamIn.Rim[1] = FVector3d(-12.425, 0.0, 3.05);
		CamIn.HeadingFwd = FVector2d(std::cos(Yaw), std::sin(Yaw));
		Camera->UpdateCamera(CamIn, DeltaSeconds);
	}

	TickSelfTest();
}
