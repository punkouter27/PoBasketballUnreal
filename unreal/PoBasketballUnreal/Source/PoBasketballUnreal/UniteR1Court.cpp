#include "UniteR1Court.h"
#include "PoBasketballUnreal.h"
#include "StreetballWorld.h"
#include "BroadcastCamera.h"
#include "MuJoCoSim.h"
#include "MuJoCoBoneMapper.h"
#include "PolicyRunner.h"
#include "StreetballShowcase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Internationalization/Regex.h"
#include <cmath>

static_assert(mjVERSION_HEADER == 4001000, "UNITE v3 requires MuJoCo 4.1.0 (RULES.md R17)");

namespace
{
	using namespace UniteContract_unitree_r1_a5;

	constexpr const TCHAR* kRoleJointNames[kNRoles] = {
		TEXT("left_hip_pitch_joint"),
		TEXT("left_hip_roll_joint"),
		TEXT("left_hip_yaw_joint"),
		TEXT("left_knee_joint"),
		TEXT("left_ankle_pitch_joint"),
		TEXT("left_ankle_roll_joint"),
		nullptr, // toe_l (masked)
		TEXT("right_hip_pitch_joint"),
		TEXT("right_hip_roll_joint"),
		TEXT("right_hip_yaw_joint"),
		TEXT("right_knee_joint"),
		TEXT("right_ankle_pitch_joint"),
		TEXT("right_ankle_roll_joint"),
		nullptr, // toe_r (masked)
		TEXT("waist_roll_joint"),
		TEXT("waist_yaw_joint"),
		TEXT("left_shoulder_pitch_joint"),
		TEXT("left_shoulder_roll_joint"),
		TEXT("left_shoulder_yaw_joint"),
		TEXT("left_elbow_joint"),
		TEXT("left_wrist_roll_joint"),
		TEXT("right_shoulder_pitch_joint"),
		TEXT("right_shoulder_roll_joint"),
		TEXT("right_shoulder_yaw_joint"),
		TEXT("right_elbow_joint"),
		TEXT("right_wrist_roll_joint"),
		TEXT("head_pitch_joint"),
		TEXT("head_yaw_joint")
	};

	constexpr float kGaitPeriodS = 0.8f;

	double QuatYaw(const double* Q) noexcept
	{
		const double w = Q[0], x = Q[1], y = Q[2], z = Q[3];
		return std::atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y * y + z * z));
	}

	double ProjectedGravityZ(const double* Q) noexcept
	{
		const double w = Q[0], x = Q[1], y = Q[2], z = Q[3];
		const double n = w * w + x * x + y * y + z * z;
		if (n < 1e-12) return -1.0;
		const double s = 2.0 / n;
		return -(1.0 - s * (x * x + y * y));
	}

	bool EnginePrimitiveForMjGeom(int32 GeomType, const FVector& SizeM, FString& OutMeshPath, FVector& OutScale)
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
		case mjGEOM_CAPSULE:
		case mjGEOM_CYLINDER:
			OutMeshPath = TEXT("/Engine/BasicShapes/Cylinder.Cylinder");
			OutScale = FVector(SizeM.X * 2.0, SizeM.X * 2.0, SizeM.Y * 2.0 + (GeomType == mjGEOM_CAPSULE ? SizeM.X * 2.0 : 0.0));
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

// ============================================================================ FUniteR1SimBinding

bool FUniteR1SimBinding::Initialize(UMuJoCoSim* InSim, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	bInit = false;
	for (int32 i = 0; i < kNRoles; ++i)
	{
		RoleQAdr[i] = -1;
		RoleVAdr[i] = -1;
		RoleActId[i] = -1;
	}
	if (!InSim || !InSim->IsLoaded())
	{
		OutError = TEXT("MuJoCoSim is not loaded");
		return false;
	}
	const mjModel* M = InSim->GetModel();
	const mjData* D = InSim->GetData();
	PelvisBodyId = InSim->BodyId(TEXT("pelvis"));
	if (PelvisBodyId < 0)
	{
		OutError = TEXT("pelvis body not found in MuJoCo model");
		return false;
	}
	const int32 RootJnt = InSim->JointId(TEXT("floating_base_joint"));
	if (RootJnt < 0)
	{
		OutError = TEXT("floating_base_joint not found in MuJoCo model");
		return false;
	}
	RootQAdr = M->jnt_qposadr[RootJnt];
	RootVAdr = M->jnt_dofadr[RootJnt];
	NumActuators = M->nu;

	// Map joint_id -> actuator_id once at init
	TMap<int32, int32> ActByJoint;
	for (int32 ai = 0; ai < M->nu; ++ai)
	{
		ActByJoint.Add(M->actuator_trnid[2 * ai], ai);
	}

	for (int32 ri = 0; ri < kNRoles; ++ri)
	{
		if (!kRoleMask[ri] || kRoleJointNames[ri] == nullptr) continue;
		const int32 Jid = InSim->JointId(kRoleJointNames[ri]);
		if (Jid < 0)
		{
			OutError = FString::Printf(TEXT("missing UNITE R1 joint %s"), kRoleJointNames[ri]);
			return false;
		}
		RoleQAdr[ri] = M->jnt_qposadr[Jid];
		RoleVAdr[ri] = M->jnt_dofadr[Jid];
		if (const int32* Ai = ActByJoint.Find(Jid))
		{
			RoleActId[ri] = *Ai;
		}
		else
		{
			OutError = FString::Printf(TEXT("missing actuator for UNITE R1 joint %s"), kRoleJointNames[ri]);
			return false;
		}
	}

	HomeZ = (RootQAdr >= 0 && RootQAdr + 2 < M->nq && D->qpos[RootQAdr + 2] > 0.2)
		? D->qpos[RootQAdr + 2] : 0.7332;
	bInit = true;
	return true;
}

