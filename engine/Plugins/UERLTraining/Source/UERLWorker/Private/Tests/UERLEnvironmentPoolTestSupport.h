#pragma once

#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PreviewScene.h"
#include "Dom/JsonObject.h"
#include "UERLEnvironmentPool.h"
#include "UERLIsolatedGridEnvironment.h"
#include "UERLRegistry.h"
#include "UERLSharedMapEnvironment.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR


namespace UERLEnvironmentPoolTestSupport
{
	struct FResetProbe
	{
		double Position = -1.0;
		FVector LastOrigin = FVector::ZeroVector;
		TArray<FUERLSlotContext> Slots;
		bool FailReset = false;
	};

	struct FSharedSlotProbe
	{
		TArray<FUERLSlotContext> Slots;
		int32 ResetRows = 0;
		mutable int32 CollectedRows = 0;
	};

	class FProbeEnvironment final : public IUERLEnvironment
	{
	public:
		bool CreateSlots(
			UWorld& World,
			int32 NumSlots,
			const FUERLSlotCollisionPlan& CollisionPlan,
			const FUERLTerrainConfig&,
			TArray<FUERLSlotContext>& OutSlots,
			FString&) override
		{
			for (int32 SlotId = 0; SlotId < NumSlots; ++SlotId)
			{
				AActor* Owner = World.SpawnActor<AActor>();
				UBoxComponent* Collision = NewObject<UBoxComponent>(Owner);
				Owner->SetRootComponent(Collision);
				Collision->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				Collision->RegisterComponent();
				Owners.Add(Owner);

				FUERLSlotContext& Slot = OutSlots.AddDefaulted_GetRef();
				Slot.SlotId = SlotId;
				Slot.CollisionProfile = CollisionPlan.Profile(SlotId);
				Slot.CollisionProfile.ApplySlotEnvironment(*Collision);
				Slot.EnvironmentActors.Add(Owner);
			}
			return true;
		}
		bool ResolveGroundFrame(
			int32,
			uint16,
			FVector&,
			double&,
			FVector&,
			FString& OutError) const override
		{
			OutError = TEXT("probe Environment has no terrain levels");
			return false;
		}

		bool ResetSlots(const FUERLResetBatch&, FString&) override { return true; }
		void CollectState(const TArray<int32>&, FUERLNamedStateWriter&) const override {}
		EUERLSlotFaultCode ValidateSlot(int32, FString&) const override { return EUERLSlotFaultCode::None; }
		void DestroySlots() override
		{
			for (const TWeakObjectPtr<AActor>& Owner : Owners)
			{
				if (Owner.IsValid())
				{
					Owner->Destroy();
				}
			}
			Owners.Reset();
		}

	private:
		TArray<TWeakObjectPtr<AActor>> Owners;
	};

	class FProbeEnvironmentFactory final : public IUERLEnvironmentFactory
	{
	public:
		const FUERLEnvironmentDescriptor& Describe() const override { return Descriptor; }
		bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& Out, FString&) const override
		{
			Out = Input;
			return true;
		}
		TUniquePtr<IUERLEnvironment> Create(const FUERLProviderConfig&) const override
		{
			return MakeUnique<FProbeEnvironment>();
		}

	private:
		FUERLEnvironmentDescriptor Descriptor;
	};

	class FProbeRobot final : public IUERLRobot
	{
	public:
		explicit FProbeRobot(const TSharedRef<FResetProbe>& InProbe) : Probe(InProbe) {}

		bool SpawnIntoSlots(UWorld&, const TArray<FUERLSlotContext>& InSlots, FString&) override
		{
			Probe->Slots = InSlots;
			return true;
		}
		bool ApplyCommands(const FUERLNamedActionReader&, FString&) override { return true; }
		bool ResetSlots(const FUERLResetBatch& Reset, FString&) override
		{
			check(Reset.Rows.Num() == 1);
			if (Probe->FailReset)
			{
				return false;
			}
			Probe->LastOrigin = Reset.Rows[0].Origin;
			Probe->Position = Reset.Rows[0].Values.IsEmpty() ? 0.35 : Reset.Rows[0].Values[0];
			return true;
		}
		void CollectState(const TArray<int32>&, FUERLNamedStateWriter&) const override {}
		EUERLSlotFaultCode ValidateSlot(int32, FString&) const override { return EUERLSlotFaultCode::None; }
		void DestroySlots() override {}

	private:
		TSharedRef<FResetProbe> Probe;
	};

	class FProbeRobotFactory final : public IUERLRobotFactory
	{
	public:
		explicit FProbeRobotFactory(const TSharedRef<FResetProbe>& InProbe) : Probe(InProbe) {}

		const FUERLRobotDescriptor& Describe() const override { return Descriptor; }
		bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& Out, FString&) const override
		{
			Out = Input;
			return true;
		}
		TUniquePtr<IUERLRobot> Create(const FUERLProviderConfig&) const override
		{
			return MakeUnique<FProbeRobot>(Probe);
		}

	private:
		TSharedRef<FResetProbe> Probe;
		FUERLRobotDescriptor Descriptor;
	};

	class FSharedProbeRobot final : public IUERLRobot
	{
	public:
		explicit FSharedProbeRobot(const TSharedRef<FSharedSlotProbe>& InProbe) : Probe(InProbe) {}

		bool SpawnIntoSlots(UWorld&, const TArray<FUERLSlotContext>& InSlots, FString&) override
		{
			Probe->Slots = InSlots;
			return true;
		}
		bool ApplyCommands(const FUERLNamedActionReader&, FString&) override { return true; }
		bool ResetSlots(const FUERLResetBatch& Reset, FString&) override
		{
			Probe->ResetRows = Reset.Rows.Num();
			return true;
		}
		void CollectState(const TArray<int32>& SlotIds, FUERLNamedStateWriter&) const override
		{
			Probe->CollectedRows = SlotIds.Num();
		}
		EUERLSlotFaultCode ValidateSlot(int32, FString&) const override { return EUERLSlotFaultCode::None; }
		void DestroySlots() override {}

	private:
		TSharedRef<FSharedSlotProbe> Probe;
	};

	class FSharedProbeRobotFactory final : public IUERLRobotFactory
	{
	public:
		explicit FSharedProbeRobotFactory(const TSharedRef<FSharedSlotProbe>& InProbe) : Probe(InProbe) {}

		const FUERLRobotDescriptor& Describe() const override { return Descriptor; }
		bool ValidateConfig(const FUERLProviderConfig& Input, FUERLProviderConfig& Out, FString&) const override
		{
			Out = Input;
			return true;
		}
		TUniquePtr<IUERLRobot> Create(const FUERLProviderConfig&) const override
		{
			return MakeUnique<FSharedProbeRobot>(Probe);
		}

	private:
		TSharedRef<FSharedSlotProbe> Probe;
		FUERLRobotDescriptor Descriptor;
	};
}


#endif
