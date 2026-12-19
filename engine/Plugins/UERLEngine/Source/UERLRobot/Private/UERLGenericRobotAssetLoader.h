#pragma once

#include "CoreMinimal.h"
#include "PhysicsEngine/ConstraintDrives.h"
#include "UERLInterfaceTypes.h"
#include "UERLProvider.h"
#include "UERLSlotCollisionPlan.h"

class AActor;
class USkeletalMeshComponent;
class UWorld;
struct FProxyTimestampBase;

struct FUERLGenericRobotCanonicalBody
{
	FTransform SlotTransform = FTransform::Identity;
	FVector SlotLinearVelocity = FVector::ZeroVector;
	FVector SlotAngularVelocity = FVector::ZeroVector;
};

struct FUERLGenericRobotClaimedConstraintState
{
	int32 ConstraintIndex = INDEX_NONE;
	TSharedPtr<const FProxyTimestampBase, ESPMode::ThreadSafe> JointLifetime;
	bool bProjectionEnabled = false;
	FLinearDriveConstraint LinearDrive;
	FAngularDriveConstraint AngularDrive;
};

struct FUERLGenericRobotComponentLease
{
	bool bActive = false;
	bool bPreserveOwnerTransform = false;
	bool bPreservedAuthoredCollisionProfile = false;
	TEnumAsByte<EComponentMobility::Type> Mobility = EComponentMobility::Movable;
	TEnumAsByte<ECollisionEnabled::Type> CollisionEnabled = ECollisionEnabled::NoCollision;
	FName CollisionProfile = NAME_None;
	bool bNotifyRigidBodyCollision = false;
	bool bGravityEnabled = true;
	bool bTickEnabled = true;
	bool bSimulatePhysics = false;
	TWeakObjectPtr<USceneComponent> AttachParent;
	FName AttachSocketName = NAME_None;
	FTransform RelativeTransform = FTransform::Identity;
	TArray<FUERLGenericRobotClaimedConstraintState> Constraints;
};

struct FUERLGenericRobotSpawnedSlot
{
	TWeakObjectPtr<AActor> Owner;
	TWeakObjectPtr<USkeletalMeshComponent> Component;
	TArray<int32> BoneIndices;
	TArray<int32> ConstraintIndices;
	FVector Origin = FVector::ZeroVector;
	FQuat GroundRotation = FQuat::Identity;
	FUERLSlotCollisionProfile CollisionProfile;
	TArray<TWeakObjectPtr<AActor>> TerrainQueryActors;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
	bool bWorldUpObservationFrame = false;
	FVector2D TerrainHalfExtent = FVector2D::ZeroVector;
	FVector TerrainBoundsOriginOffset = FVector::ZeroVector;
	bool bTerrainBoundsValid = false;
	TArray<FUERLGenericRobotCanonicalBody> CanonicalBodies;
	TArray<float> Targets;
	bool bOwnsActor = true;
	FUERLGenericRobotComponentLease ComponentLease;
};

UERLROBOT_API bool ResolveGenericRobotRuntimeConstraintIndices(
	USkeletalMeshComponent& Component,
	const FUERLRobotTopology& Topology,
	TArray<int32>& OutIndices,
	FString& OutError);

UERLROBOT_API bool SpawnGenericRobotSlots(
	UWorld& World,
	const FString& AssetPath,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	bool bClaimAuthoredActor,
	const TArray<FUERLSlotContext>& SlotContexts,
	TArray<FUERLGenericRobotSpawnedSlot>& OutSlots,
	FString& OutError,
	USkeletalMeshComponent* ExplicitClaimedComponent = nullptr,
	const FTransform* ExplicitPlacementTransform = nullptr);

UERLROBOT_API void DestroyGenericRobotSpawnedSlots(TArray<FUERLGenericRobotSpawnedSlot>& Slots);
