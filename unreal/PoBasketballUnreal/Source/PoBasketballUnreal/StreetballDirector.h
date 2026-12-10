#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "StreetballTracker.h"
#include "StreetballDirector.generated.h"

/** Blueprint C.3 runtime state machine states. */
UENUM(BlueprintType)
enum class EStreetballState : uint8
{
	Stand,
	Roam,
	DribbleStationary,
	DribbleMoving,
	JumpShot,
	Scramble,
	HardReset
};

/** What the world must do with the sim after a director update. */
struct POBASKETBALLUNREAL_API FStreetballResetSpec
{
	bool bRequested = false;
	bool bOffsetRoot = false;
	FVector2d RootXY = FVector2d::ZeroVector;   // sim metres
	double RootYaw = 0.0;                        // radians about +Z
	bool bPlaceBall = false;
	FVector3d BallPos = FVector3d::ZeroVector;   // sim metres
	/** Tiers 3-4: ball at the dribble spot of the active hand mid-cycle (sim l2_dribble / l3_roam on_reset).
	 *  The world computes the spot from the root pose it applies. */
	bool bDribbleStart = false;
	double DribbleHand = 1.0;                    // +1 right, -1 left
	double DribbleSpotFwd = 0.45;                // m ahead of the root (0.30 in tier 4)
	double DribbleSpotSide = 0.30;               // m toward the active hand (0.35 in tier 4)
	double BallStartZ = 0.7;                     // m
	double BallStartVz = 0.0;                    // m/s
	const TCHAR* Reason = TEXT("");              // string literal only (no heap allocation in the control step)
};

/** Per-step director output consumed by the world. */
struct POBASKETBALLUNREAL_API FStreetballDirectorOutput
{
	EStreetballState State = EStreetballState::Stand;
	FName PolicyName;                   // policy family, e.g. "locomotion" (FName: no allocation per step)
	float Task[12] = {0};
	FStreetballResetSpec Reset;
	bool bScoreEvent = false;           // for the net-rattle sound
	bool bBounceEvent = false;
	bool bCleanBounce = false;
};

/** Counters the HUD shows (PRD section 6). */
struct POBASKETBALLUNREAL_API FStreetballProgress
{
	int32 ActiveTier = 1;               // 1..5
	FString TierName;
	bool Mastered[5] = {false, false, false, false, false};
	float Progress01 = 0.f;             // toward the active tier's milestone
	double BalanceTime = 0.0;           // tier 1
	int32 Waypoints = 0;                // tier 2
	int32 CleanStreak = 0;              // tier 3 (also live counter in later tiers)
	int32 HandSwitches = 0;
	double CourseDistance = 0.0;        // tier 4 metres
	int32 Saves = 0;                    // tier 4
	int32 ShotsTaken = 0, ShotsMade = 0;// tier 5
	double TotalDistance = 0.0;         // cumulative pelvis travel (HUD)
	bool bLoose = false;
	float CountdownFrac = 1.f;
};

/** One row of shared/transition_table.json "states". */
struct POBASKETBALLUNREAL_API FStreetballStateRow
{
	FName Policy;                       // family name ("balance", ...); NAME_None for HARD_RESET
	int32 Tier = 0;
	FString Layout;                     // key into Layouts
	bool bHasSpeed = false;
	FVector2d SpeedRange = FVector2d::ZeroVector;   // [lo, hi]; lo == hi means fixed
	FIntPoint HandSwitchEvery = FIntPoint(0, 0);     // 0 = no commanded switches
};

/**
 * The autonomous "coach": picks the active skill policy family, builds its 12-float task block
 * from the layout in shared/transition_table.json (mirrors sim/streetball/levels/<level>.py), tracks
 * PRD tier milestones, runs the scramble countdown and orders hard resets. Pure logic over
 * FTrackedState so it is testable without a sim. Built-in defaults equal transition_table.json v1,
 * so it also works when the table file is absent.
 */
UCLASS()
class POBASKETBALLUNREAL_API UStreetballDirector : public UObject
{
	GENERATED_BODY()

public:
	void Initialize(int32 Seed = 7);

	/** Load states/policies/layouts from the transition table. Returns false (defaults kept) if unreadable. */
	bool LoadTransitionTable(const FString& JsonPath);
	bool HasTable() const { return bTableLoaded; }
	int32 TableVersion() const { return TableVersionNum; }

	/** One control step. S is the tracker state *after* this step; Dt is the control period. */
	void Update(const FTrackedState& S, double Dt, FStreetballDirectorOutput& Out);

	/** Must be called by the world after it applied a requested reset (so bookkeeping restarts cleanly). */
	void NotifyResetApplied(const FTrackedState& S);

	/** Tiers 1-2 never use the ball: park it where training parks it (l0_stand / l1_traverse on_reset). */
	static void ParkBallForTier(int32 Tier, FStreetballResetSpec& Spec);

	/** Fill the ball/hand part of a reset for the tier (tiers 1-2: ParkBallForTier; tiers 3-4: dribble start).
	 *  For tiers 3-4 the hand is chosen here and kept by the EnterTier that follows the reset. */
	void PrepareReset(int32 Tier, FStreetballResetSpec& Spec);

	/** Skip ahead (command line -StreetballStartTier=N): earlier tiers are marked mastered. */
	void StartAtTier(int32 Tier);

	/** Play mode: steer Roam / DribbleMoving toward a user-picked court coordinate (sim metres). */
	void SetManualWaypoint(const FVector2d& SimXY);
	void ClearManualWaypoint() { bManualWaypoint = false; }
	bool HasManualWaypoint() const { return bManualWaypoint; }
	FVector2d GetWaypoint() const { return Waypoint; }

