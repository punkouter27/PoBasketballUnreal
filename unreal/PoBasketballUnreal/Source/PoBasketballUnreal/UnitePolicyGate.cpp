#include "UnitePolicyGate.h"
#include "Unite/unitree_r1_a5.gen.h"
#include "UniteSha256.h"
#include "PolicyRunner.h"
#include "PoBasketballUnreal.h"
#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	bool LoadJsonObject(const FString& Path, TSharedPtr<FJsonObject>& OutObj, FString& OutErr)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Path))
		{
			OutErr = FString::Printf(TEXT("cannot read %s"), *Path);
			return false;
		}
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), OutObj) || !OutObj.IsValid())
		{
			OutErr = FString::Printf(TEXT("invalid JSON in %s"), *Path);
			return false;
		}
		return true;
	}

	FString ShortHash(const FString& H)
	{
		return H.Len() > 16 ? H.Left(16) : (H.IsEmpty() ? TEXT("<missing>") : H);
	}
}

bool FUnitePolicyGate::VerifyLock(const FString& LockPath, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	TSharedPtr<FJsonObject> Lock;
	if (!LoadJsonObject(LockPath, Lock, OutError))
	{
		return false;
	}
	const TArray<TSharedPtr<FJsonValue>>* Creatures = nullptr;
	if (!Lock->TryGetArrayField(TEXT("creatures"), Creatures) || !Creatures)
	{
		OutError = TEXT("contracts.lock.json has no creatures array");
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Val : *Creatures)
	{
		const TSharedPtr<FJsonObject> C = Val.IsValid() ? Val->AsObject() : nullptr;
		if (!C.IsValid()) continue;
		FString Id;
		if (!C->TryGetStringField(TEXT("id"), Id) || Id != ANSI_TO_TCHAR(kCreature)) continue;

		int32 Ver = 0;
		C->TryGetNumberField(TEXT("contract_version"), Ver);
		if (Ver != kContractVersion)
		{
			OutError = FString::Printf(TEXT("lock contract_version=%d != compiled %d"), Ver, kContractVersion);
			return false;
		}
		int32 NObs = 0, NAct = 0;
		C->TryGetNumberField(TEXT("n_obs"), NObs);
		C->TryGetNumberField(TEXT("n_action"), NAct);
		if (NObs != kNObs || NAct != kNAction)
		{
			OutError = FString::Printf(TEXT("lock io %d->%d != compiled %d->%d"), NObs, NAct, kNObs, kNAction);
			return false;
		}
		FString Mj;
		C->TryGetStringField(TEXT("mujoco"), Mj);
		if (Mj != ANSI_TO_TCHAR(kMujocoVersion))
		{
			OutError = FString::Printf(TEXT("lock mujoco=%s != compiled %s"), *Mj, ANSI_TO_TCHAR(kMujocoVersion));
			return false;
		}
		const TSharedPtr<FJsonObject>* Hashes = nullptr;
		if (!C->TryGetObjectField(TEXT("hashes"), Hashes) || !Hashes || !Hashes->IsValid())
		{
			OutError = TEXT("lock creature entry missing hashes object");
			return false;
		}
		FString IFace, Morph, Phys;
		(*Hashes)->TryGetStringField(TEXT("interface_sha256"), IFace);
		(*Hashes)->TryGetStringField(TEXT("morphology_sha256"), Morph);
		(*Hashes)->TryGetStringField(TEXT("physics_sha256"), Phys);
		if (!VerifySidecarHashes(TCHAR_TO_ANSI(*IFace), TCHAR_TO_ANSI(*Morph), TCHAR_TO_ANSI(*Phys)))
		{
			OutError = FString::Printf(
				TEXT("lock hashes differ from compiled header (iface=%s morph=%s phys=%s)"),
				*ShortHash(IFace), *ShortHash(Morph), *ShortHash(Phys));
			return false;
		}
		return true;
	}
	OutError = FString::Printf(TEXT("creature %s not found in %s"), ANSI_TO_TCHAR(kCreature), *LockPath);
	return false;
}

