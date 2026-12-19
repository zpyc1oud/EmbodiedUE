#include "UERLGenericRobotProvider.h"

#include "UERLBatchBinding.h"
#include "UERLInputProvider.h"
#include "UERLGenericRobotAssetLoader.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotObservationSampler.h"
#include "UERLGenericRobotResetApplier.h"
#include "UERLGenericRobotStateFields.h"
#include "UERLBoundRobotBatch.h"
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
			bool bAtlas = false;
			mutable bool bTerrainBoundary = false;
			mutable bool bHasRootTransformCheck = false;
			mutable bool bLastRootTransformValid = true;
			TArray<FUERLGenericRobotCanonicalBody> CanonicalBodies;
			mutable TArray<float> TerrainHeightValues;
			mutable TArray<FVector> TerrainHeightWorldHits;
			mutable TArray<uint8> TerrainHeightHitValid;
			mutable TArray<FVector> GroundClearanceWorldHits;
			mutable TArray<uint8> GroundClearanceHitValid;
			bool bOwnsActor = true;
			FUERLGenericRobotComponentLease ComponentLease;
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
					return TryObserveBodyWorldTransform(Slots[SlotId], BodyIndex, Value, Error);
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
				Slot.bAtlas = SlotContexts[Slots.Num() - 1].AtlasColumn != INDEX_NONE;
				Slot.Owner = Item.Owner;
				Slot.Component = Item.Component;
				Slot.BoneIndices = MoveTemp(Item.BoneIndices);
				Slot.ConstraintIndices = MoveTemp(Item.ConstraintIndices);
				Slot.Origin = Item.Origin;
				Slot.GroundRotation = Item.GroundRotation;
				Slot.CollisionProfile = Item.CollisionProfile;
				Slot.TerrainQueryActors = MoveTemp(Item.TerrainQueryActors);
				Slot.TerrainQueryPurpose = Item.TerrainQueryPurpose;
				Slot.GroundTraceChannel = Item.GroundTraceChannel;
				Slot.bWorldUpObservationFrame = Item.bWorldUpObservationFrame;
				Slot.TerrainHalfExtent = Item.TerrainHalfExtent;
				Slot.TerrainBoundsOriginOffset = Item.TerrainBoundsOriginOffset;
				Slot.bTerrainBoundsValid = Item.bTerrainBoundsValid;
				Slot.CanonicalBodies = MoveTemp(Item.CanonicalBodies);
				Slot.TerrainHeightValues.SetNumUninitialized(UERLTerrainHeightScanWidth);
				Slot.TerrainHeightWorldHits.SetNumZeroed(UERLTerrainHeightScanWidth);
				Slot.TerrainHeightHitValid.SetNumZeroed(UERLTerrainHeightScanWidth);
				Slot.GroundClearanceWorldHits.SetNumZeroed(Topology.BodyNames.Num());
				Slot.GroundClearanceHitValid.SetNumZeroed(Topology.BodyNames.Num());
				Slot.bOwnsActor = Item.bOwnsActor;
				Slot.ComponentLease = MoveTemp(Item.ComponentLease);
			}
			const int32 TargetsPerSlot = Actuators.Num();
			FlatTargets.SetNumZeroed(Slots.Num() * TargetsPerSlot);
			FlatTorqueScales.Init(CurrentTorqueScale, Slots.Num());
			for (int32 SlotId = 0; SlotId < Spawned.Num(); ++SlotId)
			{
				const int32 CopyCount = FMath::Min(TargetsPerSlot, Spawned[SlotId].Targets.Num());
				if (CopyCount > 0)
				{
					FMemory::Memcpy(
						FlatTargets.GetData() + SlotId * TargetsPerSlot,
						Spawned[SlotId].Targets.GetData(),
						static_cast<SIZE_T>(CopyCount) * sizeof(float));
				}
			}
			PhysicsBatch = FUERLBoundRobotBatch(&World);
			TArray<FUERLSlotRuntimeBinding> Bindings;
			BuildPhysicsModelAndBindings(Bindings);
			if (!PhysicsBatch.Bind(World, PhysicsModel, Bindings, OutError))
			{
				DestroySlots();
				return false;
			}
			if (TargetsPerSlot > 0 && !PhysicsBatch.WriteTargets(FlatTargets, {}, OutError))
			{
				DestroySlots();
				return false;
			}
			return true;
		}

		bool ApplyFlatTargets(TConstArrayView<float> Targets, FString& OutError)
		{
			if (!PhysicsBatch.IsBound() || Slots.Num() != 1 || Targets.Num() != Actuators.Num())
			{
				OutError = TEXT("generic SkeletalMesh Robot direct target write requires a bound single-slot batch matching actuator count");
				return false;
			}
			FlatTargets.SetNumUninitialized(Targets.Num());
			FMemory::Memcpy(
				FlatTargets.GetData(),
				Targets.GetData(),
				static_cast<SIZE_T>(Targets.Num()) * sizeof(float));
			return PhysicsBatch.WriteTargets(FlatTargets, {}, OutError);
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
			if (ActionBinding->Field.Width != TargetsPerSlot)
			{
				OutError = TEXT("generic SkeletalMesh Robot actuator target width mismatch");
				return false;
			}
			FlatTargets.SetNumUninitialized(Slots.Num() * TargetsPerSlot);
			for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
			{
				TArrayView<float> SlotView(FlatTargets.GetData() + SlotId * TargetsPerSlot, TargetsPerSlot);
				if (!Reader.ReadVector(SlotId, *ActionBinding, SlotView))
				{
					OutError = TEXT("generic SkeletalMesh Robot could not read robot.actuator.target");
					return false;
				}
			}
			return PhysicsBatch.IsBound() && PhysicsBatch.WriteTargets(FlatTargets, {}, OutError);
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
			if (PhysicsBatch.IsBound() && !Slots.IsEmpty())
			{
				FlatTorqueScales.Init(CurrentTorqueScale, Slots.Num());
				return PhysicsBatch.SetTorqueScales(FlatTorqueScales, {}, OutError);
			}
			return true;
		}

		virtual bool ReconfigureInPlace(
			const TArray<FUERLFieldDescriptor>& SelectedStateFields,
			TConstArrayView<FUERLActuatorConfig> NewActuators,
			FString& OutError) override
		{
			OutError.Reset();
			if (NewActuators.Num() != Actuators.Num() || NewActuators.IsEmpty())
			{
				OutError = TEXT("in-place reconfiguration requires the same non-empty actuator layout");
				return false;
			}
			for (int32 Index = 0; Index < Actuators.Num(); ++Index)
			{
				const FUERLActuatorConfig& Current = Actuators[Index];
				const FUERLActuatorConfig& Candidate = NewActuators[Index];
				if (Current.Index != Candidate.Index || Current.JointIndex != Candidate.JointIndex
					|| Current.TargetMode != Candidate.TargetMode)
				{
					OutError = FString::Printf(
						TEXT("in-place reconfiguration cannot change actuator order or control mode at %d: '%s' (%s) -> '%s' (%s)"),
						Index, *Current.JointName.ToString(), *Current.TargetMode,
						*Candidate.JointName.ToString(), *Candidate.TargetMode);
					return false;
				}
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

			FUERLCompiledRobotModel CandidateModel = PhysicsModel;
			CandidateModel.Actuators.Reset(NewActuators.Num());
			CandidateModel.Actuators.Append(NewActuators.GetData(), NewActuators.Num());
			if (PhysicsBatch.IsBound()
				&& !PhysicsBatch.UpdateModel(EUERLPhysicsModelFlags::Actuators, CandidateModel, OutError))
			{
				return false;
			}

			PhysicsModel = MoveTemp(CandidateModel);
			FlatTargets.SetNumUninitialized(Slots.Num() * NewActuators.Num());
			for (int32 SlotId = 0; SlotId < Slots.Num(); ++SlotId)
			{
				float* Dst = FlatTargets.GetData() + SlotId * NewActuators.Num();
				for (int32 Index = 0; Index < NewActuators.Num(); ++Index)
				{
					Dst[Index] = NewActuators[Index].TargetMode == TEXT("position")
						? static_cast<float>(NewActuators[Index].DefaultPosition) : 0.0f;
				}
			}
			Plan = MoveTemp(NewPlan);
			ContactSupportBodyIndices = MoveTemp(NewContactSupportBodyIndices);
			ContactForceBodyIndices = MoveTemp(NewContactForceBodyIndices);
			Actuators.Reset(NewActuators.Num());
			Actuators.Append(NewActuators.GetData(), NewActuators.Num());
			DriveActuators = MoveTemp(NewDriveActuators);
			return true;
		}

		virtual bool IsLiveBindingValid() const override
		{
			if (Slots.IsEmpty() || (PhysicsBatch.IsBound() && !PhysicsBatch.IsLiveBindingValid()))
			{
				return false;
			}
			for (const FSlot& Slot : Slots)
			{
				if (!Slot.Component.IsValid() || !Slot.Component->GetWorld())
				{
					return false;
				}
			}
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
			if (!PhysicsBatch.IsBound() || Slots.IsEmpty())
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
			if (!PhysicsBatch.SampleContacts(AllSlotIds, SolverStepSeconds, ContactError))
			{
				UE_LOG(LogUERLRobot, Warning, TEXT("generic Robot SampleContacts failed: %s"), *ContactError);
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
			if (!PhysicsBatch.IsBound())
			{
				OutError = TEXT("generic SkeletalMesh Robot has no active physics batch for root_push");
				return false;
			}
			TArray<FVector, TInlineAllocator<64>> WorldDeltasMeters;
			WorldDeltasMeters.Reserve(Event.SlotIds.Num());
			for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
			{
				const int32 SlotId = Event.SlotIds[Row];
				if (!Slots.IsValidIndex(SlotId))
				{
					OutError = FString::Printf(TEXT("root_push references invalid Robot Slot %d"), SlotId);
					return false;
				}
				WorldDeltasMeters.Add(Slots[SlotId].GroundRotation.RotateVector(Event.Values[Row]));
			}
			return PhysicsBatch.ApplyRootDeltaVelocity(Event.SlotIds, WorldDeltasMeters, OutError);
		}

		virtual bool ResetSlots(const FUERLResetBatch& Reset, FString& OutError) override
		{
			if (!PhysicsBatch.IsBound())
			{
				OutError = TEXT("generic Robot has no active physics batch for ResetSlots");
				return false;
			}
			TArray<FUERLRobotResetSlotRef> SlotRefs;
			SlotRefs.Reserve(Slots.Num());
			for (FSlot& Slot : Slots)
			{
				FUERLRobotResetSlotRef& Ref = SlotRefs.AddDefaulted_GetRef();
				Ref.Owner = Slot.Owner.Get();
				Ref.Component = Slot.Component.Get();
				Ref.ConstraintIndices = &Slot.ConstraintIndices;
				Ref.CanonicalBodies = &Slot.CanonicalBodies;
				Ref.bPreserveOwnerTransform = Slot.ComponentLease.bPreserveOwnerTransform;
			}
			FUERLSlotResetBatch BackendBatch;
			TArray<FUERLStagedSlotResetCommit> StagedCommits;
			if (!BuildGenericRobotResetBatch(
				SlotRefs, Topology, ParentBodyIndices, Actuators, ResetBindings, Reset, BackendBatch, StagedCommits, OutError))
			{
				return false;
			}
			if (!BackendBatch.Entries.IsEmpty() && !PhysicsBatch.ResetSlots(BackendBatch, OutError))
			{
				return false;
			}
			const int32 TargetsPerSlot = Actuators.Num();
			for (FUERLStagedSlotResetCommit& Commit : StagedCommits)
			{
				if (!Slots.IsValidIndex(Commit.SlotId))
				{
					continue;
				}
				FSlot& Slot = Slots[Commit.SlotId];
				Slot.Origin = Commit.NewOrigin;
				Slot.GroundRotation = Commit.NewGroundRotation;
				Slot.bTerrainBoundary = false;
				if (TargetsPerSlot > 0
					&& Commit.NewTargets.Num() == TargetsPerSlot
					&& FlatTargets.Num() >= (Commit.SlotId + 1) * TargetsPerSlot)
				{
					FMemory::Memcpy(
						FlatTargets.GetData() + Commit.SlotId * TargetsPerSlot,
						Commit.NewTargets.GetData(),
						static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
				}
			}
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
			return true;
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
				if (!TryObserveBodyWorldTransform(Slots[0], Topology.RootBodyIndex, OutTransform, OutError))
				{
					return false;
				}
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
			if (!PhysicsBatch.IsBound())
			{
				return false;
			}
			FUERLSolverClockSnapshot Clock;
			FString ClockError;
			if (!PhysicsBatch.ReadStepClock(Clock, ClockError))
			{
				return false;
			}
			OutCompletedSteps = Clock.Frame;
			OutSolverTime = Clock.SolverTime;
			OutLastDt = Clock.LastDt;
			return true;
		}

		virtual void ClearContactState() override
		{
			PhysicsBatch.ClearContacts();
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

		bool RefreshBatchPhysicsState(const TArray<int32>& SlotIds, FString& OutError) const
		{
			if (SlotIds.IsEmpty())
			{
				return true;
			}
			if (!PhysicsBatch.IsBound())
			{
				OutError = TEXT("generic Robot has no active physics batch for CaptureState");
				return false;
			}
			if (!PhysicsBatch.CaptureState(SlotIds, OutError))
			{
				return false;
			}
			const FUERLPhysicsState& State = PhysicsBatch.LatestFrame().State;
			for (const int32 SlotId : SlotIds)
			{
				if (Slots.IsValidIndex(SlotId) && State.RootTransformValid.IsValidIndex(SlotId))
				{
					Slots[SlotId].bHasRootTransformCheck = true;
					Slots[SlotId].bLastRootTransformValid = State.RootTransformValid[SlotId] != 0;
				}
			}
			return true;
		}

		virtual bool RefreshPhysicsState(const TArray<int32>& SlotIds, FString& OutError) const override
		{
			return RefreshBatchPhysicsState(SlotIds, OutError);
		}

		virtual bool TryCollectState(
			const TArray<int32>& SlotIds,
			FUERLNamedStateWriter& Writer,
			FString& OutError) const override
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERL_GenericRobot_CollectState);
			if (!RefreshBatchPhysicsState(SlotIds, OutError))
			{
				return false;
			}
			TArray<const FUERLBatchFieldBinding*, TInlineAllocator<64>> PlanBindings;
			PlanBindings.SetNumZeroed(Plan.Num());
			for (int32 PlanIndex = 0; PlanIndex < Plan.Num(); ++PlanIndex)
			{
				PlanBindings[PlanIndex] = Writer.ResolveState(Plan[PlanIndex].FieldName);
			}

			TArray<int32, TInlineAllocator<64>> ActiveSlotIds;
			TArray<FUERLRobotObservationSlotView, TInlineAllocator<64>> ActiveSlotViews;
			ActiveSlotIds.Reserve(SlotIds.Num());
			ActiveSlotViews.Reserve(SlotIds.Num());
			bool bUniqueSlots = true;
			TBitArray<TInlineAllocator<16>> Seen(false, Slots.Num());

			for (const int32 SlotId : SlotIds)
			{
				checkf(
					Slots.IsValidIndex(SlotId) && Slots[SlotId].Component.IsValid(),
					TEXT("generic Robot cannot collect State for invalid Slot %d"), SlotId);
				if (Seen[SlotId])
				{
					bUniqueSlots = false;
				}
				Seen[SlotId] = true;
				const FSlot& Slot = Slots[SlotId];
				if (Slot.bTerrainBoundsValid)
				{
					bool bBoundary = false;
					if (!TryCheckTerrainBoundary(Slot, bBoundary, OutError))
					{
						return false;
					}
					if (bBoundary)
					{
						Slot.bTerrainBoundary = true;
						continue;
					}
				}
				ActiveSlotIds.Add(SlotId);
				ActiveSlotViews.Add(MakeObservationSlotView(Slot));
			}

			if (ActiveSlotIds.IsEmpty())
			{
				OutError.Reset();
				return true;
			}

			FUERLTerrainQueryBatchRequest TerrainRequest;
			TArray<FUERLSlotTerrainRaySlice> TerrainSlices;
			if (BuildGenericRobotTerrainQueryBatch(
				ActiveSlotIds, ActiveSlotViews, Topology, Plan, TerrainRequest, TerrainSlices))
			{
				FUERLTerrainQueryBatchResult TerrainResult;
				if (!PhysicsBatch.QueryBatchTerrain(TerrainRequest, TerrainResult, OutError))
				{
					return false;
				}
				ApplyGenericRobotTerrainQueryBatchResult(
					ActiveSlotViews, Topology, Plan, TerrainSlices, TerrainResult);
			}

			const bool bCanParallelize = bUniqueSlots && ActiveSlotIds.Num() >= 4;
			if (!bCanParallelize)
			{
				return WriteGenericRobotObservationBatch(
					ActiveSlotIds, ActiveSlotViews, Topology, Plan, Writer, OutError, PlanBindings);
			}

			FCriticalSection ErrorMutex;
			int32 FirstErrorIndex = MAX_int32;
			FString FirstError;
			const int32 NumChunks = FMath::Min<int32>(
				ActiveSlotIds.Num(),
				FMath::Max<int32>(1, FPlatformMisc::NumberOfWorkerThreadsToSpawn()));
			const int32 ChunkSize = FMath::DivideAndRoundUp(ActiveSlotIds.Num(), NumChunks);
			ParallelFor(NumChunks, [&](int32 ChunkIndex)
			{
				const int32 Start = ChunkIndex * ChunkSize;
				const int32 End = FMath::Min(Start + ChunkSize, ActiveSlotIds.Num());
				if (Start >= End)
				{
					return;
				}
				FString LocalError;
				if (!WriteGenericRobotObservationBatch(
					TConstArrayView<int32>(ActiveSlotIds.GetData() + Start, End - Start),
					TConstArrayView<FUERLRobotObservationSlotView>(ActiveSlotViews.GetData() + Start, End - Start),
					Topology,
					Plan,
					Writer,
					LocalError,
					PlanBindings))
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
			PhysicsBatch.Unbind();
			FlatTargets.Reset();
			FlatTorqueScales.Reset();
			TArray<FUERLGenericRobotSpawnedSlot> Spawned;
			Spawned.Reserve(Slots.Num());
			for (FSlot& Slot : Slots)
			{
				FUERLGenericRobotSpawnedSlot& Item = Spawned.AddDefaulted_GetRef();
				Item.Owner = Slot.Owner;
				Item.Component = Slot.Component;
				Item.bOwnsActor = Slot.bOwnsActor;
				Item.ComponentLease = MoveTemp(Slot.ComponentLease);
			}
			Slots.Reset();
			DestroyGenericRobotSpawnedSlots(Spawned);
		}

	private:
		bool ApplyGroundFriction(const FUERLEventBatch& Event, FString& OutError)
		{
			if (!PhysicsBatch.IsBound())
			{
				OutError = TEXT("generic SkeletalMesh Robot has no active physics batch for ground_friction");
				return false;
			}
			TArray<float, TInlineAllocator<64>> StaticFrictions;
			TArray<float, TInlineAllocator<64>> DynamicFrictions;
			StaticFrictions.Reserve(Event.SlotIds.Num());
			DynamicFrictions.Reserve(Event.SlotIds.Num());
			for (int32 Row = 0; Row < Event.SlotIds.Num(); ++Row)
			{
				StaticFrictions.Add(static_cast<float>(Event.Values[Row].X));
				DynamicFrictions.Add(static_cast<float>(Event.Values[Row].Y));
			}
			return PhysicsBatch.SetSlotFriction(Event.SlotIds, StaticFrictions, DynamicFrictions, OutError);
		}

		FUERLRobotObservationSlotView MakeObservationSlotView(const FSlot& Slot) const
		{
			const FUERLPhysicsFrame& Frame = PhysicsBatch.LatestFrame();
			FUERLRobotObservationSlotView View;
			View.Component = Slot.Component.Get();
			View.SlotIndex = static_cast<int32>(&Slot - Slots.GetData());
			View.PhysicsState = (Frame.State.NumSlots == Slots.Num()) ? &Frame.State : nullptr;
			View.PhysicsContacts = (Frame.Contacts.NumSlots == Slots.Num()) ? &Frame.Contacts : nullptr;
			View.bAtlas = Slot.bAtlas;
			View.Origin = Slot.Origin;
			View.GroundRotation = Slot.GroundRotation;
			View.ObservationRotation = Slot.bWorldUpObservationFrame
				? FQuat::Identity : Slot.GroundRotation;
			View.TerrainQueryPurpose = Slot.TerrainQueryPurpose;
			View.TerrainHeightValues = &Slot.TerrainHeightValues;
			View.TerrainHeightWorldHits = &Slot.TerrainHeightWorldHits;
			View.TerrainHeightHitValid = &Slot.TerrainHeightHitValid;
			View.GroundClearanceWorldHits = &Slot.GroundClearanceWorldHits;
			View.GroundClearanceHitValid = &Slot.GroundClearanceHitValid;
			return View;
		}

		bool TryCheckTerrainBoundary(const FSlot& Slot, bool& bOutIsBoundary, FString& OutError) const
		{
			checkf(Slot.bTerrainBoundsValid, TEXT("terrain boundary query requires generated terrain bounds"));
			const FTransform BoundsFrame(
				Slot.GroundRotation, Slot.Origin + Slot.TerrainBoundsOriginOffset);
			FTransform BodyTransform = FTransform::Identity;
			if (!TryObserveBodyWorldTransform(Slot, Topology.RootBodyIndex, BodyTransform, OutError))
			{
				bOutIsBoundary = false;
				return false;
			}
			const FVector LocalRoot = BoundsFrame.InverseTransformPosition(BodyTransform.GetLocation());
			bOutIsBoundary = FMath::Abs(LocalRoot.X) >= Slot.TerrainHalfExtent.X
				|| FMath::Abs(LocalRoot.Y) >= Slot.TerrainHalfExtent.Y;
			return true;
		}

		bool TryObserveBodyWorldTransform(
			const FSlot& Slot,
			int32 BodyIndex,
			FTransform& OutTransform,
			FString& OutError) const
		{
			const int32 SlotId = static_cast<int32>(&Slot - Slots.GetData());
			if (!Slots.IsValidIndex(SlotId) || !Slot.Component.IsValid() || !Slot.Component->IsPhysicsStateCreated())
			{
				OutTransform = FTransform::Identity;
				OutError = FString::Printf(TEXT("generic Robot Slot %d has no active physics state"), SlotId);
				return false;
			}
			const FUERLPhysicsState& CachedState = PhysicsBatch.LatestFrame().State;
			bool bNeedsRead = CachedState.NumSlots != Slots.Num()
				|| !CachedState.SlotUpdatedFrame.IsValidIndex(SlotId)
				|| CachedState.SlotUpdatedFrame[SlotId] < 0;
			if (!bNeedsRead && PhysicsBatch.IsBound())
			{
				FUERLSolverClockSnapshot LiveClock;
				FString ClockError;
				if (!PhysicsBatch.ReadStepClock(LiveClock, ClockError)
					|| CachedState.SlotUpdatedFrame[SlotId] != LiveClock.Frame)
				{
					bNeedsRead = true;
				}
			}
			if (bNeedsRead)
			{
				if (!PhysicsBatch.IsBound())
				{
					OutTransform = FTransform::Identity;
					OutError = TEXT("generic Robot has no active physics batch for body transform read");
					return false;
				}
				const int32 SingleSlot[1] = { SlotId };
				if (!PhysicsBatch.CaptureState(SingleSlot, OutError))
				{
					OutTransform = FTransform::Identity;
					return false;
				}
			}
			OutTransform = ObserveGenericRobotBodyWorldTransform(
				MakeObservationSlotView(Slot), Topology, BodyIndex);
			if (OutTransform.ContainsNaN())
			{
				OutTransform = FTransform::Identity;
				OutError = TEXT("generic Robot observed body transform is non-finite");
				return false;
			}
			OutError.Reset();
			return true;
		}

		void BuildPhysicsModelAndBindings(TArray<FUERLSlotRuntimeBinding>& OutBindings)
		{
			PhysicsModel = FUERLCompiledRobotModel();
			PhysicsModel.NumSlots = Slots.Num();
			PhysicsModel.BodiesPerSlot = Topology.BodyNames.Num();
			PhysicsModel.JointsPerSlot = Topology.Joints.Num();
			PhysicsModel.RootBodyIndex = Topology.RootBodyIndex;
			PhysicsModel.BodyNames = Topology.BodyNames;
			PhysicsModel.Topology = Topology;
			PhysicsModel.Actuators = Actuators;

			OutBindings.Reset(Slots.Num());
			PhysicsModel.SlotRootCanonicalTransform.Reserve(Slots.Num());
			PhysicsModel.SlotCollisionIsolation.Reserve(Slots.Num());
			for (const FSlot& Slot : Slots)
			{
				PhysicsModel.SlotRootCanonicalTransform.Add(
					Slot.CanonicalBodies.IsValidIndex(Topology.RootBodyIndex)
						? Slot.CanonicalBodies[Topology.RootBodyIndex].SlotTransform
						: FTransform::Identity);

				FUERLCollisionIsolation Isolation;
				if (Slot.ComponentLease.bPreservedAuthoredCollisionProfile)
				{
					Isolation.Mode = EUERLCollisionIsolationMode::PreserveAuthored;
				}
				else if (Slot.CollisionProfile.IsValid()
					&& Slot.CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SlotIsolated)
				{
					Isolation.Mode = EUERLCollisionIsolationMode::SlotIsolatedChannel;
					Isolation.Channel = Slot.CollisionProfile.Channel();
				}
				else if (Slot.CollisionProfile.IsValid())
				{
					Isolation.Mode = EUERLCollisionIsolationMode::SharedWorldGroup;
					Isolation.CollisionGroup = Slot.CollisionProfile.CollisionGroup();
				}
				PhysicsModel.SlotCollisionIsolation.Add(Isolation);

				FUERLSlotRuntimeBinding& Binding = OutBindings.AddDefaulted_GetRef();
				Binding.Owner = Slot.Owner.Get();
				Binding.Component = Slot.Component.Get();
				Binding.ConstraintIndices = Slot.ConstraintIndices;
				Binding.InitialFrame.OriginCm = Slot.Origin;
				Binding.InitialFrame.GroundRotation = Slot.GroundRotation;
				Binding.CollisionProfile = Slot.CollisionProfile;
				Binding.TerrainQueryActors = Slot.TerrainQueryActors;
				Binding.TerrainQueryPurpose = Slot.TerrainQueryPurpose;
				Binding.GroundTraceChannel = Slot.GroundTraceChannel;
				Binding.bClaimedAuthoredActor = bClaimAuthoredActor;
				Binding.bPreserveAuthoredCollisionProfile = Slot.ComponentLease.bPreservedAuthoredCollisionProfile;
			}
		}

		mutable FUERLBoundRobotBatch PhysicsBatch;
		FUERLCompiledRobotModel PhysicsModel;
		TArray<float> FlatTargets;
		TArray<float> FlatTorqueScales;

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

bool UERLGenericRobot::ApplyActuatorTargets(
	IUERLRobot& Robot,
	TConstArrayView<float> Targets,
	FString& OutError)
{
	return static_cast<FUERLGenericRobot&>(Robot).ApplyFlatTargets(Targets, OutError);
}
