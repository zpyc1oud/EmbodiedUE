#include "Misc/AutomationTest.h"
#include "UERLPhysicsBackend.h"

namespace
{
	class FUERLMockPhysicsBackend final : public IUERLPhysicsBackend
	{
	public:
		FName BackendName() const override { return TEXT("Mock"); }

		bool BindSlots(
			const FUERLPhysicsModel& Model,
			TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
			FString& OutError) override
		{
			if (Model.NumSlots <= 0 || Bindings.Num() != Model.NumSlots)
			{
				OutError = TEXT("Mock BindSlots requires matching positive NumSlots and Bindings");
				return false;
			}
			BoundModel = Model;
			bBound = true;
			StepCount = 0;
			OutError.Reset();
			return true;
		}

		void UnbindSlots() override
		{
			bBound = false;
			BoundModel = FUERLPhysicsModel();
		}

		bool NotifyModelChanged(
			EUERLPhysicsModelFlags Flags,
			const FUERLPhysicsModel& Model,
			FString& OutError) override
		{
			if (!bBound)
			{
				OutError = TEXT("Mock NotifyModelChanged called before BindSlots");
				return false;
			}
			LastModelFlags = Flags;
			BoundModel = Model;
			OutError.Reset();
			return true;
		}

		bool WriteControl(
			const FUERLPhysicsControl& Control,
			FString& OutError) override
		{
			if (!bBound)
			{
				OutError = TEXT("Mock WriteControl called before BindSlots");
				return false;
			}
			LastControl = Control;
			OutError.Reset();
			return true;
		}

		bool ResetSlots(
			const FUERLSlotResetBatch& Batch,
			FString& OutError) override
		{
			if (!bBound)
			{
				OutError = TEXT("Mock ResetSlots called before BindSlots");
				return false;
			}
			ResetCount += Batch.Entries.Num();
			OutError.Reset();
			return true;
		}

		bool StepSubsteps(
			int32 NumSubsteps,
			double DtSeconds,
			FString& OutError) override
		{
			if (NumSubsteps < 0 || !FMath::IsFinite(DtSeconds) || DtSeconds <= 0.0)
			{
				OutError = TEXT("Mock StepSubsteps invalid arguments");
				return false;
			}
			StepCount += NumSubsteps;
			SimTime += static_cast<double>(NumSubsteps) * DtSeconds;
			LastDt = DtSeconds;
			OutError.Reset();
			return true;
		}

		bool ReadBatchState(
			TConstArrayView<int32> SlotIndices,
			FUERLPhysicsState& OutState,
			FString& OutError) const override
		{
			if (!bBound)
			{
				OutError = TEXT("Mock ReadBatchState called before BindSlots");
				return false;
			}
			OutState.Resize(BoundModel.NumSlots, BoundModel.BodiesPerSlot, BoundModel.JointsPerSlot);
			OutState.SolverFrame = StepCount;
			OutState.SolverTime = SimTime;
			OutState.LastDt = LastDt;
			for (const int32 SlotIdx : SlotIndices)
			{
				if (BoundModel.BodiesPerSlot > 0)
				{
					OutState.BodyPosMeters[OutState.BodyOffset(SlotIdx, 0)] = FVector(0.0, 0.0, 0.5);
				}
			}
			OutError.Reset();
			return true;
		}

		bool ReadBatchContacts(
			TConstArrayView<int32> SlotIndices,
			double SolverStepSeconds,
			FUERLPhysicsContacts& OutContacts,
			FString& OutError) override
		{
			if (!bBound || SolverStepSeconds <= 0.0)
			{
				OutError = TEXT("Mock ReadBatchContacts invalid state");
				return false;
			}
			OutContacts.Resize(BoundModel.NumSlots, BoundModel.BodiesPerSlot);
			OutContacts.ClearStep();
			for (const int32 SlotIdx : SlotIndices)
			{
				if (BoundModel.BodiesPerSlot > 0)
				{
					const int32 Off = OutContacts.BodyOffset(SlotIdx, 0);
					OutContacts.NetForceNewtons[Off] = FVector(0.0, 0.0, 120.0);
					OutContacts.NormalForceNewtons[Off] = 120.0f;
					OutContacts.ContactNormal[Off] = FVector::UpVector;
					OutContacts.bInContact[Off] = 1;
					OutContacts.bGroundSupported[Off] = 1;
					OutContacts.ContactAgeSteps[Off] = 1;
				}
			}
			OutError.Reset();
			return true;
		}

		bool QueryBatchTerrain(
			const FUERLTerrainQueryBatchRequest& Request,
			FUERLTerrainQueryBatchResult& OutResult,
			FString& OutError) const override
		{
			const int32 Count = Request.ProbeStartsMeters.Num();
			OutResult.HitPointMeters.Init(FVector::ZeroVector, Count);
			OutResult.HitDistanceMeters.Init(0.5f, Count);
			OutResult.HitValid.Init(1, Count);
			OutError.Reset();
			return true;
		}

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
			OutClock.Frame = 42 + StepCount;
			OutClock.SolverTime = 0.21 + SimTime;
			OutClock.LastDt = LastDt;
			OutError.Reset();
			return true;
		}

