#include "UERLHeightFieldInput.h"

#include "UERLGroundInputParameters.h"
#include "UERLStaticHeightField.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"

namespace UERLHeightFieldPrivate
{
	using UERLGroundInput::FParameters;

	bool HasUsableBake(const AUERLHeightFieldBaker& Baker)
	{
		if (!Baker.HeightField || Baker.BakedGroundSources.IsEmpty())
		{
			return false;
		}
		const FUERLBakedHeightGrid& Grid = Baker.HeightField->Grid;
		const int64 Count = int64(Grid.Cells.X) * Grid.Cells.Y;
		if (Grid.Cells.X <= 0 || Grid.Cells.Y <= 0 || Count != Grid.HeightsCm.Num()
			|| (Count + 7) / 8 != Grid.ValidBits.Num() || !(Grid.CellSizeCm > 0.0)
			|| !FMath::IsFinite(Grid.CellSizeCm) || Grid.OriginCm.ContainsNaN()
			|| !Grid.OriginCm.Equals(Baker.GetActorLocation())
			|| !Baker.GetActorQuat().Equals(FQuat::Identity) || !Baker.GetActorScale3D().Equals(FVector::OneVector)
			|| Grid.Sources.Num() != Baker.BakedGroundSources.Num())
		{
			return false;
		}
		for (const AStaticMeshActor* Source : Baker.BakedGroundSources)
		{
			if (!IsValid(Source) || Source->GetWorld() != Baker.GetWorld()) { return false; }
		}
		return true;
	}

	bool MatchesSources(const AUERLHeightFieldBaker& Baker, const TArray<TWeakObjectPtr<AActor>>& Actors)
	{
		if (Baker.BakedGroundSources.Num() != Actors.Num()) { return false; }
		for (const AStaticMeshActor* Source : Baker.BakedGroundSources)
		{
			if (!IsValid(Source) || !Actors.ContainsByPredicate(
				[Source](const TWeakObjectPtr<AActor>& Actor) { return Actor.Get() == Source; }))
			{
				return false;
			}
		}
		return true;
	}

	class FProvider final : public IUERLInputProvider
	{
	public:
		FProvider(FUERLInputSpec InSpec, FParameters InParameters)
			: Spec(MoveTemp(InSpec)), Parameters(MoveTemp(InParameters)) {}

		bool Bind(TConstArrayView<FUERLInputSlotBinding> Bindings, FString& OutError) override
		{
			Release();
			TMap<UWorld*, TArray<AUERLHeightFieldBaker*>> BakersByWorld;
			for (const FUERLInputSlotBinding& Binding : Bindings)
			{
				UWorld* World = Binding.World.Get();
				const auto* Reader = Binding.TransformReaders.Find(Spec.Attachment);
				const auto* Actors = !Spec.SceneBindings.IsEmpty()
					? Binding.SceneBindings.Find(Spec.SceneBindings[0]) : nullptr;
				const bool bDeployment = Binding.Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
				const bool bExplicit = Actors && !Actors->IsEmpty();
				if (bDeployment && !bExplicit && (Spec.SceneBindings.Num() != 1 || Spec.SceneBindings[0] != TEXT("ground")))
				{
					OutError = TEXT("height field deployment requires an explicit actor binding for a non-ground logical name");
					return false;
				}
				if (!World || !Binding.Slot.CollisionProfile.IsValid() || !Reader || !*Reader
					|| (!bDeployment && !bExplicit))
				{
					OutError = FString::Printf(TEXT("height field slot %d requires world, attachment and ground binding"),
						Binding.Slot.SlotId);
					return false;
				}
				if (!BakersByWorld.Contains(World))
				{
					auto& Bakers = BakersByWorld.Add(World);
					for (TActorIterator<AUERLHeightFieldBaker> It(World); It; ++It)
					{
						Bakers.Add(*It);
					}
				}
				FSlot& Slot = Slots.Add(Binding.Slot.SlotId);
				Slot.World = World;
				Slot.Reader = *Reader;
				Slot.bUseEndOnMiss = Binding.Slot.AtlasColumn != INDEX_NONE;
				Slot.bExplicit = bExplicit;
				for (AUERLHeightFieldBaker* Baker : BakersByWorld.FindChecked(World))
				{
					if (bExplicit && !MatchesSources(*Baker, *Actors)) { continue; }
					if (!HasUsableBake(*Baker))
					{
						OutError = FString::Printf(TEXT("height field '%s' lacks a usable bake"), *Baker->GetName());
						return false;
					}
					Slot.Bakers.Add({Baker, Baker->HeightField.Get()});
				}
				if (Slot.Bakers.IsEmpty() || (bExplicit && Slot.Bakers.Num() != 1))
				{
					OutError = FString::Printf(TEXT("height field slot %d requires %s cooked bake"),
						Binding.Slot.SlotId, bExplicit ? TEXT("exactly one matching ground") : TEXT("a map"));
					return false;
				}
			}
			return true;
		}