void FUniteR1SimBinding::BuildObs(const UMuJoCoSim* InSim, const float PrevAction[kNRoles],
                                  const float Cmd[3], float GaitPhase, float OutObs[kNObs]) const noexcept
{
	using namespace UniteContract_unitree_r1_a5;

	float RolePos[kNRoles];
	float RoleVel[kNRoles];
	const mjData* D = InSim->GetData();
	for (int32 i = 0; i < kNRoles; ++i)
	{
		if (kRoleMask[i] && RoleQAdr[i] >= 0 && RoleVAdr[i] >= 0)
		{
			RolePos[i] = static_cast<float>(D->qpos[RoleQAdr[i]]);
			RoleVel[i] = static_cast<float>(D->qvel[RoleVAdr[i]]);
		}
		else
		{
			RolePos[i] = 0.0f;
			RoleVel[i] = 0.0f;
		}
	}
	const float Quat[4] = {
		static_cast<float>(D->qpos[RootQAdr + 3]),
		static_cast<float>(D->qpos[RootQAdr + 4]),
		static_cast<float>(D->qpos[RootQAdr + 5]),
		static_cast<float>(D->qpos[RootQAdr + 6])
	};
	const float AngVel[3] = {
		static_cast<float>(D->qvel[RootVAdr + 3]),
		static_cast<float>(D->qvel[RootVAdr + 4]),
		static_cast<float>(D->qvel[RootVAdr + 5])
	};
	UniteContract_unitree_r1_a5::BuildObs(RolePos, RoleVel, Quat, AngVel, PrevAction, Cmd, GaitPhase, OutObs);
}

void FUniteR1SimBinding::ActionToCtrl(const float RawAction[kNAction], TArray<float>& OutCtrl) const noexcept
{
	using namespace UniteContract_unitree_r1_a5;

	float Targets[kNRoles];
	MapAction(RawAction, Targets);
	for (int32 i = 0; i < kNRoles; ++i)
	{
		const int32 Ai = RoleActId[i];
		if (Ai >= 0 && Ai < OutCtrl.Num())
		{
			OutCtrl[Ai] = kRoleMask[i] ? Targets[i] : kRoleDefaults[i];
		}
	}
}

bool FUniteR1SimBinding::IsFallen(const UMuJoCoSim* InSim) const noexcept
{
	const mjData* D = InSim->GetData();
	const double Z = D->qpos[RootQAdr + 2];
	const double Gz = ProjectedGravityZ(&D->qpos[RootQAdr + 3]);
	return !FMath::IsFinite(Z) || Z < 0.55 * HomeZ || std::fabs(Gz) < 0.3;
}

void FUniteR1SimBinding::GetPelvisPoseSim(const UMuJoCoSim* InSim, FVector3d& OutPos, double& OutYaw) const noexcept
{
	const mjData* D = InSim->GetData();
	OutPos = FVector3d(D->qpos[RootQAdr + 0], D->qpos[RootQAdr + 1], D->qpos[RootQAdr + 2]);
	OutYaw = QuatYaw(&D->qpos[RootQAdr + 3]);
}

// ============================================================================ AUniteR1CourtWorld

AUniteR1CourtWorld::AUniteR1CourtWorld()
{
	PrimaryActorTick.bCanEverTick = true;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);

	ProxyMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("ProxyMesh"));
	ProxyMesh->SetupAttachment(Root);
	ProxyMesh->SetSimulatePhysics(false);
	ProxyMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ProxyMesh->SetEnableGravity(false);
	ProxyMesh->SetAnimationMode(EAnimationMode::AnimationBlueprint);
	ProxyMesh->SetAnimInstanceClass(UStreetballAnimInstance::StaticClass());
	ProxyMesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	ProxyMesh->bEnableUpdateRateOptimizations = false;

	FMemory::Memzero(PrevAction, sizeof(PrevAction));
}

