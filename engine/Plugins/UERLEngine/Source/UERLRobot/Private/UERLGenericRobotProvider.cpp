#include "UERLGenericRobotProvider.h"

#include "UERLBatchBinding.h"
#include "UERLInputProvider.h"
#include "UERLGenericRobotAssetLoader.h"
#include "Chaos/UERLGenericRobotContactListener.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotObservationSampler.h"
#include "UERLGenericRobotResetApplier.h"
#include "UERLGenericRobotStateFields.h"
#include "UERLPhysicsBackend.h"
#include "UERLRobotLog.h"
#include "UERLRobotObservationPlan.h"

#include "Async/ParallelFor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformMisc.h"
#include "Misc/App.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include <limits>

namespace UERLGenericRobot
{
	const FName RobotId(TEXT("uerl.robot.skeletal_mesh"));
	const FName ClaimAuthoredActor(TEXT("robot.claim_authored_actor"));
	const FName SolverStepCommands(TEXT("robot.solver_step_commands"));
}
namespace
{
	class FUERLGenericRobot final : public IUERLRobot
	{
		struct FSlot
		{
			TWeakObjectPtr<AActor> Owner;
			TWeakObjectPtr<USkeletalMeshComponent> Component;
			TWeakObjectPtr<UERLGenericRobotContactListener> ContactListener;
			TUniquePtr<FGenericRobotContactState> ContactState;
			TArray<int32> BoneIndices;
			TArray<int32> ConstraintIndices;
			TArray<AActor*> ResolvedTerrainQueryActors;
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
			mutable bool bTerrainBoundary = false;
			mutable bool bHasRootTransformCheck = false;
			mutable bool bLastRootTransformValid = true;
			TArray<FUERLGenericRobotCanonicalBody> CanonicalBodies;
			TArray<float> Targets;
			mutable TArray<FHitResult> SupportTraceHits;
			mutable TArray<FHitResult> TerrainTraceHits;
			mutable TArray<float> TerrainHeightValues;
			mutable TArray<FVector> TerrainHeightWorldHits;
			mutable TArray<uint8> TerrainHeightHitValid;
			mutable TArray<FVector> GroundClearanceWorldHits;
			mutable TArray<uint8> GroundClearanceHitValid;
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

	public:
		virtual void FillInputSlotBinding(int32 SlotId, FUERLInputSlotBinding& Binding) const override
		{
			if (!Slots.IsValidIndex(SlotId)) { return; }
			Binding.Robot = Slots[SlotId].Component;
			auto AddReader = [&](const FString& Name, int32 BodyIndex)
			{
				Binding.TransformReaders.Add(Name, [this, SlotId, BodyIndex](FTransform& Value, FString& Error)
				{
					if (!Slots.IsValidIndex(SlotId) || !Slots[SlotId].Component.IsValid())
					{ Error = TEXT("input attachment Robot is unavailable"); return false; }
					Value = ObservedBodyWorldTransform(Slots[SlotId], BodyIndex); return true;
				});
			};
			for (int32 I = 0; I < Topology.BodyNames.Num(); ++I) { AddReader(Topology.BodyNames[I].ToString(), I); }
			AddReader(TEXT("root"), Topology.RootBodyIndex);
		}

		FUERLGenericRobot(
			FString InAssetPath,
			FUERLRobotTopology InTopology,
			const TArray<FUERLFieldDescriptor>& InAvailableStateFields,
			TArray<FUERLActuatorConfig> InActuators,
			TArray<FUERLResetBinding> InResetBindings,
			bool bInClaimAuthoredActor,
			bool bInSolverStepCommands,
			USkeletalMeshComponent* InClaimedComponent,
			const FTransform& InPlacementTransform,
			bool bInHasPlacementTransform)
			: AssetPath(MoveTemp(InAssetPath))
			, Topology(MoveTemp(InTopology))
			, AvailableStateFields(InAvailableStateFields)
			, Actuators(MoveTemp(InActuators))
			, ResetBindings(MoveTemp(InResetBindings))
			, bClaimAuthoredActor(bInClaimAuthoredActor)
			, bSolverStepCommands(bInSolverStepCommands)
			, ClaimedComponent(InClaimedComponent)
			, PlacementTransform(InPlacementTransform)
			, bHasPlacementTransform(bInHasPlacementTransform)
		{
			bFloatingRoot = Topology.BodyMotionTypes.IsValidIndex(Topology.RootBodyIndex)
				&& Topology.BodyMotionTypes[Topology.RootBodyIndex] == EUERLBodyMotionType::Simulated;
			ParentBodyIndices.Init(INDEX_NONE, Topology.BodyNames.Num());
			for (const FUERLJointTopology& Joint : Topology.Joints)
			{
				ParentBodyIndices[Joint.ChildBodyIndex] = Joint.ParentBodyIndex;
			}
			for (const FUERLActuatorConfig& Actuator : Actuators)
			{
				if (IsGenericRobotDriveActuator(Actuator))
				{
					DriveActuators.Add(Actuator);
				}
			}
		}

		virtual bool PrepareState(
			const TArray<FUERLFieldDescriptor>& SelectedStateFields,
			FString& OutError) override
		{
			TArray<FUERLFieldDescriptor> SelectedRobotFields;
			SelectRobotObservationFields(AvailableStateFields, SelectedStateFields, SelectedRobotFields);
			ContactSupportBodyIndices.Reset();
			ContactForceBodyIndices.Reset();
			if (!CompileRobotObservationPlan(Topology, SelectedRobotFields, Plan, OutError))
			{
				return false;
			}
			for (const FUERLRobotObservationPlanEntry& Entry : Plan)
			{
				if (Entry.Type == EUERLObservationType::Contact)
				{
					ContactSupportBodyIndices.AddUnique(Entry.BodyIndex);
				}
				else if (Entry.Type == EUERLObservationType::ContactForce)
				{
					ContactForceBodyIndices.AddUnique(Entry.BodyIndex);
				}
			}
			return true;
		}

