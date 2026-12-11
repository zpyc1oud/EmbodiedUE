#include "Chaos/UERLChaosTerrainQuery.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

namespace
{
	bool ComponentsMatch(
		TConstArrayView<UPrimitiveComponent*> A,
		TConstArrayView<UPrimitiveComponent*> B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (int32 Idx = 0; Idx < A.Num(); ++Idx)
		{
			if (A[Idx] != B[Idx])
			{
				return false;
			}
		}
		return true;
	}

	void ResolveLivePermittedComponents(
		const FUERLChaosSlotCache& Slot,
		TArray<UPrimitiveComponent*, TInlineAllocator<8>>& OutLive)
	{
		OutLive.Reset();
		for (const TWeakObjectPtr<UPrimitiveComponent>& WeakComp : Slot.PermittedGroundComponents)
		{
			if (UPrimitiveComponent* LiveComp = WeakComp.Get())
			{
				OutLive.Add(LiveComp);
			}
		}
	}

	bool ValidateTerrainQueryRequest(
		const FUERLChaosSlotRegistry& Registry,
		const FUERLTerrainQueryBatchRequest& Request,
		FString& OutError)
	{
		if (!Registry.IsBound())
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain called before BindSlots");
			return false;
		}
		const int32 TotalRays = Request.ProbeStartsMeters.Num();
		if (Request.ProbeEndsMeters.Num() != TotalRays
			|| Request.SlotIndices.Num() != Request.RaysPerSlot.Num())
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain request array lengths do not match");
			return false;
		}
		int32 ExpectedRays = 0;
		for (const int32 Count : Request.RaysPerSlot)
		{
			if (Count < 0)
			{
				OutError = TEXT("Chaos backend QueryBatchTerrain RaysPerSlot cannot be negative");
				return false;
			}
			ExpectedRays += Count;
		}
		if (ExpectedRays != TotalRays)
		{
			OutError = TEXT("Chaos backend QueryBatchTerrain RaysPerSlot sum does not match probe count");
			return false;
		}
		const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();
		TArray<UPrimitiveComponent*, TInlineAllocator<8>> LiveComps;
		for (int32 ReqIdx = 0; ReqIdx < Request.SlotIndices.Num(); ++ReqIdx)
		{
			const int32 SlotIdx = Request.SlotIndices[ReqIdx];
			if (!Slots.IsValidIndex(SlotIdx))
			{
				OutError = FString::Printf(TEXT("Chaos backend QueryBatchTerrain invalid SlotIndex %d"), SlotIdx);
				return false;
			}
			const bool bRequiresPermittedGround =
				Slots[SlotIdx].TerrainQueryPurpose == EUERLTerrainQueryPurpose::ExplicitBinding
				|| (Slots[SlotIdx].CollisionProfile.Scope() == EUERLEnvironmentCollisionScope::SharedWorld
					&& Slots[SlotIdx].TerrainQueryPurpose == EUERLTerrainQueryPurpose::TrainingOwned);
			if (Request.RaysPerSlot[ReqIdx] > 0 && bRequiresPermittedGround)
			{
				ResolveLivePermittedComponents(Slots[SlotIdx], LiveComps);
				if (LiveComps.IsEmpty())
				{
					OutError = FString::Printf(
						TEXT("Chaos backend QueryBatchTerrain failed: Slot %d has no training terrain owner (missing or destroyed)."), SlotIdx);
					return false;
				}
			}
		}
		return true;
	}
}

