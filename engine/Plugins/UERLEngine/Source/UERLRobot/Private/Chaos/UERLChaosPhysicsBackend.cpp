#include "UERLPhysicsBackend.h"

#include "Chaos/UERLChaosResetExecutor.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLChaosStateReader.h"
#include "Chaos/UERLChaosTerrainQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

namespace
{
	class FUERLChaosPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		explicit FUERLChaosPhysicsBackend(UWorld* InWorld)
			: BoundWorld(InWorld)
		{
		}

		~FUERLChaosPhysicsBackend() override
		{
			UnbindSlots();
		}

		bool BindSlots(
			const FUERLPhysicsModel& Model,
			TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return Registry.Bind(*World, Model, Bindings, OutError);
		}

		void UnbindSlots() override
		{
			Registry.Unbind();
		}

		bool NotifyModelChanged(
			EUERLPhysicsModelFlags Flags,
			const FUERLPhysicsModel& Model,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return Registry.ApplyModelUpdate(*World, Flags, Model, OutError);
		}

		bool WriteControl(
			const FUERLPhysicsControl& Control,
			FString& OutError) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend WriteControl called before BindSlots");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			const int32 TargetsPerSlot = Control.TargetsPerSlot;
			if (TargetsPerSlot < 0 || Control.JointTargets.Num() < Control.NumSlots * TargetsPerSlot)
			{
				OutError = TEXT("Chaos backend WriteControl target buffer size mismatch");
				return false;
			}

			TArray<int32, TInlineAllocator<64>> SlotList;
			if (Control.DirtySlotIndices.IsEmpty())
			{
				SlotList.Reserve(Slots.Num());
				for (int32 Idx = 0; Idx < Slots.Num(); ++Idx)
				{
					SlotList.Add(Idx);
				}
			}
			else
			{
				SlotList.Append(Control.DirtySlotIndices.GetData(), Control.DirtySlotIndices.Num());
			}

			bool bAnyTorqueScaleChanged = false;
			for (const int32 SlotIdx : SlotList)
			{
				if (!Slots.IsValidIndex(SlotIdx))
				{
					OutError = FString::Printf(TEXT("Chaos backend WriteControl invalid SlotIndex %d"), SlotIdx);
					return false;
				}
				FUERLChaosSlotCache& Slot = Slots[SlotIdx];
				const float EffectiveScale = Control.SlotTorqueScale.IsValidIndex(SlotIdx)
					? FMath::Clamp(Control.SlotTorqueScale[SlotIdx], 0.0f, 2.0f)
					: 1.0f;
				if (!FMath::IsNearlyEqual(Slot.TorqueScale, EffectiveScale, 1.0e-5f))
				{
					Slot.TorqueScale = EffectiveScale;
					bAnyTorqueScaleChanged = true;
				}
				if (TargetsPerSlot > 0)
				{
					Slot.CachedTargets.SetNumUninitialized(TargetsPerSlot);
					FMemory::Memcpy(
						Slot.CachedTargets.GetData(),
						Control.JointTargets.GetData() + SlotIdx * TargetsPerSlot,
						static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
				}
			}

			Registry.SimCallback().PublishControl(Slots, TargetsPerSlot, bAnyTorqueScaleChanged);
			OutError.Reset();
			return true;
		}