		virtual bool SpawnIntoSlots(
			UWorld& World,
			const TArray<FUERLSlotContext>& SlotContexts,
			FString& OutError) override
		{
			DestroySlots();
			TArray<FUERLGenericRobotSpawnedSlot> Spawned;
			if (!SpawnGenericRobotSlots(
				World,
				AssetPath,
				Topology,
				Actuators,
				bClaimAuthoredActor,
				SlotContexts,
				Spawned,
				OutError,
				ClaimedComponent,
				bHasPlacementTransform ? &PlacementTransform : nullptr))
			{
				return false;
			}
			Slots.Reserve(Spawned.Num());
			for (FUERLGenericRobotSpawnedSlot& Item : Spawned)
			{
				FSlot& Slot = Slots.AddDefaulted_GetRef();
				Slot.Owner = Item.Owner;
				Slot.Component = Item.Component;
				Slot.ContactListener = Item.ContactListener;
				Slot.ContactState = MoveTemp(Item.ContactState);
				Slot.BoneIndices = MoveTemp(Item.BoneIndices);
				Slot.ConstraintIndices = MoveTemp(Item.ConstraintIndices);
				Slot.Origin = Item.Origin;
				Slot.GroundRotation = Item.GroundRotation;
				Slot.CollisionProfile = Item.CollisionProfile;
				Slot.TerrainQueryActors = MoveTemp(Item.TerrainQueryActors);
				Slot.ResolvedTerrainQueryActors.Reset(Slot.TerrainQueryActors.Num());
				for (const TWeakObjectPtr<AActor>& WeakActor : Slot.TerrainQueryActors)
				{
					if (AActor* RawActor = WeakActor.Get())
					{
						Slot.ResolvedTerrainQueryActors.Add(RawActor);
					}
				}
				Slot.TerrainQueryPurpose = Item.TerrainQueryPurpose;
				Slot.GroundTraceChannel = Item.GroundTraceChannel;
				Slot.bWorldUpObservationFrame = Item.bWorldUpObservationFrame;
				Slot.TerrainHalfExtent = Item.TerrainHalfExtent;
				Slot.TerrainBoundsOriginOffset = Item.TerrainBoundsOriginOffset;
				Slot.bTerrainBoundsValid = Item.bTerrainBoundsValid;
				Slot.CanonicalBodies = MoveTemp(Item.CanonicalBodies);
				Slot.Targets = MoveTemp(Item.Targets);
				Slot.TerrainHeightValues.SetNumUninitialized(UERLTerrainHeightScanWidth);
				Slot.TerrainHeightWorldHits.SetNumZeroed(UERLTerrainHeightScanWidth);
				Slot.TerrainHeightHitValid.SetNumZeroed(UERLTerrainHeightScanWidth);
				Slot.GroundClearanceWorldHits.SetNumZeroed(Topology.BodyNames.Num());
				Slot.GroundClearanceHitValid.SetNumZeroed(Topology.BodyNames.Num());
				Slot.bOwnsActor = Item.bOwnsActor;
				Slot.bPreserveOwnerTransform = Item.bPreserveOwnerTransform;
				Slot.bPreservedAuthoredCollisionProfile = Item.bPreservedAuthoredCollisionProfile;
				Slot.ClaimedTransform = Item.ClaimedTransform;
				Slot.ClaimedMobility = Item.ClaimedMobility;
				Slot.ClaimedCollisionEnabled = Item.ClaimedCollisionEnabled;
				Slot.ClaimedCollisionProfile = Item.ClaimedCollisionProfile;
				Slot.bClaimedNotifyRigidBodyCollision = Item.bClaimedNotifyRigidBodyCollision;
				Slot.bClaimedGravityEnabled = Item.bClaimedGravityEnabled;
				Slot.bClaimedTickEnabled = Item.bClaimedTickEnabled;
				Slot.bHasClaimedSettings = Item.bHasClaimedSettings;
				Slot.bClaimedSimulatePhysics = Item.bClaimedSimulatePhysics;
				Slot.ClaimedAttachParent = Item.ClaimedAttachParent;
				Slot.ClaimedRelativeTransform = Item.ClaimedRelativeTransform;
				Slot.ClaimedProjection = MoveTemp(Item.ClaimedProjection);
				Slot.ClaimedAngularDrives = MoveTemp(Item.ClaimedAngularDrives);
				Slot.ClaimedPhysMaterialOverride = MoveTemp(Item.ClaimedPhysMaterialOverride);
			}
			PhysicsBackend = CreateUERLChaosPhysicsBackend(&World);
			TArray<FUERLSlotRuntimeBinding> Bindings;
			BuildPhysicsModelAndBindings(Bindings);
			if (!PhysicsBackend->BindSlots(PhysicsModel, Bindings, OutError))
			{
				DestroySlots();
				return false;
			}
			return true;
		}

