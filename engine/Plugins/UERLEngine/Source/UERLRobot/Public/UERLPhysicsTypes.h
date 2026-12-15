#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "UERLInterfaceTypes.h"
#include "UERLProvider.h"
#include "UERLSlotCollisionPlan.h"

class AActor;
class USkeletalMeshComponent;

namespace UERLPhysicsUnits
{
	inline constexpr double MetersToCm = 100.0;
	inline constexpr double CmToMeters = 0.01;
}

/** Bitmask for incremental hot-updates to a bound physics model. */
enum class EUERLPhysicsModelFlags : uint32
{
	None = 0,
	Actuators = 1u << 0,
	Solver = 1u << 1,
	Collision = 1u << 2,
	Mass = 1u << 3,
	All = Actuators | Solver | Collision | Mass,
};
ENUM_CLASS_FLAGS(EUERLPhysicsModelFlags);

/**
 * Orthogonal per-slot collision isolation policy.
 * Separates authored deployment collision preservation from shared-world
 * negative collision groups and slot-isolated custom channels.
 */
enum class EUERLCollisionIsolationMode : uint8
{
	PreserveAuthored,
	SharedWorldGroup,
	SlotIsolatedChannel,
};

struct UERLROBOT_API FUERLCollisionIsolation
{
	EUERLCollisionIsolationMode Mode = EUERLCollisionIsolationMode::SharedWorldGroup;
	int32 CollisionGroup = 0;
	ECollisionChannel Channel = ECC_WorldStatic;
};

/** Dynamic per-slot ground reference frame (UE cm origin + ground rotation). */
struct UERLROBOT_API FUERLSlotFrame
{
	FVector OriginCm = FVector::ZeroVector;
	FQuat GroundRotation = FQuat::Identity;
};

/** Minimum Chaos/solver iteration floor applied while a slot is leased. */
struct UERLROBOT_API FUERLSolverIterationSpec
{
	uint8 MinPositionIterations = 32;
	uint8 MinVelocityIterations = 8;
	uint8 MinProjectionIterations = 0;
};

/**
 * Static topology, actuator, and solver description shared across all slots
 * bound to a FUERLBoundRobotBatch instance.
 */
struct UERLROBOT_API FUERLCompiledRobotModel
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;
	int32 RootBodyIndex = 0;

	/** Canonical body names, length = BodiesPerSlot. */
	TArray<FName> BodyNames;

	/** Full robot topology (single source of truth for bodies and joints). */
	FUERLRobotTopology Topology;

	/** Constraint reference frames populated by BindSlots (length = JointsPerSlot). */
	TArray<FTransform> JointChildRefFrame;
	TArray<FTransform> JointParentRefFrame;

	/** Canonical root body transform in slot space per slot, length = NumSlots. */
	TArray<FTransform> SlotRootCanonicalTransform;

	/** Per-slot collision isolation policy, length = NumSlots. */
	TArray<FUERLCollisionIsolation> SlotCollisionIsolation;

	/** Full actuator configs for backend drive / solver-step command evaluation. */
	TArray<FUERLActuatorConfig> Actuators;

	/** Optional per-slot DR overrides [Slot * BodiesPerSlot + Body]; empty uses authored defaults. */
	TArray<float> BodyMassScales;
	TArray<FVector> BodyComOffsetsMeters;

	/** Optional per-slot actuator DR overrides [Slot * Actuators.Num() + Act]; empty uses Actuators[Act]. */
	TArray<float> ActuatorStiffness;
	TArray<float> ActuatorDamping;
	TArray<float> ActuatorEffortLimit;

	FUERLSolverIterationSpec Iterations;
};

/** Per-slot runtime handles passed once during BindSlots(). */
struct UERLROBOT_API FUERLSlotRuntimeBinding
{
	AActor* Owner = nullptr;
	USkeletalMeshComponent* Component = nullptr;
	TArray<int32> ConstraintIndices;
	FUERLSlotFrame InitialFrame;
	FUERLSlotCollisionProfile CollisionProfile;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bClaimedAuthoredActor = false;
	bool bPreserveAuthoredCollisionProfile = false;
};