		bool Sample(int32 SlotId, const FUERLInputSampleStamp&, TArrayView<float> Values, FString& OutError) override
		{
			FSlot* Slot = Slots.Find(SlotId);
			if (!Slot || !Slot->World.IsValid() || Values.Num() != Parameters.Offsets.Num())
			{
				OutError = TEXT("height field binding expired or output width differs"); return false;
			}
			FTransform Transform;
			if (!Slot->Reader(Transform, OutError)) { return false; }
			if (Transform.ContainsNaN() || !Transform.GetRotation().IsNormalized())
			{
				OutError = TEXT("attachment transform must be finite with a unit rotation"); return false;
			}
			// Explicit binding fixes the baked grid for the slot. In a game without an
			// explicit binding, the root selects exactly one grid. A scan never combines
			// samples from neighbouring bakes even when their bounds are adjacent.
			const FVector Position = Transform.GetLocation();
			const FUERLBakedHeightGrid* Grid = nullptr;
			const AUERLHeightFieldBaker* SelectedBaker = nullptr;
			for (const auto& Bake : Slot->Bakers)
			{
				const AUERLHeightFieldBaker* Baker = Bake.Baker.Get();
				const UUERLStaticHeightField* Asset = Bake.Asset.Get();
				if (!Baker || !Asset || Baker->HeightField.Get() != Asset)
				{
					OutError = TEXT("height field bake expired or changed"); return false;
				}
				const FUERLBakedHeightGrid& Candidate = Asset->Grid;
				const double GX = (Position.X - Candidate.OriginCm.X) / Candidate.CellSizeCm;
				const double GY = (Position.Y - Candidate.OriginCm.Y) / Candidate.CellSizeCm;
				if (!Slot->bExplicit && !(GX >= 0.0 && GX < Candidate.Cells.X && GY >= 0.0 && GY < Candidate.Cells.Y))
				{
					continue;
				}
				if (Grid)
				{
					OutError = TEXT("height field: ambiguous root coverage by multiple baked grids"); return false;
				}
				Grid = &Candidate;
				SelectedBaker = Baker;
			}
			if (!Grid || !SelectedBaker)
			{
				OutError = TEXT("height field: no baked grid covers root"); return false;
			}
			for (const AStaticMeshActor* Source : SelectedBaker->BakedGroundSources)
			{
				if (!IsValid(Source))
				{
					OutError = TEXT("height field ground source expired"); return false;
				}
			}
			const FQuat Rotation = Parameters.Alignment == TEXT("yaw")
				? FRotator(0.0, Transform.Rotator().Yaw, 0.0).Quaternion() : FQuat::Identity;
			for (int32 Index = 0; Index < Parameters.Offsets.Num(); ++Index)
			{
				const FVector2D& XY = Parameters.Offsets[Index];
				const FVector Probe = Position + Rotation.RotateVector(FVector(XY.X * 100.0, XY.Y * 100.0, 0.0));
				double ZCm = 0.0;
				const bool bFound = Grid->TryGetWorldHeightCm(FVector2D(Probe.X, Probe.Y), ZCm);
				double HeightM = (ZCm - Position.Z) / 100.0;
				if (!bFound || !FMath::IsFinite(HeightM) || HeightM > Parameters.StartHeightM
					|| HeightM < -Parameters.EndDepthM)
				{
					if (!Slot->bUseEndOnMiss)
					{
						OutError = FString::Printf(TEXT("height field %d: no baked surface within vertical query range"), Index);
						return false;
					}
					HeightM = -Parameters.EndDepthM;
				}
				Values[Index] = static_cast<float>(Parameters.Output == TEXT("height") ? HeightM : -HeightM);
			}
			return true;
		}

		bool Reset(TConstArrayView<int32>, FString&) override { return true; }
		void Release() override { Slots.Reset(); }

	private:
		struct FBakeBinding
		{
			TWeakObjectPtr<AUERLHeightFieldBaker> Baker;
			TWeakObjectPtr<UUERLStaticHeightField> Asset;
		};
		struct FSlot
		{
			TWeakObjectPtr<UWorld> World;
			TFunction<bool(FTransform&, FString&)> Reader;
			TArray<FBakeBinding> Bakers;
			bool bExplicit = false;
			bool bUseEndOnMiss = false;
		};
		FUERLInputSpec Spec;
		FParameters Parameters;
		TMap<int32, FSlot> Slots;
	};

	class FFactory final : public IUERLInputFactory
	{
	public:
		FString GetId() const override { return TEXT("uerl.height_field"); }
		int32 GetVersion() const override { return 1; }
		bool Validate(const FUERLInputSpec& Spec, FUERLInputSpec& OutSpec,
			TArray<FUERLFieldDescriptor>& Fields, FString& OutError) const override
		{
			return UERLGroundInput::Validate(GetId(), GetVersion(), Spec, OutSpec, Fields, OutError);
		}
		TUniquePtr<IUERLInputProvider> Create(const FUERLInputSpec& Spec) const override
		{
			FParameters Parameters; FString Error;
			if (!UERLGroundInput::Parse(Spec, Parameters, Error)) { return nullptr; }
			return MakeUnique<FProvider>(Spec, MoveTemp(Parameters));
		}
	};
}

TSharedRef<IUERLInputFactory> MakeUERLHeightFieldInputFactory()
{
	return MakeShared<UERLHeightFieldPrivate::FFactory>();
}