		virtual bool ApplyCommands(const FUERLNamedActionReader& Reader, FString& OutError) override
		{
			if (Reader.NumRows() != Slots.Num())
			{
				OutError = TEXT("generic SkeletalMesh Robot Action batch has the wrong number of rows");
				return false;
			}
			if (Actuators.IsEmpty())
			{
				OutError = TEXT("generic SkeletalMesh Robot has no indexed actuators");
				return false;
			}
			const FUERLBatchFieldBinding* ActionBinding = Reader.ResolveAction(FName(TEXT("robot.actuator.target")));
			if (!ActionBinding)
			{
				OutError = TEXT("generic SkeletalMesh Robot could not read robot.actuator.target");
				return false;
			}
			const int32 TargetsPerSlot = Actuators.Num();
			CachedPhysicsControl.NumSlots = Slots.Num();
			CachedPhysicsControl.TargetsPerSlot = TargetsPerSlot;
			CachedPhysicsControl.JointTargets.SetNumUninitialized(Slots.Num() * TargetsPerSlot);
			CachedPhysicsControl.SlotTorqueScale.Init(CurrentTorqueScale, Slots.Num());
			CachedPhysicsControl.DirtySlotIndices.Reset();
			for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
			{
				FSlot& Slot = Slots[SlotId];
				if (!Reader.ReadVector(SlotId, *ActionBinding, Slot.Targets))
				{
					OutError = TEXT("generic SkeletalMesh Robot could not read robot.actuator.target");
					return false;
				}
				if (Slot.Targets.Num() != TargetsPerSlot)
				{
					OutError = TEXT("generic SkeletalMesh Robot actuator target width mismatch");
					return false;
				}
				FMemory::Memcpy(
					CachedPhysicsControl.JointTargets.GetData() + SlotId * TargetsPerSlot,
					Slot.Targets.GetData(),
					static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
			}
			return PhysicsBackend.IsValid() && PhysicsBackend->WriteControl(CachedPhysicsControl, OutError);
		}

		virtual bool SetTorqueScale(float Scale, FString& OutError) override
		{
			OutError.Reset();
			if (!FMath::IsFinite(Scale))
			{
				OutError = TEXT("generic SkeletalMesh Robot TorqueScale must be finite");
				return false;
			}
			const float Clamped = FMath::Clamp(Scale, 0.0f, 2.0f);
			CurrentTorqueScale = Clamped;
			if (PhysicsBackend.IsValid() && !Slots.IsEmpty())
			{
				const int32 TargetsPerSlot = Actuators.Num();
				CachedPhysicsControl.NumSlots = Slots.Num();
				CachedPhysicsControl.TargetsPerSlot = TargetsPerSlot;
				CachedPhysicsControl.JointTargets.SetNumUninitialized(Slots.Num() * TargetsPerSlot);
				CachedPhysicsControl.SlotTorqueScale.Init(CurrentTorqueScale, Slots.Num());
				CachedPhysicsControl.DirtySlotIndices.Reset();
				for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
				{
					FMemory::Memcpy(
						CachedPhysicsControl.JointTargets.GetData() + SlotId * TargetsPerSlot,
						Slots[SlotId].Targets.GetData(),
						static_cast<SIZE_T>(FMath::Min(TargetsPerSlot, Slots[SlotId].Targets.Num())) * sizeof(float));
				}
				return PhysicsBackend->WriteControl(CachedPhysicsControl, OutError);
			}
			return true;
		}

		virtual bool ReconfigureInPlace(
			const TArray<FUERLFieldDescriptor>& SelectedStateFields,
			TConstArrayView<FUERLActuatorConfig> NewActuators,
			FString& OutError) override
		{
			OutError.Reset();
			if (NewActuators.IsEmpty())
			{
				OutError = TEXT("in-place reconfiguration requires at least one actuator");
				return false;
			}
			TArray<FUERLFieldDescriptor> SelectedRobotFields;
			SelectRobotObservationFields(AvailableStateFields, SelectedStateFields, SelectedRobotFields);
			TArray<FUERLRobotObservationPlanEntry> NewPlan;
			if (!CompileRobotObservationPlan(Topology, SelectedRobotFields, NewPlan, OutError))
			{
				return false;
			}
			TArray<int32> NewContactSupportBodyIndices;
			TArray<int32> NewContactForceBodyIndices;
			for (const FUERLRobotObservationPlanEntry& Entry : NewPlan)
			{
				if (Entry.Type == EUERLObservationType::Contact)
				{
					NewContactSupportBodyIndices.AddUnique(Entry.BodyIndex);
				}
				else if (Entry.Type == EUERLObservationType::ContactForce)
				{
					NewContactForceBodyIndices.AddUnique(Entry.BodyIndex);
				}
			}
			TArray<FUERLActuatorConfig> NewDriveActuators;
			for (const FUERLActuatorConfig& Actuator : NewActuators)
			{
				if (IsGenericRobotDriveActuator(Actuator))
				{
					NewDriveActuators.Add(Actuator);
				}
			}
			for (FSlot& Slot : Slots)
			{
				if (!Slot.Component.IsValid() || !Slot.Component->GetWorld())
				{
					OutError = TEXT("in-place reconfiguration lost the live Robot component or World");
					return false;
				}
			}
			for (FSlot& Slot : Slots)
			{
				Slot.Targets.SetNum(NewActuators.Num());
				for (int32 Index = 0; Index < NewActuators.Num(); ++Index)
				{
					Slot.Targets[Index] = NewActuators[Index].TargetMode == TEXT("position")
						? static_cast<float>(NewActuators[Index].DefaultPosition) : 0.0f;
				}
			}
			PhysicsModel.RawActuators.Reset(NewActuators.Num());
			PhysicsModel.RawActuators.Append(NewActuators.GetData(), NewActuators.Num());
			PhysicsModel.bEnableSolverStepCallback = bSolverStepCommands && !NewActuators.IsEmpty();
			RebuildModelActuatorSpecs(PhysicsModel);
			if (PhysicsBackend.IsValid()
				&& !PhysicsBackend->NotifyModelChanged(EUERLPhysicsModelFlags::Actuators, PhysicsModel, OutError))
			{
				return false;
			}

			Plan = MoveTemp(NewPlan);
			ContactSupportBodyIndices = MoveTemp(NewContactSupportBodyIndices);
			ContactForceBodyIndices = MoveTemp(NewContactForceBodyIndices);
			Actuators.Reset(NewActuators.Num());
			Actuators.Append(NewActuators.GetData(), NewActuators.Num());
			DriveActuators = MoveTemp(NewDriveActuators);
			return true;
		}

		virtual bool RequiresCommandsEveryPhysicsFrame() const override
		{
			return !bSolverStepCommands && DriveActuators.Num() != Actuators.Num();
		}

		virtual void SamplePhysicsContacts(double SolverStepSeconds) override
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERL_GenericRobot_SamplePhysicsContacts);
			if (ContactSupportBodyIndices.IsEmpty() && ContactForceBodyIndices.IsEmpty())
			{
				return;
			}
			checkf(
				FMath::IsFinite(SolverStepSeconds) && SolverStepSeconds > 0.0,
				TEXT("generic Robot contact sample requires a positive solver-step dt"));
			if (!PhysicsBackend.IsValid() || Slots.IsEmpty())
			{
				return;
			}
			TArray<int32, TInlineAllocator<64>> AllSlotIds;
			AllSlotIds.Reserve(Slots.Num());
			for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
			{
				AllSlotIds.Add(SlotId);
			}
			FString ContactError;
			if (!PhysicsBackend->ReadBatchContacts(AllSlotIds, SolverStepSeconds, CachedPhysicsContacts, ContactError))
			{
				UE_LOG(LogUERLRobot, Warning, TEXT("generic Robot ReadBatchContacts failed: %s"), *ContactError);
				return;
			}
			for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
			{
				FSlot& Slot = Slots[SlotId];
				if (!Slot.ContactState.IsValid())
				{
					continue;
				}
				Slot.ContactState->BeginPhysicsSample();
				for (int32 BodyIdx = 0; BodyIdx < Topology.BodyNames.Num(); ++BodyIdx)
				{
					const int32 Offset = CachedPhysicsContacts.BodyOffset(SlotId, BodyIdx);
					Slot.ContactState->RecordContactForce(
						BodyIdx,
						static_cast<float>(CachedPhysicsContacts.NetForceNewtons[Offset].Size()));
					if (CachedPhysicsContacts.bGroundSupported[Offset] != 0)
					{
						Slot.ContactState->MarkSupport(BodyIdx);
					}
				}
			}
		}

