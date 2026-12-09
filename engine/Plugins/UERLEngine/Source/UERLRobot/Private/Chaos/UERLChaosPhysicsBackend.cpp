#include "UERLPhysicsBackend.h"

#include "Engine/World.h"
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

		FName BackendName() const override
		{
			return TEXT("Chaos");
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
	};
}

TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend(UWorld* World)
{
	return MakeUnique<FUERLChaosPhysicsBackend>(World);
}