bool FUnitePolicyGate::Verify(const FString& OnnxPath, const FString& LockPath, bool bAllowDev,
                              FUnitePolicyInfo& OutInfo, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	OutInfo = FUnitePolicyInfo();
	auto Refuse = [&](const FString& Reason) -> bool
	{
		OutError = Reason;
		UE_LOG(LogStreetball, Error,
			TEXT("policy incompatible, refused %s: %s | sidecar iface=%s morph=%s phys=%s | contract iface=%s morph=%s phys=%s"),
			*OnnxPath, *Reason,
			*ShortHash(OutInfo.InterfaceSha256), *ShortHash(OutInfo.MorphologySha256), *ShortHash(OutInfo.PhysicsSha256),
			*ShortHash(ANSI_TO_TCHAR(kInterfaceSha256)), *ShortHash(ANSI_TO_TCHAR(kMorphologySha256)), *ShortHash(ANSI_TO_TCHAR(kPhysicsSha256)));
		return false;
	};

	if (!VerifyLock(LockPath, OutError))
	{
		return Refuse(FString::Printf(TEXT("lock check failed: %s"), *OutError));
	}
	if (!FPaths::FileExists(OnnxPath))
	{
		return Refuse(TEXT("onnx file does not exist"));
	}

	const FString SidecarPath = FPaths::ChangeExtension(OnnxPath, TEXT("json"));
	TSharedPtr<FJsonObject> Sc;
	if (!LoadJsonObject(SidecarPath, Sc, OutError))
	{
		return Refuse(FString::Printf(TEXT("missing or invalid sidecar (%s)"), *OutError));
	}

	Sc->TryGetStringField(TEXT("policy_name"), OutInfo.PolicyName);
	Sc->TryGetStringField(TEXT("creature"), OutInfo.Creature);
	Sc->TryGetStringField(TEXT("skill"), OutInfo.Skill);
	Sc->TryGetStringField(TEXT("tier"), OutInfo.Tier);
	Sc->TryGetStringField(TEXT("mujoco"), OutInfo.MujocoVersion);
	Sc->TryGetStringField(TEXT("interface_sha256"), OutInfo.InterfaceSha256);
	Sc->TryGetStringField(TEXT("morphology_sha256"), OutInfo.MorphologySha256);
	Sc->TryGetStringField(TEXT("physics_sha256"), OutInfo.PhysicsSha256);
	Sc->TryGetStringField(TEXT("policy_sha256"), OutInfo.PolicySha256);
	Sc->TryGetBoolField(TEXT("portable"), OutInfo.bPortable);

	double VerNum = 0.0;
	if (Sc->TryGetNumberField(TEXT("contract_version"), VerNum))
	{
		OutInfo.ContractVersion = FMath::RoundToInt(VerNum);
	}
	else
	{
		OutInfo.ContractVersion = 1; // R46: missing contract_version defaults to v1 and must be refused on v3
	}
	if (OutInfo.ContractVersion != kContractVersion)
	{
		return Refuse(FString::Printf(TEXT("contract_version %d != %d (R46)"), OutInfo.ContractVersion, kContractVersion));
	}
	if (OutInfo.Creature != ANSI_TO_TCHAR(kCreature))
	{
		return Refuse(FString::Printf(TEXT("creature '%s' != '%s'"), *OutInfo.Creature, ANSI_TO_TCHAR(kCreature)));
	}
	if (OutInfo.MujocoVersion != ANSI_TO_TCHAR(kMujocoVersion))
	{
		return Refuse(FString::Printf(TEXT("mujoco '%s' != '%s' (R17)"), *OutInfo.MujocoVersion, ANSI_TO_TCHAR(kMujocoVersion)));
	}
	int32 NObs = 0, NAct = 0;
	Sc->TryGetNumberField(TEXT("n_obs"), NObs);
	Sc->TryGetNumberField(TEXT("n_action"), NAct);
	if (NObs != kNObs || NAct != kNAction)
	{
		return Refuse(FString::Printf(TEXT("shape %d->%d != %d->%d"), NObs, NAct, kNObs, kNAction));
	}
	if (!VerifySidecarHashes(
			TCHAR_TO_ANSI(*OutInfo.InterfaceSha256),
			TCHAR_TO_ANSI(*OutInfo.MorphologySha256),
			TCHAR_TO_ANSI(*OutInfo.PhysicsSha256)))
	{
		return Refuse(TEXT("contract hash mismatch (R14)"));
	}
	FString ActualOnnxHash;
	if (!UniteSha256::HashFileHex(OnnxPath, ActualOnnxHash))
	{
		return Refuse(TEXT("cannot hash onnx bytes"));
	}
	if (!ActualOnnxHash.Equals(OutInfo.PolicySha256, ESearchCase::IgnoreCase))
	{
		return Refuse(FString::Printf(TEXT("policy_sha256 mismatch (file=%s sidecar=%s)"),
			*ShortHash(ActualOnnxHash), *ShortHash(OutInfo.PolicySha256)));
	}

	FString CardHash;
	if (Sc->TryGetStringField(TEXT("training_card_sha256"), CardHash) && !CardHash.IsEmpty())
	{
		const FString CardPath = FPaths::ChangeExtension(OnnxPath, TEXT("training.json"));
		FString ActualCardHash;
		if (!UniteSha256::HashFileHex(CardPath, ActualCardHash))
		{
			return Refuse(TEXT("training_card_sha256 set but training.json missing"));
		}
		if (!ActualCardHash.Equals(CardHash, ESearchCase::IgnoreCase))
		{
			return Refuse(TEXT("training_card_sha256 mismatch"));
		}
	}

	if (!OutInfo.bPortable)
	{
		if (!bAllowDev)
		{
			return Refuse(TEXT("portable=false (R41 requires portable=true; pass -StreetballUniteAllowDev for test-only)"));
		}
		OutInfo.bTestOnly = true;
	}

	return true;
}

