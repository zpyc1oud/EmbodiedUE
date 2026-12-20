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

struct UERLROBOT_API FUERLSlotFrame
{
	FVector OriginCm = FVector::ZeroVector;
	FQuat GroundRotation = FQuat::Identity;
};

struct UERLROBOT_API FUERLSolverIterationSpec
{
	uint8 MinPositionIterations = 32;
	uint8 MinVelocityIterations = 8;
	uint8 MinProjectionIterations = 0;
};

struct UERLROBOT_API FUERLCompiledRobotModel
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;
	int32 RootBodyIndex = 0;

	TArray<FName> BodyNames;

	FUERLRobotTopology Topology;

	TArray<FTransform> JointChildRefFrame;
	TArray<FTransform> JointParentRefFrame;

	TArray<FTransform> SlotRootCanonicalTransform;

	TArray<FUERLCollisionIsolation> SlotCollisionIsolation;

	TArray<FUERLActuatorConfig> Actuators;

	TArray<float> BodyMassScales;
	TArray<FVector> BodyComOffsetsMeters;

	TArray<float> ActuatorStiffness;
	TArray<float> ActuatorDamping;
	TArray<float> ActuatorEffortLimit;

	FUERLSolverIterationSpec Iterations;
};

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

struct UERLROBOT_API FUERLPhysicsState
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;
	int32 JointsPerSlot = 0;

	TArray<FVector> BodyPosMeters;
	TArray<FQuat> BodyRot;
	TArray<FVector> BodyLinVelMeters;
	TArray<FVector> BodyAngVelRad;
	TArray<uint8> RootTransformValid;
	TArray<int32> SlotUpdatedFrame;

	TArray<float> JointPos;
	TArray<float> JointVel;
	TArray<float> JointAppliedTorque;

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

struct UERLROBOT_API FUERLPhysicsContacts
{
	int32 NumSlots = 0;
	int32 BodiesPerSlot = 0;

	TArray<FVector> NetForceNewtons;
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

struct UERLROBOT_API FUERLPhysicsFrame
{
	FUERLPhysicsState State;
	FUERLPhysicsContacts Contacts;

	void Resize(int32 InNumSlots, int32 InBodiesPerSlot, int32 InJointsPerSlot)
	{
		State.Resize(InNumSlots, InBodiesPerSlot, InJointsPerSlot);
		Contacts.Resize(InNumSlots, InBodiesPerSlot);
	}

	void Reset()
	{
		State = FUERLPhysicsState();
		Contacts = FUERLPhysicsContacts();
	}
};

struct UERLROBOT_API FUERLSlotResetEntry
{
	int32 SlotIndex = INDEX_NONE;
	FUERLSlotFrame SlotFrame;
	bool bUpdateSlotFrame = false;
	FTransform TargetOwnerWorld = FTransform::Identity;
	bool bResetOwnerTransform = false;
	FTransform TargetComponentWorld = FTransform::Identity;
	bool bResetComponentTransform = false;
	TArray<FTransform> BodyWorldTransforms;
	TArray<FVector> BodyLinVelMeters;
	TArray<FVector> BodyAngVelRad;
	TArray<float> InitialActuatorTargets;
};

struct UERLROBOT_API FUERLSlotResetBatch
{
	TArray<FUERLSlotResetEntry> Entries;
};

struct UERLROBOT_API FUERLTerrainQueryBatchRequest
{
	TArray<int32> SlotIndices;
	TArray<int32> RaysPerSlot;
	TArray<FVector> ProbeStartsMeters;
	TArray<FVector> ProbeEndsMeters;
};

struct UERLROBOT_API FUERLTerrainQueryBatchResult
{
	TArray<FVector> HitPointMeters;
	TArray<float> HitDistanceMeters;
	TArray<uint8> HitValid;
};