		bool ReadCompletedCallbackClock(
			int32& OutCompletedSteps,
			double& OutSolverTime,
			double& OutLastDt) const override
		{
			OutCompletedSteps = StepCount;
			OutSolverTime = SimTime;
			OutLastDt = LastDt;
			return bBound;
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

		bool bBound = false;
		FUERLPhysicsModel BoundModel;
		EUERLPhysicsModelFlags LastModelFlags = EUERLPhysicsModelFlags::None;
		FUERLPhysicsControl LastControl;
		int32 ResetCount = 0;
		int32 StepCount = 0;
		double SimTime = 0.0;
		double LastDt = 0.005;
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

		ChaosError.Reset();
		TestFalse(
			TEXT("Null-world Chaos backend fails StepSubsteps cleanly"),
			ChaosBackend->StepSubsteps(1, 0.005, ChaosError));
		TestFalse(TEXT("Null-world Chaos StepSubsteps populates error message"), ChaosError.IsEmpty());
	}

	FUERLMockPhysicsBackend MockBackendImpl;
	IUERLPhysicsBackend& MockBackend = MockBackendImpl;
	TestEqual(TEXT("Mock backend name is Mock"), MockBackend.BackendName(), FName(TEXT("Mock")));

	FUERLPhysicsModel Model;
	Model.NumSlots = 2;
	Model.BodiesPerSlot = 1;
	Model.JointsPerSlot = 1;
	Model.BodyNames.Add(FName(TEXT("root")));
	TArray<FUERLSlotRuntimeBinding> Bindings;
	Bindings.SetNum(2);

	FString Error;
	TestTrue(TEXT("Mock BindSlots succeeds"), MockBackend.BindSlots(Model, Bindings, Error));
	TestTrue(
		TEXT("Mock NotifyModelChanged succeeds"),
		MockBackend.NotifyModelChanged(EUERLPhysicsModelFlags::Actuators, Model, Error));

	FUERLPhysicsControl Control;
	Control.NumSlots = 2;
	Control.TargetsPerSlot = 1;
	Control.JointTargets = {0.1f, -0.1f};
	Control.JointControlWeights = {1.0f, 0.5f};
	Control.SlotTorqueScale = {1.0f, 1.0f};
	TestTrue(TEXT("Mock WriteControl succeeds"), MockBackend.WriteControl(Control, Error));

	FUERLSlotResetBatch ResetBatch;
	ResetBatch.Entries.AddDefaulted();
	TestTrue(TEXT("Mock ResetSlots succeeds"), MockBackend.ResetSlots(ResetBatch, Error));
	TestEqual(TEXT("Mock ResetSlots recorded 1 reset"), MockBackendImpl.ResetCount, 1);

	TestTrue(TEXT("Mock StepSubsteps advances 4 substeps"), MockBackend.StepSubsteps(4, 0.005, Error));

	TArray<int32> SlotIds = {0, 1};
	FUERLPhysicsState State;
	TestTrue(TEXT("Mock ReadBatchState succeeds"), MockBackend.ReadBatchState(SlotIds, State, Error));
	TestEqual(TEXT("Mock ReadBatchState atomic SolverFrame matches steps"), State.SolverFrame, 4);
	TestEqual(TEXT("Mock ReadBatchState root z is 0.5m"), State.BodyPosMeters[0].Z, 0.5);

	FUERLPhysicsContacts Contacts;
	TestTrue(TEXT("Mock ReadBatchContacts succeeds"), MockBackend.ReadBatchContacts(SlotIds, 0.005, Contacts, Error));
	TestEqual(TEXT("Mock ReadBatchContacts normal force"), Contacts.NormalForceNewtons[0], 120.0f);
	TestEqual(TEXT("Mock ReadBatchContacts ground support flag"), Contacts.bGroundSupported[0], static_cast<uint8>(1));

	FUERLTerrainQueryBatchRequest TerrainReq;
	TerrainReq.SlotIndices = {0};
	TerrainReq.RaysPerSlot = {1};
	TerrainReq.ProbeStartsMeters = {FVector(0.0, 0.0, 1.0)};
	TerrainReq.ProbeEndsMeters = {FVector(0.0, 0.0, -1.0)};
	FUERLTerrainQueryBatchResult TerrainRes;
	TestTrue(TEXT("Mock QueryBatchTerrain succeeds"), MockBackend.QueryBatchTerrain(TerrainReq, TerrainRes, Error));
	TestEqual(TEXT("Mock QueryBatchTerrain hit valid"), TerrainRes.HitValid[0], static_cast<uint8>(1));

	FUERLPhysicsSnapshot Snapshot;
	TestTrue(TEXT("Mock snapshot succeeds without UWorld"), MockBackend.ReadWorldSnapshot(nullptr, Snapshot, Error));
	TestTrue(TEXT("Mock snapshot reports solver"), Snapshot.bHasSolver);

	FUERLSolverClockSnapshot Clock;
	TestTrue(TEXT("Mock solver clock succeeds without UWorld"), MockBackend.ReadSolverClock(Clock, Error));
	TestEqual(TEXT("Mock clock frame includes substeps"), Clock.Frame, 46);

	int32 CallbackSteps = 0;
	double CallbackTime = 0.0;
	double CallbackDt = 0.0;
	TestTrue(
		TEXT("Mock ReadCompletedCallbackClock succeeds"),
		MockBackend.ReadCompletedCallbackClock(CallbackSteps, CallbackTime, CallbackDt));
	TestEqual(TEXT("Mock callback steps"), CallbackSteps, 4);

	double ClearanceMeters = 0.0;
	TestTrue(
		TEXT("Mock ground clearance succeeds without UWorld"),
		MockBackend.MeasureGroundClearanceMeters(FVector::ZeroVector, FVector::UpVector, ClearanceMeters, Error));
	TestEqual(TEXT("Mock ground clearance is 0.25m"), ClearanceMeters, 0.25);

	MockBackend.UnbindSlots();
	TestFalse(TEXT("Mock UnbindSlots clears bound state"), MockBackendImpl.bBound);
	return true;
}
