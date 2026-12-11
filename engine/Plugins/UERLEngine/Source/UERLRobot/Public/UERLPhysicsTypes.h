#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "UERLActuatorLaw.h"
#include "UERLInterfaceTypes.h"
#include "UERLProvider.h"
#include "UERLSlotCollisionPlan.h"

class AActor;
class USkeletalMeshComponent;

/** Flags describing which static model sections changed in NotifyModelChanged(). */
enum class EUERLPhysicsModelFlags : uint32
{
	None = 0,
	Actuators = 1u << 0,
	Solver = 1u << 1,
	Collision = 1u << 2,
	All = Actuators | Solver | Collision,
};
ENUM_CLASS_FLAGS(EUERLPhysicsModelFlags);

/** Backend execution path for one actuator sharing the same SI control law. */
enum class EUERLActuatorBackendMode : uint8
{
	ImplicitJointDrive,
	ExplicitSolverStepEffort,
};

/** Backend-agnostic SI specification for one indexed robot actuator. */
struct UERLROBOT_API FUERLPhysicsActuatorSpec
{
	int32 JointIndex = INDEX_NONE;
	int32 TargetIndex = INDEX_NONE;
	EUERLActuatorBackendMode Mode = EUERLActuatorBackendMode::ExplicitSolverStepEffort;
	UERLRobot::FUERLActuatorLawConfig Law;
};

/** Configurable Chaos/PBD iteration floor per robot topology (no global 32-iter hardcode). */
struct UERLROBOT_API FUERLSolverIterationSpec
{
	uint8 MinPositionIterations = 16;
	uint8 MinVelocityIterations = 4;
	uint8 MinProjectionIterations = 0;
};

/**
 * Static multi-slot robot topology, actuator parameters, and solver settings
 * (analogous to Newton's Model, using SI units and UWorld-free value types).
 */
struct UERLROBOT_API FUERLPhysicsModel
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;
	int32 RootBodyIndex = INDEX_NONE;

	TArray<FName> BodyNames;
	TArray<int32> JointParentBody;
	TArray<int32> JointChildBody;
	TArray<EUERLJointCoordinate> JointCoordinate;
	TArray<bool> JointIsPrismatic;
	TArray<FTransform> JointChildRefFrame;
	TArray<FTransform> JointParentRefFrame;

	TArray<FUERLPhysicsActuatorSpec> Actuators;
	TArray<FUERLActuatorConfig> RawActuators;
	FUERLRobotTopology Topology;
	FUERLSolverIterationSpec Iterations;
	bool bEnableSolverStepCallback = false;

	TArray<FVector> SlotOriginCm;
	TArray<FQuat> SlotGroundRotation;
	TArray<FTransform> SlotRootCanonicalTransform;
	TArray<FUERLSlotCollisionProfile> SlotCollisionProfiles;
};

/**
 * Per-slot runtime actor/component binding passed once at BindSlots().
 * Encapsulates UE-specific ownership, authored-actor claiming, and terrain query filters.
 */
struct UERLROBOT_API FUERLSlotRuntimeBinding
{
	AActor* Owner = nullptr;
	USkeletalMeshComponent* Component = nullptr;
	TArray<int32> ConstraintIndices;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bClaimedAuthoredActor = false;
	float ProbeCeilingOffsetMeters = 1.0f;
	float ProbeFloorDepthMeters = 2.0f;
};

/**
 * Contiguous SoA read-only physics state snapshot (analogous to Newton's State).
 * All linear/angular quantities are in SI units (m, rad, m/s, rad/s) and root
 * bodies are already rebased through SlotRootCanonicalTransform.
 */
struct UERLROBOT_API FUERLPhysicsState
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;

	/** Atomic solver clock captured under the same read lock as body/joint state. */
	int32 SolverFrame = 0;
	double SolverTime = 0.0;
	double LastDt = 0.0;

	TArray<FVector> BodyPosMeters;
	TArray<FQuat> BodyRot;
	TArray<FVector> BodyLinVelMeters;
	TArray<FVector> BodyAngVelRad;
	TArray<float> JointPos;
	TArray<float> JointVel;
	TArray<uint8> RootTransformValid;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		NumSlots = FMath::Max(0, InNumSlots);
		BodiesPerSlot = FMath::Max(0, InBodiesPerSlot);
		JointsPerSlot = FMath::Max(0, InJointsPerSlot);
		const int32 TotalBodies = NumSlots * BodiesPerSlot;
		const int32 TotalJoints = NumSlots * JointsPerSlot;
		BodyPosMeters.SetNumZeroed(TotalBodies);
		BodyRot.Init(FQuat::Identity, TotalBodies);
		BodyLinVelMeters.SetNumZeroed(TotalBodies);
		BodyAngVelRad.SetNumZeroed(TotalBodies);
		JointPos.SetNumZeroed(TotalJoints);
		JointVel.SetNumZeroed(TotalJoints);
		RootTransformValid.Init(1, NumSlots);
	}

	FORCEINLINE int32 BodyOffset(int32 SlotIndex, int32 BodyIndex) const
	{
		return SlotIndex * BodiesPerSlot + BodyIndex;
	}

	FORCEINLINE int32 JointOffset(int32 SlotIndex, int32 JointIndex) const
	{
		return SlotIndex * JointsPerSlot + JointIndex;
	}
};