bool AUniteR1CourtWorld::WriteHostCourtXml(const FString& OutXmlPath, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	const FString CourtSrc = FPaths::Combine(Streetball::SimDir(), TEXT("court.xml"));
	FString CourtText;
	if (!FFileHelper::LoadFileToString(CourtText, *CourtSrc))
	{
		OutError = FString::Printf(TEXT("cannot read %s"), *CourtSrc);
		return false;
	}
	const FString CreatureXml = FPaths::Combine(Streetball::UniteR1CreatureDir(), TEXT("creature.xml"));
	if (!FPaths::FileExists(CreatureXml))
	{
		OutError = FString::Printf(TEXT("missing UNITE creature.xml at %s (R28)"), *CreatureXml);
		return false;
	}

	// Strip streetball_humanoid palm contact pairs and court.xml's 500 Hz <option> block (mirrors sim/streetball/r1_guest.py)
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
	// Ensure host floor enforces priority="2" condim="3" to beat R1's condim="6" foot geoms (world.json, R37)
	CourtText.ReplaceInline(
		TEXT("<geom name=\"floor\""),
		TEXT("<geom name=\"floor\" priority=\"2\" condim=\"3\""));

	const FString FullOutPath = FPaths::ConvertRelativePathToFull(OutXmlPath);
	const FString OutDir = FPaths::GetPath(FullOutPath);
	IFileManager::Get().MakeDirectory(*OutDir, true);
	const FString GuestCourtPath = FPaths::Combine(OutDir, TEXT("court_guest_r1.xml"));
	if (!FFileHelper::SaveStringToFile(CourtText, *GuestCourtPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("cannot write %s"), *GuestCourtPath);
		return false;
	}

	// Build home keyframe: ball (7 floats at rest) + R1 floating base at (-4, 0, 0.7332) + 26 default joints
	// Order matches unitree_r1_a5 creature.xml qpos_names:
	//   L leg (6), R leg (6), waist (2), L arm (5), R arm (5), head (2)
	static constexpr int32 kQposRoleOrder[26] = {
		0, 1, 2, 3, 4, 5,           // left leg
		7, 8, 9, 10, 11, 12,        // right leg
		14, 15,                     // waist
		16, 17, 18, 19, 20,         // left arm
		21, 22, 23, 24, 25,         // right arm
		26, 27                      // head
	};
	FString KeyQpos = TEXT("1.0 -0.6 0.1205 1 0 0 0  -4.0 0.0 0.7332 1 0 0 0");
	for (int32 i = 0; i < 26; ++i)
	{
		KeyQpos += FString::Printf(TEXT(" %.6g"), kRoleDefaults[kQposRoleOrder[i]]);
	}

	FString CourtInc = FPaths::ConvertRelativePathToFull(GuestCourtPath);
	FString CreatureInc = FPaths::ConvertRelativePathToFull(CreatureXml);
	CourtInc.ReplaceInline(TEXT("\\"), TEXT("/"));
	CreatureInc.ReplaceInline(TEXT("\\"), TEXT("/"));

	const FString HostXml = FString::Printf(
		TEXT("<mujoco model=\"court_with_unitree_r1_a5\">\n")
		TEXT("  <compiler angle=\"radian\" autolimits=\"true\"/>\n")
		TEXT("  <include file=\"%s\"/>\n")
		TEXT("  <include file=\"%s\"/>\n")
		TEXT("  <option timestep=\"0.005\" integrator=\"implicitfast\" cone=\"pyramidal\"\n")
		TEXT("    solver=\"Newton\" jacobian=\"auto\" iterations=\"10\" ls_iterations=\"20\"\n")
		TEXT("    impratio=\"1\" tolerance=\"1e-8\" gravity=\"0 0 -9.81\"/>\n")
		TEXT("  <keyframe><key name=\"home\" qpos=\"%s\"/></keyframe>\n")
		TEXT("</mujoco>\n"),
		*CourtInc, *CreatureInc, *KeyQpos);

	if (!FFileHelper::SaveStringToFile(HostXml, *FullOutPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("cannot write %s"), *FullOutPath);
		return false;
	}
	return true;
}

bool AUniteR1CourtWorld::AssertR15Physics(const UMuJoCoSim* InSim, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	if (!InSim || !InSim->IsLoaded())
	{
		OutError = TEXT("R15: sim not loaded");
		return false;
	}
	if (UMuJoCoSim::GetMuJoCoVersion() != 4001000)
	{
		OutError = FString::Printf(TEXT("R17: runtime mj_version()=%d != 4001000"), UMuJoCoSim::GetMuJoCoVersion());
		return false;
	}
	const mjOption& O = InSim->GetModel()->opt;
	if (FMath::Abs(O.timestep - static_cast<double>(kTimestep)) > 1e-6)
	{
		OutError = FString::Printf(TEXT("R15: timestep=%.6g != %.6g"), O.timestep, kTimestep);
		return false;
	}
	if (O.integrator != mjINT_IMPLICITFAST || O.cone != mjCONE_PYRAMIDAL || O.solver != mjSOL_NEWTON)
	{
		OutError = FString::Printf(TEXT("R15: solver block mismatch (int=%d cone=%d solver=%d)"),
			O.integrator, O.cone, O.solver);
		return false;
	}
	if (O.iterations != 10 || O.ls_iterations != 20)
	{
		OutError = FString::Printf(TEXT("R15: iterations=%d/%d != 10/20"), O.iterations, O.ls_iterations);
		return false;
	}
	if (FMath::Abs(O.gravity[0]) > 1e-9 || FMath::Abs(O.gravity[1]) > 1e-9 || FMath::Abs(O.gravity[2] + 9.81) > 1e-9)
	{
		OutError = FString::Printf(TEXT("R19: gravity=(%.3f,%.3f,%.3f) != (0,0,-9.81)"),
			O.gravity[0], O.gravity[1], O.gravity[2]);
		return false;
	}
	return true;
}