/**
 * Flattened SI-unit physics state snapshot read atomically under one backend read lock.
 * Layout:
 *   Body arrays:  [SlotIndex * BodiesPerSlot + BodyIndex]
 *   Joint arrays: [SlotIndex * JointsPerSlot + JointIndex]
 */
struct UERLROBOT_API FUERLPhysicsState
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;

	/** World-space positions in metres (root body is already recovered to mesh frame). */
	TArray<FVector> BodyPosMeters;
	/** World-space orientations (unit quaternions). */
	TArray<FQuat> BodyRot;
	/** World-space linear velocities in m/s. */
	TArray<FVector> BodyLinVelMeters;
	/** World-space angular velocities in rad/s. */
	TArray<FVector> BodyAngVelRad;
	/** Per-slot root transform finiteness flag (1 = valid, 0 = NaN/Inf). */
	TArray<uint8> RootTransformValid;
	/** Solver frame at which each slot was last refreshed (-1 = never refreshed). */
	TArray<int32> SlotUpdatedFrame;

	/** Joint positions in radians (revolute) or metres (prismatic). */
	TArray<float> JointPos;
	/** Joint velocities in rad/s (revolute) or m/s (prismatic). */
	TArray<float> JointVel;
	/** Last applied actuator effort per joint in N*m (revolute) or N (prismatic). */
	TArray<float> JointAppliedTorque;

	/** Atomic solver clock captured inside the same read lock. */
	int32 SolverFrame = 0;
	double SolverTimeSeconds = 0.0;
	double LastStepDtSeconds = 0.0;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		if (NumSlots == InNumSlots && BodiesPerSlot == InBodiesPerSlot && JointsPerSlot == InJointsPerSlot
			&& BodyPosMeters.Num() == InNumSlots * InBodiesPerSlot
			&& JointPos.Num() == InNumSlots * InJointsPerSlot
			&& JointAppliedTorque.Num() == InNumSlots * InJointsPerSlot)
		{
			return;
		}
		NumSlots = InNumSlots;
		BodiesPerSlot = InBodiesPerSlot;
		JointsPerSlot = InJointsPerSlot;
		const int32 TotalBodies = FMath::Max(0, NumSlots * BodiesPerSlot);
		const int32 TotalJoints = FMath::Max(0, NumSlots * JointsPerSlot);
		BodyPosMeters.SetNumZeroed(TotalBodies);
		BodyRot.Init(FQuat::Identity, TotalBodies);
		BodyLinVelMeters.SetNumZeroed(TotalBodies);
		BodyAngVelRad.SetNumZeroed(TotalBodies);
		RootTransformValid.Init(1, FMath::Max(0, NumSlots));
		SlotUpdatedFrame.Init(-1, FMath::Max(0, NumSlots));
		JointPos.SetNumZeroed(TotalJoints);
		JointVel.SetNumZeroed(TotalJoints);
		JointAppliedTorque.SetNumZeroed(TotalJoints);
	}

	FORCEINLINE int32 BodyOffset(int32 SlotIdx, int32 BodyIdx) const
	{
		return SlotIdx * BodiesPerSlot + BodyIdx;
	}

	FORCEINLINE int32 JointOffset(int32 SlotIdx, int32 JointIdx) const
	{
		return SlotIdx * JointsPerSlot + JointIdx;
	}
};

/**
 * Flattened 3D SI-unit contact output per slot and body.
 * Layout: [SlotIndex * BodiesPerSlot + BodyIndex].
 */