/**
 * Unified SI actuator control input (analogous to Newton's Control).
 * Supports both per-slot TorqueScale and optional per-joint control weights [0, 1]
 * for partial-body blending / ragdoll transitions.
 */
struct UERLROBOT_API FUERLPhysicsControl
{
	int32 NumSlots = 0;
	int32 TargetsPerSlot = 0;

	TArray<float> JointTargets;
	/** Optional [NumSlots * TargetsPerSlot] per-joint weights in [0, 1]; empty means 1.0 everywhere. */
	TArray<float> JointControlWeights;
	/** Per-slot scalar torque scale in [0, 2]; empty means 1.0 everywhere. */
	TArray<float> SlotTorqueScale;
	/** Empty means update all slots; non-empty updates only the listed slots. */
	TArray<int32> DirtySlotIndices;
};

/**
 * First-class SI contact buffer (analogous to Newton's Contacts).
 * Replaces legacy hit-event + raycast support heuristics with direct 3D solver impulses.
 */
struct UERLROBOT_API FUERLPhysicsContacts
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;

	TArray<FVector> NetForceNewtons;
	TArray<float> NormalForceNewtons;
	TArray<FVector> ContactNormal;
	TArray<uint8> bInContact;
	TArray<uint8> bGroundSupported;
	TArray<int32> ContactAgeSteps;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot)
	{
		NumSlots = FMath::Max(0, InNumSlots);
		BodiesPerSlot = FMath::Max(0, InBodiesPerSlot);
		const int32 TotalBodies = NumSlots * BodiesPerSlot;
		NetForceNewtons.SetNumZeroed(TotalBodies);
		NormalForceNewtons.SetNumZeroed(TotalBodies);
		ContactNormal.SetNumZeroed(TotalBodies);
		bInContact.SetNumZeroed(TotalBodies);
		bGroundSupported.SetNumZeroed(TotalBodies);
		ContactAgeSteps.SetNumZeroed(TotalBodies);
	}

	void ClearStep()
	{
		for (FVector& Force : NetForceNewtons)
		{
			Force = FVector::ZeroVector;
		}
		for (float& NormalForce : NormalForceNewtons)
		{
			NormalForce = 0.0f;
		}
		for (FVector& Normal : ContactNormal)
		{
			Normal = FVector::ZeroVector;
		}
		for (uint8& Flag : bInContact)
		{
			Flag = 0;
		}
		for (uint8& Flag : bGroundSupported)
		{
			Flag = 0;
		}
	}

	FORCEINLINE int32 BodyOffset(int32 SlotIndex, int32 BodyIndex) const
	{
		return SlotIndex * BodiesPerSlot + BodyIndex;
	}
};

/** One slot entry inside an atomic multi-slot physics reset batch. */
struct UERLROBOT_API FUERLSlotResetEntry
{
	int32 SlotIndex = INDEX_NONE;
	/** Target world transforms in UE space for each body (length = BodiesPerSlot). */
	TArray<FTransform> BodyWorldTransforms;
	/** Target linear velocities in SI m/s (length = BodiesPerSlot). */
	TArray<FVector> BodyLinVelMeters;
	/** Target angular velocities in SI rad/s (length = BodiesPerSlot). */
	TArray<FVector> BodyAngVelRad;
	/** Optional initial actuator targets to republish after reset. */
	TArray<float> InitialActuatorTargets;
	bool bResetComponentTransform = false;
	FTransform TargetComponentWorld = FTransform::Identity;
};

/** Atomic batch of slot resets (validated completely before mutating any body). */
struct UERLROBOT_API FUERLSlotResetBatch
{
	TArray<FUERLSlotResetEntry> Entries;
};

/** Pure SI batch terrain raycast request (no FHitResult or Chaos implicit shapes leaked). */
struct UERLROBOT_API FUERLTerrainQueryBatchRequest
{
	TArray<int32> SlotIndices;
	TArray<FVector> ProbeStartsMeters;
	TArray<FVector> ProbeEndsMeters;
	TArray<int32> RaysPerSlot;
};

/** Pure SI batch terrain raycast result aligned 1-to-1 with request probes. */
struct UERLROBOT_API FUERLTerrainQueryBatchResult
{
	TArray<FVector> HitPointMeters;
	TArray<float> HitDistanceMeters;
	TArray<uint8> HitValid;
};
