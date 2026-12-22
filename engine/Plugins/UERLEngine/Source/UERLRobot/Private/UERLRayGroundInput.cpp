#include "UERLRayGroundInput.h"

#include "Chaos/UERLGroundQuery.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "UERLGroundInputParameters.h"
#include "Engine/World.h"

namespace UERLRayGroundPrivate
{
	using namespace UERLGroundInput;

	class FProvider final : public IUERLInputProvider
	{
	public:
		FProvider(FUERLInputSpec InSpec, FParameters InParameters)
			: Spec(MoveTemp(InSpec)), Parameters(MoveTemp(InParameters)) {}
		bool Bind(TConstArrayView<FUERLInputSlotBinding> Bindings, FString& OutError) override
		{
			Release();
			for (const FUERLInputSlotBinding& Binding : Bindings)
			{
				const auto* Reader = Binding.TransformReaders.Find(Spec.Attachment);
				const auto* Actors = !Spec.SceneBindings.IsEmpty()
					? Binding.SceneBindings.Find(Spec.SceneBindings[0])
					: nullptr;
				const bool bDeploymentSlot =
					Binding.Slot.TerrainQueryPurpose == EUERLTerrainQueryPurpose::DeploymentWorldStatic;
				const bool bHasExplicitActors = Actors != nullptr && !Actors->IsEmpty();
				if (!Binding.World.IsValid() || !Binding.Slot.CollisionProfile.IsValid()
					|| !Reader || !*Reader || (!bDeploymentSlot && !bHasExplicitActors))
				{
					OutError = FString::Printf(TEXT("ray Slot %d requires World, collision profile, attachment '%s' and ground '%s'"),
						Binding.Slot.SlotId, *Spec.Attachment,
						!Spec.SceneBindings.IsEmpty() ? *Spec.SceneBindings[0] : TEXT("ground"));
					return false;
				}
				FSlot& Slot = Slots.Add(Binding.Slot.SlotId);
				Slot.World = Binding.World;
				Slot.Reader = *Reader;
				if (bHasExplicitActors)
				{
					Slot.Actors = *Actors;
				}
				Slot.bUseEndOnMiss = Binding.Slot.AtlasColumn != INDEX_NONE;
				Slot.bUseDeploymentChannel = bDeploymentSlot && !bHasExplicitActors;
				Slot.GroundTraceChannel = Binding.Slot.GroundTraceChannel;
				Slot.CollisionProfile = Binding.Slot.CollisionProfile;
				Slot.IgnoredActor = Binding.Robot.IsValid() ? Binding.Robot->GetOwner() : nullptr;
				if (!Slot.bUseDeploymentChannel)
				{
					FUERLGroundQueryContext BindQuery;
					BindQuery.IgnoredActor = Slot.IgnoredActor.Get();
					BindQuery.CollisionProfile = Slot.CollisionProfile;
					BindQuery.Purpose = EUERLTerrainQueryPurpose::ExplicitBinding;
					BindQuery.PermittedActors = &Slot.Actors;
					TArray<UPrimitiveComponent*, TInlineAllocator<8>> Comps;
					ResolveUERLPermittedGroundComponents(BindQuery, Comps);
					for (UPrimitiveComponent* Comp : Comps)
					{
						if (Comp)
						{
							Slot.CachedComponents.Add(Comp);
						}
					}
				}
			}
			return true;
		}
		bool Sample(int32 SlotId, const FUERLInputSampleStamp&, TArrayView<float> Values, FString& OutError) override
		{
			FSlot* Slot = Slots.Find(SlotId);
			if (!Slot || !Slot->World.IsValid() || Values.Num() != Parameters.Offsets.Num())
			{
				OutError = TEXT("ray binding expired or output width differs"); return false;
			}
			FTransform Transform;
			if (!Slot->Reader(Transform, OutError)) { return false; }
			if (Transform.ContainsNaN() || !Transform.GetRotation().IsNormalized())
			{
				OutError = TEXT("attachment transform must be finite with a unit rotation"); return false;
			}
			const FVector Position = Transform.GetLocation();
			const FQuat Rotation = Parameters.Alignment == TEXT("yaw")
				? FRotator(0.0, Transform.Rotator().Yaw, 0.0).Quaternion() : FQuat::Identity;
			FUERLGroundQueryContext Query;
			Query.IgnoredActor = Slot->IgnoredActor.Get();
			Query.CollisionProfile = Slot->CollisionProfile;
			Query.ScratchHits = &Slot->Hits;
			Query.GroundTraceChannel = Slot->GroundTraceChannel;
			if (Slot->bUseDeploymentChannel)
			{
				Query.Purpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic;
				Query.PermittedActors = nullptr;
				for (int32 Index = 0; Index < Parameters.Offsets.Num(); ++Index)
				{
					const FVector2D& XY = Parameters.Offsets[Index];
					const FVector Probe = Position + Rotation.RotateVector(FVector(XY.X * 100.0, XY.Y * 100.0, 0.0));
					FHitResult Hit;
					if (!QueryUERLGroundHit(Query, *Slot->World.Get(),
						Probe + FVector::UpVector * (Parameters.StartHeightM * 100.0),
						Probe - FVector::UpVector * (Parameters.EndDepthM * 100.0), TEXT("declared-ray"), Hit, OutError))
					{
						OutError = FString::Printf(TEXT("ray %d: %s"), Index, *OutError); return false;
					}
					const double HeightM = (Hit.ImpactPoint.Z - Position.Z) / 100.0;
					Values[Index] = static_cast<float>(Parameters.Output == TEXT("height") ? HeightM : -HeightM);
				}
				return true;
			}

			Query.Purpose = EUERLTerrainQueryPurpose::ExplicitBinding;
			Query.PermittedActors = &Slot->Actors;
			TArray<UPrimitiveComponent*, TInlineAllocator<8>> PermittedComps;
			PermittedComps.Reserve(Slot->CachedComponents.Num());
			for (const TWeakObjectPtr<UPrimitiveComponent>& WeakComp : Slot->CachedComponents)
			{
				if (UPrimitiveComponent* Comp = WeakComp.Get())
				{
					PermittedComps.Add(Comp);
				}
			}
			if (PermittedComps.IsEmpty())
			{
				ResolveUERLPermittedGroundComponents(Query, PermittedComps);
			}
			TArray<FVector, TInlineAllocator<32>> StartsCm;
			TArray<FVector, TInlineAllocator<32>> EndsCm;
			StartsCm.Reserve(Parameters.Offsets.Num());
			EndsCm.Reserve(Parameters.Offsets.Num());
			for (int32 Index = 0; Index < Parameters.Offsets.Num(); ++Index)
			{
				const FVector2D& XY = Parameters.Offsets[Index];
				const FVector Probe = Position + Rotation.RotateVector(FVector(XY.X * 100.0, XY.Y * 100.0, 0.0));
				StartsCm.Add(Probe + FVector::UpVector * (Parameters.StartHeightM * 100.0));
				EndsCm.Add(Probe - FVector::UpVector * (Parameters.EndDepthM * 100.0));
			}
			TArray<FVector> ImpactPointsCm;
			if (!QueryUERLGroundHitsBatch_Locked(
				Slot->World.Get(), PermittedComps, Query, StartsCm, EndsCm, TEXT("declared-ray"), ImpactPointsCm, OutError, Slot->bUseEndOnMiss))
			{
				return false;
			}
			for (int32 Index = 0; Index < Parameters.Offsets.Num(); ++Index)
			{
				const double HeightM = (ImpactPointsCm[Index].Z - Position.Z) / 100.0;
				Values[Index] = static_cast<float>(Parameters.Output == TEXT("height") ? HeightM : -HeightM);
			}
			return true;
		}
		bool Reset(TConstArrayView<int32>, FString&) override { return true; }
		void Release() override { Slots.Reset(); }
	private:
		struct FSlot
		{
			TWeakObjectPtr<UWorld> World;
			TWeakObjectPtr<AActor> IgnoredActor;
			TFunction<bool(FTransform&, FString&)> Reader;
			TArray<TWeakObjectPtr<AActor>> Actors;
			TArray<TWeakObjectPtr<UPrimitiveComponent>> CachedComponents;
			FUERLSlotCollisionProfile CollisionProfile;
			ECollisionChannel GroundTraceChannel = ECC_WorldStatic;
			bool bUseEndOnMiss = false;
			bool bUseDeploymentChannel = false;
			TArray<FHitResult> Hits;
		};
		FUERLInputSpec Spec;
		FParameters Parameters;
		TMap<int32, FSlot> Slots;
	};

	class FFactory final : public IUERLInputFactory
	{
	public:
		FString GetId() const override { return TEXT("uerl.ray_ground"); }
		int32 GetVersion() const override { return 1; }
		bool Validate(const FUERLInputSpec& Spec, FUERLInputSpec& OutSpec,
			TArray<FUERLFieldDescriptor>& Fields, FString& OutError) const override
		{
			return UERLGroundInput::Validate(GetId(), GetVersion(), Spec, OutSpec, Fields, OutError);
		}
		TUniquePtr<IUERLInputProvider> Create(const FUERLInputSpec& Spec) const override
		{
			FParameters Parameters; FString Error;
			if (!Parse(Spec, Parameters, Error)) { return nullptr; }
			return MakeUnique<FProvider>(Spec, MoveTemp(Parameters));
		}
	};
}

TSharedRef<IUERLInputFactory> MakeUERLRayGroundInputFactory()
{
	return MakeShared<UERLRayGroundPrivate::FFactory>();
}
