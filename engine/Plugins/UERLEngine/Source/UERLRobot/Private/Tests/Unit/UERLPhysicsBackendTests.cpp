#include "Misc/AutomationTest.h"
#include "UERLPhysicsBackend.h"

namespace
{
	class FUERLMockPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		FName BackendName() const override { return TEXT("Mock"); }

		bool ReadWorldSnapshot(
			const UWorld& World,
			const AActor* Owner,
			FUERLPhysicsSnapshot& OutSnapshot,
			FString& OutError) const override
		{
			OutSnapshot = FUERLPhysicsSnapshot();
			OutSnapshot.SolverPath = TEXT("MockSolver");
			OutSnapshot.bHasSolver = true;
			OutSnapshot.bTickPhysicsAsync = true;
			OutSnapshot.AsyncFixedTimeStepSize = 0.005;
			OutSnapshot.GravityZ = -980.0;
			OutError.Reset();
			return true;
		}

		bool ReadSolverClock(
			const UWorld& World,
			FUERLSolverClockSnapshot& OutClock,
			FString& OutError) const override
		{
			OutClock.Frame = 42;
			OutClock.SolverTime = 0.21;
			OutClock.LastDt = 0.005;
			OutError.Reset();
			return true;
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
			OutMeters = 0.25;
			OutError.Reset();
			return true;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicsBackendContractTest,
	"UERL.Unit.Robot.PhysicsBackend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUERLPhysicsBackendContractTest::RunTest(const FString& Parameters)
{
	const TUniquePtr<IUERLPhysicsBackend> ChaosBackend = CreateUERLChaosPhysicsBackend();
	TestTrue(TEXT("Default Chaos backend is constructed"), ChaosBackend.IsValid());
	if (ChaosBackend.IsValid())
	{
		TestEqual(TEXT("Default backend name is Chaos"), ChaosBackend->BackendName(), FName(TEXT("Chaos")));
	}

	const FUERLMockPhysicsBackend MockBackend;
	TestEqual(TEXT("Mock backend name is Mock"), MockBackend.BackendName(), FName(TEXT("Mock")));

	const UWorld* DummyWorld = reinterpret_cast<const UWorld*>(this);
	FUERLPhysicsSnapshot Snapshot;
	FString Error;
	TestTrue(TEXT("Mock snapshot succeeds without UWorld"), MockBackend.ReadWorldSnapshot(*DummyWorld, nullptr, Snapshot, Error));
	TestTrue(TEXT("Mock snapshot reports solver"), Snapshot.bHasSolver);
	TestEqual(TEXT("Mock fixed dt is 5ms"), Snapshot.AsyncFixedTimeStepSize, 0.005);

	FUERLSolverClockSnapshot Clock;
	TestTrue(TEXT("Mock solver clock succeeds"), MockBackend.ReadSolverClock(*DummyWorld, Clock, Error));
	TestEqual(TEXT("Mock clock frame"), Clock.Frame, 42);
	return true;
}