void AUniteR1CourtWorld::BeginPlay()
{
	Super::BeginPlay();

	bSelfTest = FParse::Param(FCommandLine::Get(), TEXT("StreetballR1SelfTest"));
	const bool bAllowDev = FParse::Param(FCommandLine::Get(), TEXT("StreetballUniteAllowDev"));

	FString BrainArg, StandArg, WalkArg;
	FParse::Value(FCommandLine::Get(), TEXT("StreetballR1Brain="), BrainArg);
	FParse::Value(FCommandLine::Get(), TEXT("StreetballR1Stand="), StandArg);
	FParse::Value(FCommandLine::Get(), TEXT("StreetballR1Walk="), WalkArg);
	if (!BrainArg.IsEmpty())
	{
		if (StandArg.IsEmpty()) StandArg = BrainArg;
		if (WalkArg.IsEmpty()) WalkArg = BrainArg;
	}

	if (!Setup(GetWorld(), StandArg, WalkArg, bAllowDev))
	{
		UE_LOG(LogStreetball, Error, TEXT("[StreetballR1] Setup failed: %s"), *LastRefusal);
		if (bSelfTest)
		{
			UE_LOG(LogStreetball, Error, TEXT("[StreetballR1SelfTest] FAIL %s"), *LastRefusal);
			UKismetSystemLibrary::QuitGame(GetWorld(), nullptr, EQuitPreference::Quit, true);
		}
		return;
	}
}