		virtual bool ApplyEvent(const FUERLEventBatch& Event, FString& OutError) override
		{
			if (Event.Kind == EUERLEventKind::GroundFriction)
			{
				return ApplyGroundFriction(Event, OutError);
			}
			if (Event.Kind != EUERLEventKind::RootPush)
			{
				OutError = TEXT("generic SkeletalMesh Robot only accepts ground_friction and root_push events");
				return false;
			}
			if (!Topology.BodyMotionTypes.IsValidIndex(Topology.RootBodyIndex)
				|| Topology.BodyMotionTypes[Topology.RootBodyIndex] != EUERLBodyMotionType::Simulated)
			{
				OutError = TEXT("generic SkeletalMesh Robot root body is not simulated");
				return false;
			}
			const FName RootBodyName = Topology.BodyNames[Topology.RootBodyIndex];
			for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
			{
				const int32 SlotId = Event.SlotIds[Row];
				if (!Slots.IsValidIndex(SlotId) || !Slots[SlotId].Component.IsValid())
				{
					OutError = FString::Printf(TEXT("root_push references invalid Robot Slot %d"), SlotId);
					return false;
				}
				const FVector WorldVelocityDelta = Slots[SlotId].GroundRotation.RotateVector(Event.Values[Row]) * 100.0;
				Slots[SlotId].Component->AddImpulse(WorldVelocityDelta, RootBodyName, true);
			}
			return true;
		}

		virtual bool ResetSlots(const FUERLResetBatch& Reset, FString& OutError) override
		{
			TArray<FUERLRobotResetSlotRef> SlotRefs;
			SlotRefs.Reserve(Slots.Num());
			for (FSlot& Slot : Slots)
			{
				FUERLRobotResetSlotRef& Ref = SlotRefs.AddDefaulted_GetRef();
				Ref.Owner = Slot.Owner.Get();
				Ref.Component = Slot.Component.Get();
				Ref.BoneIndices = &Slot.BoneIndices;
				Ref.ConstraintIndices = &Slot.ConstraintIndices;
				Ref.Origin = &Slot.Origin;
				Ref.GroundRotation = &Slot.GroundRotation;
				Ref.CanonicalBodies = &Slot.CanonicalBodies;
				Ref.Targets = &Slot.Targets;
				Ref.ContactState = Slot.ContactState.Get();
				Ref.bTerrainBoundary = &Slot.bTerrainBoundary;
				Ref.bPreserveOwnerTransform = Slot.bPreserveOwnerTransform;
			}
			const bool bReset = ResetGenericRobotSlots(
				SlotRefs, Topology, ParentBodyIndices, Actuators, ResetBindings, Reset, OutError);
			if (bReset)
			{
				for (const FUERLResetRow& Row : Reset.Rows)
				{
					if (!Slots.IsValidIndex(Row.SlotId))
					{
						continue;
					}
					FSlot& Slot = Slots[Row.SlotId];
					for (uint8& Valid : Slot.TerrainHeightHitValid)
					{
						Valid = 0;
					}
					for (uint8& Valid : Slot.GroundClearanceHitValid)
					{
						Valid = 0;
					}
					Slot.bHasRootTransformCheck = false;
					Slot.bLastRootTransformValid = true;
				}
				if (PhysicsBackend.IsValid() && !Reset.Rows.IsEmpty())
				{
					FUERLSlotResetBatch BackendBatch;
					BackendBatch.Entries.Reserve(Reset.Rows.Num());
					for (const FUERLResetRow& Row : Reset.Rows)
					{
						if (!Slots.IsValidIndex(Row.SlotId))
						{
							continue;
						}
						FUERLSlotResetEntry& Entry = BackendBatch.Entries.AddDefaulted_GetRef();
						Entry.SlotIndex = Row.SlotId;
						Entry.InitialActuatorTargets = Slots[Row.SlotId].Targets;
					}
					if (!BackendBatch.Entries.IsEmpty())
					{
						FString BackendResetError;
						if (!PhysicsBackend->ResetSlots(BackendBatch, BackendResetError))
						{
							OutError = MoveTemp(BackendResetError);
							return false;
						}
					}
				}
			}
			return bReset;
		}

