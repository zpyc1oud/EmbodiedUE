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
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "ReferenceSkeleton.h"
#include "UObject/UObjectGlobals.h"

namespace UERLGenericRobotAssetLoaderDetail
{
	struct FClaimedComponentSnapshot
	{
		FTransform ClaimedTransform = FTransform::Identity;
		FName ClaimedCollisionProfile = NAME_None;
		TEnumAsByte<EComponentMobility::Type> ClaimedMobility = EComponentMobility::Movable;
		TEnumAsByte<ECollisionEnabled::Type> ClaimedCollisionEnabled = ECollisionEnabled::NoCollision;
		bool bClaimedNotifyRigidBodyCollision = false;
		bool bClaimedGravityEnabled = false;
		bool bClaimedTickEnabled = false;
		bool bClaimedSimulatePhysics = false;
		USceneComponent* ClaimedAttachParent = nullptr;
		FTransform ClaimedRelativeTransform = FTransform::Identity;
	};

	void RestoreClaimedAngularDrive(FConstraintInstance& Constraint, const FAngularDriveConstraint& Drive)
	{
		Constraint.ProfileInstance.AngularDrive = Drive;
		Constraint.SetAngularDriveMode(Drive.AngularDriveMode);
		Constraint.SetOrientationDriveTwistAndSwing(
			Drive.TwistDrive.bEnablePositionDrive,
			Drive.SwingDrive.bEnablePositionDrive);
		Constraint.SetOrientationDriveSLERP(Drive.SlerpDrive.bEnablePositionDrive);
		Constraint.SetAngularVelocityDriveTwistAndSwing(
			Drive.TwistDrive.bEnableVelocityDrive,
			Drive.SwingDrive.bEnableVelocityDrive);
		Constraint.SetAngularVelocityDriveSLERP(Drive.SlerpDrive.bEnableVelocityDrive);
		const FConstraintDrive& ParamsSource = Drive.AngularDriveMode == EAngularDriveMode::SLERP
			? Drive.SlerpDrive
			: (Drive.TwistDrive.bEnablePositionDrive || Drive.TwistDrive.bEnableVelocityDrive
				? Drive.TwistDrive
				: Drive.SwingDrive);
		Constraint.SetAngularDriveParams(
			ParamsSource.Stiffness,
			ParamsSource.Damping,
			ParamsSource.MaxForce);
	}

	void RestoreClaimedSlotSettings(const FUERLGenericRobotSpawnedSlot& Slot)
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
				RestoreClaimedAngularDrive(*Constraint, SavedDrive.AngularDrive);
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

