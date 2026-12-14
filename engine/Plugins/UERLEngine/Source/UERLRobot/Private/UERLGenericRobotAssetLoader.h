#pragma once

#include "CoreMinimal.h"
#include "PhysicsEngine/ConstraintDrives.h"
#include "UERLInterfaceTypes.h"
#include "UERLProvider.h"
#include "UERLSlotCollisionPlan.h"
#include "UObject/StrongObjectPtr.h"

class AActor;
class UPhysicalMaterial;
class USkeletalMeshComponent;
class UWorld;

struct FUERLGenericRobotCanonicalBody
{
	FTransform SlotTransform = FTransform::Identity;
	FVector SlotLinearVelocity = FVector::ZeroVector;
	FVector SlotAngularVelocity = FVector::ZeroVector;
};

struct FUERLGenericRobotClaimedAngularDrive
{
	int32 ConstraintIndex = INDEX_NONE;
	FAngularDriveConstraint AngularDrive;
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
	bool bPreserveOwnerTransform = false;
	bool bPreservedAuthoredCollisionProfile = false;
	FTransform ClaimedTransform = FTransform::Identity;
	TEnumAsByte<EComponentMobility::Type> ClaimedMobility = EComponentMobility::Movable;
	TEnumAsByte<ECollisionEnabled::Type> ClaimedCollisionEnabled = ECollisionEnabled::NoCollision;
	FName ClaimedCollisionProfile = NAME_None;
	bool bClaimedNotifyRigidBodyCollision = false;
	bool bClaimedGravityEnabled = true;
	bool bClaimedTickEnabled = true;
	bool bHasClaimedSettings = false;
	TWeakObjectPtr<USceneComponent> ClaimedAttachParent;
	FTransform ClaimedRelativeTransform = FTransform::Identity;
	bool bClaimedSimulatePhysics = false;
	TArray<TPair<int32, bool>> ClaimedProjection;
	TArray<FUERLGenericRobotClaimedAngularDrive> ClaimedAngularDrives;
	TStrongObjectPtr<UPhysicalMaterial> ClaimedPhysMaterialOverride;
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