bool FUnitePolicyGate::Load(UObject* Outer, const FString& OnnxPath, const FString& LockPath, bool bAllowDev,
                            UPolicyRunner*& OutRunner, FUnitePolicyInfo& OutInfo, FString& OutError)
{
	using namespace UniteContract_unitree_r1_a5;

	OutRunner = nullptr;
	if (!Verify(OnnxPath, LockPath, bAllowDev, OutInfo, OutError))
	{
		return false;
	}
	UPolicyRunner* Runner = NewObject<UPolicyRunner>(Outer);
	if (!Runner->LoadOnnx(OnnxPath, kNObs, kNAction, TEXT("NNERuntimeORTCpu")))
	{
		OutError = FString::Printf(TEXT("NNERuntimeORTCpu failed to load %s"), *OnnxPath);
		UE_LOG(LogStreetball, Error, TEXT("policy incompatible, refused %s: %s"), *OnnxPath, *OutError);
		return false;
	}
	Runner->Level = OutInfo.Skill.IsEmpty() ? OutInfo.PolicyName : OutInfo.Skill;
	OutRunner = Runner;
	UE_LOG(LogStreetball, Log, TEXT("UNITE R1 policy loaded: %s (skill=%s tier=%s portable=%s test_only=%s)"),
		*OnnxPath, *OutInfo.Skill, *OutInfo.Tier,
		OutInfo.bPortable ? TEXT("true") : TEXT("false"),
		OutInfo.bTestOnly ? TEXT("true") : TEXT("false"));
	return true;
}

