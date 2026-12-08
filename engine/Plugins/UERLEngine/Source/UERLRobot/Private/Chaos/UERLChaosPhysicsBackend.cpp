#include "UERLPhysicsBackend.h"

namespace
{
	class FUERLChaosPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		FName BackendName() const override
		{
			return TEXT("Chaos");
		}

		bool ReadWorldSnapshot(
			const UWorld& World,
			const AActor* Owner,
			FUERLPhysicsSnapshot& OutSnapshot,
			FString& OutError) const override
		{
			return ReadUERLPhysicsSnapshot(World, Owner, OutSnapshot, OutError);
		}

		bool ReadSolverClock(
			const UWorld& World,
			FUERLSolverClockSnapshot& OutClock,
			FString& OutError) const override
		{
			return ReadUERLSolverClock(World, OutClock, OutError);
		}

		bool MeasureGroundClearanceMeters(
			UWorld& World,
			const FVector& Location,
			const FVector& Up,
			double& OutMeters,
			FString& OutError,
			const AActor* IgnoreActor,
			ECollisionChannel TraceChannel) const override
		{
			return MeasureUERLWorldStaticClearanceMeters(
				World,
				Location,
				Up,
				OutMeters,
				OutError,
				IgnoreActor,
				TraceChannel);
		}
	};
}

TUniquePtr<IUERLPhysicsBackend> CreateUERLChaosPhysicsBackend()
{
	return MakeUnique<FUERLChaosPhysicsBackend>();
}