bool AUniteR1CourtWorld::Setup(UWorld* InWorld, const FString& StandBrainOverride,
                               const FString& WalkBrainOverride, bool bAllowDev)
{
	using namespace UniteContract_unitree_r1_a5;

	bReady = false;
	LastRefusal.Reset();
	if (!InWorld) return false;

	const FString HostXmlPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("UniteR1/court_unitree_r1_a5.xml"));
	FString Err;
	if (!WriteHostCourtXml(HostXmlPath, Err))
	{
		LastRefusal = Err;
		return false;
	}

	Sim = NewObject<UMuJoCoSim>(this, TEXT("UniteR1Sim"));
	if (!Sim->LoadXml(HostXmlPath))
	{
		LastRefusal = FString::Printf(TEXT("UMuJoCoSim::LoadXml failed for %s"), *HostXmlPath);
		return false;
	}
	if (!AssertR15Physics(Sim, Err))
	{
		LastRefusal = Err;
		return false;
	}
	Sim->ResetToKeyframe(TEXT("home"));
	Sim->Forward();

	if (!Binding.Initialize(Sim, Err))
	{
		LastRefusal = Err;
		return false;
	}

	// Pre-allocate zero-alloc control buffers (R34)
	ObsBuf.SetNumZeroed(kNObs);
	ActionBuf.SetNumZeroed(kNAction);
	CtrlBuf.SetNumZeroed(Binding.NumActuators);
	FMemory::Memzero(PrevAction, sizeof(PrevAction));

	// Pre-allocate interpolation buffers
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

	// Load R1 proxy skeletal mesh if imported (from PoPunkouterSoftware/docs/unite/creatures/unitree_r1_a5/skin.glb)
	USkeletalMesh* R1Mesh = LoadObject<USkeletalMesh>(nullptr, R1ProxyMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!R1Mesh)
	{
		R1Mesh = LoadObject<USkeletalMesh>(nullptr, R1ProxyMeshAltPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}
	if (R1Mesh)
	{
		ProxyMesh->SetSkeletalMeshAsset(R1Mesh);
		ProxyMesh->SetSimulatePhysics(false);
		ProxyMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		ProxyMesh->SetEnableGravity(false);
		bHasProxyMesh = true;
		BindProxySkeleton();
		UE_LOG(LogStreetball, Log, TEXT("[StreetballR1] Bound SK_unitree_r1_a5_Proxy (%d bone links)"), ProxyLinks.Num());
	}
	else
	{
		bHasProxyMesh = false;
		ProxyMesh->SetVisibility(false);
		UE_LOG(LogStreetball, Warning, TEXT("[StreetballR1] SK_unitree_r1_a5_Proxy not imported yet; rendering MuJoCo primitive geoms"));
	}

	// Pre-allocate court + ball (and fallback robot) geom actors
	FActorSpawnParameters SP;
	SP.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	UMaterialInterface* ShapeMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));

	GeomActors.Reset();
	DynamicGeomActors.Reset();
	const int32 BallBody = Sim->BodyId(TEXT("ball"));
	for (int32 g = 0; g < Sim->NumGeoms(); ++g)
	{
		const int32 Body = Sim->GetGeomBody(g);
		const bool bIsRobot = Body > 0 && Sim->IsBodyDynamic(Body) && Body != BallBody;
		if (bIsRobot && bHasProxyMesh) continue;
		FString MeshPath;
		FVector Scale;
		if (!EnginePrimitiveForMjGeom(Sim->GetGeomType(g), Sim->GetGeomSize(g), MeshPath, Scale)) continue;
		UStaticMesh* SM = LoadObject<UStaticMesh>(nullptr, *MeshPath);
		if (!SM) continue;
		AStreetballGeomActor* A = InWorld->SpawnActor<AStreetballGeomActor>(AStreetballGeomActor::StaticClass(), FTransform::Identity, SP);
		A->GeomId = g;
		A->BodyId = Body;
		A->bDynamic = Sim->IsBodyDynamic(Body);
		A->MeshScale = Scale;
		A->Mesh->SetStaticMesh(SM);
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
		if (A->bDynamic) A->GeomInBody = GX.GetRelativeTransform(Sim->GetBodyTransformUE(Body));
		else A->Mesh->SetMobility(EComponentMobility::Static);
		GeomActors.Add(A);
		if (A->bDynamic) DynamicGeomActors.Add(A);
	}

	Camera = InWorld->SpawnActor<ABroadcastCamera>(ABroadcastCamera::StaticClass(), FTransform(FVector(0, 930, 220)), SP);
	if (APlayerController* PC = UGameplayStatics::GetPlayerController(InWorld, 0))
	{
		PC->SetViewTarget(Camera);
	}

	// Court locomotion waypoints (sim metres on 28 x 15 m court, inside free-throw / key area)
	Waypoints = {
		FVector2d(-1.0, 0.0),
		FVector2d(3.5, 2.5),
		FVector2d(3.5, -2.5),
		FVector2d(-3.5, -2.5),
		FVector2d(-3.5, 2.5)
	};
	WaypointIdx = 0;

	// Verify and load UNITE stand + walk policies through FUnitePolicyGate (R14/R41/R46)
	const FString LockPath = Streetball::ContractsLockPath();
	const FString StandPath = StandBrainOverride.IsEmpty()
		? FPaths::Combine(Streetball::UniteBrainDir(), TEXT("r1_stand_v5_portable/policy.onnx")) : StandBrainOverride;
	const FString WalkPath = WalkBrainOverride.IsEmpty()
		? FPaths::Combine(Streetball::UniteBrainDir(), TEXT("r1_walk_v12_portable/policy.onnx")) : WalkBrainOverride;

	auto TryLoadBrain = [&](const FString& Label, const FString& Path, TObjectPtr<UPolicyRunner>& OutRunner, FUnitePolicyInfo& OutInfo)
	{
		if (!FPaths::FileExists(Path))
		{
			UE_LOG(LogStreetball, Warning, TEXT("[StreetballR1] %s brain not found at %s (holding nominal PD)"), *Label, *Path);
			return;
		}
		UPolicyRunner* LoadedRunner = nullptr;
		FString GateErr;
		if (!FUnitePolicyGate::Load(this, Path, LockPath, bAllowDev, LoadedRunner, OutInfo, GateErr))
		{
			LastRefusal = GateErr;
			return;
		}
		OutRunner = LoadedRunner;
	};
	TryLoadBrain(TEXT("stand"), StandPath, StandPolicy, StandInfo);
	TryLoadBrain(TEXT("walk"), WalkPath, WalkPolicy, WalkInfo);

	PolicySteps = 0;
	FallCount = 0;
	bWasFallen = false;
	SimAccum = 0.0;
	SimElapsed = 0.0;
	GaitPhase = 0.f;
	bReady = true;
	UpdateVisuals(1.f);
	return true;
}

void AUniteR1CourtWorld::BindProxySkeleton()
{
	ProxyLinks.Reset();
	if (!ProxyMesh || !ProxyMesh->GetSkeletalMeshAsset() || !Sim) return;

	TArray<FTransform> BindCS;
	UMuJoCoBoneMapper::BindPoseComponentSpace(ProxyMesh, BindCS);
	const FReferenceSkeleton& RefSkel = ProxyMesh->GetSkeletalMeshAsset()->GetRefSkeleton();

	const int32 NB = Sim->NumBodies();
	for (int32 b = 1; b < NB; ++b)
	{
		const FString BodyNameStr = Sim->BodyName(b);
		const FName BoneName(*BodyNameStr);
		const int32 BoneIdx = RefSkel.FindBoneIndex(BoneName);
		if (BoneIdx == INDEX_NONE || !BindCS.IsValidIndex(BoneIdx)) continue;

		const FTransform HomeUE = Sim->GetBodyTransformUE(b);
		FUniteR1BoneLink Link;
		Link.BoneName = BoneName;
		Link.BoneIndex = BoneIdx;
		Link.BodyId = b;
		Link.bDrivePosition = (b == Binding.PelvisBodyId);
		Link.RotOffset = HomeUE.GetRotation().Inverse() * BindCS[BoneIdx].GetRotation();
		ProxyLinks.Add(Link);
	}
}

