#include "UERLGenericRobotAssetLoader.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLInterfaceTypes.h"
#include "UERLProvider.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Misc/App.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "ReferenceSkeleton.h"
#include "UObject/UObjectGlobals.h"


bool ResolveGenericRobotRuntimeConstraintIndices(
	USkeletalMeshComponent& Component,
	const FUERLRobotTopology& Topology,
	TArray<int32>& OutIndices,
	FString& OutError)
{
	OutIndices.Init(INDEX_NONE, Topology.Joints.Num());
	TSet<int32> UsedConstraintIndices;
	for (int32 JointIndex = 0; JointIndex < Topology.Joints.Num(); ++JointIndex)
	{
		const FUERLJointTopology& Joint = Topology.Joints[JointIndex];
		if (!Topology.BodyNames.IsValidIndex(Joint.ChildBodyIndex)
			|| !Topology.BodyNames.IsValidIndex(Joint.ParentBodyIndex))
		{
			OutError = FString::Printf(TEXT("generic Robot joint %d references an invalid body"), JointIndex);
			return false;
		}
		int32 MatchIndex = INDEX_NONE;
		for (int32 ConstraintIndex = 0;; ++ConstraintIndex)
		{
			FConstraintInstance* Instance = Component.GetConstraintInstanceByIndex(ConstraintIndex);
			if (!Instance)
			{
				break;
			}
			if (Instance->JointName == Joint.Name
				&& Instance->ConstraintBone1 == Topology.BodyNames[Joint.ChildBodyIndex]
				&& Instance->ConstraintBone2 == Topology.BodyNames[Joint.ParentBodyIndex])
			{
				if (MatchIndex != INDEX_NONE)
				{
					OutError = FString::Printf(
						TEXT("generic Robot runtime has duplicate constraint identity for joint '%s'"),
						*Joint.Name.ToString());
					return false;
				}
				MatchIndex = ConstraintIndex;
			}
		}
		if (MatchIndex == INDEX_NONE)
		{
			OutError = FString::Printf(
				TEXT("generic Robot runtime has no constraint matching joint '%s'"),
				*Joint.Name.ToString());
			return false;
		}
		if (UsedConstraintIndices.Contains(MatchIndex))
		{
			OutError = FString::Printf(
				TEXT("generic Robot runtime maps multiple topology joints to constraint index %d"), MatchIndex);
			return false;
		}
		UsedConstraintIndices.Add(MatchIndex);
		OutIndices[JointIndex] = MatchIndex;
	}
	return true;
}

