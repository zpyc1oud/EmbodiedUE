#include "Misc/AutomationTest.h"
#include "UERLPhysicsBackend.h"

namespace
{
	class FUERLMockPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		FName BackendName() const override { return TEXT("Mock"); }

		bool ReadWorldSnapshot(
			const AActor* Owner,
			FUERLPhysicsSnapshot& OutSnapshot,
			FString& OutError) const override
		{
			(void)Owner;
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
			const FVector& Location,
			const FVector& Up,
			double& OutMeters,
			FString& OutError,
			const AActor* IgnoreActor,
			ECollisionChannel TraceChannel) const override
		{
			(void)Location;
			(void)Up;
			(void)IgnoreActor;
			(void)TraceChannel;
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
	(void)Parameters;
	const TUniquePtr<IUERLPhysicsBackend> ChaosBackend = CreateUERLChaosPhysicsBackend(nullptr);
	TestTrue(TEXT("Default Chaos backend is constructed"), ChaosBackend.IsValid());
	if (ChaosBackend.IsValid())
	{
		TestEqual(TEXT("Default backend name is Chaos"), ChaosBackend->BackendName(), FName(TEXT("Chaos")));
		FUERLPhysicsSnapshot EmptySnapshot;
		FString ChaosError;
		TestFalse(
			TEXT("Null-world Chaos backend fails ReadWorldSnapshot cleanly"),
			ChaosBackend->ReadWorldSnapshot(nullptr, EmptySnapshot, ChaosError));
		TestFalse(TEXT("Null-world Chaos backend populates error message"), ChaosError.IsEmpty());

		FUERLSolverClockSnapshot EmptyClock;
		ChaosError.Reset();
		TestFalse(
			TEXT("Null-world Chaos backend fails ReadSolverClock cleanly"),
			ChaosBackend->ReadSolverClock(EmptyClock, ChaosError));
		TestFalse(TEXT("Null-world Chaos clock populates error message"), ChaosError.IsEmpty());
	}

	const FUERLMockPhysicsBackend MockBackendImpl;
	const IUERLPhysicsBackend& MockBackend = MockBackendImpl;
	TestEqual(TEXT("Mock backend name is Mock"), MockBackend.BackendName(), FName(TEXT("Mock")));

	FUERLPhysicsSnapshot Snapshot;
	FString Error;
	TestTrue(TEXT("Mock snapshot succeeds without UWorld"), MockBackend.ReadWorldSnapshot(nullptr, Snapshot, Error));
	TestTrue(TEXT("Mock snapshot reports solver"), Snapshot.bHasSolver);
	TestEqual(TEXT("Mock fixed dt is 5ms"), Snapshot.AsyncFixedTimeStepSize, 0.005);

	FUERLSolverClockSnapshot Clock;
	TestTrue(TEXT("Mock solver clock succeeds without UWorld"), MockBackend.ReadSolverClock(Clock, Error));
	TestEqual(TEXT("Mock clock frame"), Clock.Frame, 42);

	double ClearanceMeters = 0.0;
	TestTrue(
		TEXT("Mock ground clearance succeeds without UWorld"),
		MockBackend.MeasureGroundClearanceMeters(FVector::ZeroVector, FVector::UpVector, ClearanceMeters, Error));
	TestEqual(TEXT("Mock ground clearance is 0.25m"), ClearanceMeters, 0.25);
	return true;
}