void AUniteR1CourtWorld::ResetEpisode()
{
	if (!bReady || !Sim) return;
	Sim->ResetToKeyframe(TEXT("home"));
	Sim->Forward();
	FMemory::Memzero(PrevAction, sizeof(PrevAction));
	GaitPhase = 0.f;
	bWasFallen = false;
	const int32 NB = Sim->NumBodies();
	for (int32 b = 0; b < NB; ++b)
	{
		const FTransform T = Sim->GetBodyTransformUE(b);
		PrevBodyPosUE[b] = CurrBodyPosUE[b] = T.GetLocation();
		PrevBodyRotUE[b] = CurrBodyRotUE[b] = T.GetRotation();
	}
	UpdateVisuals(1.f);
}

void AUniteR1CourtWorld::ComputeTier2Command(float OutCmd[3], bool& OutUseWalk)
{
	if (bSelfTest)
	{
		// Deterministic self-test: 0..2 s stand, 2..5 s walk forward at 0.5 m/s (with 0.5 m/s push at 3.5 s)
		if (SimElapsed < 2.0)
		{
			OutCmd[0] = 0.f; OutCmd[1] = 0.f; OutCmd[2] = 0.f;
			OutUseWalk = false;
		}
		else
		{
			OutCmd[0] = 0.5f; OutCmd[1] = 0.f; OutCmd[2] = 0.f;
			OutUseWalk = true;
		}
		return;
	}
	if (bManualCmd)
	{
		OutCmd[0] = CurrentCmd[0]; OutCmd[1] = CurrentCmd[1]; OutCmd[2] = CurrentCmd[2];
		OutUseWalk = (FMath::Sqrt(OutCmd[0] * OutCmd[0] + OutCmd[1] * OutCmd[1] + OutCmd[2] * OutCmd[2]) >= 0.1f);
		return;
	}
	if (!bRoamMode || Waypoints.Num() == 0)
	{
		OutCmd[0] = 0.f; OutCmd[1] = 0.f; OutCmd[2] = 0.f;
		OutUseWalk = false;
		return;
	}

	FVector3d Pos;
	double Yaw = 0.0;
	Binding.GetPelvisPoseSim(Sim, Pos, Yaw);
	const FVector2d Goal = Waypoints[WaypointIdx];
	const FVector2d Delta(Goal.X - Pos.X, Goal.Y - Pos.Y);
	const double Dist = Delta.Size();
	if (Dist < 0.65)
	{
		WaypointIdx = (WaypointIdx + 1) % Waypoints.Num();
	}
	const double GoalYaw = std::atan2(Delta.Y, Delta.X);
	double YawErr = GoalYaw - Yaw;
	while (YawErr > PI) YawErr -= 2.0 * PI;
	while (YawErr < -PI) YawErr += 2.0 * PI;

	// Stay inside UNITE walk command range: vx [-0.4, 0.8], vy [-0.3, 0.3], wz [-0.5, 0.5]
	const float Wz = static_cast<float>(FMath::Clamp(YawErr * 0.9, -0.5, 0.5));
	const float Align = static_cast<float>(FMath::Clamp(std::cos(YawErr), 0.0, 1.0));
	const float Vx = static_cast<float>(FMath::Clamp(Dist * 0.45, 0.0, 0.75)) * Align;
	OutCmd[0] = Vx;
	OutCmd[1] = 0.f;
	OutCmd[2] = Wz;
	OutUseWalk = true;
}