struct UERLROBOT_API FUERLPhysicsContacts
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;

	/** Net 3D contact force in Newtons (world space). */
	TArray<FVector> NetForceNewtons;
	/** 1 if contact is valid ground support (normal force above threshold along ground-up). */
	TArray<uint8> bGroundSupported;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot)
	{
		if (NumSlots == InNumSlots && BodiesPerSlot == InBodiesPerSlot
			&& NetForceNewtons.Num() == InNumSlots * InBodiesPerSlot
			&& bGroundSupported.Num() == InNumSlots * InBodiesPerSlot)
		{
			return;
		}
		NumSlots = InNumSlots;
		BodiesPerSlot = InBodiesPerSlot;
		const int32 TotalBodies = FMath::Max(0, NumSlots * BodiesPerSlot);
		NetForceNewtons.SetNumZeroed(TotalBodies);
		bGroundSupported.SetNumZeroed(TotalBodies);
	}

	void ClearSlot(int32 SlotIdx)
	{
		if (SlotIdx < 0 || SlotIdx >= NumSlots || BodiesPerSlot <= 0)
		{
			return;
		}
		const int32 Base = SlotIdx * BodiesPerSlot;
		for (int32 B = 0; B < BodiesPerSlot; ++B)
		{
			const int32 Off = Base + B;
			NetForceNewtons[Off] = FVector::ZeroVector;
			bGroundSupported[Off] = 0;
		}
	}

	void ClearStep()
	{
		for (FVector& V : NetForceNewtons) { V = FVector::ZeroVector; }
		for (uint8& B : bGroundSupported) { B = 0; }
	}

	FORCEINLINE int32 BodyOffset(int32 SlotIdx, int32 BodyIdx) const
	{
		return SlotIdx * BodiesPerSlot + BodyIdx;
	}
};

enum class EUERLPhysicsFrameKind : uint8
{
	None,
	Reset,
	Solved,
};

/** Published physics frame owning the latest captured state and contact sample. */
struct UERLROBOT_API FUERLPhysicsFrame
{
	EUERLPhysicsFrameKind Kind = EUERLPhysicsFrameKind::None;
	FUERLPhysicsState State;
	FUERLPhysicsContacts Contacts;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		State.Resize(InNumSlots, InBodiesPerSlot, InJointsPerSlot);
		Contacts.Resize(InNumSlots, InBodiesPerSlot);
	}

	void Reset()
	{
		Kind = EUERLPhysicsFrameKind::None;
		State = FUERLPhysicsState();
		Contacts = FUERLPhysicsContacts();
	}
};

/** Atomic per-slot reset payload validated before any mutation. */
struct UERLROBOT_API FUERLSlotResetEntry
{
	int32 SlotIndex = INDEX_NONE;
	/** Updated dynamic slot ground frame (OriginCm + GroundRotation). */
	FUERLSlotFrame SlotFrame;
	bool bUpdateSlotFrame = false;
	/** Optional owner actor teleport transform (UE cm). */
	FTransform TargetOwnerWorld = FTransform::Identity;
	bool bResetOwnerTransform = false;
	/** Optional component teleport transform (UE cm). */
	FTransform TargetComponentWorld = FTransform::Identity;
	bool bResetComponentTransform = false;
	/** Per-body world transforms (UE cm, length = BodiesPerSlot). */
	TArray<FTransform> BodyWorldTransforms;
	/** Per-body linear velocities in m/s (length = BodiesPerSlot). */
	TArray<FVector> BodyLinVelMeters;
	/** Per-body angular velocities in rad/s (length = BodiesPerSlot). */
	TArray<FVector> BodyAngVelRad;
	/** Optional initial actuator targets to publish after reset. */
	TArray<float> InitialActuatorTargets;
};

struct UERLROBOT_API FUERLSlotResetBatch
{
	TArray<FUERLSlotResetEntry> Entries;
};

/** Batched terrain raycast request in SI metres. */
struct UERLROBOT_API FUERLTerrainQueryBatchRequest
{
	/** Slot index for each group of rays. */
	TArray<int32> SlotIndices;
	/** Number of rays belonging to each entry in SlotIndices. */
	TArray<int32> RaysPerSlot;
	/** Flattened ray start points in world metres (sum of RaysPerSlot). */
	TArray<FVector> ProbeStartsMeters;
	/** Flattened ray end points in world metres (sum of RaysPerSlot). */
	TArray<FVector> ProbeEndsMeters;
};

/** Batched terrain raycast result in SI metres. */
struct UERLROBOT_API FUERLTerrainQueryBatchResult
{
	/** Flattened world impact points in metres. */
	TArray<FVector> HitPointMeters;
	/** Flattened ray hit distances in metres. */
	TArray<float> HitDistanceMeters;
	/** 1 if the ray hit valid permitted terrain, 0 otherwise. */
	TArray<uint8> HitValid;
};