		virtual bool GetPrimaryActorTransform(FTransform& OutTransform, FString& OutError) const override
		{
			if (Slots.IsEmpty() || !Slots[0].Component.IsValid())
			{
				OutTransform = FTransform::Identity;
				OutError = TEXT("generic Robot has no primary Slot mesh");
				return false;
			}
			if (bFloatingRoot && Slots[0].bOwnsActor && !FApp::CanEverRender())
			{
				OutTransform = ObservedBodyWorldTransform(Slots[0], Topology.RootBodyIndex);
			}
			else
			{
				OutTransform = Slots[0].Component->GetComponentTransform();
			}
			if (OutTransform.ContainsNaN())
			{
				OutError = TEXT("generic Robot primary Slot mesh transform is non-finite");
				return false;
			}
			OutError.Reset();
			return true;
		}

		virtual AActor* GetPrimaryActor() const override
		{
			return Slots.IsEmpty() ? nullptr : Slots[0].Owner.Get();
		}

		virtual bool ReadSolverStepClock(int32& OutCompletedSteps, double& OutSolverTime, double& OutLastDt) const override
		{
			if (!PhysicsBackend.IsValid())
			{
				return false;
			}
			return PhysicsBackend->ReadCompletedCallbackClock(OutCompletedSteps, OutSolverTime, OutLastDt);
		}

		virtual void ClearContactState() override
		{
			for (FSlot& Slot : Slots)
			{
				if (Slot.ContactState.IsValid())
				{
					Slot.ContactState->Clear();
				}
			}
		}

		virtual void ClearObservationCaches() override
		{
			ClearContactState();
			for (FSlot& Slot : Slots)
			{
				for (uint8& Valid : Slot.TerrainHeightHitValid)
				{
					Valid = 0;
				}
				for (uint8& Valid : Slot.GroundClearanceHitValid)
				{
					Valid = 0;
				}
			}
		}

		virtual void CollectState(const TArray<int32>& SlotIds, FUERLNamedStateWriter& Writer) const override
		{
			FString Error;
			if (!TryCollectState(SlotIds, Writer, Error))
			{
				UE_LOG(LogUERLRobot, Error, TEXT("generic Robot State collection failed: %s"), *Error);
			}
		}

		void RefreshBatchPhysicsState(const TArray<int32>& SlotIds) const
		{
			if (!PhysicsBackend.IsValid() || SlotIds.IsEmpty())
			{
				return;
			}
			FString StateError;
			if (!PhysicsBackend->ReadBatchState(SlotIds, CachedPhysicsState, StateError))
			{
				return;
			}
			for (const int32 SlotId : SlotIds)
			{
				if (Slots.IsValidIndex(SlotId) && CachedPhysicsState.RootTransformValid.IsValidIndex(SlotId))
				{
					Slots[SlotId].bHasRootTransformCheck = true;
					Slots[SlotId].bLastRootTransformValid = CachedPhysicsState.RootTransformValid[SlotId] != 0;
				}
			}
		}

		virtual bool TryCollectState(
			const TArray<int32>& SlotIds,
			FUERLNamedStateWriter& Writer,
			FString& OutError) const override
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERL_GenericRobot_CollectState);
			RefreshBatchPhysicsState(SlotIds);
			TArray<const FUERLBatchFieldBinding*, TInlineAllocator<64>> PlanBindings;
			PlanBindings.SetNumZeroed(Plan.Num());
			for (int32 PlanIndex = 0; PlanIndex < Plan.Num(); ++PlanIndex)
			{
				PlanBindings[PlanIndex] = Writer.ResolveState(Plan[PlanIndex].FieldName);
			}

			bool bCanParallelize = SlotIds.Num() >= 4;
			if (bCanParallelize)
			{
				TBitArray<TInlineAllocator<16>> Seen(false, Slots.Num());
				for (const int32 SlotId : SlotIds)
				{
					checkf(
						Slots.IsValidIndex(SlotId) && Slots[SlotId].Component.IsValid(),
						TEXT("generic Robot cannot collect State for invalid Slot %d"), SlotId);
					if (Seen[SlotId])
					{
						bCanParallelize = false;
						break;
					}
					Seen[SlotId] = true;
				}
			}

			if (!bCanParallelize)
			{
				for (const int32 SlotId : SlotIds)
				{
					checkf(
						Slots.IsValidIndex(SlotId) && Slots[SlotId].Component.IsValid(),
						TEXT("generic Robot cannot collect State for invalid Slot %d"), SlotId);
					const FSlot& Slot = Slots[SlotId];
					if (Slot.bTerrainBoundsValid && IsTerrainBoundary(Slot))
					{
						Slot.bTerrainBoundary = true;
						continue;
					}
					if (!WriteGenericRobotObservationFields(
						SlotId, MakeObservationSlotView(Slot), Topology, Plan, Writer, OutError, PlanBindings))
					{
						return false;
					}
				}
				OutError.Reset();
				return true;
			}