void DestroyGenericRobotSpawnedSlots(TArray<FUERLGenericRobotSpawnedSlot>& Slots)
{
	for (const FUERLGenericRobotSpawnedSlot& Slot : Slots)
	{
		if (Slot.bHasClaimedSettings && Slot.Component.IsValid())
		{
			USkeletalMeshComponent* Component = Slot.Component.Get();
			if (Component->GetPhysicsMaterialOverride() != Slot.ClaimedPhysMaterialOverride.Get())
			{
				Component->SetPhysMaterialOverride(Slot.ClaimedPhysMaterialOverride.Get());
			}
			Component->SetSimulatePhysics(Slot.bClaimedSimulatePhysics);
			Component->SetComponentTickEnabled(Slot.bClaimedTickEnabled);
			Component->SetEnableGravity(Slot.bClaimedGravityEnabled);
			Component->SetNotifyRigidBodyCollision(Slot.bClaimedNotifyRigidBodyCollision);
			Component->SetCollisionEnabled(Slot.ClaimedCollisionEnabled);
			if (!Slot.bPreservedAuthoredCollisionProfile && !Slot.ClaimedCollisionProfile.IsNone())
			{
				Component->SetCollisionProfileName(Slot.ClaimedCollisionProfile);
			}
			Component->SetMobility(Slot.ClaimedMobility);
			for (const TPair<int32, bool>& Projection : Slot.ClaimedProjection)
			{
				if (FConstraintInstance* Constraint = Component->GetConstraintInstanceByIndex(Projection.Key))
				{
					if (Projection.Value) { Constraint->EnableProjection(); }
					else { Constraint->DisableProjection(); }
				}
			}
			for (const FUERLGenericRobotClaimedAngularDrive& SavedDrive : Slot.ClaimedAngularDrives)
			{
				if (FConstraintInstance* Constraint = Component->GetConstraintInstanceByIndex(SavedDrive.ConstraintIndex))
				{
					const FAngularDriveConstraint& Drive = SavedDrive.AngularDrive;
					Constraint->ProfileInstance.AngularDrive = Drive;
					Constraint->SetAngularDriveMode(Drive.AngularDriveMode);
					Constraint->SetOrientationDriveTwistAndSwing(
						Drive.TwistDrive.bEnablePositionDrive,
						Drive.SwingDrive.bEnablePositionDrive);
					Constraint->SetOrientationDriveSLERP(Drive.SlerpDrive.bEnablePositionDrive);
					Constraint->SetAngularVelocityDriveTwistAndSwing(
						Drive.TwistDrive.bEnableVelocityDrive,
						Drive.SwingDrive.bEnableVelocityDrive);
					Constraint->SetAngularVelocityDriveSLERP(Drive.SlerpDrive.bEnableVelocityDrive);
					const FConstraintDrive& ParamsSource = Drive.AngularDriveMode == EAngularDriveMode::SLERP
						? Drive.SlerpDrive
						: (Drive.TwistDrive.bEnablePositionDrive || Drive.TwistDrive.bEnableVelocityDrive
							? Drive.TwistDrive
							: Drive.SwingDrive);
					Constraint->SetAngularDriveParams(
						ParamsSource.Stiffness,
						ParamsSource.Damping,
						ParamsSource.MaxForce);
				}
			}
			if (Slot.bPreserveOwnerTransform && Slot.ClaimedAttachParent.IsValid())
			{
				Component->AttachToComponent(
					Slot.ClaimedAttachParent.Get(),
					FAttachmentTransformRules::SnapToTargetNotIncludingScale);
				Component->SetRelativeTransform(Slot.ClaimedRelativeTransform);
			}
			if (Slot.bPreserveOwnerTransform && Slot.Owner.IsValid())
			{
				Slot.Owner->SetActorTransform(Slot.ClaimedTransform, false, nullptr, ETeleportType::TeleportPhysics);
			}
		}
		if (Slot.bOwnsActor && Slot.Owner.IsValid())
		{
			Slot.Owner->Destroy();
		}
	}
	Slots.Reset();
}

