#include "Chaos/UERLChaosTerrainQuery.h"

#include "Chaos/UERLChaosSlotRegistry.h"
#include "Chaos/UERLGroundQuery.h"
#include "Engine/World.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

namespace
{
	constexpr double MetersToCm = 100.0;
	constexpr double CmToMeters = 0.01;
}

bool ExecuteChaosTerrainQuery(
	UWorld& World,
	const FUERLChaosSlotRegistry& Registry,
	const FUERLTerrainQueryBatchRequest& Request,
	FUERLTerrainQueryBatchResult& OutResult,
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
	for (const int32 SlotIdx : Request.SlotIndices)
	{
		if (!Slots.IsValidIndex(SlotIdx))
		{
			OutError = FString::Printf(TEXT("Chaos backend QueryBatchTerrain invalid SlotIndex %d"), SlotIdx);
			return false;
		}
	}

	OutResult.HitPointMeters.SetNumZeroed(TotalRays);
	OutResult.HitDistanceMeters.SetNumZeroed(TotalRays);
	OutResult.HitValid.SetNumZeroed(TotalRays);
	if (TotalRays == 0)
	{
		OutError.Reset();
		return true;
	}

	FPhysScene* Scene = World.GetPhysicsScene();
	TArray<FHitResult> ScratchHits;

	// Partition slots into lock-free prepared-shape queries vs unlocked world traces.
	int32 RayCursor = 0;
	for (int32 ReqIdx = 0; ReqIdx < Request.SlotIndices.Num(); ++ReqIdx)
	{
		const int32 SlotIdx = Request.SlotIndices[ReqIdx];
		const int32 RayCount = Request.RaysPerSlot[ReqIdx];
		const FUERLChaosSlotCache& Slot = Slots[SlotIdx];

		FUERLGroundQueryContext Query;
		Query.IgnoredActor = Slot.Owner.Get();
		Query.CollisionProfile = Slot.CollisionProfile;
		Query.PermittedActors = &Slot.TerrainQueryActors;
		Query.Purpose = Slot.TerrainQueryPurpose;
		Query.GroundTraceChannel = Slot.GroundTraceChannel;
		Query.ScratchHits = &ScratchHits;
		Query.PermittedComponents = Slot.PermittedGroundComponents;

		const bool bUsePrepared = Scene != nullptr
			&& Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::TrainingOwned
			&& !Slot.PermittedGroundComponents.IsEmpty();

		if (bUsePrepared)
		{
			FPhysicsCommand::ExecuteRead(Scene, [&]()
			{
				FUERLPreparedGroundTargets Prepared;
				PrepareUERLPermittedGroundTargets_AssumesLocked(Slot.PermittedGroundComponents, Prepared);
				for (int32 LocalRay = 0; LocalRay < RayCount; ++LocalRay)
				{
					const int32 Idx = RayCursor + LocalRay;
					const FVector StartCm = Request.ProbeStartsMeters[Idx] * MetersToCm;
					const FVector EndCm = Request.ProbeEndsMeters[Idx] * MetersToCm;
					FVector ImpactCm = FVector::ZeroVector;
					FString RayError;
					if (QueryUERLGroundHit_PreparedLocked(
						Query, Prepared, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), ImpactCm, RayError))
					{
						OutResult.HitPointMeters[Idx] = ImpactCm * CmToMeters;
						OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, ImpactCm) * CmToMeters);
						OutResult.HitValid[Idx] = 1;
					}
				}
			});
		}
		else
		{
			for (int32 LocalRay = 0; LocalRay < RayCount; ++LocalRay)
			{
				const int32 Idx = RayCursor + LocalRay;
				const FVector StartCm = Request.ProbeStartsMeters[Idx] * MetersToCm;
				const FVector EndCm = Request.ProbeEndsMeters[Idx] * MetersToCm;
				FHitResult Hit;
				FString RayError;
				if (QueryUERLGroundHit(Query, World, StartCm, EndCm, TEXT("ChaosBackendTerrainQuery"), Hit, RayError))
				{
					OutResult.HitPointMeters[Idx] = Hit.ImpactPoint * CmToMeters;
					OutResult.HitDistanceMeters[Idx] = static_cast<float>(FVector::Dist(StartCm, Hit.ImpactPoint) * CmToMeters);
					OutResult.HitValid[Idx] = 1;
				}
			}
		}

		RayCursor += RayCount;
	}

	OutError.Reset();
	return true;
}