bool FUnitePolicyGate::VerifyForCreature(const FString& CreatureId, const FString& OnnxPath, const FString& LockPath,
                                         bool bAllowDev, FUnitePolicyInfo& OutInfo, int32& OutNObs, int32& OutNAction,
                                         FString& OutError)
{
	OutInfo = FUnitePolicyInfo();
	OutNObs = 0;
	OutNAction = 0;

	auto Refuse = [&](const FString& Reason) -> bool
	{
		OutError = Reason;
		UE_LOG(LogStreetball, Error, TEXT("policy incompatible, refused %s (%s): %s"), *OnnxPath, *CreatureId, *Reason);
		return false;
	};

	TSharedPtr<FJsonObject> Lock;
	if (!LoadJsonObject(LockPath, Lock, OutError))
	{
		return Refuse(FString::Printf(TEXT("lock check failed: %s"), *OutError));
	}
	const TArray<TSharedPtr<FJsonValue>>* Creatures = nullptr;
	if (!Lock->TryGetArrayField(TEXT("creatures"), Creatures) || !Creatures)
	{
		return Refuse(TEXT("contracts.lock.json has no creatures array"));
	}

	TSharedPtr<FJsonObject> LockEntry;
	for (const TSharedPtr<FJsonValue>& Val : *Creatures)
	{
		const TSharedPtr<FJsonObject> C = Val.IsValid() ? Val->AsObject() : nullptr;
		FString Id;
		if (C.IsValid() && C->TryGetStringField(TEXT("id"), Id) && Id == CreatureId)
		{
			LockEntry = C;
			break;
		}
	}
	if (!LockEntry.IsValid())
	{
		return Refuse(FString::Printf(TEXT("creature '%s' not found in %s"), *CreatureId, *LockPath));
	}

	int32 LockVer = 0, LockNObs = 0, LockNAct = 0;
	FString LockMj;
	LockEntry->TryGetNumberField(TEXT("contract_version"), LockVer);
	LockEntry->TryGetNumberField(TEXT("n_obs"), LockNObs);
	LockEntry->TryGetNumberField(TEXT("n_action"), LockNAct);
	LockEntry->TryGetStringField(TEXT("mujoco"), LockMj);
	const TSharedPtr<FJsonObject>* LockHashes = nullptr;
	if (!LockEntry->TryGetObjectField(TEXT("hashes"), LockHashes) || !LockHashes || !LockHashes->IsValid())
	{
		return Refuse(TEXT("lock creature entry missing hashes"));
	}
	FString LockIface, LockMorph, LockPhys;
	(*LockHashes)->TryGetStringField(TEXT("interface_sha256"), LockIface);
	(*LockHashes)->TryGetStringField(TEXT("morphology_sha256"), LockMorph);
	(*LockHashes)->TryGetStringField(TEXT("physics_sha256"), LockPhys);

	if (LockVer != 3)
	{
		return Refuse(FString::Printf(TEXT("lock contract_version %d != 3 (R46)"), LockVer));
	}
	if (LockMj != TEXT("4.1.0"))
	{
		return Refuse(FString::Printf(TEXT("lock mujoco '%s' != '4.1.0' (R17)"), *LockMj));
	}
	if (!FPaths::FileExists(OnnxPath))
	{
		return Refuse(TEXT("onnx file does not exist"));
	}

	const FString SidecarPath = FPaths::ChangeExtension(OnnxPath, TEXT("json"));
	TSharedPtr<FJsonObject> Sc;
	if (!LoadJsonObject(SidecarPath, Sc, OutError))
	{
		return Refuse(FString::Printf(TEXT("missing or invalid sidecar (%s)"), *OutError));
	}

	Sc->TryGetStringField(TEXT("policy_name"), OutInfo.PolicyName);
	Sc->TryGetStringField(TEXT("creature"), OutInfo.Creature);
	Sc->TryGetStringField(TEXT("skill"), OutInfo.Skill);
	Sc->TryGetStringField(TEXT("tier"), OutInfo.Tier);
	Sc->TryGetStringField(TEXT("mujoco"), OutInfo.MujocoVersion);
	Sc->TryGetStringField(TEXT("interface_sha256"), OutInfo.InterfaceSha256);
	Sc->TryGetStringField(TEXT("morphology_sha256"), OutInfo.MorphologySha256);
	Sc->TryGetStringField(TEXT("physics_sha256"), OutInfo.PhysicsSha256);
	Sc->TryGetStringField(TEXT("policy_sha256"), OutInfo.PolicySha256);
	Sc->TryGetBoolField(TEXT("portable"), OutInfo.bPortable);

	double VerNum = 0.0;
	OutInfo.ContractVersion = Sc->TryGetNumberField(TEXT("contract_version"), VerNum) ? FMath::RoundToInt(VerNum) : 1;
	if (OutInfo.ContractVersion != LockVer)
	{
		return Refuse(FString::Printf(TEXT("contract_version %d != %d (R46)"), OutInfo.ContractVersion, LockVer));
	}
	if (OutInfo.Creature != CreatureId)
	{
		return Refuse(FString::Printf(TEXT("creature '%s' != '%s'"), *OutInfo.Creature, *CreatureId));
	}
	if (OutInfo.MujocoVersion != LockMj)
	{
		return Refuse(FString::Printf(TEXT("mujoco '%s' != '%s' (R17)"), *OutInfo.MujocoVersion, *LockMj));
	}
	int32 ScObs = 0, ScAct = 0;
	Sc->TryGetNumberField(TEXT("n_obs"), ScObs);
	Sc->TryGetNumberField(TEXT("n_action"), ScAct);
	if (ScObs != LockNObs || ScAct != LockNAct)
	{
		return Refuse(FString::Printf(TEXT("shape %d->%d != lock %d->%d"), ScObs, ScAct, LockNObs, LockNAct));
	}
	if (!OutInfo.InterfaceSha256.Equals(LockIface, ESearchCase::IgnoreCase)
		|| !OutInfo.MorphologySha256.Equals(LockMorph, ESearchCase::IgnoreCase)
		|| !OutInfo.PhysicsSha256.Equals(LockPhys, ESearchCase::IgnoreCase))
	{
		return Refuse(TEXT("contract hash mismatch vs lock (R14)"));
	}

	FString ActualOnnxHash;
	if (!UniteSha256::HashFileHex(OnnxPath, ActualOnnxHash))
	{
		return Refuse(TEXT("cannot hash onnx bytes"));
	}
	if (!ActualOnnxHash.Equals(OutInfo.PolicySha256, ESearchCase::IgnoreCase))
	{
		return Refuse(FString::Printf(TEXT("policy_sha256 mismatch (file=%s sidecar=%s)"),
			*ShortHash(ActualOnnxHash), *ShortHash(OutInfo.PolicySha256)));
	}

	FString CardHash;
	if (Sc->TryGetStringField(TEXT("training_card_sha256"), CardHash) && !CardHash.IsEmpty())
	{
		const FString CardPath = FPaths::ChangeExtension(OnnxPath, TEXT("training.json"));
		FString ActualCardHash;
		if (!UniteSha256::HashFileHex(CardPath, ActualCardHash) || !ActualCardHash.Equals(CardHash, ESearchCase::IgnoreCase))
		{
			return Refuse(TEXT("training_card_sha256 mismatch or missing training.json"));
		}
	}

	if (!OutInfo.bPortable)
	{
		if (!bAllowDev)
		{
			return Refuse(TEXT("portable=false (R41 requires portable=true; pass -StreetballUniteAllowDev for test-only)"));
		}
		OutInfo.bTestOnly = true;
	}

	OutNObs = LockNObs;
	OutNAction = LockNAct;
	return true;
}