bool SpawnGenericRobotSlots(
	UWorld& World,
	const FString& AssetPath,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	bool bClaimAuthoredActor,
	const TArray<FUERLSlotContext>& SlotContexts,
	TArray<FUERLGenericRobotSpawnedSlot>& OutSlots,
	FString& OutError,
	USkeletalMeshComponent* ExplicitClaimedComponent,
	const FTransform* ExplicitPlacementTransform)
{
	DestroyGenericRobotSpawnedSlots(OutSlots);
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *AssetPath);
	UPhysicsAsset* PhysicsAsset = Mesh ? Mesh->GetPhysicsAsset() : nullptr;
	if (!Mesh || !PhysicsAsset)
	{
		OutError = TEXT("generic Robot asset could not load a SkeletalMesh with a PhysicsAsset");
		return false;
	}
	AActor* AuthoredOwner = nullptr;
	USkeletalMeshComponent* AuthoredComponent = nullptr;
	if (bClaimAuthoredActor)
	{
		if (SlotContexts.Num() != 1)
		{
			OutError = TEXT("authored generic Robot requires exactly one Slot");
			return false;
		}
		if (ExplicitClaimedComponent)
		{
			if (ExplicitClaimedComponent->GetWorld() != &World
				|| ExplicitClaimedComponent->GetSkeletalMeshAsset() != Mesh)
			{
				OutError = TEXT("explicit claimed SkeletalMesh component does not belong to the World or asset");
				return false;
			}
			AuthoredComponent = ExplicitClaimedComponent;
			AuthoredOwner = ExplicitClaimedComponent->GetOwner();
		}
		for (TActorIterator<AActor> ActorIt(&World); !AuthoredComponent && ActorIt; ++ActorIt)
		{
			TInlineComponentArray<USkeletalMeshComponent*> Components(*ActorIt);
			for (USkeletalMeshComponent* Candidate : Components)
			{
				if (Candidate && Candidate->GetSkeletalMeshAsset() == Mesh)
				{
					if (AuthoredComponent)
					{
						OutError = TEXT("authored generic Robot found more than one matching SkeletalMesh component");
						return false;
					}
					AuthoredOwner = *ActorIt;
					AuthoredComponent = Candidate;
				}
			}
		}
		if (!AuthoredOwner || !AuthoredComponent)
		{
			OutError = TEXT("authored generic Robot found no matching SkeletalMesh component");
			return false;
		}
	}

	OutSlots.Reserve(SlotContexts.Num());
	for (const FUERLSlotContext& Context : SlotContexts)
	{
		if (Context.SlotId != OutSlots.Num())
		{
			OutError = TEXT("generic Robot requires contiguous Slot identities");
			DestroyGenericRobotSpawnedSlots(OutSlots);
			return false;
		}
		checkf(
			Context.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld
				|| !Context.EnvironmentActors.IsEmpty(),
			TEXT("isolated generic Robot Slot has no Environment owners"));
		const FQuat GroundRotation = FQuat::FindBetweenNormals(
			FVector::UpVector, Context.GroundNormal.GetSafeNormal());
		AActor* Owner = AuthoredOwner;
		USkeletalMeshComponent* Component = AuthoredComponent;
		const bool bOwnsActor = !bClaimAuthoredActor;
		if (bOwnsActor)
		{
			Owner = World.SpawnActor<AActor>(
				AActor::StaticClass(), Context.Origin, GroundRotation.Rotator());
		}
		if (!Owner)
		{
			OutError = FString::Printf(TEXT("failed to spawn generic Robot Actor for Slot %d"), Context.SlotId);
			DestroyGenericRobotSpawnedSlots(OutSlots);
			return false;
		}

		if (bOwnsActor)
		{
			Component = NewObject<USkeletalMeshComponent>(Owner, TEXT("RobotSkeletalMesh"));
			Owner->SetRootComponent(Component);
		}
		checkf(Component, TEXT("generic Robot SkeletalMesh component is missing"));
		const FVector PlacementOrigin = bOwnsActor
			? (ExplicitPlacementTransform ? ExplicitPlacementTransform->GetLocation() : Context.Origin)
			: Owner->GetActorLocation();
		const FQuat PlacementRotation = bOwnsActor
			? (ExplicitPlacementTransform ? ExplicitPlacementTransform->GetRotation() : GroundRotation)
			: Owner->GetActorQuat();
		const FTransform ClaimedTransform = bOwnsActor ? FTransform::Identity : Owner->GetActorTransform();
		const FName ClaimedCollisionProfile = bOwnsActor ? NAME_None : Component->GetCollisionProfileName();
		const TEnumAsByte<EComponentMobility::Type> ClaimedMobility = Component->Mobility;
		const TEnumAsByte<ECollisionEnabled::Type> ClaimedCollisionEnabled = Component->GetCollisionEnabled();
		const bool bClaimedNotifyRigidBodyCollision = ReadUERLChaosRootNotifyRigidBodyCollision(Component);
		const bool bClaimedGravityEnabled = Component->IsGravityEnabled();
		const bool bClaimedTickEnabled = Component->IsComponentTickEnabled();
		const bool bClaimedSimulatePhysics = Component->IsSimulatingPhysics();
		USceneComponent* const ClaimedAttachParent = Component->GetAttachParent();
		const FTransform ClaimedRelativeTransform = Component->GetRelativeTransform();
		const FQuat SlotGroundRotation = bOwnsActor
			? GroundRotation
			: FRotator(0.0f, Owner->GetActorRotation().Yaw, 0.0f).Quaternion();
		if (bOwnsActor)
		{
			Owner->SetActorLocationAndRotation(
				PlacementOrigin, PlacementRotation.Rotator(), false, nullptr, ETeleportType::TeleportPhysics);
		}
		Component->SetMobility(EComponentMobility::Movable);
		if (bOwnsActor)
		{
			Component->SetWorldLocationAndRotation(PlacementOrigin, PlacementRotation);
			Component->SetSkeletalMeshAsset(Mesh);
			Component->SetPhysicsAsset(PhysicsAsset, true);
		}
		const bool bUnconfiguredDefaultCollision =
			Component->GetCollisionEnabled() == ECollisionEnabled::NoCollision
			&& Component->GetCollisionProfileName() == UCollisionProfile::NoCollision_ProfileName;
		const bool bApplyDefaultRobotCollision =
			!Context.bPreserveAuthoredCollisionProfile || bOwnsActor || bUnconfiguredDefaultCollision;
		if (bApplyDefaultRobotCollision)
		{
			Context.CollisionProfile.ApplyRobot(*Component);
			Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		}
		else if (Component->GetCollisionEnabled() != ECollisionEnabled::QueryAndPhysics)
		{
			Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		}
		if (bOwnsActor)
		{
			Component->SetGenerateOverlapEvents(false);
			if (!FApp::CanEverRender())
			{
				Component->SetNotifyRigidBodyCollision(false);
				Component->bUpdateOverlapsOnAnimationFinalize = false;
				Component->SetCastShadow(false);
			}
			else
			{
				Component->SetNotifyRigidBodyCollision(true);
			}
		}
		else
		{
			Component->SetNotifyRigidBodyCollision(true);
		}
		if (!Component->IsRegistered())
		{
			Component->RegisterComponent();
		}
		const bool bComponentIsOwnerRoot = !bOwnsActor && Owner && Owner->GetRootComponent() == Component;
		const bool bFloatingRoot = Topology.BodyMotionTypes.IsValidIndex(Topology.RootBodyIndex)
			&& Topology.BodyMotionTypes[Topology.RootBodyIndex] == EUERLBodyMotionType::Simulated;
		if (bFloatingRoot)
		{
			Component->PrimaryComponentTick.bCanEverTick = true;
			Component->SetComponentTickEnabled(true);
			Component->PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::SimulationUpatesComponentTransform;
			if (UPhysicsAsset* PhysicsAssetForRoot = Component->GetPhysicsAsset())
			{
				const int32 RootPhysicsBodyIndex = PhysicsAssetForRoot->FindBodyIndex(
					Topology.BodyNames[Topology.RootBodyIndex]);
				if (RootPhysicsBodyIndex != INDEX_NONE)
				{
					Component->SetRootBodyIndex(RootPhysicsBodyIndex);
				}
			}
			Component->RegisterEndPhysicsTick(true);
		}
		Component->SetEnableGravity(true);
		FUERLGenericRobotSpawnedSlot& Slot = OutSlots.AddDefaulted_GetRef();
		Slot.Owner = Owner;
		Slot.Component = Component;
		Slot.bOwnsActor = bOwnsActor;
		Slot.bPreserveOwnerTransform = !bOwnsActor && !bComponentIsOwnerRoot;
		Slot.bPreservedAuthoredCollisionProfile = !bApplyDefaultRobotCollision;
		Slot.ClaimedTransform = ClaimedTransform;
		Slot.ClaimedMobility = ClaimedMobility;
		Slot.ClaimedCollisionEnabled = ClaimedCollisionEnabled;
		Slot.ClaimedCollisionProfile = ClaimedCollisionProfile;
		Slot.bClaimedNotifyRigidBodyCollision = bClaimedNotifyRigidBodyCollision;
		Slot.bClaimedGravityEnabled = bClaimedGravityEnabled;
		Slot.bClaimedTickEnabled = bClaimedTickEnabled;
		Slot.bHasClaimedSettings = !bOwnsActor;
		Slot.bClaimedSimulatePhysics = bClaimedSimulatePhysics;
		Slot.ClaimedAttachParent = ClaimedAttachParent;
		Slot.ClaimedRelativeTransform = ClaimedRelativeTransform;
		Slot.ClaimedPhysMaterialOverride.Reset(bOwnsActor ? nullptr : Component->GetPhysicsMaterialOverride());
		const FTransform SlotFrame(SlotGroundRotation, PlacementOrigin);
		const FTransform CanonicalFrame = !bOwnsActor && bFloatingRoot
			? Component->GetComponentTransform() : SlotFrame;
		if (!InitializeUERLChaosRobotBodies(
			*Component,
			Topology,
			bOwnsActor,
			Context.bPreserveAuthoredCollisionProfile,
			Context.CollisionProfile,
			Context.SlotId,
			CanonicalFrame,
			SlotGroundRotation,
			Slot.BodyInstances,
			Slot.CanonicalBodies,
			OutError))
		{
			DestroyGenericRobotSpawnedSlots(OutSlots);
			return false;
		}

		Slot.Origin = PlacementOrigin;
		Slot.GroundRotation = SlotGroundRotation;
		Slot.CollisionProfile = Context.CollisionProfile;
		Slot.TerrainQueryActors = Context.TerrainQueryActors;
		Slot.TerrainQueryPurpose = Context.TerrainQueryPurpose;
		Slot.GroundTraceChannel = Context.GroundTraceChannel;
		Slot.bWorldUpObservationFrame =
			Context.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
		Slot.TerrainHalfExtent = Context.TerrainHalfExtent;
		Slot.TerrainBoundsOriginOffset = Context.TerrainBoundsOriginOffset;
		Slot.bTerrainBoundsValid = Context.bTerrainBoundsValid;
		Slot.Targets.SetNum(Actuators.Num());
		for (int32 ActuatorIndex = 0; ActuatorIndex < Actuators.Num(); ++ActuatorIndex)
		{
			Slot.Targets[ActuatorIndex] = Actuators[ActuatorIndex].TargetMode == TEXT("position")
				? static_cast<float>(Actuators[ActuatorIndex].DefaultPosition) : 0.0f;
		}
		Slot.BoneIndices.Reserve(Topology.BodyNames.Num());
		for (const FName BodyName : Topology.BodyNames)
		{
			const int32 BoneIndex = Component->GetBoneIndex(BodyName);
			if (BoneIndex == INDEX_NONE)
			{
				OutError = FString::Printf(
					TEXT("generic Robot SkeletalMesh has no reflected body bone '%s'"),
					*BodyName.ToString());
				DestroyGenericRobotSpawnedSlots(OutSlots);
				return false;
			}
			Slot.BoneIndices.Add(BoneIndex);
		}
		if (!ResolveGenericRobotRuntimeConstraintIndices(*Component, Topology, Slot.ConstraintIndices, OutError))
		{
			DestroyGenericRobotSpawnedSlots(OutSlots);
			return false;
		}
		Slot.Constraints.Reserve(Slot.ConstraintIndices.Num());
		for (const int32 ConstraintIndex : Slot.ConstraintIndices)
		{
			FConstraintInstance* Constraint = Component->GetConstraintInstanceByIndex(ConstraintIndex);
			checkf(Constraint, TEXT("generic Robot runtime constraint %d is missing"), ConstraintIndex);
			Slot.Constraints.Add(Constraint);
			if (!bOwnsActor)
			{
				Slot.ClaimedProjection.Emplace(ConstraintIndex, Constraint->IsProjectionEnabled());
				FUERLGenericRobotClaimedAngularDrive& SavedDrive = Slot.ClaimedAngularDrives.AddDefaulted_GetRef();
				SavedDrive.ConstraintIndex = ConstraintIndex;
				SavedDrive.AngularDrive = Constraint->ProfileInstance.AngularDrive;
			}
			// Projection changes joint poses outside the velocity solve. Robot
			// feedback must describe one physical trajectory in train and deploy.
			Constraint->DisableProjection();
			Constraint->SetLinearPositionDrive(false, false, false);
			Constraint->SetLinearVelocityDrive(false, false, false);
			Constraint->SetOrientationDriveTwistAndSwing(false, false);
			Constraint->SetOrientationDriveSLERP(false);
			Constraint->SetAngularVelocityDriveTwistAndSwing(false, false);
			Constraint->SetAngularVelocityDriveSLERP(false);
		}
		ConfigureGenericRobotRevoluteAngularDrives(*Component, Slot.ConstraintIndices, Actuators);
		Component->WakeAllRigidBodies();
		if (!FApp::CanEverRender())
		{
			Component->SetComponentTickEnabled(false);
			FinalizeUERLChaosHeadlessBodyBlend(*Component);
		}
	}
	return true;
}