void AUniteR1CourtWorld::StepControl()
{
	using namespace UniteContract_unitree_r1_a5;

	if (!bReady || !Sim) return;

	// Snapshot previous transforms for interpolation (R32)
	const int32 NB = Sim->NumBodies();
	for (int32 b = 0; b < NB; ++b)
	{
		PrevBodyPosUE[b] = CurrBodyPosUE[b];
		PrevBodyRotUE[b] = CurrBodyRotUE[b];
	}

	bool bUseWalk = false;
	ComputeTier2Command(CurrentCmd, bUseWalk);

	UPolicyRunner* ActivePolicy = bUseWalk
		? (WalkPolicy ? WalkPolicy.Get() : StandPolicy.Get())
		: (StandPolicy ? StandPolicy.Get() : WalkPolicy.Get());

	if (ActivePolicy && ActivePolicy->IsLoaded())
	{
		Binding.BuildObs(Sim, PrevAction, CurrentCmd, GaitPhase, ObsBuf.GetData());
		if (ActivePolicy->Run(ObsBuf, ActionBuf))
		{
			++PolicySteps;
			for (int32 i = 0; i < kNAction; ++i)
			{
				if (!FMath::IsFinite(ActionBuf[i])) ActionBuf[i] = 0.f;
			}
			Binding.ActionToCtrl(ActionBuf.GetData(), CtrlBuf);
			Sim->SetCtrl(CtrlBuf);
			FMemory::Memcpy(PrevAction, ActionBuf.GetData(), sizeof(PrevAction));

			if (UStreetballShowcaseSubsystem* Showcase = UStreetballShowcaseSubsystem::Get(this))
			{
				Showcase->ReportInferenceMs(static_cast<float>(ActivePolicy->LastInferenceMs));
				Showcase->SetCurriculumStage(bUseWalk ? TEXT("UNITE R1 Walk") : TEXT("UNITE R1 Stand"));
			}
		}
	}
	else
	{
		// Hold nominal defaults when no brain is loaded
		static constexpr float ZeroAct[kNAction] = {};
		Binding.ActionToCtrl(ZeroAct, CtrlBuf);
		Sim->SetCtrl(CtrlBuf);
	}

	// Self-test push at 3.5 s (0.5 m/s lateral impulse, same as r1_guest.py)
	if (bSelfTest && !bSelfTestPushed && SimElapsed >= 3.5)
	{
		bSelfTestPushed = true;
		mjData* D = Sim->GetData();
		D->qvel[Binding.RootVAdr + 1] += 0.5;
	}

	Sim->Step(kDecimation);
	SimElapsed += static_cast<double>(kControlDt);
	GaitPhase = FMath::Fmod(GaitPhase + kControlDt / kGaitPeriodS, 1.0f);

	const bool bFallen = Binding.IsFallen(Sim);
	if (bFallen && !bWasFallen)
	{
		++FallCount;
	}
	bWasFallen = bFallen;

	for (int32 b = 0; b < NB; ++b)
	{
		const FTransform T = Sim->GetBodyTransformUE(b);
		CurrBodyPosUE[b] = T.GetLocation();
		CurrBodyRotUE[b] = T.GetRotation();
	}
}

void AUniteR1CourtWorld::MeasureProxyError(double& OutMaxPosMm, double& OutMaxAngleDeg) const
{
	OutMaxPosMm = 0.0;
	OutMaxAngleDeg = 0.0;
	if (!Sim || !bHasProxyMesh || !ProxyMesh) return;

	for (const FUniteR1BoneLink& L : ProxyLinks)
	{
		const FTransform SimUE = Sim->GetBodyTransformUE(L.BodyId);
		const FQuat TargetRot = SimUE.GetRotation() * L.RotOffset;
		if (const FQuat* DrivenRot = BoneTargets.Rotations.Find(L.BoneIndex))
		{
			const double AngDeg = FMath::RadiansToDegrees(DrivenRot->AngularDistance(TargetRot));
			OutMaxAngleDeg = FMath::Max(OutMaxAngleDeg, AngDeg);
		}
		if (L.bDrivePosition)
		{
			if (const FVector* DrivenPos = BoneTargets.Positions.Find(L.BoneIndex))
			{
				const double PosMm = FVector::Dist(*DrivenPos, SimUE.GetLocation()) * 10.0; // cm -> mm
				OutMaxPosMm = FMath::Max(OutMaxPosMm, PosMm);
			}
		}
	}
}

bool AUniteR1CourtWorld::IsChaosDisabled() const
{
	if (!ProxyMesh) return true;
	if (ProxyMesh->IsSimulatingPhysics()) return false;
	if (const USkeletalMesh* SM = ProxyMesh->GetSkeletalMeshAsset())
	{
		if (const UPhysicsAsset* PA = SM->GetPhysicsAsset())
		{
			for (const USkeletalBodySetup* BS : PA->SkeletalBodySetups)
			{
				if (BS && BS->PhysicsType == PhysType_Simulated)
				{
					return false;
				}
			}
		}
	}
	return true;
}

