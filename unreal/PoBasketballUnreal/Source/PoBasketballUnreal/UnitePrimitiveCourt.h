#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "UnitePolicyGate.h"
#include "UnitePrimitiveCourt.generated.h"

class UMuJoCoSim;
class UPolicyRunner;
class ABroadcastCamera;
class AStreetballGeomActor;
class USceneComponent;

/** Dynamic contract specification loaded at runtime from PoPunkouterSoftware/docs/unite/creatures/<id>/contract.json. */
struct POBASKETBALLUNREAL_API FUniteDynamicContract
{
	struct FSlot
	{
		int32 Start = 0;
		int32 Size = 0;
		float Scale = 1.f;
	};

	struct FRoleJoint
	{
		FString JointName;
		FString ActuatorName;
		float DefaultQ = 0.f;
		float ActionScale = 0.25f;
		float SoftLo = -3.14159265f;
		float SoftHi = 3.14159265f;
		uint8 Mask = 0;
	};

	FString CreatureId;
	FString Kind;
	FString RootBody;
	int32 NObs = 0;
	int32 NAction = 0;
	int32 NRoles = 0;
	int32 Decimation = 4;
	float Timestep = 0.005f;
	float ControlDt = 0.02f;
	float ActionClipLo = -5.f;
	float ActionClipHi = 5.f;
	float SoftLimitFactor = 0.9f;
	float FallHeightFrac = 0.55f;
	float FallUprightMin = 0.3f;
	TArray<float> MorphologyDesc;
	TArray<FRoleJoint> Roles;
	TMap<FString, FSlot> Slots;

	bool LoadFromFile(const FString& ContractPath, FString& OutError);
};

/** Runtime MuJoCo <-> UNITE contract binding for any non-skinned primitive creature (R6-R15). */
struct POBASKETBALLUNREAL_API FUniteDynamicBinding
{
	bool Initialize(UMuJoCoSim* InSim, const FUniteDynamicContract& InContract, FString& OutError);
	bool IsInitialized() const { return bInit; }

	void BuildObs(const UMuJoCoSim* InSim, const TArray<float>& PrevAction,
	              const float Cmd[3], float GaitPhase, TArray<float>& OutObs) const;

	void ActionToCtrl(const TArray<float>& RawAction, TArray<float>& OutCtrl) const;

	bool IsFallen(const UMuJoCoSim* InSim) const;
	void GetRootPoseSim(const UMuJoCoSim* InSim, FVector3d& OutPos, double& OutYaw) const;

	FUniteDynamicContract Contract;
	int32 RootBodyId = INDEX_NONE;
	int32 RootQAdr = -1;
	int32 RootVAdr = -1;
	int32 NumActuators = 0;
	double HomeZ = 0.45;
	TArray<int32> RoleQAdr;
	TArray<int32> RoleVAdr;
	TArray<int32> RoleActId;

private:
	bool bInit = false;
};

/**
 * Generic UNITE v3 non-skinned primitive creature/object actor on the PoBasketballUnreal streetball court.
 * - Reads PoPunkouterSoftware/docs/unite/creatures/<CreatureId>/{contract.json,creature.xml} by path (R26/R27).
 * - Verifies contracts.lock.json + ONNX sidecar + SHA-256 through FUnitePolicyGate::LoadForCreature on NNE CPU (R14/R34).
 * - Renders the creature from its MuJoCo primitive geoms (box, capsule, cylinder, sphere, ellipsoid) with Chaos OFF (R33).
 * - Drives the creature on the basketball court with random forward walking bursts (vx > 0, mild random steering).
 */
UCLASS()
class POBASKETBALLUNREAL_API AUnitePrimitiveCourtWorld : public AActor
{
	GENERATED_BODY()

public:
	AUnitePrimitiveCourtWorld();

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	/** Build runtime host XML mounting court.xml (without palm pairs) + UNITE creature.xml. */
	static bool WriteHostCourtXml(const FString& CreatureId, const FUniteDynamicContract& Contract,
	                              const FString& OutXmlPath, FString& OutError);

	/** Setup MuJoCo court sim, primitive geom actors, and verified NNE CPU policy for CreatureId. */
	bool Setup(UWorld* InWorld, const FString& InCreatureId, const FString& BrainOverride = FString(),
	           bool bAllowDev = false, int32 RandomSeed = 42);

	/** Execute one control step (default 50 Hz). */
	void StepControl();

	/** Reset the primitive creature to its court start pose (-2, 0, HomeZ) facing +X. */
	void ResetEpisode();

	/** Push interpolated (or Alpha=1 exact) MuJoCo body transforms onto all dynamic primitive geom actors. */
	void UpdateVisuals(float Alpha);

	bool IsReady() const { return bReady; }
	bool IsPolicyLoaded() const { return Policy != nullptr; }
	int32 GetPolicySteps() const { return PolicySteps; }
	int32 GetFallCount() const { return FallCount; }
	int32 GetPrimitiveGeomCount() const { return PrimitiveGeomCount; }
	double GetForwardDistanceM() const { return ForwardDistanceM; }
	double GetTotalPathM() const { return TotalPathM; }
	bool IsChaosDisabled() const;
	const FString& GetLastRefusal() const { return LastRefusal; }
	const FUnitePolicyInfo& GetPolicyInfo() const { return PolicyInfo; }

private:
	void SampleRandomForwardWalkCommand(float OutCmd[3]);
	void TickSelfTest();

	UPROPERTY() TObjectPtr<USceneComponent> Root = nullptr;
	UPROPERTY() TObjectPtr<UMuJoCoSim> Sim = nullptr;
	UPROPERTY() TObjectPtr<UPolicyRunner> Policy = nullptr;
	UPROPERTY() TObjectPtr<ABroadcastCamera> Camera = nullptr;
	UPROPERTY() TArray<TObjectPtr<AStreetballGeomActor>> GeomActors;
	UPROPERTY() TArray<TObjectPtr<AStreetballGeomActor>> DynamicGeomActors;

	FString CreatureId;
	FUniteDynamicBinding Binding;
	FUnitePolicyInfo PolicyInfo;

	TArray<float> ObsBuf;
	TArray<float> ActionBuf;
	TArray<float> PrevAction;
	TArray<float> CtrlBuf;

	TArray<FVector> PrevBodyPosUE;
	TArray<FQuat> PrevBodyRotUE;
	TArray<FVector> CurrBodyPosUE;
	TArray<FQuat> CurrBodyRotUE;

	FRandomStream Rng;
	float CurrentCmd[3] = { 0.5f, 0.f, 0.f };
	double NextCmdChangeS = 0.0;
	double SimAccum = 0.0;
	double SimElapsed = 0.0;
	float GaitPhase = 0.f;

	FVector3d StartPosSim = FVector3d::ZeroVector;
	FVector3d PrevPosSim = FVector3d::ZeroVector;
	double ForwardDistanceM = 0.0;
	double TotalPathM = 0.0;
	int32 PrimitiveGeomCount = 0;
	int32 PolicySteps = 0;
	int32 FallCount = 0;
	bool bWasFallen = false;
	bool bReady = false;
	bool bSelfTest = false;
	FString LastRefusal;
};