	bool ResolveAuthoredRobotTarget(
		UWorld& World,
		USkeletalMesh* Mesh,
		int32 SlotCount,
		USkeletalMeshComponent* ExplicitClaimedComponent,
		AActor*& OutOwner,
		USkeletalMeshComponent*& OutComponent,
		FString& OutError)
	{
		if (SlotCount != 1)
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
			OutComponent = ExplicitClaimedComponent;
			OutOwner = ExplicitClaimedComponent->GetOwner();
		}
		for (TActorIterator<AActor> ActorIt(&World); !OutComponent && ActorIt; ++ActorIt)
		{
			TInlineComponentArray<USkeletalMeshComponent*> Components(*ActorIt);
			for (USkeletalMeshComponent* Candidate : Components)
			{
				if (Candidate && Candidate->GetSkeletalMeshAsset() == Mesh)
				{
					if (OutComponent)
					{
						OutError = TEXT("authored generic Robot found more than one matching SkeletalMesh component");
						return false;
					}
					OutOwner = *ActorIt;
					OutComponent = Candidate;
				}
			}
		}
		if (!OutOwner || !OutComponent)
		{
			OutError = TEXT("authored generic Robot found no matching SkeletalMesh component");
			return false;
		}
		return true;
	}

	FClaimedComponentSnapshot CaptureComponentSnapshot(
		const AActor& Owner,
		const USkeletalMeshComponent& Component,
		bool bOwnsActor)
	{
		FClaimedComponentSnapshot Snapshot;
		Snapshot.ClaimedTransform = bOwnsActor ? FTransform::Identity : Owner.GetActorTransform();
		Snapshot.ClaimedCollisionProfile = bOwnsActor ? NAME_None : Component.GetCollisionProfileName();
		Snapshot.ClaimedMobility = Component.Mobility;
		Snapshot.ClaimedCollisionEnabled = Component.GetCollisionEnabled();
		Snapshot.bClaimedNotifyRigidBodyCollision = ReadUERLChaosRootNotifyRigidBodyCollision(&Component);
		Snapshot.bClaimedGravityEnabled = Component.IsGravityEnabled();
		Snapshot.bClaimedTickEnabled = Component.IsComponentTickEnabled();
		Snapshot.bClaimedSimulatePhysics = Component.IsSimulatingPhysics();
		Snapshot.ClaimedAttachParent = Component.GetAttachParent();
		Snapshot.ClaimedRelativeTransform = Component.GetRelativeTransform();
		return Snapshot;
	}

	bool ConfigureComponentCollisionAndPhysics(
		USkeletalMeshComponent& Component,
		const FUERLRobotTopology& Topology,
		const FUERLSlotContext& Context,
		bool bOwnsActor,
		bool bFloatingRoot)
	{
		const bool bUnconfiguredDefaultCollision =
			Component.GetCollisionEnabled() == ECollisionEnabled::NoCollision
			&& Component.GetCollisionProfileName() == UCollisionProfile::NoCollision_ProfileName;
		const bool bApplyDefaultRobotCollision =
			!Context.bPreserveAuthoredCollisionProfile || bOwnsActor || bUnconfiguredDefaultCollision;
		if (bApplyDefaultRobotCollision)
		{
			Context.CollisionProfile.ApplyRobot(Component);
			Component.SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		}
		else if (Component.GetCollisionEnabled() != ECollisionEnabled::QueryAndPhysics)
		{
			Component.SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		}
		if (bOwnsActor)
		{
			Component.SetGenerateOverlapEvents(false);
			if (!FApp::CanEverRender())
			{
				Component.SetNotifyRigidBodyCollision(false);
				Component.bUpdateOverlapsOnAnimationFinalize = false;
				Component.SetCastShadow(false);
			}
			else
			{
				Component.SetNotifyRigidBodyCollision(true);
			}
		}
		else
		{
			Component.SetNotifyRigidBodyCollision(true);
		}
		if (!Component.IsRegistered())
		{
			Component.RegisterComponent();
		}
		if (bFloatingRoot)
		{
			Component.PrimaryComponentTick.bCanEverTick = true;
			Component.SetComponentTickEnabled(true);
			Component.PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::SimulationUpatesComponentTransform;
			if (UPhysicsAsset* PhysicsAssetForRoot = Component.GetPhysicsAsset())
			{
				const int32 RootPhysicsBodyIndex = PhysicsAssetForRoot->FindBodyIndex(
					Topology.BodyNames[Topology.RootBodyIndex]);
				if (RootPhysicsBodyIndex != INDEX_NONE)
				{
					Component.SetRootBodyIndex(RootPhysicsBodyIndex);
				}
			}
			Component.RegisterEndPhysicsTick(true);
		}
		Component.SetEnableGravity(true);
		return bApplyDefaultRobotCollision;
	}

	void ApplySlotMetadataAndSnapshot(
		AActor* Owner,
		USkeletalMeshComponent* Component,
		const FUERLSlotContext& Context,
		const FClaimedComponentSnapshot& Snapshot,
		bool bOwnsActor,
		bool bComponentIsOwnerRoot,
		bool bAppliedDefaultCollision,
		const FVector& PlacementOrigin,
		const FQuat& SlotGroundRotation,
		FUERLGenericRobotSpawnedSlot& InOutSlot)
	{
		InOutSlot.Owner = Owner;
		InOutSlot.Component = Component;
		InOutSlot.bOwnsActor = bOwnsActor;
		InOutSlot.bPreserveOwnerTransform = !bOwnsActor && !bComponentIsOwnerRoot;
		InOutSlot.bPreservedAuthoredCollisionProfile = !bAppliedDefaultCollision;
		InOutSlot.ClaimedTransform = Snapshot.ClaimedTransform;
		InOutSlot.ClaimedMobility = Snapshot.ClaimedMobility;
		InOutSlot.ClaimedCollisionEnabled = Snapshot.ClaimedCollisionEnabled;
		InOutSlot.ClaimedCollisionProfile = Snapshot.ClaimedCollisionProfile;
		InOutSlot.bClaimedNotifyRigidBodyCollision = Snapshot.bClaimedNotifyRigidBodyCollision;
		InOutSlot.bClaimedGravityEnabled = Snapshot.bClaimedGravityEnabled;
		InOutSlot.bClaimedTickEnabled = Snapshot.bClaimedTickEnabled;
		InOutSlot.bHasClaimedSettings = !bOwnsActor;
		InOutSlot.bClaimedSimulatePhysics = Snapshot.bClaimedSimulatePhysics;
		InOutSlot.ClaimedAttachParent = Snapshot.ClaimedAttachParent;
		InOutSlot.ClaimedRelativeTransform = Snapshot.ClaimedRelativeTransform;
		InOutSlot.ClaimedPhysMaterialOverride.Reset(bOwnsActor ? nullptr : Component->GetPhysicsMaterialOverride());
		InOutSlot.Origin = PlacementOrigin;
		InOutSlot.GroundRotation = SlotGroundRotation;
		InOutSlot.CollisionProfile = Context.CollisionProfile;
		InOutSlot.TerrainQueryActors = Context.TerrainQueryActors;
		InOutSlot.TerrainQueryPurpose = Context.TerrainQueryPurpose;
		InOutSlot.GroundTraceChannel = Context.GroundTraceChannel;
		InOutSlot.bWorldUpObservationFrame =
			Context.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
		InOutSlot.TerrainHalfExtent = Context.TerrainHalfExtent;
		InOutSlot.TerrainBoundsOriginOffset = Context.TerrainBoundsOriginOffset;
		InOutSlot.bTerrainBoundsValid = Context.bTerrainBoundsValid;
	}

	bool BindSlotBonesAndConstraints(
		USkeletalMeshComponent& Component,
		const FUERLRobotTopology& Topology,
		TConstArrayView<FUERLActuatorConfig> Actuators,
		bool bOwnsActor,
		FUERLGenericRobotSpawnedSlot& InOutSlot,
		FString& OutError)
	{
		InOutSlot.Targets.SetNum(Actuators.Num());
		for (int32 ActuatorIndex = 0; ActuatorIndex < Actuators.Num(); ++ActuatorIndex)
		{
			InOutSlot.Targets[ActuatorIndex] = Actuators[ActuatorIndex].TargetMode == TEXT("position")
				? static_cast<float>(Actuators[ActuatorIndex].DefaultPosition) : 0.0f;
		}
		InOutSlot.BoneIndices.Reserve(Topology.BodyNames.Num());
		for (const FName BodyName : Topology.BodyNames)
		{
			const int32 BoneIndex = Component.GetBoneIndex(BodyName);
			if (BoneIndex == INDEX_NONE)
			{
				OutError = FString::Printf(
					TEXT("generic Robot SkeletalMesh has no reflected body bone '%s'"),
					*BodyName.ToString());
				return false;
			}
			InOutSlot.BoneIndices.Add(BoneIndex);
		}
		if (!ResolveGenericRobotRuntimeConstraintIndices(Component, Topology, InOutSlot.ConstraintIndices, OutError))
		{
			return false;
		}
		for (const int32 ConstraintIndex : InOutSlot.ConstraintIndices)
		{
			FConstraintInstance* Constraint = Component.GetConstraintInstanceByIndex(ConstraintIndex);
			checkf(Constraint, TEXT("generic Robot runtime constraint %d is missing"), ConstraintIndex);
			if (!bOwnsActor)
			{
				InOutSlot.ClaimedProjection.Emplace(ConstraintIndex, Constraint->IsProjectionEnabled());
				FUERLGenericRobotClaimedAngularDrive& SavedDrive = InOutSlot.ClaimedAngularDrives.AddDefaulted_GetRef();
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
		ConfigureGenericRobotRevoluteAngularDrives(Component, InOutSlot.ConstraintIndices, Actuators);
		Component.WakeAllRigidBodies();
		if (!FApp::CanEverRender())
		{
			Component.SetComponentTickEnabled(false);
			FinalizeUERLChaosHeadlessBodyBlend(Component);
		}
		return true;
	}

	bool SpawnSingleGenericRobotSlot(
		UWorld& World,
		USkeletalMesh* Mesh,
		UPhysicsAsset* PhysicsAsset,
		const FUERLRobotTopology& Topology,
		TConstArrayView<FUERLActuatorConfig> Actuators,
		bool bClaimAuthoredActor,
		AActor* AuthoredOwner,
		USkeletalMeshComponent* AuthoredComponent,
		const FUERLSlotContext& Context,
		const FTransform* ExplicitPlacementTransform,
		TArray<FUERLGenericRobotSpawnedSlot>& OutSlots,
		FString& OutError)
	{
		if (Context.SlotId != OutSlots.Num())
		{
			OutError = TEXT("generic Robot requires contiguous Slot identities");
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
		const FClaimedComponentSnapshot Snapshot = CaptureComponentSnapshot(*Owner, *Component, bOwnsActor);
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

		const bool bComponentIsOwnerRoot = !bOwnsActor && Owner && Owner->GetRootComponent() == Component;
		const bool bFloatingRoot = Topology.BodyMotionTypes.IsValidIndex(Topology.RootBodyIndex)
			&& Topology.BodyMotionTypes[Topology.RootBodyIndex] == EUERLBodyMotionType::Simulated;
		const bool bAppliedDefaultCollision = ConfigureComponentCollisionAndPhysics(
			*Component, Topology, Context, bOwnsActor, bFloatingRoot);

		FUERLGenericRobotSpawnedSlot& Slot = OutSlots.AddDefaulted_GetRef();
		ApplySlotMetadataAndSnapshot(
			Owner, Component, Context, Snapshot, bOwnsActor, bComponentIsOwnerRoot,
			bAppliedDefaultCollision, PlacementOrigin, SlotGroundRotation, Slot);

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
			Slot.CanonicalBodies,
			OutError))
		{
			return false;
		}
		return BindSlotBonesAndConstraints(*Component, Topology, Actuators, bOwnsActor, Slot, OutError);
	}
}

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
			UERLGenericRobotAssetLoaderDetail::RestoreClaimedSlotSettings(Slot);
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
	using namespace UERLGenericRobotAssetLoaderDetail;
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
	if (bClaimAuthoredActor
		&& !ResolveAuthoredRobotTarget(
			World, Mesh, SlotContexts.Num(), ExplicitClaimedComponent, AuthoredOwner, AuthoredComponent, OutError))
	{
		return false;
	}

	OutSlots.Reserve(SlotContexts.Num());
	for (const FUERLSlotContext& Context : SlotContexts)
	{
		if (!SpawnSingleGenericRobotSlot(
			World, Mesh, PhysicsAsset, Topology, Actuators, bClaimAuthoredActor,
			AuthoredOwner, AuthoredComponent, Context, ExplicitPlacementTransform, OutSlots, OutError))
		{
			DestroyGenericRobotSpawnedSlots(OutSlots);
			return false;
		}
	}
	return true;
}