bool ExecuteChaosTerrainQuery(
	UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
	FString& OutError)
{
	if (!ValidateTerrainQueryRequest(Registry, Request, OutError))
	{
		return false;
	}
	const int32 TotalRays = Request.ProbeStartsMeters.Num();
	const TArray<FUERLChaosSlotCache>& Slots = Registry.Slots();

	OutResult.HitPointMeters.SetNumZeroed(TotalRays);
	OutResult.HitDistanceMeters.SetNumZeroed(TotalRays);
	OutResult.HitValid.SetNumZeroed(TotalRays);
	if (TotalRays == 0)
	{
		OutError.Reset();
		return true;
	}

	struct FSlotRaySpan
	{
		int32 SlotIdx = INDEX_NONE;
		int32 RayStart = 0;
		int32 RayCount = 0;
		TArray<UPrimitiveComponent*, TInlineAllocator<8>> LiveComponents;
	};
	TArray<FSlotRaySpan, TInlineAllocator<64>> PreparedSpans;
	TArray<FSlotRaySpan, TInlineAllocator<16>> WorldTraceSpans;

	FPhysScene* Scene = World.GetPhysicsScene();
	int32 RayCursor = 0;
	for (int32 ReqIdx = 0; ReqIdx < Request.SlotIndices.Num(); ++ReqIdx)
	{
		const int32 SlotIdx = Request.SlotIndices[ReqIdx];
		const int32 RayCount = Request.RaysPerSlot[ReqIdx];
		const FUERLChaosSlotCache& Slot = Slots[SlotIdx];
		FSlotRaySpan Span;
		Span.SlotIdx = SlotIdx;
		Span.RayStart = RayCursor;
		Span.RayCount = RayCount;
		ResolveLivePermittedComponents(Slot, Span.LiveComponents);
		const bool bUsePrepared = Scene != nullptr
			&& Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::TrainingOwned
			&& !Span.LiveComponents.IsEmpty();
		if (bUsePrepared)
		{
			PreparedSpans.Add(MoveTemp(Span));
		}
		else
		{
			WorldTraceSpans.Add(MoveTemp(Span));
		}
		RayCursor += RayCount;
	}

	TArray<FHitResult> ScratchHits;

	// Single hoisted physics read lock for all prepared-shape slots, deduplicating
	// shared terrain targets across slots that reference the same live ground primitives.
	if (!PreparedSpans.IsEmpty())
	{
		FPhysicsCommand::ExecuteRead(Scene, [&]()
		{
			struct FPreparedGroup
			{
				TConstArrayView<UPrimitiveComponent*> Components;
				FUERLPreparedGroundTargets Targets;
			};
			TArray<FPreparedGroup, TInlineAllocator<8>> Cache;

			for (const FSlotRaySpan& Span : PreparedSpans)
			{
				const FUERLChaosSlotCache& Slot = Slots[Span.SlotIdx];
				const FUERLPreparedGroundTargets* PreparedPtr = nullptr;
				for (const FPreparedGroup& Group : Cache)
				{
					if (ComponentsMatch(Group.Components, Span.LiveComponents))
					{
						PreparedPtr = &Group.Targets;
						break;
					}
				}
				if (!PreparedPtr)
				{
					FPreparedGroup& Group = Cache.AddDefaulted_GetRef();
					Group.Components = Span.LiveComponents;
					PrepareUERLPermittedGroundTargets_AssumesLocked(Span.LiveComponents, Group.Targets);
					PreparedPtr = &Group.Targets;
				}

				FUERLGroundQueryContext Query;
				Query.IgnoredActor = Slot.Owner.Get();
				Query.CollisionProfile = Slot.CollisionProfile;
				Query.PermittedActors = &Slot.TerrainQueryActors;
				Query.Purpose = Slot.TerrainQueryPurpose;
				Query.GroundTraceChannel = Slot.GroundTraceChannel;
				Query.ScratchHits = &ScratchHits;
				Query.PermittedComponents = Span.LiveComponents;

				for (int32 LocalRay = 0; LocalRay < Span.RayCount; ++LocalRay)
				{
					const int32 Idx = Span.RayStart + LocalRay;
					const FVector StartCm = Request.ProbeStartsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
					const FVector EndCm = Request.ProbeEndsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
					FVector ImpactCm = FVector::ZeroVector;
					FString RayError;
					if (QueryUERLGroundHit_PreparedLocked(
						Query, *PreparedPtr, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), ImpactCm, RayError))
					{
						OutResult.HitPointMeters[Idx] = ImpactCm * UERLPhysicsUnits::CmToMeters;
						OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, ImpactCm) * UERLPhysicsUnits::CmToMeters);
						OutResult.HitValid[Idx] = 1;
					}
				}
			}
		});
	}

	// Deployment / WorldStatic fallback traces outside the read lock.
	for (const FSlotRaySpan& Span : WorldTraceSpans)
	{
		const FUERLChaosSlotCache& Slot = Slots[Span.SlotIdx];
		FUERLGroundQueryContext Query;
		Query.IgnoredActor = Slot.Owner.Get();
		Query.CollisionProfile = Slot.CollisionProfile;
		Query.PermittedActors = &Slot.TerrainQueryActors;
		Query.Purpose = Slot.TerrainQueryPurpose;
		Query.GroundTraceChannel = Slot.GroundTraceChannel;
		Query.ScratchHits = &ScratchHits;
		Query.PermittedComponents = Span.LiveComponents;

		for (int32 LocalRay = 0; LocalRay < Span.RayCount; ++LocalRay)
		{
			const int32 Idx = Span.RayStart + LocalRay;
			const FVector StartCm = Request.ProbeStartsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
			const FVector EndCm = Request.ProbeEndsMeters[Idx] * UERLPhysicsUnits::MetersToCm;
			FHitResult Hit;
			FString RayError;
			if (QueryUERLGroundHit(Query, World, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), Hit, RayError))
			{
				OutResult.HitPointMeters[Idx] = Hit.ImpactPoint * UERLPhysicsUnits::CmToMeters;
				OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, Hit.ImpactPoint) * UERLPhysicsUnits::CmToMeters);
				OutResult.HitValid[Idx] = 1;
			}
		}
	}

	OutError.Reset();
	return true;
}
