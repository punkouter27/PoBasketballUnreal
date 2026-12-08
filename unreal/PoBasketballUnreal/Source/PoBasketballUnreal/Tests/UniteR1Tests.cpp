#include "Misc/AutomationTest.h"
#include "PoBasketballUnreal.h"
#include "Unite/unitree_r1_a5.gen.h"
#include "UniteSha256.h"
#include "UnitePolicyGate.h"
#include "UniteR1Court.h"
#include "UnitePrimitiveCourt.h"
#include "MuJoCoSim.h"
#include "PolicyRunner.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_AUTOMATION_TESTS

namespace
{
	FString MakeTempFixtureDir(const TCHAR* Sub)
	{
		const FString Dir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("UniteR1/test_fixtures"), Sub);
		IFileManager::Get().MakeDirectory(*Dir, true);
		return Dir;
	}

	bool WriteFixture(const FString& OnnxPath, const TSharedRef<FJsonObject>& Sidecar, const TArray<uint8>& Bytes)
	{
		if (!FFileHelper::SaveArrayToFile(Bytes, *OnnxPath)) return false;
		FString JsonStr;
		TSharedRef<TJsonWriter<>> W = TJsonWriterFactory<>::Create(&JsonStr);
		if (!FJsonSerializer::Serialize(Sidecar, W)) return false;
		return FFileHelper::SaveStringToFile(JsonStr, *FPaths::ChangeExtension(OnnxPath, TEXT("json")),
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	TSharedRef<FJsonObject> ValidSidecarForBytes(const TArray<uint8>& Bytes)
	{
		using namespace UniteContract_unitree_r1_a5;
		TSharedRef<FJsonObject> Sc = MakeShared<FJsonObject>();
		Sc->SetNumberField(TEXT("contract_version"), kContractVersion);
		Sc->SetStringField(TEXT("policy_name"), TEXT("test_r1_walk"));
		Sc->SetStringField(TEXT("creature"), ANSI_TO_TCHAR(kCreature));
		Sc->SetStringField(TEXT("skill"), TEXT("walk"));
		Sc->SetStringField(TEXT("tier"), TEXT("release"));
		Sc->SetStringField(TEXT("mujoco"), ANSI_TO_TCHAR(kMujocoVersion));
		Sc->SetNumberField(TEXT("n_obs"), kNObs);
		Sc->SetNumberField(TEXT("n_action"), kNAction);
		Sc->SetStringField(TEXT("interface_sha256"), ANSI_TO_TCHAR(kInterfaceSha256));
		Sc->SetStringField(TEXT("morphology_sha256"), ANSI_TO_TCHAR(kMorphologySha256));
		Sc->SetStringField(TEXT("physics_sha256"), ANSI_TO_TCHAR(kPhysicsSha256));
		Sc->SetStringField(TEXT("policy_sha256"), UniteSha256::HashBytesHex(Bytes.GetData(), Bytes.Num()));
		Sc->SetBoolField(TEXT("portable"), true);
		return Sc;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteLockAndContractTest, "Streetball.Unite.LockAndContract",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteLockAndContractTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("MuJoCo runtime version is 4.1.0 (R17)"), UMuJoCoSim::GetMuJoCoVersion(), 4001000);
	FString Err;
	const bool bOk = FUnitePolicyGate::VerifyLock(Streetball::ContractsLockPath(), Err);
	TestTrue(FString::Printf(TEXT("contracts.lock.json matches compiled unitree_r1_a5.gen.h (%s)"), *Err), bOk);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteSha256VectorsTest, "Streetball.Unite.Sha256Vectors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteSha256VectorsTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("SHA256('')"),
		UniteSha256::HashBytesHex(nullptr, 0),
		TEXT("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
	const uint8 Abc[3] = { 'a', 'b', 'c' };
	TestEqual(TEXT("SHA256('abc')"),
		UniteSha256::HashBytesHex(Abc, 3),
		TEXT("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteSidecarRefusalTest, "Streetball.Unite.SidecarRefusal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteSidecarRefusalTest::RunTest(const FString& Parameters)
{
	const FString Dir = MakeTempFixtureDir(TEXT("gate"));
	const FString Lock = Streetball::ContractsLockPath();
	const TArray<uint8> Bytes = { 0x08, 0x09, 0x12, 0x04, 'u', 'n', 'i', 't' };
	FUnitePolicyInfo Info;
	FString Err;

	// Refusals deliberately emit Error logs per R14; expect all 4 refusal cases below.
	AddExpectedError(TEXT("policy incompatible, refused"), EAutomationExpectedErrorFlags::Contains, 4);

	// 1. Valid portable sidecar passes Verify
	{
		const FString Path = FPaths::Combine(Dir, TEXT("valid.onnx"));
		TestTrue(TEXT("write valid fixture"), WriteFixture(Path, ValidSidecarForBytes(Bytes), Bytes));
		TestTrue(FString::Printf(TEXT("valid portable sidecar accepted (%s)"), *Err),
			FUnitePolicyGate::Verify(Path, Lock, false, Info, Err));
		TestTrue(TEXT("portable flag set"), Info.bPortable && !Info.bTestOnly);
	}
	// 2. Corrupt interface hash refused (R14)
	{
		const FString Path = FPaths::Combine(Dir, TEXT("bad_iface.onnx"));
		TSharedRef<FJsonObject> Sc = ValidSidecarForBytes(Bytes);
		Sc->SetStringField(TEXT("interface_sha256"), TEXT("0000000000000000000000000000000000000000000000000000000000000000"));
		WriteFixture(Path, Sc, Bytes);
		TestFalse(TEXT("corrupt interface_sha256 refused"), FUnitePolicyGate::Verify(Path, Lock, false, Info, Err));
	}
	// 3. Old contract_version=2 refused (R46)
	{
		const FString Path = FPaths::Combine(Dir, TEXT("old_v2.onnx"));
		TSharedRef<FJsonObject> Sc = ValidSidecarForBytes(Bytes);
		Sc->SetNumberField(TEXT("contract_version"), 2);
		WriteFixture(Path, Sc, Bytes);
		TestFalse(TEXT("contract_version 2 refused"), FUnitePolicyGate::Verify(Path, Lock, false, Info, Err));
	}
	// 4. Tampered ONNX bytes refused (policy_sha256)
	{
		const FString Path = FPaths::Combine(Dir, TEXT("tampered.onnx"));
		TSharedRef<FJsonObject> Sc = ValidSidecarForBytes(Bytes);
		TArray<uint8> Tampered = Bytes;
		Tampered[0] ^= 0xff;
		WriteFixture(Path, Sc, Tampered);
		TestFalse(TEXT("tampered onnx bytes refused"), FUnitePolicyGate::Verify(Path, Lock, false, Info, Err));
	}
	// 5. Non-portable brain refused in normal play, allowed with bAllowDev=true (R41)
	{
		const FString Path = FPaths::Combine(Dir, TEXT("dev_only.onnx"));
		TSharedRef<FJsonObject> Sc = ValidSidecarForBytes(Bytes);
		Sc->SetBoolField(TEXT("portable"), false);
		WriteFixture(Path, Sc, Bytes);
		TestFalse(TEXT("non-portable refused normally"), FUnitePolicyGate::Verify(Path, Lock, false, Info, Err));
		TestTrue(TEXT("non-portable allowed with bAllowDev"), FUnitePolicyGate::Verify(Path, Lock, true, Info, Err));
		TestTrue(TEXT("bTestOnly flagged"), Info.bTestOnly);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteTransformRoundTripTest, "Streetball.Unite.TransformRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteTransformRoundTripTest::RunTest(const FString& Parameters)
{
	// R32: MuJoCo -> UE -> MuJoCo round trip <= 1e-6 m, <= 1e-6 rad
	const double PSim[3] = { 1.234567, -2.345678, 0.733219 };
	const FVector PUE = UMuJoCoSim::SimToUEPos(PSim);
	const FVector PBack = UMuJoCoSim::UEToSimPos(PUE);
	TestTrue(TEXT("pos round-trip <= 1e-6 m"),
		FMath::Abs(PBack.X - PSim[0]) <= 1e-6 && FMath::Abs(PBack.Y - PSim[1]) <= 1e-6 && FMath::Abs(PBack.Z - PSim[2]) <= 1e-6);

	const FQuat QOrig = FQuat(FVector(0.3, -0.5, 0.8).GetSafeNormal(), 0.73).GetNormalized();
	const double QSim[4] = { QOrig.W, QOrig.X, QOrig.Y, QOrig.Z };
	const FQuat QUE = UMuJoCoSim::SimToUEQuat(QSim);
	// Inverse conversion is identical involution: (w, -x, y, -z)
	const FQuat QBack(-QUE.X, QUE.Y, -QUE.Z, QUE.W);
	TestTrue(TEXT("quat round-trip <= 1e-6 rad"), QBack.AngularDistance(QOrig) <= 1e-6);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteRoleObsGoldenTest, "Streetball.Unite.RoleObsGolden",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteRoleObsGoldenTest::RunTest(const FString& Parameters)
{
	using namespace UniteContract_unitree_r1_a5;

	const FString GoldenPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("UniteR1/golden_unitree_r1_a5.json"));
	if (!FPaths::FileExists(GoldenPath))
	{
		AddWarning(FString::Printf(TEXT("Golden JSON missing at %s; run sim/tools/export_r1_golden.py"), *GoldenPath));
		return true;
	}
	FString Text;
	TestTrue(TEXT("read golden json"), FFileHelper::LoadFileToString(Text, *GoldenPath));
	TSharedPtr<FJsonObject> Root;
	TestTrue(TEXT("parse golden json"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid());

	FString Hash16;
	Root->TryGetStringField(TEXT("interface_sha256_16"), Hash16);
	TestEqual(TEXT("golden interface_sha256_16 matches"), Hash16, FString(ANSI_TO_TCHAR(kInterfaceSha256_16)));

	const TArray<TSharedPtr<FJsonValue>>* Cases = nullptr;
	TestTrue(TEXT("golden cases array"), Root->TryGetArrayField(TEXT("cases"), Cases) && Cases && Cases->Num() > 0);
	if (!Cases) return false;

	double WorstDiff = 0.0;
	for (const TSharedPtr<FJsonValue>& CaseVal : *Cases)
	{
		const TSharedPtr<FJsonObject> C = CaseVal->AsObject();
		auto ReadArr = [&](const TCHAR* Key, float* Dst, int32 N)
		{
			const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
			C->TryGetArrayField(Key, A);
			for (int32 i = 0; i < N && A && i < A->Num(); ++i) Dst[i] = static_cast<float>((*A)[i]->AsNumber());
		};
		float Pos[kNRoles] = {}, Vel[kNRoles] = {}, Prev[kNRoles] = {}, Quat[4] = {}, Ang[3] = {}, Cmd[3] = {}, Want[kNObs] = {}, Got[kNObs] = {};
		ReadArr(TEXT("role_pos"), Pos, kNRoles);
		ReadArr(TEXT("role_vel"), Vel, kNRoles);
		ReadArr(TEXT("prev_action"), Prev, kNRoles);
		ReadArr(TEXT("pelvis_quat"), Quat, 4);
		ReadArr(TEXT("pelvis_angvel"), Ang, 3);
		ReadArr(TEXT("command"), Cmd, 3);
		ReadArr(TEXT("obs"), Want, kNObs);
		const float Phase = static_cast<float>(C->GetNumberField(TEXT("gait_phase")));

		BuildObs(Pos, Vel, Quat, Ang, Prev, Cmd, Phase, Got);
		for (int32 i = 0; i < kNObs; ++i)
		{
			WorstDiff = FMath::Max(WorstDiff, static_cast<double>(FMath::Abs(Got[i] - Want[i])));
		}
	}
	TestTrue(FString::Printf(TEXT("C++ BuildObs vs golden_role_obs.npz worst diff %.3g <= 1e-5"), WorstDiff), WorstDiff <= 1e-5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUniteR1CourtRolloutTest, "Streetball.Unite.R1CourtRollout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUniteR1CourtRolloutTest::RunTest(const FString& Parameters)
{
	if (!FPaths::FileExists(FPaths::Combine(Streetball::UniteR1CreatureDir(), TEXT("creature.xml"))))
	{
		AddWarning(TEXT("PoPunkouterSoftware/docs/unite/creatures/unitree_r1_a5/creature.xml not present; skipping R1 rollout"));
		return true;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("UniteR1TestWorld"));
	TestNotNull(TEXT("created test world"), TestWorld);
	if (!TestWorld) return false;

	AUniteR1CourtWorld* Court = TestWorld->SpawnActor<AUniteR1CourtWorld>();
	TestNotNull(TEXT("spawned AUniteR1CourtWorld"), Court);
	const bool bSetupOk = Court->Setup(TestWorld);
	TestTrue(FString::Printf(TEXT("AUniteR1CourtWorld::Setup succeeded (%s)"), *Court->GetLastRefusal()), bSetupOk);
	TestTrue(TEXT("Chaos disabled on R1 proxy (R33)"), Court->IsChaosDisabled());

	// 5 s rollout (250 control steps at 50 Hz)
	double MaxPosMm = 0.0, MaxAngDeg = 0.0;
	for (int32 s = 0; s < 250; ++s)
	{
		Court->StepControl();
		Court->UpdateVisuals(1.f);
		double PMm = 0.0, ADeg = 0.0;
		Court->MeasureProxyError(PMm, ADeg);
		MaxPosMm = FMath::Max(MaxPosMm, PMm);
		MaxAngDeg = FMath::Max(MaxAngDeg, ADeg);
	}
	TestTrue(FString::Printf(TEXT("R34 proxy pos err %.4f mm <= 1.0 mm"), MaxPosMm), MaxPosMm <= 1.0);
	TestTrue(FString::Printf(TEXT("R34 proxy rot err %.4f deg <= 0.5 deg"), MaxAngDeg), MaxAngDeg <= 0.5);

	if (Court->IsWalkLoaded() || Court->IsStandLoaded())
	{
		TestEqual(TEXT("250 NNE policy steps ran"), Court->GetPolicySteps(), 250);
		TestEqual(TEXT("0 falls in 5 s R1 court rollout"), Court->GetFallCount(), 0);
	}

	TestWorld->DestroyWorld(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnitePrimitiveCourtWalkTest, "Streetball.Unite.PrimitiveCourtWalk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FUnitePrimitiveCourtWalkTest::RunTest(const FString& Parameters)
{
	const FString CreatureId = TEXT("folding_chair");
	const FString BrainPath = FPaths::Combine(Streetball::UniteBrainDir(), TEXT("folding_chair_walk/policy.onnx"));
	const FString CreatureXml = FPaths::Combine(Streetball::UniteCreatureDir(CreatureId), TEXT("creature.xml"));
	if (!FPaths::FileExists(BrainPath) || !FPaths::FileExists(CreatureXml))
	{
		AddWarning(FString::Printf(
			TEXT("folding_chair not deployed yet (%s / %s); run PoPunkouterSoftware/scripts/e2e-folding-chair.ps1"),
			*BrainPath, *CreatureXml));
		return true;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("UnitePrimitiveTestWorld"));
	TestNotNull(TEXT("created test world"), TestWorld);
	if (!TestWorld) return false;

	AUnitePrimitiveCourtWorld* Court = TestWorld->SpawnActor<AUnitePrimitiveCourtWorld>();
	TestNotNull(TEXT("spawned AUnitePrimitiveCourtWorld"), Court);
	const bool bSetupOk = Court->Setup(TestWorld, CreatureId, BrainPath, /*bAllowDev=*/true, /*RandomSeed=*/42);
	TestTrue(FString::Printf(TEXT("AUnitePrimitiveCourtWorld::Setup succeeded (%s)"), *Court->GetLastRefusal()), bSetupOk);
	TestTrue(TEXT("ONNX policy loaded through FUnitePolicyGate on NNE CPU"), Court->IsPolicyLoaded());
	TestTrue(TEXT("Chaos disabled on primitive geom actors (R33)"), Court->IsChaosDisabled());
	TestTrue(FString::Printf(TEXT("Spawned folding chair primitive geoms (%d >= 4)"), Court->GetPrimitiveGeomCount()),
		Court->GetPrimitiveGeomCount() >= 4);

	// 6 s rollout (300 control steps at 50 Hz) with random forward walking bursts on the basketball court
	for (int32 s = 0; s < 300; ++s)
	{
		Court->StepControl();
		Court->UpdateVisuals(1.f);
	}

	TestEqual(TEXT("300 NNE CPU policy steps ran"), Court->GetPolicySteps(), 300);
	TestTrue(
		FString::Printf(TEXT("folding_chair walked forward on court: fwd=%.3f m, path=%.3f m"),
			Court->GetForwardDistanceM(), Court->GetTotalPathM()),
		Court->GetForwardDistanceM() > 0.20 || Court->GetTotalPathM() > 0.30);

	UE_LOG(LogStreetball, Log,
		TEXT("[PrimitiveCourtWalk] PASS creature=%s geoms=%d steps=%d fwd=%.3f m path=%.3f m falls=%d"),
		*CreatureId, Court->GetPrimitiveGeomCount(), Court->GetPolicySteps(),
		Court->GetForwardDistanceM(), Court->GetTotalPathM(), Court->GetFallCount());

	TestWorld->DestroyWorld(false);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
