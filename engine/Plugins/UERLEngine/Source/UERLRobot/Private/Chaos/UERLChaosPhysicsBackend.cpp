#include "UERLPhysicsBackend.h"

#include "Chaos/UERLChaosResetExecutor.h"
#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLChaosStateReader.h"
#include "Chaos/UERLChaosTerrainQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsEngine/BodyInstance.h"
#include "UObject/UObjectGlobals.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "UObject/WeakObjectPtr.h"

#include <limits>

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

		FName BackendName() const override
		{
			return TEXT("Chaos");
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
			const FUERLPhysicsModel& Model = Registry.Model();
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

			const bool bHasWeights = Control.JointControlWeights.Num() == Control.NumSlots * TargetsPerSlot;
			for (const int32 SlotIdx : SlotList)
			{
				if (!Slots.IsValidIndex(SlotIdx))
				{
					OutError = FString::Printf(TEXT("Chaos backend WriteControl invalid SlotIndex %d"), SlotIdx);
					return false;
				}
				FUERLChaosSlotCache& Slot = Slots[SlotIdx];
				const float RequestedScale = Control.SlotTorqueScale.IsValidIndex(SlotIdx)
					? FMath::Clamp(Control.SlotTorqueScale[SlotIdx], 0.0f, 2.0f)
					: Slot.TorqueScale;

				float EffectiveWeight = 1.0f;
				if (bHasWeights && TargetsPerSlot > 0)
				{
					float SumWeight = 0.0f;
					for (int32 TIdx = 0; TIdx < TargetsPerSlot; ++TIdx)
					{
						SumWeight += FMath::Clamp(Control.JointControlWeights[SlotIdx * TargetsPerSlot + TIdx], 0.0f, 1.0f);
					}
					EffectiveWeight = SumWeight / static_cast<float>(TargetsPerSlot);
				}
				const float EffectiveScale = RequestedScale * EffectiveWeight;
				const bool bScaleChanged = !FMath::IsNearlyEqual(Slot.TorqueScale, EffectiveScale, 1.0e-5f);
				Slot.TorqueScale = EffectiveScale;

				if (TargetsPerSlot > 0)
				{
					Slot.CachedTargets.SetNumUninitialized(TargetsPerSlot);
					FMemory::Memcpy(
						Slot.CachedTargets.GetData(),
						Control.JointTargets.GetData() + SlotIdx * TargetsPerSlot,
						static_cast<SIZE_T>(TargetsPerSlot) * sizeof(float));
				}

				if (Slot.SolverStepCommands && Slot.SolverStepCommands->HasActiveCallback())
				{
					Slot.SolverStepCommands->PublishTargets(Slot.CachedTargets, Slot.TorqueScale);
				}
				else
				{
					if (bScaleChanged)
					{
						for (float& Cached : Slot.LastAppliedDriveTargets)
						{
							Cached = std::numeric_limits<float>::quiet_NaN();
						}
					}
					if (!Model.RawActuators.IsEmpty()
						&& !ApplyGenericRobotActuatorForces(
							Registry.MakeCommandView(Slot),
							Model.Topology,
							Model.RawActuators,
							OutError,
							Slot.TorqueScale))
					{
						return false;
					}
				}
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
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadChaosBatchContacts(*World, Registry, SlotIndices, SolverStepSeconds, OutContacts, OutError);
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

		bool ReadWorldSnapshot(
			const AActor* Owner,
			FUERLPhysicsSnapshot& OutSnapshot,
			FString& OutError) const override
		{
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutSnapshot = FUERLPhysicsSnapshot();
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadUERLPhysicsSnapshot(*World, Owner, OutSnapshot, OutError);
		}

		bool ReadSolverClock(
			FUERLSolverClockSnapshot& OutClock,
			FString& OutError) const override
		{
			const UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutClock = FUERLSolverClockSnapshot();
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return ReadUERLSolverClock(*World, OutClock, OutError);
		}

		bool ReadCompletedCallbackClock(
			int32& OutCompletedSteps,
			double& OutSolverTime,
			double& OutLastDt) const override
		{
			const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
			if (Slots.IsEmpty() || !Slots[0].SolverStepCommands || !Slots[0].SolverStepCommands->HasActiveCallback())
			{
				return false;
			}
			return Slots[0].SolverStepCommands->ReadCompletedClock(OutCompletedSteps, OutSolverTime, OutLastDt);
		}

		bool MeasureGroundClearanceMeters(
			const FVector& Location,
			const FVector& Up,
			double& OutMeters,
			FString& OutError,
			const AActor* IgnoreActor,
			ECollisionChannel TraceChannel) const override
		{
			UWorld* World = BoundWorld.Get();
			if (!World)
			{
				OutMeters = 0.0;
				OutError = TEXT("Chaos physics backend has no valid UWorld");
				return false;
			}
			return MeasureUERLWorldStaticClearanceMeters(
				*World,
				Location,
				Up,
				OutMeters,
				OutError,
				IgnoreActor,
				TraceChannel);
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

void ApplyUERLRobotFrictionMaterial(
	USkeletalMeshComponent& Component,
	FName RootBodyName,
	float StaticFriction,
	float DynamicFriction)
{
	const FBodyInstance* RootBody = Component.GetBodyInstance(RootBodyName);
	UPhysicalMaterial* Material = NewObject<UPhysicalMaterial>(
		&Component, NAME_None, RF_Transient, RootBody ? RootBody->GetSimplePhysicalMaterial() : nullptr);
	Material->StaticFriction = StaticFriction;
	Material->Friction = DynamicFriction;
	Material->FrictionCombineMode = EFrictionCombineMode::Multiply;
	Material->bOverrideFrictionCombineMode = true;
	Component.SetPhysMaterialOverride(Material);
}