			FCriticalSection ErrorMutex;
			int32 FirstErrorIndex = MAX_int32;
			FString FirstError;
			UWorld* World = Slots[SlotIds[0]].Component->GetWorld();
			const int32 NumChunks = FMath::Min<int32>(
				SlotIds.Num(),
				FMath::Max<int32>(1, FPlatformMisc::NumberOfWorkerThreadsToSpawn()));
			const int32 ChunkSize = FMath::DivideAndRoundUp(SlotIds.Num(), NumChunks);
			ParallelFor(NumChunks, [&](int32 ChunkIndex)
			{
				const int32 Start = ChunkIndex * ChunkSize;
				const int32 End = FMath::Min(Start + ChunkSize, SlotIds.Num());
				if (Start >= End)
				{
					return;
				}
				TArray<int32, TInlineAllocator<32>> ChunkSlotIds;
				TArray<FUERLRobotObservationSlotView, TInlineAllocator<32>> ChunkSlotViews;
				ChunkSlotIds.Reserve(End - Start);
				ChunkSlotViews.Reserve(End - Start);
				for (int32 Index = Start; Index < End; ++Index)
				{
					const int32 SlotId = SlotIds[Index];
					const FSlot& Slot = Slots[SlotId];
					// State collection runs after the physics step.  Terminate only when
					// the root reference point itself has left the generated tile; do not
					// predict a boundary from the Robot footprint or a forward probe.
					if (Slot.bTerrainBoundsValid && IsTerrainBoundary(Slot))
					{
						Slot.bTerrainBoundary = true;
						continue;
					}
					ChunkSlotIds.Add(SlotId);
					ChunkSlotViews.Add(MakeObservationSlotView(Slot));
				}
				FString LocalError;
				if (!WriteGenericRobotObservationBatch(
					World, ChunkSlotIds, ChunkSlotViews, Topology, Plan, Writer, LocalError, PlanBindings))
				{
					FScopeLock Lock(&ErrorMutex);
					if (Start < FirstErrorIndex)
					{
						FirstErrorIndex = Start;
						FirstError = MoveTemp(LocalError);
					}
				}
			});
			if (FirstErrorIndex != MAX_int32)
			{
				OutError = MoveTemp(FirstError);
				return false;
			}
			OutError.Reset();
			return true;
		}

		virtual EUERLSlotFaultCode ValidateSlot(int32 SlotId, FString& OutReason) const override
		{
			const FSlot* Slot = Slots.IsValidIndex(SlotId) ? &Slots[SlotId] : nullptr;
			if (!Slot || !Slot->Owner.IsValid()
				|| !Slot->Component.IsValid() || !Slot->Component->IsRegistered()
				|| !Slot->ContactListener.IsValid() || !Slot->ContactListener->IsRegistered()
				|| !Slot->ContactState.IsValid()
				|| Slot->BoneIndices.Num() != Topology.BodyNames.Num()
				|| Slot->ConstraintIndices.Num() != Topology.Joints.Num())
			{
				OutReason = TEXT("generic Robot Actor, component, or reflected bone is missing");
				return EUERLSlotFaultCode::MissingObject;
			}
			const FTransform Transform = Slot->Component->GetComponentTransform();
			if (Transform.ContainsNaN())
			{
				OutReason = TEXT("generic Robot component transform is non-finite");
				return EUERLSlotFaultCode::PhysicsStateInvalid;
			}
			if (bFloatingRoot && Slot->bHasRootTransformCheck && !Slot->bLastRootTransformValid)
			{
				OutReason = TEXT("generic Robot component transform is non-finite");
				return EUERLSlotFaultCode::PhysicsStateInvalid;
			}
			if (Slot->bTerrainBoundary)
			{
				OutReason = TEXT("generic Robot reached the boundary of its generated terrain cell");
				return EUERLSlotFaultCode::TerrainBoundary;
			}
			return EUERLSlotFaultCode::None;
		}

		virtual void DestroySlots() override
		{
			if (PhysicsBackend.IsValid())
			{
				PhysicsBackend->UnbindSlots();
				PhysicsBackend.Reset();
			}
			TArray<FUERLGenericRobotSpawnedSlot> Spawned;
			Spawned.Reserve(Slots.Num());
			for (FSlot& Slot : Slots)
			{
				FUERLGenericRobotSpawnedSlot& Item = Spawned.AddDefaulted_GetRef();
				Item.Owner = Slot.Owner;
				Item.Component = Slot.Component;
				Item.ContactListener = Slot.ContactListener;
				Item.bOwnsActor = Slot.bOwnsActor;
				Item.bPreserveOwnerTransform = Slot.bPreserveOwnerTransform;
				Item.bPreservedAuthoredCollisionProfile = Slot.bPreservedAuthoredCollisionProfile;
				Item.ClaimedTransform = Slot.ClaimedTransform;
				Item.ClaimedMobility = Slot.ClaimedMobility;
				Item.ClaimedCollisionEnabled = Slot.ClaimedCollisionEnabled;
				Item.ClaimedCollisionProfile = Slot.ClaimedCollisionProfile;
				Item.bClaimedNotifyRigidBodyCollision = Slot.bClaimedNotifyRigidBodyCollision;
				Item.bClaimedGravityEnabled = Slot.bClaimedGravityEnabled;
				Item.bClaimedTickEnabled = Slot.bClaimedTickEnabled;
				Item.bHasClaimedSettings = Slot.bHasClaimedSettings;
				Item.bClaimedSimulatePhysics = Slot.bClaimedSimulatePhysics;
				Item.ClaimedAttachParent = Slot.ClaimedAttachParent;
				Item.ClaimedRelativeTransform = Slot.ClaimedRelativeTransform;
				Item.ClaimedProjection = MoveTemp(Slot.ClaimedProjection);
				Item.ClaimedAngularDrives = MoveTemp(Slot.ClaimedAngularDrives);
				Item.ClaimedPhysMaterialOverride = MoveTemp(Slot.ClaimedPhysMaterialOverride);
			}
			Slots.Reset();
			DestroyGenericRobotSpawnedSlots(Spawned);
		}

	private:
		/**
		 * Give each Slot's bodies its own Multiply-combined friction material; the
		 * Environment makes the ground neutral so contacts use exactly these values.
		 */
		bool ApplyGroundFriction(const FUERLEventBatch& Event, FString& OutError)
		{
			const FName RootBodyName = Topology.BodyNames[Topology.RootBodyIndex];
			for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
			{
				const int32 SlotId = Event.SlotIds[Row];
				if (!Slots.IsValidIndex(SlotId) || !Slots[SlotId].Component.IsValid())
				{
					OutError = FString::Printf(TEXT("ground_friction references invalid Robot Slot %d"), SlotId);
					return false;
				}
			}
			for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
			{
				ApplyUERLRobotFrictionMaterial(
					*Slots[Event.SlotIds[Row]].Component.Get(),
					RootBodyName,
					static_cast<float>(Event.Values[Row].X),
					static_cast<float>(Event.Values[Row].Y));
			}
			return true;
		}

		FUERLRobotObservationSlotView MakeObservationSlotView(const FSlot& Slot) const
		{
			FUERLRobotObservationSlotView View;
			View.Component = Slot.Component.Get();
			View.Owner = Slot.Owner.Get();
			View.ConstraintIndices = &Slot.ConstraintIndices;
			View.SlotIndex = static_cast<int32>(&Slot - Slots.GetData());
			View.PhysicsState = (CachedPhysicsState.NumSlots == Slots.Num()) ? &CachedPhysicsState : nullptr;
			View.PhysicsContacts = (CachedPhysicsContacts.NumSlots == Slots.Num()) ? &CachedPhysicsContacts : nullptr;
			View.Origin = Slot.Origin;
			View.GroundRotation = Slot.GroundRotation;
			View.ObservationRotation = Slot.bWorldUpObservationFrame
				? FQuat::Identity : Slot.GroundRotation;
			View.CollisionProfile = Slot.CollisionProfile;
			View.TerrainQueryActors = &Slot.TerrainQueryActors;
			View.ResolvedTerrainQueryActors = Slot.ResolvedTerrainQueryActors;
			View.TerrainQueryPurpose = Slot.TerrainQueryPurpose;
			View.GroundTraceChannel = Slot.GroundTraceChannel;
			View.ContactState = Slot.ContactState.Get();
			if (Slot.CanonicalBodies.IsValidIndex(Topology.RootBodyIndex))
			{
				View.RootCanonicalSlotTransform = Slot.CanonicalBodies[Topology.RootBodyIndex].SlotTransform;
			}
			View.TerrainTraceHits = &Slot.TerrainTraceHits;
			View.TerrainHeightValues = &Slot.TerrainHeightValues;
			View.TerrainHeightWorldHits = &Slot.TerrainHeightWorldHits;
			View.TerrainHeightHitValid = &Slot.TerrainHeightHitValid;
			View.GroundClearanceWorldHits = &Slot.GroundClearanceWorldHits;
			View.GroundClearanceHitValid = &Slot.GroundClearanceHitValid;
			View.OutRootTransformChecked = &Slot.bHasRootTransformCheck;
			View.OutRootTransformValid = &Slot.bLastRootTransformValid;
			return View;
		}

		bool IsTerrainBoundary(const FSlot& Slot) const
		{
			checkf(Slot.bTerrainBoundsValid, TEXT("terrain boundary query requires generated terrain bounds"));
			const FTransform BoundsFrame(
				Slot.GroundRotation, Slot.Origin + Slot.TerrainBoundsOriginOffset);
			const FTransform BodyTransform = ObservedBodyWorldTransform(Slot, Topology.RootBodyIndex);
			const FVector LocalRoot = BoundsFrame.InverseTransformPosition(BodyTransform.GetLocation());
			return FMath::Abs(LocalRoot.X) >= Slot.TerrainHalfExtent.X
				|| FMath::Abs(LocalRoot.Y) >= Slot.TerrainHalfExtent.Y;
		}

		FTransform ObservedBodyWorldTransform(const FSlot& Slot, int32 BodyIndex) const
		{
			return ObserveGenericRobotBodyWorldTransform(
				MakeObservationSlotView(Slot), Topology, BodyIndex);
		}

		static void RebuildModelActuatorSpecs(FUERLPhysicsModel& Model)
		{
			Model.Actuators.Reset(Model.RawActuators.Num());
			for (int32 Idx = 0; Idx < Model.RawActuators.Num(); ++Idx)
			{
				const FUERLActuatorConfig& Src = Model.RawActuators[Idx];
				FUERLPhysicsActuatorSpec& Spec = Model.Actuators.AddDefaulted_GetRef();
				Spec.JointIndex = Src.JointIndex;
				Spec.TargetIndex = Idx;
				Spec.Mode = IsGenericRobotDriveActuator(Src)
					? EUERLActuatorBackendMode::ImplicitJointDrive
					: EUERLActuatorBackendMode::ExplicitSolverStepEffort;
				Spec.Law.Stiffness = Src.Stiffness;
				Spec.Law.Damping = Src.Damping;
				Spec.Law.EffortLimit = Src.EffortLimit;
			}
		}

		void BuildPhysicsModelAndBindings(TArray<FUERLSlotRuntimeBinding>& OutBindings)
		{
			PhysicsModel = FUERLPhysicsModel();
			PhysicsModel.NumSlots = Slots.Num();
			PhysicsModel.BodiesPerSlot = Topology.BodyNames.Num();
			PhysicsModel.JointsPerSlot = Topology.Joints.Num();
			PhysicsModel.RootBodyIndex = Topology.RootBodyIndex;
			PhysicsModel.BodyNames = Topology.BodyNames;
			PhysicsModel.Topology = Topology;
			PhysicsModel.RawActuators = Actuators;
			PhysicsModel.bEnableSolverStepCallback = bSolverStepCommands && !Actuators.IsEmpty();
			RebuildModelActuatorSpecs(PhysicsModel);

			PhysicsModel.JointParentBody.Reserve(Topology.Joints.Num());
			PhysicsModel.JointChildBody.Reserve(Topology.Joints.Num());
			PhysicsModel.JointCoordinate.Reserve(Topology.Joints.Num());
			PhysicsModel.JointIsPrismatic.Reserve(Topology.Joints.Num());
			PhysicsModel.JointChildRefFrame.Reserve(Topology.Joints.Num());
			PhysicsModel.JointParentRefFrame.Reserve(Topology.Joints.Num());
			for (int32 JointIdx = 0; JointIdx < Topology.Joints.Num(); ++JointIdx)
			{
				const FUERLJointTopology& Joint = Topology.Joints[JointIdx];
				PhysicsModel.JointParentBody.Add(Joint.ParentBodyIndex);
				PhysicsModel.JointChildBody.Add(Joint.ChildBodyIndex);
				PhysicsModel.JointCoordinate.Add(Joint.Coordinate);
				PhysicsModel.JointIsPrismatic.Add(!IsGenericAngularCoordinate(Joint.Coordinate));
				PhysicsModel.JointChildRefFrame.Add(FTransform::Identity);
				PhysicsModel.JointParentRefFrame.Add(FTransform::Identity);
			}

			OutBindings.Reset(Slots.Num());
			PhysicsModel.SlotOriginCm.Reserve(Slots.Num());
			PhysicsModel.SlotGroundRotation.Reserve(Slots.Num());
			PhysicsModel.SlotRootCanonicalTransform.Reserve(Slots.Num());
			PhysicsModel.SlotCollisionProfiles.Reserve(Slots.Num());
			for (const FSlot& Slot : Slots)
			{
				PhysicsModel.SlotOriginCm.Add(Slot.Origin);
				PhysicsModel.SlotGroundRotation.Add(Slot.GroundRotation);
				PhysicsModel.SlotRootCanonicalTransform.Add(
					Slot.CanonicalBodies.IsValidIndex(Topology.RootBodyIndex)
						? Slot.CanonicalBodies[Topology.RootBodyIndex].SlotTransform
						: FTransform::Identity);
				PhysicsModel.SlotCollisionProfiles.Add(Slot.CollisionProfile);

				FUERLSlotRuntimeBinding& Binding = OutBindings.AddDefaulted_GetRef();
				Binding.Owner = Slot.Owner.Get();
				Binding.Component = Slot.Component.Get();
				Binding.ConstraintIndices = Slot.ConstraintIndices;
				Binding.TerrainQueryActors = Slot.TerrainQueryActors;
				Binding.TerrainQueryPurpose = Slot.TerrainQueryPurpose;
				Binding.GroundTraceChannel = Slot.GroundTraceChannel;
				Binding.bClaimedAuthoredActor = bClaimAuthoredActor;
			}
		}

		bool QuerySlotTerrainProbe(
			int32 SlotId,
			const FVector& StartMeters,
			const FVector& EndMeters,
			FVector& OutHitMeters,
			FString& OutError) const
		{
			if (!PhysicsBackend.IsValid())
			{
				OutError = TEXT("generic Robot has no active physics backend for terrain probe");
				return false;
			}
			FUERLTerrainQueryBatchRequest Request;
			Request.SlotIndices.Add(SlotId);
			Request.RaysPerSlot.Add(1);
			Request.ProbeStartsMeters.Add(StartMeters);
			Request.ProbeEndsMeters.Add(EndMeters);
			FUERLTerrainQueryBatchResult Result;
			if (!PhysicsBackend->QueryBatchTerrain(Request, Result, OutError)
				|| Result.HitValid.IsEmpty() || Result.HitValid[0] == 0)
			{
				return false;
			}
			OutHitMeters = Result.HitPointMeters[0];
			return true;
		}

		TUniquePtr<IUERLPhysicsBackend> PhysicsBackend;
		FUERLPhysicsModel PhysicsModel;
		mutable FUERLPhysicsState CachedPhysicsState;
		mutable FUERLPhysicsContacts CachedPhysicsContacts;
		FUERLPhysicsControl CachedPhysicsControl;

		FString AssetPath;
		FUERLRobotTopology Topology;
		TArray<FUERLFieldDescriptor> AvailableStateFields;
		TArray<FUERLActuatorConfig> Actuators;
		TArray<FUERLActuatorConfig> DriveActuators;
		TArray<FUERLResetBinding> ResetBindings;
		TArray<FUERLRobotObservationPlanEntry> Plan;
		TArray<int32> ContactSupportBodyIndices;
		TArray<int32> ContactForceBodyIndices;
		TArray<int32> ParentBodyIndices;
		TArray<FSlot> Slots;
		bool bFloatingRoot = false;
		bool bClaimAuthoredActor = false;
		bool bSolverStepCommands = false;
		float CurrentTorqueScale = 1.0f;
		USkeletalMeshComponent* ClaimedComponent = nullptr;
		FTransform PlacementTransform = FTransform::Identity;
		bool bHasPlacementTransform = false;
	};

	class FUERLGenericRobotFactory final : public IUERLRobotFactory
	{
	public:
		FUERLGenericRobotFactory()
		{
			Descriptor.Id = UERLGenericRobot::RobotId;
			Descriptor.Version = 1;
		}

		virtual const FUERLRobotDescriptor& Describe() const override { return Descriptor; }

		virtual bool ValidateConfig(
			const FUERLProviderConfig& Input,
			FUERLProviderConfig& OutEffective,
			FString& OutError) const override
		{
			return UERLGenericRobot::ValidateGenericRobotProviderConfig(
				Input, Descriptor, OutEffective, OutError);
		}

		virtual TUniquePtr<IUERLRobot> Create(const FUERLProviderConfig& EffectiveConfig) const override
		{
			return MakeUnique<FUERLGenericRobot>(
				EffectiveConfig.AssetPath, Descriptor.Topology, Descriptor.StateFields,
				EffectiveConfig.Actuators, EffectiveConfig.ResetBindings,
				EffectiveConfig.Scalars.FindRef(UERLGenericRobot::ClaimAuthoredActor) == 1.0,
				EffectiveConfig.Scalars.FindRef(UERLGenericRobot::SolverStepCommands) == 1.0,
				EffectiveConfig.ClaimedMesh,
				EffectiveConfig.PlacementTransform,
				EffectiveConfig.bHasPlacementTransform);
		}

	private:
		mutable FUERLRobotDescriptor Descriptor;
	};
}

TSharedRef<IUERLRobotFactory> UERLGenericRobot::MakeFactory()
{
	return MakeShared<FUERLGenericRobotFactory>();
}