void AUniteR1CourtWorld::UpdateVisuals(float Alpha)
{
	Alpha = FMath::Clamp(Alpha, 0.f, 1.f);
	if (bHasProxyMesh && ProxyMesh)
	{
		BoneTargets.bValid = true;
		BoneTargets.Rotations.Reset();
		BoneTargets.Positions.Reset();
		for (const FUniteR1BoneLink& L : ProxyLinks)
		{
			const FQuat InterpRot = FQuat::Slerp(PrevBodyRotUE[L.BodyId], CurrBodyRotUE[L.BodyId], Alpha).GetNormalized();
			BoneTargets.Rotations.Add(L.BoneIndex, InterpRot * L.RotOffset);
			if (L.bDrivePosition)
			{
				const FVector InterpPos = FMath::Lerp(PrevBodyPosUE[L.BodyId], CurrBodyPosUE[L.BodyId], Alpha);
				BoneTargets.Positions.Add(L.BoneIndex, InterpPos);
			}
		}
		if (UStreetballAnimInstance* Anim = Cast<UStreetballAnimInstance>(ProxyMesh->GetAnimInstance()))
		{
			Anim->SetBoneTargets(BoneTargets);
		}
	}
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

void AUniteR1CourtWorld::HandleInput()
{
	if (bSelfTest) return;
	UWorld* W = GetWorld();
	APlayerController* PC = W ? UGameplayStatics::GetPlayerController(W, 0) : nullptr;
	if (!PC) return;

	if (PC->WasInputKeyJustPressed(EKeys::One)) { bRoamMode = false; bManualCmd = false; }
	if (PC->WasInputKeyJustPressed(EKeys::Two)) { bRoamMode = true; bManualCmd = false; }
	if (PC->WasInputKeyJustPressed(EKeys::R)) { ResetEpisode(); }
	if (PC->WasInputKeyJustPressed(EKeys::SpaceBar)) { bPaused = !bPaused; }
	if (PC->WasInputKeyJustPressed(EKeys::F2) || PC->WasInputKeyJustPressed(EKeys::C))
	{
		if (Camera) Camera->CycleCameraMode();
	}

	float Vx = 0.f, Vy = 0.f, Wz = 0.f;
	if (PC->IsInputKeyDown(EKeys::W) || PC->IsInputKeyDown(EKeys::Up)) Vx += 0.65f;
	if (PC->IsInputKeyDown(EKeys::S) || PC->IsInputKeyDown(EKeys::Down)) Vx -= 0.35f;
	if (PC->IsInputKeyDown(EKeys::A) || PC->IsInputKeyDown(EKeys::Left)) Wz += 0.45f;
	if (PC->IsInputKeyDown(EKeys::D) || PC->IsInputKeyDown(EKeys::Right)) Wz -= 0.45f;
	if (PC->IsInputKeyDown(EKeys::Q)) Vy += 0.25f;
	if (PC->IsInputKeyDown(EKeys::E)) Vy -= 0.25f;
	bManualCmd = (Vx != 0.f || Vy != 0.f || Wz != 0.f);
	if (bManualCmd)
	{
		CurrentCmd[0] = Vx; CurrentCmd[1] = Vy; CurrentCmd[2] = Wz;
	}
}

void AUniteR1CourtWorld::TickSelfTest()
{
	if (!bSelfTest || !bReady) return;
	double PosMm = 0.0, AngDeg = 0.0;
	MeasureProxyError(PosMm, AngDeg);
	SelfTestMaxPosMm = FMath::Max(SelfTestMaxPosMm, PosMm);
	SelfTestMaxAngDeg = FMath::Max(SelfTestMaxAngDeg, AngDeg);

	if (SimElapsed >= 5.0)
	{
		const bool bLoaded = IsStandLoaded() || IsWalkLoaded();
		UE_LOG(LogStreetball, Log,
			TEXT("[StreetballR1SelfTest] unitree_r1_a5 policy %s, %d policy steps, %d falls, proxy_err=%.4f mm / %.4f deg, chaos_off=%d"),
			bLoaded ? TEXT("loaded") : TEXT("NOT loaded"),
			PolicySteps, FallCount, SelfTestMaxPosMm, SelfTestMaxAngDeg, IsChaosDisabled() ? 1 : 0);
		UE_LOG(LogStreetball, Log, TEXT("[StreetballR1SelfTest] done"));
		UKismetSystemLibrary::QuitGame(GetWorld(), nullptr, EQuitPreference::Quit, true);
	}
}

void AUniteR1CourtWorld::Tick(float DeltaSeconds)
{
	using namespace UniteContract_unitree_r1_a5;

	Super::Tick(DeltaSeconds);
	if (!bReady || !Sim) return;

	HandleInput();
	if (!bPaused)
	{
		const double Dt = FMath::Min(static_cast<double>(DeltaSeconds), 0.1);
		SimAccum += Dt;
		int32 Steps = 0;
		while (SimAccum >= static_cast<double>(kControlDt) && Steps < 5)
		{
			StepControl();
			SimAccum -= static_cast<double>(kControlDt);
			++Steps;
		}
	}
	const float Alpha = bSelfTest ? 1.f : static_cast<float>(SimAccum / static_cast<double>(kControlDt));
	UpdateVisuals(Alpha);

	if (Camera)
	{
		FVector3d Pos;
		double Yaw = 0.0;
		Binding.GetPelvisPoseSim(Sim, Pos, Yaw);
		FBroadcastInputs CamIn;
		CamIn.Time = SimElapsed;
		CamIn.Character = Pos;
		const int32 BallBody = Sim->BodyId(TEXT("ball"));
		if (BallBody >= 0)
		{
			FQuat4d BallQ;
			Sim->GetBodyPosQuatSim(BallBody, CamIn.Ball, BallQ);
		}
		CamIn.State = bRoamMode ? EStreetballState::Roam : EStreetballState::Stand;
		CamIn.Rim[0] = FVector3d(12.425, 0.0, 3.05);
		CamIn.Rim[1] = FVector3d(-12.425, 0.0, 3.05);
		CamIn.HeadingFwd = FVector2d(std::cos(Yaw), std::sin(Yaw));
		Camera->UpdateCamera(CamIn, DeltaSeconds);
	}

	TickSelfTest();
}