bool FUnitePolicyGate::LoadForCreature(UObject* Outer, const FString& CreatureId, const FString& OnnxPath,
                                       const FString& LockPath, bool bAllowDev, UPolicyRunner*& OutRunner,
                                       FUnitePolicyInfo& OutInfo, FString& OutError)
{
	OutRunner = nullptr;
	int32 NObs = 0, NAct = 0;
	if (!VerifyForCreature(CreatureId, OnnxPath, LockPath, bAllowDev, OutInfo, NObs, NAct, OutError))
	{
		return false;
	}
	UPolicyRunner* Runner = NewObject<UPolicyRunner>(Outer);
	if (!Runner->LoadOnnx(OnnxPath, NObs, NAct, TEXT("NNERuntimeORTCpu")))
	{
		OutError = FString::Printf(TEXT("NNERuntimeORTCpu failed to load %s"), *OnnxPath);
		UE_LOG(LogStreetball, Error, TEXT("policy incompatible, refused %s: %s"), *OnnxPath, *OutError);
		return false;
	}
	Runner->Level = OutInfo.Skill.IsEmpty() ? OutInfo.PolicyName : OutInfo.Skill;
	OutRunner = Runner;
	UE_LOG(LogStreetball, Log, TEXT("UNITE creature '%s' policy loaded: %s (%d->%d, skill=%s tier=%s portable=%s test_only=%s)"),
		*CreatureId, *OnnxPath, NObs, NAct, *OutInfo.Skill, *OutInfo.Tier,
		OutInfo.bPortable ? TEXT("true") : TEXT("false"),
		OutInfo.bTestOnly ? TEXT("true") : TEXT("false"));
	return true;
}