	/** Fill State/PolicyName/Task for the current state without advancing any logic. */
	void Describe(const FTrackedState& S, FStreetballDirectorOutput& Out) const;

	EStreetballState GetState() const { return State; }
	const FStreetballProgress& GetProgress() const { return P; }
	/** Dribble hand currently in use (+1 right, -1 left); ForcedHand is only the command-line override. */
	double GetHand() const { return Hand; }
	static FString StateName(EStreetballState St);
	static bool StateFromName(const FString& Name, EStreetballState& Out);
	static int32 TierForState(EStreetballState St);
	// dribble spot (fwd, side toward the active hand) in the heading frame: tier 3 = sim L2Dribble.hand_offset, else (0.30, 0.35)
	static FVector2d DribbleSpotOffset(int32 Tier) { return Tier == 3 ? FVector2d(0.45, 0.30) : FVector2d(0.30, 0.35); }

	/** Policy family for a state (table-driven; HARD_RESET maps to the active tier's state). */
	FName PolicyFor(EStreetballState St) const;
	/** Relative file for a family from the table ("policies/balance.onnx"); empty if unknown. */
	FString PolicyFileFor(const FString& Family) const;
	const TMap<FString, FString>& GetPolicyFiles() const { return PolicyFiles; }
	const TArray<FString>& LayoutFor(const FString& Layout) const;
	const FStreetballStateRow* RowFor(EStreetballState St) const { return Rows.Find(St); }

	/** Test hooks. */
	void ForceState(EStreetballState St, const FTrackedState& S);
	void SetMastered(int32 Tier, bool bValue) { if (Tier >= 1 && Tier <= 5) P.Mastered[Tier - 1] = bValue; }

	// ---- tunables (PRD / blueprint) ----
	double BalanceGoalS = 60.0;
	/** Highest tier the run may advance to (command line -StreetballMaxTier=N). A mastered tier at the cap restarts its goal. */
	int32 MaxTier = 5;
	double FootDriftLimit = 0.15;
	int32 WaypointGoal = 10;
	double ReachRadius = 0.5;
	FVector2d CourtHalf = FVector2d(13.0, 6.5);
	int32 StreakGoal = 50;
	FVector2d ApexBand = FVector2d(0.65, 1.00);     // 2026-11-19: mirrors sim L2Dribble (was 0.80-1.15, target 1.0)
	double ApexTarget = 0.8;
	double NearSpotR = 0.3;
	bool bStationaryAnchor = true;                  // 2026-11-21: stationary dribble sends the way back to its anchor (sim anchor_obs)
	FVector2d DribbleAnchor = FVector2d::ZeroVector; // pelvis xy when the stationary dribble last (re)started                         // 2026-11-20: clean bounce = ball within this of the dribble spot all cycle (sim near_spot_r)
	double CourseGoal = 100.0;
	int32 SavesGoal = 3;
	int32 ShotsGoal = 20;
	double ShotFgGoal = 0.30;
	double ShotTimeout = 8.0;
	double ScrambleS = 3.0;
	/** Command line -StreetballDribbleHand=right|left: 0 = table (random hand, commanded crossovers), +1/-1 = that
	 *  hand only, no switches. For single-hand previews (the l2a policy only learned the right hand). */
	double ForcedHand = 0.0;
	FVector2d DribbleStartHeight = FVector2d(0.30, 0.75);

private:
	void InstallDefaultTable();
	void EnterState(EStreetballState St, const FTrackedState& S);
	void EnterTier(int32 Tier, const FTrackedState& S);
	void NewWaypoint(const FTrackedState& S);
	void SetHand(bool bRandom, const FTrackedState& S);
	void UpdateBounce(const FTrackedState& S, FStreetballDirectorOutput& Out);
	void RequestHardReset(const TCHAR* Reason, FStreetballDirectorOutput& Out);
	void RequestShotReset(FStreetballDirectorOutput& Out);
	void FillTask(const FTrackedState& S, FStreetballDirectorOutput& Out) const;
	double TaskField(const FString& Field, const FTrackedState& S) const;

	// table
	TMap<EStreetballState, FStreetballStateRow> Rows;
	TMap<FString, TArray<FString>> Layouts;
	TMap<FString, FString> PolicyFiles;
	bool bTableLoaded = false;
	int32 TableVersionNum = 0;

	EStreetballState State = EStreetballState::Stand;
	EStreetballState ReturnState = EStreetballState::DribbleStationary;   // where Scramble returns to
	EStreetballState TierState = EStreetballState::Stand;                 // state the active tier runs in
	FStreetballProgress P;
	FRandomStream Rng;

	// tier 1
	FVector2d FootStart[2];
	bool bFootStartValid = false;
	// tier 2 / 4
	FVector2d Waypoint = FVector2d::ZeroVector;
	bool bManualWaypoint = false;
	double SpeedCmd = 1.0;
	FVector2d LastPelvisXY = FVector2d::ZeroVector;
	bool bLastPelvisValid = false;
	// tier 3
	double Hand = 1.0;                  // +1 right, -1 left
	bool bHandPreset = false;           // PrepareReset chose the hand; the next EnterTier keeps it
	int32 UntilSwitch = 3;
	bool bPrevFloor = false, bPalmSince = true, bNearSince = true;
	double Apex = 0.0;
	// tier 5
	bool bTriggered = false, bGathered = false, bReleased = false, bScored = false;
	double TriggerT = 0.0, ShotStartT = 0.0, PrevBallZ = 0.0;
	int32 RimIndex = 0;
	double LastStateChangeT = 0.0;
};