		bool ApplyRootImpulses(
			TConstArrayView<int32> SlotIndices,
			TConstArrayView<FVector> WorldVelocityDeltasMetersPerSec,
			FString& OutError) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses called before BindSlots");
				return false;
			}
			if (SlotIndices.Num() != WorldVelocityDeltasMetersPerSec.Num())
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses array lengths do not match");
				return false;
			}
			const FUERLPhysicsModel& Model = Registry.Model();
			if (!Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex)
				|| Model.Topology.BodyMotionTypes[Model.RootBodyIndex] != EUERLBodyMotionType::Simulated)
			{
				OutError = TEXT("Chaos backend ApplyRootImpulses requires a simulated root body");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			for (const int32 SlotIdx : SlotIndices)
			{
				if (!Slots.IsValidIndex(SlotIdx) || !Slots[SlotIdx].Component.IsValid())
				{
					OutError = FString::Printf(TEXT("Chaos backend ApplyRootImpulses invalid SlotIndex %d"), SlotIdx);
					return false;
				}
			}
			const FName RootBodyName = Model.BodyNames[Model.RootBodyIndex];
			for (int32 Row = 0; Row < SlotIndices.Num(); ++Row)
			{
				const FVector DeltaCm = WorldVelocityDeltasMetersPerSec[Row] * UERLPhysicsUnits::MetersToCm;
				Slots[SlotIndices[Row]].Component->AddImpulse(DeltaCm, RootBodyName, true);
			}
			OutError.Reset();
			return true;
		}

		bool SetSlotFriction(
			TConstArrayView<int32> SlotIndices,
			TConstArrayView<float> StaticFrictions,
			TConstArrayView<float> DynamicFrictions,
			FString& OutError) override
		{
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend SetSlotFriction called before BindSlots");
				return false;
			}
			if (SlotIndices.Num() != StaticFrictions.Num() || SlotIndices.Num() != DynamicFrictions.Num())
			{
				OutError = TEXT("Chaos backend SetSlotFriction array lengths do not match");
				return false;
			}
			TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			for (const int32 SlotIdx : SlotIndices)
			{
				if (!Slots.IsValidIndex(SlotIdx) || !Slots[SlotIdx].Component.IsValid())
				{
					OutError = FString::Printf(TEXT("Chaos backend SetSlotFriction invalid SlotIndex %d"), SlotIdx);
					return false;
				}
			}
			const FUERLPhysicsModel& Model = Registry.Model();
			for (int32 Row = 0; Row < SlotIndices.Num(); ++Row)
			{
				FUERLChaosSlotCache& Slot = Slots[SlotIndices[Row]];
				USkeletalMeshComponent* Comp = Slot.Component.Get();
				if (!Slot.FrictionMaterial.IsValid())
				{
					const FBodyInstance* RootBody = Slot.BodyInstances.IsValidIndex(Model.RootBodyIndex)
						? Slot.BodyInstances[Model.RootBodyIndex] : nullptr;
					Slot.FrictionMaterial.Reset(NewObject<UPhysicalMaterial>(
						Comp,
						NAME_None,
						RF_Transient,
						RootBody ? RootBody->GetSimplePhysicalMaterial() : nullptr));
				}
				UPhysicalMaterial* Material = Slot.FrictionMaterial.Get();
				Material->StaticFriction = StaticFrictions[Row];
				Material->Friction = DynamicFrictions[Row];
				Material->FrictionCombineMode = EFrictionCombineMode::Multiply;
				Material->bOverrideFrictionCombineMode = true;
				Comp->SetPhysMaterialOverride(Material);
			}
			OutError.Reset();
			return true;
		}

		bool ResetSlots(
			const FUERLSlotResetBatch& Batch,
			FString& OutError) override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ExecuteChaosResetSlots(*World, Registry, Batch, OutError);
		}

		bool StepSubsteps(
			int32 NumSubsteps,
			double DtSeconds,
			FString& OutError) override
		{
			if (NumSubsteps <= 0)
			{
				OutError.Reset();
				return true;
			}
			if (!FMath::IsFinite(DtSeconds) || DtSeconds <= 0.0)
			{
				OutError = TEXT("Chaos backend StepSubsteps requires a positive finite DtSeconds");
				return false;
			}
			UWorld* World = BoundWorld.Get();
			FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
			Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
			if (!Solver)
			{
				OutError = TEXT("Chaos physics backend has no active solver for StepSubsteps");
				return false;
			}
			// Cast through float to match FChaosScene::SetUpForFrame(float InDeltaSeconds) bit-for-bit.
			const Chaos::FReal StepDt = static_cast<Chaos::FReal>(static_cast<float>(DtSeconds));
			for (int32 Substep = 0; Substep < NumSubsteps; ++Substep)
			{
				Solver->AdvanceAndDispatch_External(StepDt);
			}
			OutError.Reset();
			return true;
		}

		bool ReadBatchState(
			TConstArrayView<int32> SlotIndices,
			FUERLPhysicsState& OutState,
			FString& OutError) const override
		{
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadChaosBatchState(*World, Registry, SlotIndices, OutState, OutError);
		}

		bool ReadBatchContacts(
			TConstArrayView<int32> SlotIndices,
			double SolverStepSeconds,
			FUERLPhysicsContacts& OutContacts,
			FString& OutError) override
		{
			if (!BoundWorld.IsValid())
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			if (!Registry.IsBound())
			{
				OutError = TEXT("Chaos backend ReadBatchContacts called before BindSlots");
				return false;
			}
			return Registry.SimCallback().ConsumeContacts(
				SlotIndices, SolverStepSeconds, Registry.Slots(), OutContacts, OutError);
		}

		bool QueryBatchTerrain(
			const FUERLTerrainQueryBatchRequest& Request,
			FUERLTerrainQueryBatchResult& OutResult,
			FString& OutError) const override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ExecuteChaosTerrainQuery(*World, Registry, Request, OutResult, OutError);
		}

		bool ReadStepClock(
			FUERLSolverClockSnapshot& OutClock,
			FString& OutError) const override
		{
			if (Registry.SimCallback().ReadCompletedClock(OutClock))
			{
				OutError.Reset();
				return true;
			}
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutClock = FUERLSolverClockSnapshot();
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadUERLSolverClock(*World, OutClock, OutError);
		}

	private:
		TWeakObjectPtr<UWorld> BoundWorld;
		FUERLChaosSlotRegistry Registry;
	};
}

TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend(UWorld* World)
{
	return MakeUnique<FUERLChaosPhysicsBackend>(World);
}

void NeutralizeUERLGroundFriction(UPrimitiveComponent& Ground)
{
	FBodyInstance* BodyInstance = Ground.GetBodyInstance();
	UPhysicalMaterial* Current = BodyInstance ? BodyInstance->GetSimplePhysicalMaterial() : nullptr;
	if (Current && Current->Friction == 1.0f && Current->StaticFriction == 1.0f
		&& Current->FrictionCombineMode == EFrictionCombineMode::Multiply)
	{
		return;
	}
	UPhysicalMaterial* Neutral = NewObject<UPhysicalMaterial>(&Ground, NAME_None, RF_Transient, Current);
	Neutral->Friction = 1.0f;
	Neutral->StaticFriction = 1.0f;
	Neutral->FrictionCombineMode = EFrictionCombineMode::Multiply;
	Neutral->bOverrideFrictionCombineMode = true;
	Ground.SetPhysMaterialOverride(Neutral);
}

bool IsUERLValidPhysicsPrimitive(const UPrimitiveComponent* Component)
{
	const FBodyInstance* BodyInstance = Component ? Component->GetBodyInstance() : nullptr;
	return BodyInstance != nullptr && BodyInstance->IsValidBodyInstance();
}
