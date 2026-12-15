#include "Misc/AutomationTest.h"

#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/UERLChaosTestStepHelper.h"
#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PBDRigidsSolver.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PreviewScene.h"
#include "UERLGenericRobotKinematics.h"
#include "UERLGenericRobotProvider.h"
#include "UERLInputProvider.h"
#include "UERLPhysicsBackend.h"
#include "UERLSlotCollisionPlan.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	const TCHAR* CartPoleMeshAsset = TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole");

	TUniquePtr<FPreviewScene> MakeBackendPreviewScene()
	{
		return MakeUnique<FPreviewScene>(
			FPreviewScene::ConstructionValues()
				.SetCreateDefaultLighting(false)
				.SetCreatePhysicsScene(true)
				.ShouldSimulatePhysics(true)
				.SetTransactional(false)
				.SetEditor(false));
	}

	struct FCartPoleFixture
	{
		AActor* Owner = nullptr;
		USkeletalMeshComponent* Mesh = nullptr;
	};

	bool SpawnCartPoleFixture(
		UWorld& World,
		const FVector& LocationCm,
		FCartPoleFixture& OutFixture,
		FString& OutError)
	{
		USkeletalMesh* Asset = LoadObject<USkeletalMesh>(nullptr, CartPoleMeshAsset);
		if (!Asset)
		{
			OutError = TEXT("failed to load CartPole SkeletalMesh asset");
			return false;
		}
		AActor* Owner = World.SpawnActor<AActor>(AActor::StaticClass(), FTransform(LocationCm));
		if (!Owner)
		{
			OutError = TEXT("failed to spawn CartPole fixture Actor");
			return false;
		}
		USkeletalMeshComponent* Mesh = NewObject<USkeletalMeshComponent>(Owner);
		Mesh->SetSkeletalMesh(Asset);
		Owner->SetRootComponent(Mesh);
		Mesh->SetWorldLocation(LocationCm);
		Mesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Mesh->SetCollisionObjectType(ECC_PhysicsBody);
		Mesh->SetCollisionResponseToAllChannels(ECR_Block);
		Mesh->RegisterComponent();
		Mesh->SetSimulatePhysics(true);
		OutFixture.Owner = Owner;
		OutFixture.Mesh = Mesh;
		return true;
	}

	AActor* SpawnWorldStaticFloor(UWorld& World, double TopZCm = 0.0)
	{
		AActor* Floor = World.SpawnActor<AActor>();
		UBoxComponent* Box = NewObject<UBoxComponent>(Floor);
		Floor->SetRootComponent(Box);
		Box->SetBoxExtent(FVector(2000.0, 2000.0, 50.0));
		Box->SetWorldLocation(FVector(0.0, 0.0, TopZCm - 50.0));
		Box->SetCollisionObjectType(ECC_WorldStatic);
		Box->SetCollisionResponseToAllChannels(ECR_Block);
		Box->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Box->RegisterComponent();
		return Floor;
	}

	bool BuildCartPoleModelAndBindings(
		TConstArrayView<FCartPoleFixture> Fixtures,
		const FUERLSlotCollisionPlan& Plan,
		AActor* GroundActor,
		bool bClaimAuthored,
		FUERLPhysicsModel& OutModel,
		TArray<FUERLSlotRuntimeBinding>& OutBindings,
		FString& OutError)
	{
		TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
		FUERLProviderConfig Input;
		Input.AssetPath = CartPoleMeshAsset;
		FUERLProviderConfig Effective;
		if (!Factory->ValidateConfig(Input, Effective, OutError))
		{
			return false;
		}
		const FUERLRobotTopology Topology = Factory->Describe().Topology;
		OutModel = FUERLPhysicsModel();
		OutModel.NumSlots = Fixtures.Num();
		OutModel.BodiesPerSlot = Topology.BodyNames.Num();
		OutModel.JointsPerSlot = Topology.Joints.Num();
		OutModel.RootBodyIndex = Topology.RootBodyIndex;
		OutModel.BodyNames = Topology.BodyNames;
		OutModel.Topology = Topology;
		OutModel.SlotRootCanonicalTransform.Init(FTransform::Identity, Fixtures.Num());

		OutBindings.Reset();
		OutBindings.Reserve(Fixtures.Num());
		for (int32 SlotIdx = 0; SlotIdx < Fixtures.Num(); ++SlotIdx)
		{
			const FCartPoleFixture& Fix = Fixtures[SlotIdx];
			FUERLSlotRuntimeBinding Binding;
			Binding.Owner = Fix.Owner;
			Binding.Component = Fix.Mesh;
			for (const FUERLJointTopology& Joint : Topology.Joints)
			{
				Binding.ConstraintIndices.Add(Fix.Mesh->Constraints.IndexOfByPredicate(
					[&Joint](const FConstraintInstance* C) { return C && C->JointName == Joint.Name; }));
			}
			Binding.InitialFrame.OriginCm = Fix.Owner->GetActorLocation();
			Binding.InitialFrame.GroundRotation = FQuat::Identity;
			Binding.CollisionProfile = Plan.Profile(SlotIdx);
			if (GroundActor)
			{
				Binding.TerrainQueryActors.Add(GroundActor);
			}
			Binding.TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
			Binding.GroundTraceChannel = ECC_WorldStatic;
			Binding.bClaimedAuthoredActor = bClaimAuthored;
			OutBindings.Add(MoveTemp(Binding));
		}
		return true;
	}

	bool AddPoleDrive(FUERLPhysicsModel& Model)
	{
		const int32 JointIdx = Model.Topology.Joints.IndexOfByPredicate([](const FUERLJointTopology& Joint)
		{
			return Joint.CoordinateType == EUERLJointCoordinateType::Revolute;
		});
		if (JointIdx == INDEX_NONE)
		{
			return false;
		}
		const FUERLJointTopology& Joint = Model.Topology.Joints[JointIdx];
		Model.Actuators.Add(FUERLActuatorConfig{
			0, JointIdx, Joint.Name, TEXT("revolute"), UERLJointCoordinateName(Joint.Coordinate),
			TEXT("rad"), TEXT("position"), 25.0, 0.5, 10.0, 0.0 });
		return true;
	}

	bool PoleDriveHasTarget(const FCartPoleFixture& Fix, const FUERLPhysicsModel& Model, float Target)
	{
		const FUERLJointTopology& Joint = Model.Topology.Joints[Model.Actuators[0].JointIndex];
		const FConstraintInstance* Constraint = Fix.Mesh->FindConstraintInstance(Joint.Name);
		if (!Constraint)
		{
			return false;
		}
		const FPhysicsConstraintHandle& Ref = Constraint->GetPhysicsConstraintRef();
		const auto* Proxy = Ref.IsValid() && Ref.Constraint->IsType(Chaos::EConstraintType::JointConstraintType)
			? static_cast<Chaos::FJointConstraint*>(Ref.Constraint)->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
		const auto* SolverJoint = Proxy ? Proxy->GetHandle() : nullptr;
		if (!SolverJoint)
		{
			return false;
		}
		const Chaos::FPBDJointSettings& Settings = SolverJoint->GetSettings();
		const bool bEnabled = Joint.Coordinate == EUERLJointCoordinate::Twist
			? Settings.bAngularTwistPositionDriveEnabled : Settings.bAngularSwingPositionDriveEnabled;
		return bEnabled && Settings.AngularDriveStiffness.X > 0.0
			&& Settings.AngularDrivePositionTarget.Equals(FQuat(GenericJointCoordinateAxis(Joint.Coordinate), Target), 1.0e-5);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendBindStepAndLeaseTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.BindReadStepClockAndUnbindLease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendBindStepAndLeaseTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	if (!TestNotNull(TEXT("preview world available"), World))
	{
		return false;
	}
	FCartPoleFixture Fix;
	FString Error;
	if (!SpawnCartPoleFixture(*World, FVector(150.0, -50.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(FName(TEXT("pole")));
	if (!TestNotNull(TEXT("CartPole dynamic pole body exists"), RootBody))
	{
		return false;
	}
	RootBody->SetPositionSolverIterationCount(12);
	RootBody->SetVelocitySolverIterationCount(4);
	RootBody->SetProjectionSolverIterationCount(0);
	RootBody->SetOverrideIterationCounts(true);

	FUERLSlotCollisionPlan Plan;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, true, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!TestTrue(TEXT("BindSlots succeeds on live world"), Backend->BindSlots(Model, Bindings, Error)))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("BindSlots raises position iteration floor >= 32"), RootBody->GetPositionSolverIterationCount() >= 32);
	TestTrue(TEXT("BindSlots raises velocity iteration floor >= 8"), RootBody->GetVelocitySolverIterationCount() >= 8);
	TestEqual(TEXT("BindSlots preserves authored projection count 0"), RootBody->GetProjectionSolverIterationCount(), 0);

	FUERLPhysicsState State;
	if (!TestTrue(TEXT("ReadBatchState succeeds"), Backend->ReadBatchState({ 0 }, State, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("RootTransformValid is 1"), static_cast<int32>(State.RootTransformValid[0]), 1);
	const FVector RootPosM = State.BodyPosMeters[State.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Root position X is reported in SI metres"), FMath::IsNearlyEqual(RootPosM.X, 1.5, 0.25));

	FUERLSolverClockSnapshot ClockBefore;
	TestTrue(TEXT("ReadStepClock before stepping succeeds"), Backend->ReadStepClock(ClockBefore, Error));
	TestTrue(TEXT("Chaos test stepper advances Chaos solver"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.034f);
	++GFrameCounter;
	FUERLSolverClockSnapshot ClockAfter;
	TestTrue(TEXT("ReadStepClock after stepping succeeds"), Backend->ReadStepClock(ClockAfter, Error));
	TestTrue(TEXT("Solver clock advances after Chaos test stepper"),
		ClockAfter.Frame > ClockBefore.Frame && ClockAfter.SolverTime > ClockBefore.SolverTime);

	Backend->UnbindSlots();
	TestEqual(TEXT("UnbindSlots restores authored position iterations"), RootBody->GetPositionSolverIterationCount(), 12);
	TestEqual(TEXT("UnbindSlots restores authored velocity iterations"), RootBody->GetVelocitySolverIterationCount(), 4);
	TestEqual(TEXT("UnbindSlots restores authored projection iterations"), RootBody->GetProjectionSolverIterationCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendAtomicResetTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.AtomicResetRejectsBadBatchWithoutMutating",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendAtomicResetTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Slot0;
	FCartPoleFixture Slot1;
	FString Error;
	if (!World
		|| !SpawnCartPoleFixture(*World, FVector(-300.0, 0.0, 200.0), Slot0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(300.0, 0.0, 200.0), Slot1, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLPhysicsState BeforeState;
	Backend->ReadBatchState({ 0, 1 }, BeforeState, Error);
	const FVector Slot0Before = BeforeState.BodyPosMeters[BeforeState.BodyOffset(0, Model.RootBodyIndex)];

	FUERLSlotResetBatch BadBatch;
	FUERLSlotResetEntry GoodEntry;
	GoodEntry.SlotIndex = 0;
	GoodEntry.bResetOwnerTransform = true;
	GoodEntry.TargetOwnerWorld = FTransform(FVector(500.0, 0.0, 400.0));
	FUERLSlotResetEntry InvalidEntry;
	InvalidEntry.SlotIndex = 99;
	BadBatch.Entries = { GoodEntry, InvalidEntry };
	TestFalse(TEXT("ResetSlots rejects batch containing invalid slot index"), Backend->ResetSlots(BadBatch, Error));
	TestFalse(TEXT("ResetSlots failure populates OutError"), Error.IsEmpty());

	FUERLPhysicsState AfterBadState;
	Backend->ReadBatchState({ 0 }, AfterBadState, Error);
	const FVector Slot0AfterBad = AfterBadState.BodyPosMeters[AfterBadState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Failed ResetSlots leaves Slot 0 unmutated"), Slot0AfterBad.Equals(Slot0Before, 1.0e-4));

	FUERLSlotResetBatch ValidBatch;
	GoodEntry.bResetComponentTransform = true;
	GoodEntry.TargetComponentWorld = FTransform(FVector(500.0, 0.0, 400.0));
	ValidBatch.Entries = { GoodEntry };
	TestTrue(TEXT("Valid ResetSlots succeeds"), Backend->ResetSlots(ValidBatch, Error));

	FUERLPhysicsState AfterGoodState;
	Backend->ReadBatchState({ 0 }, AfterGoodState, Error);
	const FVector Slot0AfterGood = AfterGoodState.BodyPosMeters[AfterGoodState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Valid ResetSlots moves Slot 0 to X=5.0m"), FMath::IsNearlyEqual(Slot0AfterGood.X, 5.0, 0.25));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendContactsAndAgeTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.BatchContactsAndAgeTracking",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendContactsAndAgeTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetAllBodiesSimulatePhysics(true);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	const FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	const double RootBottomZ = RootBody ? RootBody->GetBodyBounds().Min.Z : 200.0;
	AActor* Floor = SpawnWorldStaticFloor(*World, RootBottomZ);
	Bindings[0].TerrainQueryActors.Add(Floor);

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	auto StepAndTick = [&]()
	{
		TestTrue(TEXT("Chaos test stepper advances Chaos solver"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;
	};

	FUERLPhysicsContacts Contacts;
	const int32 RootOff = Model.RootBodyIndex;
	StepAndTick();
	TestTrue(TEXT("First ReadBatchContacts succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Root body grounded on WorldStatic floor via PT impulse"), static_cast<int32>(Contacts.bGroundSupported[RootOff]), 1);
	TestTrue(TEXT("Real PT contact produces positive upward normal force"), Contacts.NormalForceNewtons[RootOff] > 0.0f);
	TestEqual(TEXT("Contact age increments to 1 on first contact"), Contacts.ContactAgeSteps[RootOff], 1);

	StepAndTick();
	TestTrue(TEXT("Second ReadBatchContacts succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Contact age increments to 2 on consecutive contact"), Contacts.ContactAgeSteps[RootOff], 2);

	FUERLSlotResetBatch HoverBatch;
	FUERLSlotResetEntry HoverEntry;
	HoverEntry.SlotIndex = 0;
	HoverEntry.bResetOwnerTransform = true;
	HoverEntry.TargetOwnerWorld = FTransform(FVector(0.0, 0.0, 202.5));
	HoverEntry.bResetComponentTransform = true;
	HoverEntry.TargetComponentWorld = FTransform(FVector(0.0, 0.0, 202.5));
	HoverBatch.Entries = { HoverEntry };
	TestTrue(TEXT("ResetSlots hovers robot 2.5cm above floor"), Backend->ResetSlots(HoverBatch, Error));
	TestTrue(TEXT("ReadBatchContacts while hovering succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Hovering 2.5cm above floor is NOT grounded"), static_cast<int32>(Contacts.bGroundSupported[RootOff]), 0);
	TestEqual(TEXT("Hovering normal force is zero"), Contacts.NormalForceNewtons[RootOff], 0.0f);
	TestEqual(TEXT("Hovering resets contact age to 0"), Contacts.ContactAgeSteps[RootOff], 0);

	FUERLSlotResetBatch LiftBatch;
	FUERLSlotResetEntry LiftEntry;
	LiftEntry.SlotIndex = 0;
	LiftEntry.bResetOwnerTransform = true;
	LiftEntry.TargetOwnerWorld = FTransform(FVector(0.0, 0.0, 800.0));
	LiftEntry.bResetComponentTransform = true;
	LiftEntry.TargetComponentWorld = FTransform(FVector(0.0, 0.0, 800.0));
	LiftBatch.Entries = { LiftEntry };
	TestTrue(TEXT("ResetSlots lifts robot off ground"), Backend->ResetSlots(LiftBatch, Error));

	TestTrue(TEXT("ReadBatchContacts in air succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Lifted robot is not grounded"), static_cast<int32>(Contacts.bGroundSupported[RootOff]), 0);
	TestEqual(TEXT("Contact age resets to 0 in air"), Contacts.ContactAgeSteps[RootOff], 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendTerrainQueryTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.QueryBatchTerrainTrainingAndDeployment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendTerrainQueryTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	AActor* Floor = SpawnWorldStaticFloor(*World, 0.0);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, Floor, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLTerrainQueryBatchRequest Req;
	Req.SlotIndices = { 0 };
	Req.RaysPerSlot = { 1 };
	Req.ProbeStartsMeters = { FVector(0.0, 0.0, 1.0) };
	Req.ProbeEndsMeters = { FVector(0.0, 0.0, -1.0) };
	FUERLTerrainQueryBatchResult Res;
	TestTrue(TEXT("QueryBatchTerrain hits permitted WorldStatic floor"), Backend->QueryBatchTerrain(Req, Res, Error));
	TestEqual(TEXT("Terrain ray reports valid hit"), static_cast<int32>(Res.HitValid[0]), 1);
	TestTrue(TEXT("Terrain hit Z is near 0.0m"), FMath::IsNearlyEqual(Res.HitPointMeters[0].Z, 0.0, 0.02));

	Bindings[0].TerrainQueryActors.Reset();
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	Error.Reset();
	TestFalse(TEXT("SharedWorld TrainingOwned with no terrain owner rejects query"), Backend->QueryBatchTerrain(Req, Res, Error));
	TestFalse(TEXT("Missing terrain owner populates OutError"), Error.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendControlAndHotUpdateTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.WriteControlDirtySlotsAndHotUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendControlAndHotUpdateTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Slot0;
	FCartPoleFixture Slot1;
	FString Error;
	if (!World
		|| !SpawnCartPoleFixture(*World, FVector(-300.0, 0.0, 200.0), Slot0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(300.0, 0.0, 200.0), Slot1, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLPhysicsControl Control;
	Control.NumSlots = 2;
	Control.TargetsPerSlot = 0;
	Control.SlotTorqueScale = { 1.0f, 0.0f };
	Control.DirtySlotIndices = { 0 };
	TestTrue(TEXT("WriteControl accepts valid DirtySlotIndices subset"), Backend->WriteControl(Control, Error));

	Control.DirtySlotIndices = { 5 };
	Error.Reset();
	TestFalse(TEXT("WriteControl rejects out-of-range DirtySlotIndices"), Backend->WriteControl(Control, Error));
	TestFalse(TEXT("WriteControl error populates OutError"), Error.IsEmpty());

	Model.Iterations.MinPositionIterations = 40;
	TestTrue(TEXT("NotifyModelChanged updates solver floor in place"),
		Backend->NotifyModelChanged(EUERLPhysicsModelFlags::Solver, Model, Error));
	FBodyInstance* Root0 = Slot0.Mesh->GetBodyInstance(FName(TEXT("pole")));
	TestTrue(TEXT("Updated position iteration floor reaches bound body"),
		Root0 && Root0->GetPositionSolverIterationCount() >= 40);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendPartialReadPreservationTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.PartialSlotReadPreservesOtherSlotState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendPartialReadPreservationTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Slot0;
	FCartPoleFixture Slot1;
	FString Error;
	if (!World
		|| !SpawnCartPoleFixture(*World, FVector(-300.0, 0.0, 200.0), Slot0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(300.0, 0.0, 200.0), Slot1, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLPhysicsState State;
	TestTrue(TEXT("Full ReadBatchState succeeds"), Backend->ReadBatchState({ 0, 1 }, State, Error));
	const FVector Slot1Initial = State.BodyPosMeters[State.BodyOffset(1, Model.RootBodyIndex)];
	TestTrue(TEXT("Slot 1 initial X is +3.0m"), FMath::IsNearlyEqual(Slot1Initial.X, 3.0, 0.25));

	const FVector Slot1Sentinel(999.0, -888.0, 777.0);
	State.BodyPosMeters[State.BodyOffset(1, Model.RootBodyIndex)] = Slot1Sentinel;
	TestTrue(TEXT("Partial ReadBatchState({0}) succeeds"), Backend->ReadBatchState({ 0 }, State, Error));
	const FVector Slot0After = State.BodyPosMeters[State.BodyOffset(0, Model.RootBodyIndex)];
	const FVector Slot1After = State.BodyPosMeters[State.BodyOffset(1, Model.RootBodyIndex)];
	TestTrue(TEXT("Slot 0 X is -3.0m"), FMath::IsNearlyEqual(Slot0After.X, -3.0, 0.25));
	TestTrue(TEXT("Slot 1 sentinel preserved across partial read"), Slot1After.Equals(Slot1Sentinel, 1.0e-6));
	TestEqual(TEXT("Slot 0 updated frame matches latest solver frame"), State.SlotUpdatedFrame[0], State.SolverFrame);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendDestroyedTerrainOwnerTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.DestroyedTerrainOwnerFailsCleanly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendDestroyedTerrainOwnerTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	AActor* Floor = SpawnWorldStaticFloor(*World, 0.0);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, Floor, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLTerrainQueryBatchRequest Req;
	Req.SlotIndices = { 0 };
	Req.RaysPerSlot = { 1 };
	Req.ProbeStartsMeters = { FVector(0.0, 0.0, 1.0) };
	Req.ProbeEndsMeters = { FVector(0.0, 0.0, -1.0) };
	FUERLTerrainQueryBatchResult Res;
	TestTrue(TEXT("Live terrain owner hits floor"), Backend->QueryBatchTerrain(Req, Res, Error));
	TestEqual(TEXT("Live terrain ray hit is valid"), static_cast<int32>(Res.HitValid[0]), 1);

	Floor->Destroy();
	TestTrue(TEXT("Chaos test stepper stays safe on PT after terrain owner destruction"),
		AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;
	Error.Reset();
	TestFalse(TEXT("Destroyed terrain owner fails cleanly via weak pointer"),
		Backend->QueryBatchTerrain(Req, Res, Error));
	TestFalse(TEXT("Destroyed terrain error is populated"), Error.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendRootImpulseTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.ApplyRootImpulsesChangesVelocity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendRootImpulseTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 500.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetAllBodiesSimulatePhysics(true);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
	{
		Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	Error.Reset();
	TestFalse(TEXT("ApplyRootImpulses rejects mismatched array sizes"),
		Backend->ApplyRootImpulses({ 0 }, {}, Error));
	TestFalse(TEXT("ApplyRootImpulses error is populated"), Error.IsEmpty());

	FUERLPhysicsState BeforeState;
	TestTrue(TEXT("ReadBatchState before impulse succeeds"), Backend->ReadBatchState({ 0 }, BeforeState, Error));
	const FVector VelBefore = BeforeState.BodyLinVelMeters[BeforeState.BodyOffset(0, Model.RootBodyIndex)];

	const FVector PosDeltaMps(2.5, 0.0, 0.0);
	TestTrue(TEXT("Positive ApplyRootImpulses succeeds"),
		Backend->ApplyRootImpulses({ 0 }, { PosDeltaMps }, Error));
	TestTrue(TEXT("Chaos test stepper advances after positive impulse"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	FUERLPhysicsState AfterPosState;
	TestTrue(TEXT("ReadBatchState after positive impulse succeeds"), Backend->ReadBatchState({ 0 }, AfterPosState, Error));
	const FVector VelAfterPos = AfterPosState.BodyLinVelMeters[AfterPosState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Root linear velocity X increases by positive impulse"),
		(VelAfterPos.X - VelBefore.X) > 1.0);

	const FVector NegDeltaMps(-5.0, 0.0, 0.0);
	TestTrue(TEXT("Negative ApplyRootImpulses succeeds"),
		Backend->ApplyRootImpulses({ 0 }, { NegDeltaMps }, Error));
	TestTrue(TEXT("Chaos test stepper advances after negative impulse"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	FUERLPhysicsState AfterNegState;
	TestTrue(TEXT("ReadBatchState after negative impulse succeeds"), Backend->ReadBatchState({ 0 }, AfterNegState, Error));
	const FVector VelAfterNeg = AfterNegState.BodyLinVelMeters[AfterNegState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Root linear velocity X decreases by negative impulse"),
		(VelAfterNeg.X - VelAfterPos.X) < -2.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendFrictionReuseTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.SetSlotFrictionReusesMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendFrictionReuseTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("First SetSlotFriction succeeds"),
		Backend->SetSlotFriction({ 0 }, { 0.85f }, { 0.45f }, Error));
	FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	UPhysicalMaterial* FirstMat = RootBody ? RootBody->GetSimplePhysicalMaterial() : nullptr;
	if (!TestNotNull(TEXT("First SetSlotFriction assigns physical material"), FirstMat))
	{
		return false;
	}
	TestTrue(TEXT("First static friction matches 0.85"), FMath::IsNearlyEqual(FirstMat->StaticFriction, 0.85f, 1.0e-4f));
	TestTrue(TEXT("First dynamic friction matches 0.45"), FMath::IsNearlyEqual(FirstMat->Friction, 0.45f, 1.0e-4f));

	TestTrue(TEXT("Second SetSlotFriction succeeds"),
		Backend->SetSlotFriction({ 0 }, { 1.35f }, { 0.65f }, Error));
	UPhysicalMaterial* SecondMat = RootBody->GetSimplePhysicalMaterial();
	TestEqual(TEXT("SetSlotFriction reuses per-slot UPhysicalMaterial instance"), SecondMat, FirstMat);
	TestTrue(TEXT("Updated static friction matches 1.35"), FMath::IsNearlyEqual(SecondMat->StaticFriction, 1.35f, 1.0e-4f));
	TestTrue(TEXT("Updated dynamic friction matches 0.65"), FMath::IsNearlyEqual(SecondMat->Friction, 0.65f, 1.0e-4f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendSingleLockResetVelocityTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.SingleLockResetZeroesVelocityAndRestoresPose",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendSingleLockResetVelocityTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 500.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetAllBodiesSimulatePhysics(true);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
	{
		Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TArray<FTransform> InitialBodyTransforms;
	InitialBodyTransforms.Reserve(Model.BodiesPerSlot);
	for (const FName& BodyName : Model.BodyNames)
	{
		FBodyInstance* Body = Fix.Mesh->GetBodyInstance(BodyName);
		InitialBodyTransforms.Add(Body ? Body->GetUnrealWorldTransform() : FTransform::Identity);
	}

	TestTrue(TEXT("Perturb root velocity before reset"),
		Backend->ApplyRootImpulses({ 0 }, { FVector(4.0, 0.0, 0.0) }, Error));
	TestTrue(TEXT("Chaos test stepper moves robot"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	FUERLPhysicsState PerturbedState;
	TestTrue(TEXT("ReadBatchState after perturbation succeeds"), Backend->ReadBatchState({ 0 }, PerturbedState, Error));
	const FVector PerturbedVel = PerturbedState.BodyLinVelMeters[PerturbedState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Robot gained non-trivial velocity before reset"), PerturbedVel.Size() > 0.5);

	FUERLSlotResetBatch ResetBatch;
	FUERLSlotResetEntry Entry;
	Entry.SlotIndex = 0;
	Entry.bResetOwnerTransform = true;
	Entry.TargetOwnerWorld = FTransform(FVector(0.0, 0.0, 500.0));
	Entry.bResetComponentTransform = true;
	Entry.TargetComponentWorld = FTransform(FVector(0.0, 0.0, 500.0));
	Entry.BodyWorldTransforms = InitialBodyTransforms;
	Entry.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	Entry.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	ResetBatch.Entries = { Entry };
	TestTrue(TEXT("Single-lock ResetSlots restores pose and zeroes velocity"),
		Backend->ResetSlots(ResetBatch, Error));

	FUERLPhysicsState ResetState;
	TestTrue(TEXT("ReadBatchState after reset succeeds"), Backend->ReadBatchState({ 0 }, ResetState, Error));
	const FVector ResetPos = ResetState.BodyPosMeters[ResetState.BodyOffset(0, Model.RootBodyIndex)];
	const FVector ResetLinVel = ResetState.BodyLinVelMeters[ResetState.BodyOffset(0, Model.RootBodyIndex)];
	const FVector ResetAngVel = ResetState.BodyAngVelRad[ResetState.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Root position restored to X=0.0m"), FMath::IsNearlyEqual(ResetPos.X, 0.0, 0.05));
	TestTrue(TEXT("Root linear velocity zeroed by single-lock reset"), ResetLinVel.IsNearlyZero(1.0e-3));
	TestTrue(TEXT("Root angular velocity zeroed by single-lock reset"), ResetAngVel.IsNearlyZero(1.0e-3));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendPerSlotMassAndRestitutionTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.PerSlotMassRestitutionAndLeaseRestore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendPerSlotMassAndRestitutionTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Slot0;
	FCartPoleFixture Slot1;
	FString Error;
	if (!World
		|| !SpawnCartPoleFixture(*World, FVector(-300.0, 0.0, 200.0), Slot0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(300.0, 0.0, 200.0), Slot1, Error))
	{
		AddError(Error);
		return false;
	}
	FBodyInstance* Pole0 = Slot0.Mesh->GetBodyInstance(FName(TEXT("pole")));
	FBodyInstance* Pole1 = Slot1.Mesh->GetBodyInstance(FName(TEXT("pole")));
	if (!TestNotNull(TEXT("Slot 0 pole body exists"), Pole0) || !TestNotNull(TEXT("Slot 1 pole body exists"), Pole1))
	{
		return false;
	}
	const float OrigMass0 = Pole0->GetBodyMass();
	const float OrigScale0 = Pole0->MassScale;
	const FVector OrigCom0 = Pole0->COMNudge;
	UPhysicalMaterial* OrigMatOverride0 = Slot0.Mesh->GetPhysicsMaterialOverride();

	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, true, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	const int32 PoleIdx = Model.BodyNames.IndexOfByKey(FName(TEXT("pole")));
	if (!TestTrue(TEXT("pole body index is valid"), PoleIdx != INDEX_NONE))
	{
		return false;
	}
	Model.BodyMassScales.Init(1.0f, Model.NumSlots * Model.BodiesPerSlot);
	Model.BodyMassScales[0 * Model.BodiesPerSlot + PoleIdx] = 2.0f;
	Model.BodyMassScales[1 * Model.BodiesPerSlot + PoleIdx] = 0.5f;
	Model.BodyComOffsetsMeters.Init(FVector::ZeroVector, Model.NumSlots * Model.BodiesPerSlot);
	Model.BodyComOffsetsMeters[0 * Model.BodiesPerSlot + PoleIdx] = FVector(0.05, 0.0, 0.0);

	TestTrue(TEXT("NotifyModelChanged(Mass) applies per-slot mass and COM overrides"),
		Backend->NotifyModelChanged(EUERLPhysicsModelFlags::Mass, Model, Error));
	TestTrue(TEXT("Slot 0 pole mass roughly doubles"),
		FMath::IsNearlyEqual(Pole0->GetBodyMass(), OrigMass0 * 2.0f, OrigMass0 * 0.1f));
	TestTrue(TEXT("Slot 1 pole mass roughly halves"),
		FMath::IsNearlyEqual(Pole1->GetBodyMass(), OrigMass0 * 0.5f, OrigMass0 * 0.1f));
	TestTrue(TEXT("Slot 0 pole COM nudge converted to cm"),
		Pole0->COMNudge.Equals(FVector(5.0, 0.0, 0.0), 1.0e-3));

	TestTrue(TEXT("SetSlotFriction with restitution succeeds"),
		Backend->SetSlotFriction({ 0 }, { 0.9f }, { 0.45f }, Error, { 0.35f }));
	UPhysicalMaterial* Mat0 = Pole0->GetSimplePhysicalMaterial();
	TestTrue(TEXT("Slot 0 restitution matches 0.35"),
		Mat0 && FMath::IsNearlyEqual(Mat0->Restitution, 0.35f, 1.0e-4f));

	Backend->UnbindSlots();
	TestTrue(TEXT("UnbindSlots restores authored MassScale"),
		FMath::IsNearlyEqual(Pole0->MassScale, OrigScale0, 1.0e-4f));
	TestTrue(TEXT("UnbindSlots restores authored COMNudge"),
		Pole0->COMNudge.Equals(OrigCom0, 1.0e-3));
	TestEqual(TEXT("UnbindSlots restores authored PhysMaterialOverride"),
		Slot0.Mesh->GetPhysicsMaterialOverride(), OrigMatOverride0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendPerSlotActuatorGainsAndTorqueReadbackTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.PerSlotActuatorGainsAndTorqueReadback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendPerSlotActuatorGainsAndTorqueReadbackTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Slot0;
	FCartPoleFixture Slot1;
	FString Error;
	if (!World
		|| !SpawnCartPoleFixture(*World, FVector(-300.0, 0.0, 200.0), Slot0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(300.0, 0.0, 200.0), Slot1, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (!TestTrue(TEXT("CartPole has at least one joint"), Model.JointsPerSlot > 0))
	{
		return false;
	}
	const FUERLJointTopology& Joint0 = Model.Topology.Joints[0];
	FUERLActuatorConfig Act;
	Act.Index = 0;
	Act.JointIndex = 0;
	Act.JointName = Joint0.Name;
	Act.CoordinateType = (Joint0.Coordinate == EUERLJointCoordinate::LinearX
		|| Joint0.Coordinate == EUERLJointCoordinate::LinearY
		|| Joint0.Coordinate == EUERLJointCoordinate::LinearZ)
		? TEXT("prismatic") : TEXT("revolute");
	Act.TargetMode = TEXT("position");
	Act.Stiffness = 20.0;
	Act.Damping = 1.0;
	Act.EffortLimit = 100.0;
	Model.Actuators = { Act };
	Model.ActuatorStiffness = { 60.0f, 10.0f };

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLPhysicsControl Control;
	Control.NumSlots = 2;
	Control.TargetsPerSlot = 1;
	Control.JointTargets = { 0.5f, 0.5f };
	TestTrue(TEXT("WriteControl publishes targets"), Backend->WriteControl(Control, Error));
	TestTrue(TEXT("Chaos test stepper advances Chaos solver"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	FUERLPhysicsState State;
	TestTrue(TEXT("ReadBatchState succeeds"), Backend->ReadBatchState({ 0, 1 }, State, Error));
	const float Torque0 = State.JointAppliedTorque[State.JointOffset(0, 0)];
	const float Torque1 = State.JointAppliedTorque[State.JointOffset(1, 0)];
	TestTrue(TEXT("Slot 0 applied joint effort is non-zero"), FMath::Abs(Torque0) > 1.0f);
	TestTrue(TEXT("Slot 1 applied joint effort is non-zero"), FMath::Abs(Torque1) > 0.1f);
	TestTrue(TEXT("Higher per-slot stiffness produces larger applied effort"),
		FMath::Abs(Torque0) > FMath::Abs(Torque1) * 1.5f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendExternalWrenchesTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.ExternalBodyWrenchesAccelerateTargetBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendExternalWrenchesTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 500.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetAllBodiesSimulatePhysics(true);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	const int32 PoleIdx = Model.BodyNames.IndexOfByKey(FName(TEXT("pole")));
	if (!TestTrue(TEXT("pole body exists"), PoleIdx != INDEX_NONE))
	{
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TArray<FTransform> InitialBodyTransforms;
	InitialBodyTransforms.Reserve(Model.BodiesPerSlot);
	for (const FName BodyName : Model.BodyNames)
	{
		const FBodyInstance* Body = Fix.Mesh->GetBodyInstance(BodyName);
		InitialBodyTransforms.Add(Body ? Body->GetUnrealWorldTransform() : FTransform::Identity);
	}

	FUERLPhysicsControl BadControl;
	BadControl.NumSlots = 2;
	BadControl.TargetsPerSlot = 0;
	TestFalse(TEXT("WriteControl rejects NumSlots mismatch"), Backend->WriteControl(BadControl, Error));

	FUERLPhysicsState BeforeState;
	TestTrue(TEXT("ReadBatchState before wrench succeeds"), Backend->ReadBatchState({ 0 }, BeforeState, Error));
	const FVector VelBefore = BeforeState.BodyLinVelMeters[BeforeState.BodyOffset(0, PoleIdx)];

	FUERLPhysicsControl ForceControl;
	ForceControl.NumSlots = 1;
	ForceControl.TargetsPerSlot = 0;
	ForceControl.BodyForceNewtons.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	ForceControl.BodyForceNewtons[PoleIdx] = FVector(120.0, 0.0, 0.0);
	TestTrue(TEXT("WriteControl accepts force-only wrench"), Backend->WriteControl(ForceControl, Error));
	TestTrue(TEXT("Chaos test stepper advances with external force"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	FUERLPhysicsState AfterForceState;
	TestTrue(TEXT("ReadBatchState after force succeeds"), Backend->ReadBatchState({ 0 }, AfterForceState, Error));
	const FVector VelAfter = AfterForceState.BodyLinVelMeters[AfterForceState.BodyOffset(0, PoleIdx)];
	TestTrue(TEXT("External +X force accelerates pole along +X"), (VelAfter.X - VelBefore.X) > 0.2);

	FUERLSlotResetBatch ResetBatch;
	FUERLSlotResetEntry& Entry = ResetBatch.Entries.AddDefaulted_GetRef();
	Entry.SlotIndex = 0;
	Entry.BodyWorldTransforms = InitialBodyTransforms;
	Entry.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	Entry.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	TestTrue(TEXT("ResetSlots restores rest pose before torque phase"), Backend->ResetSlots(ResetBatch, Error));

	FUERLPhysicsControl TorqueControl;
	TorqueControl.NumSlots = 1;
	TorqueControl.TargetsPerSlot = 0;
	TorqueControl.BodyTorqueNm.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	TorqueControl.BodyTorqueNm[PoleIdx] = FVector(0.0, 25.0, 0.0);
	TestTrue(TEXT("WriteControl accepts torque-only wrench"), Backend->WriteControl(TorqueControl, Error));
	TestTrue(TEXT("Chaos test stepper advances with external torque"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	FUERLPhysicsState AfterTorqueState;
	TestTrue(TEXT("ReadBatchState after torque succeeds"), Backend->ReadBatchState({ 0 }, AfterTorqueState, Error));
	const FVector AngAfter = AfterTorqueState.BodyAngVelRad[AfterTorqueState.BodyOffset(0, PoleIdx)];
	TestTrue(TEXT("External +Y torque induces positive Y angular velocity"), AngAfter.Y > 0.1);

	TestTrue(TEXT("ResetSlots clears cached external wrenches"), Backend->ResetSlots(ResetBatch, Error));
	TestTrue(TEXT("Chaos test stepper after wrench reset advances cleanly"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	FUERLPhysicsState AfterResetState;
	TestTrue(TEXT("ReadBatchState after wrench reset succeeds"), Backend->ReadBatchState({ 0 }, AfterResetState, Error));
	const FVector AngAfterReset = AfterResetState.BodyAngVelRad[AfterResetState.BodyOffset(0, PoleIdx)];
	TestTrue(TEXT("No residual torque after ResetSlots"), FMath::Abs(AngAfterReset.Y) < 0.05);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendFeedforwardControlTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.FeedforwardAndVelocityTargetControl",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendFeedforwardControlTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (!TestTrue(TEXT("CartPole has joint 0"), Model.JointsPerSlot > 0))
	{
		return false;
	}
	const FUERLJointTopology& Joint0 = Model.Topology.Joints[0];
	FUERLActuatorConfig Act;
	Act.Index = 0;
	Act.JointIndex = 0;
	Act.JointName = Joint0.Name;
	Act.CoordinateType = (Joint0.Coordinate == EUERLJointCoordinate::LinearX
		|| Joint0.Coordinate == EUERLJointCoordinate::LinearY
		|| Joint0.Coordinate == EUERLJointCoordinate::LinearZ)
		? TEXT("prismatic") : TEXT("revolute");
	Act.Coordinate = UERLJointCoordinateName(Joint0.Coordinate);
	Act.TargetMode = TEXT("position");
	Act.Stiffness = 0.0;
	Act.Damping = 0.0;
	Act.EffortLimit = 100.0;
	Model.Actuators = { Act };

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TArray<FTransform> InitialBodyTransforms;
	InitialBodyTransforms.Reserve(Model.BodiesPerSlot);
	for (const FName BodyName : Model.BodyNames)
	{
		const FBodyInstance* Body = Fix.Mesh->GetBodyInstance(BodyName);
		InitialBodyTransforms.Add(Body ? Body->GetUnrealWorldTransform() : FTransform::Identity);
	}

	FUERLPhysicsControl FfControl;
	FfControl.NumSlots = 1;
	FfControl.TargetsPerSlot = 1;
	FfControl.JointTargets = { 0.0f };
	FfControl.JointFeedforwardEfforts = { 50.0f };
	TestTrue(TEXT("WriteControl accepts pure feedforward"), Backend->WriteControl(FfControl, Error));
	TestTrue(TEXT("Chaos test stepper advances with feedforward"), AdvanceUERLTestWorldChaosSubsteps(World, 8, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.04f);
	++GFrameCounter;

	FUERLPhysicsState FfState;
	TestTrue(TEXT("ReadBatchState after feedforward succeeds"), Backend->ReadBatchState({ 0 }, FfState, Error));
	TestTrue(TEXT("Feedforward effort reported in JointAppliedTorque"),
		FMath::IsNearlyEqual(FfState.JointAppliedTorque[FfState.JointOffset(0, 0)], 50.0f, 1.0e-2f));
	TestTrue(TEXT("Feedforward effort produces measurable joint velocity"),
		FMath::Abs(FfState.JointVel[FfState.JointOffset(0, 0)]) > 0.05f);

	FUERLSlotResetBatch ResetBatch;
	FUERLSlotResetEntry& Entry = ResetBatch.Entries.AddDefaulted_GetRef();
	Entry.SlotIndex = 0;
	Entry.BodyWorldTransforms = InitialBodyTransforms;
	Entry.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	Entry.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	TestTrue(TEXT("ResetSlots restores rest pose before velocity-target phase"), Backend->ResetSlots(ResetBatch, Error));

	Model.Actuators[0].Damping = 20.0;
	TestTrue(TEXT("NotifyModelChanged(Actuators) updates damping for velocity target"),
		Backend->NotifyModelChanged(EUERLPhysicsModelFlags::Actuators, Model, Error));

	FUERLPhysicsControl VelControl;
	VelControl.NumSlots = 1;
	VelControl.TargetsPerSlot = 1;
	VelControl.JointTargets = { 0.0f };
	VelControl.JointVelocityTargets = { 1.5f };
	TestTrue(TEXT("WriteControl accepts velocity target"), Backend->WriteControl(VelControl, Error));
	TestTrue(TEXT("Chaos test stepper advances with velocity target"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	FUERLPhysicsState VelState;
	TestTrue(TEXT("ReadBatchState after velocity target succeeds"), Backend->ReadBatchState({ 0 }, VelState, Error));
	TestTrue(TEXT("Velocity target produces positive JointAppliedTorque"),
		VelState.JointAppliedTorque[VelState.JointOffset(0, 0)] > 0.5f);
	TestTrue(TEXT("Velocity target accelerates joint toward +1.5"),
		VelState.JointVel[VelState.JointOffset(0, 0)] > 0.05f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendContactPointAndGroundDistinctionTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.ContactPointAndGroundVsObstacleDistinction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendContactPointAndGroundDistinctionTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fix;
	FString Error;
	if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetAllBodiesSimulatePhysics(true);
	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	const FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	const double RootBottomZ = RootBody ? RootBody->GetBodyBounds().Min.Z : 200.0;
	AActor* Floor = SpawnWorldStaticFloor(*World, RootBottomZ);
	Bindings[0].TerrainQueryActors.Add(Floor);

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("Chaos test stepper establishes ground contact"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	FUERLPhysicsContacts Contacts;
	const int32 RootOff = Model.RootBodyIndex;
	TestTrue(TEXT("ReadBatchContacts on permitted floor succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Floor contact sets bInContact=1"), static_cast<int32>(Contacts.bInContact[RootOff]), 1);
	TestEqual(TEXT("Permitted floor sets bGroundContact=1"), static_cast<int32>(Contacts.bGroundContact[RootOff]), 1);
	TestTrue(TEXT("ContactPointMeters Z matches floor surface"),
		FMath::IsNearlyEqual(Contacts.ContactPointMeters[RootOff].Z, RootBottomZ * 0.01, 0.15));

	Bindings[0].TerrainQueryActors.Reset();
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Chaos test stepper establishes obstacle contact"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	TestTrue(TEXT("ReadBatchContacts on unpermitted obstacle succeeds"), Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
	TestEqual(TEXT("Obstacle contact still sets bInContact=1"), static_cast<int32>(Contacts.bInContact[RootOff]), 1);
	TestEqual(TEXT("Unpermitted obstacle sets bGroundContact=0"), static_cast<int32>(Contacts.bGroundContact[RootOff]), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendLastStepContactAndPerPairSupportTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.LastStepContactAndPerPairGroundSupport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendLastStepContactAndPerPairSupportTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	{
		TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
		UWorld* World = Scene->GetWorld();
		FCartPoleFixture Fix;
		FString Error;
		if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
		{
			AddError(Error);
			return false;
		}
		Fix.Mesh->SetAllBodiesSimulatePhysics(true);
		FUERLSlotCollisionPlan Plan;
		FUERLPhysicsModel Model;
		TArray<FUERLSlotRuntimeBinding> Bindings;
		if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
			|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}
		if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
		{
			Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
		}
		const FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
		const double RootBottomZ = RootBody ? RootBody->GetBodyBounds().Min.Z : 200.0;
		AActor* Floor = SpawnWorldStaticFloor(*World, RootBottomZ);
		Bindings[0].TerrainQueryActors.Add(Floor);

		TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
		if (!Backend->BindSlots(Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}

		TestTrue(TEXT("Step 1 on ground succeeds"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
		++GFrameCounter;

		Fix.Mesh->SetWorldLocation(FVector(0.0, 0.0, 1200.0), false, nullptr, ETeleportType::TeleportPhysics);
		TestTrue(TEXT("Airborne substeps succeed"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
		++GFrameCounter;

		FUERLPhysicsContacts Contacts;
		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(TEXT("ReadBatchContacts after airborne final step succeeds"),
			Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
		TestEqual(TEXT("Final airborne step clears bInContact (no cross-step OR)"),
			static_cast<int32>(Contacts.bInContact[RootOff]), 0);
		TestEqual(TEXT("Final airborne step clears bGroundSupported"),
			static_cast<int32>(Contacts.bGroundSupported[RootOff]), 0);
		TestTrue(TEXT("Final airborne step has zero NetForceNewtons (no cross-step sum)"),
			Contacts.NetForceNewtons[RootOff].IsNearlyZero(1.0e-3));
	}

	{
		TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
		UWorld* World = Scene->GetWorld();
		FCartPoleFixture Fix;
		FString Error;
		if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
		{
			AddError(Error);
			return false;
		}
		Fix.Mesh->SetAllBodiesSimulatePhysics(true);
		FUERLSlotCollisionPlan Plan;
		FUERLPhysicsModel Model;
		TArray<FUERLSlotRuntimeBinding> Bindings;
		if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
			|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}
		if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
		{
			Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
		}
		FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
		const FBox RootBounds = RootBody ? RootBody->GetBodyBounds() : FBox(FVector(-10, -10, 190), FVector(10, 10, 210));

		AActor* ObstacleFloor = SpawnWorldStaticFloor(*World, RootBounds.Min.Z);
		(void)ObstacleFloor;

		AActor* GroundWall = World->SpawnActor<AActor>();
		UBoxComponent* WallBox = NewObject<UBoxComponent>(GroundWall);
		GroundWall->SetRootComponent(WallBox);
		WallBox->SetBoxExtent(FVector(50.0, 500.0, 500.0));
		WallBox->SetWorldLocation(FVector(RootBounds.Max.X + 49.5, 0.0, 200.0));
		WallBox->SetCollisionObjectType(ECC_WorldStatic);
		WallBox->SetCollisionResponseToAllChannels(ECR_Block);
		WallBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		WallBox->RegisterComponent();
		Bindings[0].TerrainQueryActors.Add(GroundWall);

		TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
		if (!Backend->BindSlots(Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}

		TestTrue(TEXT("Apply +X velocity into ground wall"),
			Backend->ApplyRootImpulses({ 0 }, { FVector(2.0, 0.0, 0.0) }, Error));
		TestTrue(TEXT("Step physics against wall + obstacle floor"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
		++GFrameCounter;

		FUERLPhysicsContacts Contacts;
		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(TEXT("ReadBatchContacts for wall + obstacle floor succeeds"),
			Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
		TestEqual(TEXT("Total contact registers bInContact=1"), static_cast<int32>(Contacts.bInContact[RootOff]), 1);
		TestEqual(TEXT("Wall hit registers bGroundContact=1"), static_cast<int32>(Contacts.bGroundContact[RootOff]), 1);
		TestTrue(TEXT("Obstacle floor supplies upward NetForce Z > 0"), Contacts.NetForceNewtons[RootOff].Z > 0.1);
		TestEqual(TEXT("Wall + non-ground upward lift must NOT report bGroundSupported=1"),
			static_cast<int32>(Contacts.bGroundSupported[RootOff]), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotBypassTransformReadFailureTest,
	"UERL.Integration.Robot.GenericRobot.BypassTransformReadPropagatesFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotBypassTransformReadFailureTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	if (!TestNotNull(TEXT("world created"), World)) { return false; }

	TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FUERLProviderConfig Input;
	Input.AssetPath = CartPoleMeshAsset;
	FUERLProviderConfig Effective;
	FString Error;
	if (!TestTrue(TEXT("ValidateConfig"), Factory->ValidateConfig(Input, Effective, Error)))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLRobot> Robot = Factory->Create(Effective);
	FUERLSlotCollisionPlan Plan;
	if (!TestTrue(TEXT("Compile collision plan"), Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotContext Slot;
	Slot.SlotId = 0;
	Slot.Origin = FVector(0.0, 0.0, 200.0);
	Slot.GroundHeight = 0.0;
	Slot.GroundNormal = FVector::UpVector;
	Slot.CollisionProfile = Plan.Profile(0);
	if (!TestTrue(TEXT("SpawnIntoSlots"), Robot->SpawnIntoSlots(*World, { Slot }, Error)))
	{
		AddError(Error);
		return false;
	}

	FUERLInputSlotBinding InputBinding;
	Robot->FillInputSlotBinding(0, InputBinding);
	const auto* RootReader = InputBinding.TransformReaders.Find(TEXT("root"));
	if (!TestNotNull(TEXT("root transform reader registered"), RootReader)) { return false; }
	USkeletalMeshComponent* Comp = InputBinding.Robot.Get();
	if (!TestNotNull(TEXT("robot component available"), Comp)) { return false; }

	Comp->DestroyPhysicsState();

	FTransform OutTM = FTransform::Identity;
	FString ReadErr;
	const bool bReadOk = (*RootReader)(OutTM, ReadErr);
	TestFalse(TEXT("Bypass root transform reader fails when physics state is destroyed"), bReadOk);
	TestFalse(TEXT("Bypass root transform reader returns non-empty error"), ReadErr.IsEmpty());

	FUERLResetBatch FailedReset;
	FUERLResetRow FailedRow;
	FailedRow.SlotId = 0;
	FailedRow.Origin = FVector(999.0, 888.0, 777.0);
	FailedRow.GroundNormal = FVector::UpVector;
	FailedReset.Rows.Add(FailedRow);
	FString ResetErr;
	TestFalse(TEXT("Provider ResetSlots fails when physics state is destroyed"),
		Robot->ResetSlots(FailedReset, ResetErr));
	TestFalse(TEXT("Provider ResetSlots populates error on destroyed physics state"), ResetErr.IsEmpty());

	Robot->DestroySlots();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendResetAtomicityAndMiddleSlotIsolationTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.ResetRejectsNullHandleAndIsolatesMiddleSlot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendResetAtomicityAndMiddleSlotIsolationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FString Error;
	TArray<FCartPoleFixture> Fixes;
	Fixes.SetNum(3);
	for (int32 S = 0; S < 3; ++S)
	{
		if (!World || !SpawnCartPoleFixture(*World, FVector(S * 400.0, 0.0, 200.0), Fixes[S], Error))
		{
			AddError(Error);
			return false;
		}
		Fixes[S].Mesh->SetAllBodiesSimulatePhysics(true);
	}

	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(3, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings(Fixes, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
	{
		Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
	}
	const FBodyInstance* Root0 = Fixes[0].Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	const double FloorZ = Root0 ? Root0->GetBodyBounds().Min.Z : 200.0;
	AActor* Floor = SpawnWorldStaticFloor(*World, FloorZ);
	for (int32 S = 0; S < 3; ++S) { Bindings[S].TerrainQueryActors.Add(Floor); }

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!Backend->BindSlots(Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("Apply distinct root velocities"),
		Backend->ApplyRootImpulses({ 0, 1, 2 }, { FVector(1.0, 0.0, 0.0), FVector(0.0, 1.5, 0.0), FVector(-1.0, 0.0, 0.0) }, Error));
	TestTrue(TEXT("Step 3 slots"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	FUERLPhysicsState BeforeReset;
	TestTrue(TEXT("Read state before middle-slot reset"), Backend->ReadBatchState({ 0, 1, 2 }, BeforeReset, Error));

	FUERLSlotResetBatch MidBatch;
	FUERLSlotResetEntry MidEntry;
	MidEntry.SlotIndex = 1;
	MidEntry.bResetOwnerTransform = true;
	MidEntry.TargetOwnerWorld = FTransform(FVector(400.0, 0.0, 500.0));
	MidEntry.bResetComponentTransform = true;
	MidEntry.TargetComponentWorld = FTransform(FVector(400.0, 0.0, 500.0));
	MidEntry.BodyWorldTransforms.Init(FTransform(FVector(400.0, 0.0, 500.0)), Model.BodiesPerSlot);
	MidEntry.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	MidEntry.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	MidBatch.Entries = { MidEntry };
	TestTrue(TEXT("ResetSlots on middle slot 1 succeeds"), Backend->ResetSlots(MidBatch, Error));

	FUERLPhysicsState AfterMid;
	TestTrue(TEXT("Read state after middle-slot reset"), Backend->ReadBatchState({ 0, 1, 2 }, AfterMid, Error));
	for (int32 UntouchedSlot : { 0, 2 })
	{
		for (int32 B = 0; B < Model.BodiesPerSlot; ++B)
		{
			const int32 Off = BeforeReset.BodyOffset(UntouchedSlot, B);
			TestTrue(FString::Printf(TEXT("Slot %d body %d pos unchanged"), UntouchedSlot, B),
				AfterMid.BodyPosMeters[Off].Equals(BeforeReset.BodyPosMeters[Off], 1.0e-6));
			TestTrue(FString::Printf(TEXT("Slot %d body %d vel unchanged"), UntouchedSlot, B),
				AfterMid.BodyLinVelMeters[Off].Equals(BeforeReset.BodyLinVelMeters[Off], 1.0e-6));
		}
	}
	const int32 MidRootOff = AfterMid.BodyOffset(1, Model.RootBodyIndex);
	TestTrue(TEXT("Middle slot 1 root velocity cleared to zero"),
		AfterMid.BodyLinVelMeters[MidRootOff].IsNearlyZero(1.0e-4));

	const FTransform Slot0OwnerBefore = Fixes[0].Owner->GetActorTransform();
	Fixes[2].Mesh->DestroyPhysicsState();

	FUERLSlotResetBatch BadBatch;
	FUERLSlotResetEntry Entry0 = MidEntry;
	Entry0.SlotIndex = 0;
	Entry0.TargetOwnerWorld = FTransform(FVector(999.0, 888.0, 777.0));
	Entry0.TargetComponentWorld = FTransform(FVector(999.0, 888.0, 777.0));
	Entry0.BodyWorldTransforms.Init(FTransform(FVector(999.0, 888.0, 777.0)), Model.BodiesPerSlot);
	FUERLSlotResetEntry Entry2 = MidEntry;
	Entry2.SlotIndex = 2;
	BadBatch.Entries = { Entry0, Entry2 };

	FString BadError;
	TestFalse(TEXT("ResetSlots rejects batch containing destroyed physics handle"),
		Backend->ResetSlots(BadBatch, BadError));
	TestFalse(TEXT("ResetSlots rejection populates error"), BadError.IsEmpty());
	TestTrue(TEXT("Slot 0 Owner transform was NOT mutated before failing on slot 2"),
		Fixes[0].Owner->GetActorTransform().Equals(Slot0OwnerBefore, 1.0e-4));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendSharedMapFloorWorldStaticResponseTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.SharedMapAuthorizedFloorSupportIgnoresWorldStaticChannelResponse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendSharedMapFloorWorldStaticResponseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	auto RunFloorScenario = [this](
		const TCHAR* Label,
		ECollisionResponse FloorWorldStaticResponse,
		bool bAuthorizeFloor,
		bool bExpectSupported) -> bool
	{
		TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
		UWorld* World = Scene->GetWorld();
		FCartPoleFixture Fix;
		FString Error;
		if (!World || !SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix, Error))
		{
			AddError(Error);
			return false;
		}
		Fix.Mesh->SetAllBodiesSimulatePhysics(true);
		FUERLSlotCollisionPlan Plan;
		FUERLPhysicsModel Model;
		TArray<FUERLSlotRuntimeBinding> Bindings;
		if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
			|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}
		if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
		{
			Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
		}
		const FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
		const double RootBottomZ = RootBody ? RootBody->GetBodyBounds().Min.Z : 200.0;
		AActor* Floor = SpawnWorldStaticFloor(*World, RootBottomZ);
		if (UBoxComponent* FloorBox = Floor ? Floor->FindComponentByClass<UBoxComponent>() : nullptr)
		{
			FloorBox->SetCollisionResponseToChannel(ECC_WorldStatic, FloorWorldStaticResponse);
			FloorBox->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
			FloorBox->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
		}
		if (bAuthorizeFloor)
		{
			Bindings[0].TerrainQueryActors.Add(Floor);
		}
		else
		{
			AActor* DistantGround = SpawnWorldStaticFloor(*World, -5000.0);
			Bindings[0].TerrainQueryActors.Add(DistantGround);
		}

		TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
		if (!Backend->BindSlots(Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}
		TestTrue(FString::Printf(TEXT("%s: Chaos test stepper succeeds"), Label), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;

		FUERLPhysicsContacts Contacts;
		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(FString::Printf(TEXT("%s: ReadBatchContacts succeeds"), Label),
			Backend->ReadBatchContacts({ 0 }, 0.005, Contacts, Error));
		TestTrue(FString::Printf(TEXT("%s: floor carries positive upward load"), Label),
			Contacts.NormalForceNewtons[RootOff] > 0.0f);
		TestEqual(FString::Printf(TEXT("%s: bGroundSupported matches authorization"), Label),
			static_cast<int32>(Contacts.bGroundSupported[RootOff]), bExpectSupported ? 1 : 0);
		return true;
	};

	if (!RunFloorScenario(TEXT("AuthorizedWorldStaticBlock"), ECR_Block, true, true)) { return false; }
	if (!RunFloorScenario(TEXT("AuthorizedWorldStaticIgnore"), ECR_Ignore, true, true)) { return false; }
	if (!RunFloorScenario(TEXT("UnauthorizedWorldStaticIgnore"), ECR_Ignore, false, false)) { return false; }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendSamePhysicsAssetForceReinitSafetyTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.SamePhysicsAssetForceReinitRejectsStaleReadResetAndStepsSafely",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendSamePhysicsAssetForceReinitSafetyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FString Error;
	TArray<FCartPoleFixture> Fixes;
	Fixes.SetNum(2);
	for (int32 S = 0; S < 2; ++S)
	{
		if (!World || !SpawnCartPoleFixture(*World, FVector(S * 400.0, 0.0, 200.0), Fixes[S], Error))
		{
			AddError(Error);
			return false;
		}
		Fixes[S].Mesh->SetAllBodiesSimulatePhysics(true);
	}

	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings(Fixes, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	if (Model.Topology.BodyMotionTypes.IsValidIndex(Model.RootBodyIndex))
	{
		Model.Topology.BodyMotionTypes[Model.RootBodyIndex] = EUERLBodyMotionType::Simulated;
	}
	const FBodyInstance* Root0 = Fixes[0].Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	const double FloorZ = Root0 ? Root0->GetBodyBounds().Min.Z : 200.0;
	AActor* Floor = SpawnWorldStaticFloor(*World, FloorZ);
	for (int32 S = 0; S < 2; ++S) { Bindings[S].TerrainQueryActors.Add(Floor); }

	if (!TestTrue(TEXT("CartPole exposes a revolute drive"), AddPoleDrive(Model)))
	{
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	FUERLPhysicsControl Control;
	Control.NumSlots = 2;
	Control.TargetsPerSlot = 1;
	Control.JointTargets = { 0.35f, -0.35f };
	if (!Backend->BindSlots(Model, Bindings, Error) || !Backend->WriteControl(Control, Error))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Initial Chaos test stepper succeeds"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	if (!TestTrue(TEXT("slot 1 has a live driven PT joint before rebuild"),
		PoleDriveHasTarget(Fixes[1], Model, -0.35f)))
	{
		return false;
	}
	const FTransform Slot0OwnerBefore = Fixes[0].Owner->GetActorTransform();
	Fixes[1].Mesh->SetPhysicsAsset(Fixes[1].Mesh->GetPhysicsAsset(), true);
	TestTrue(TEXT("Slot 1 still reports IsPhysicsStateCreated() after SetPhysicsAsset(same, true)"),
		Fixes[1].Mesh->IsPhysicsStateCreated());
	TestFalse(TEXT("IsLiveBindingValid becomes false after forced PhysicsAsset reinit"),
		Backend->IsLiveBindingValid());

	FUERLPhysicsControl StaleAllControl = Control;
	StaleAllControl.JointTargets = { -0.45f, 0.45f };
	StaleAllControl.SlotTorqueScale = { 0.25f, 0.25f };
	FString WriteErr;
	TestFalse(TEXT("WriteControl rejects stale slot 1 across batch before ReadBatchState"),
		Backend->WriteControl(StaleAllControl, WriteErr));
	TestFalse(TEXT("WriteControl stale-binding error is non-empty"), WriteErr.IsEmpty());

	FUERLPhysicsControl Slot0Control = StaleAllControl;
	Slot0Control.DirtySlotIndices = { 0 };
	TestTrue(TEXT("WriteControl targeting only healthy slot 0 still succeeds"),
		Backend->WriteControl(Slot0Control, Error));

	FUERLPhysicsState StaleState;
	FString ReadErr;
	TestFalse(TEXT("ReadBatchState rejects slot 1 with stale binding after forced PhysicsAsset reinit"),
		Backend->ReadBatchState({ 1 }, StaleState, ReadErr));
	TestFalse(TEXT("ReadBatchState stale-binding error is non-empty"), ReadErr.IsEmpty());

	FUERLSlotResetBatch MetaResetBatch;
	FUERLSlotResetEntry Entry0;
	Entry0.SlotIndex = 0;
	Entry0.bResetOwnerTransform = true;
	Entry0.TargetOwnerWorld = FTransform(FVector(777.0, 666.0, 555.0));
	FUERLSlotResetEntry Entry1;
	Entry1.SlotIndex = 1;
	Entry1.bUpdateSlotFrame = true;
	Entry1.SlotFrame.OriginCm = FVector(400.0, 0.0, 200.0);
	Entry1.SlotFrame.GroundRotation = FQuat::Identity;
	MetaResetBatch.Entries = { Entry0, Entry1 };
	FString MetaResetErr;
	TestFalse(TEXT("Metadata-only ResetSlots rejects stale slot 1 after forced PhysicsAsset reinit"),
		Backend->ResetSlots(MetaResetBatch, MetaResetErr));
	TestFalse(TEXT("Metadata-only ResetSlots populates stale-binding error"), MetaResetErr.IsEmpty());
	TestTrue(TEXT("Slot 0 Owner transform unchanged when metadata ResetSlots fails on stale slot 1"),
		Fixes[0].Owner->GetActorTransform().Equals(Slot0OwnerBefore, 1.0e-4));

	FUERLSlotResetBatch BodyResetBatch;
	Entry1.BodyWorldTransforms.Init(FTransform(FVector(400.0, 0.0, 300.0)), Model.BodiesPerSlot);
	Entry1.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	Entry1.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	BodyResetBatch.Entries = { Entry0, Entry1 };
	FString BodyResetErr;
	TestFalse(TEXT("Body-override ResetSlots rejects stale slot 1 after forced PhysicsAsset reinit"),
		Backend->ResetSlots(BodyResetBatch, BodyResetErr));
	TestFalse(TEXT("Body-override ResetSlots populates stale-binding error"), BodyResetErr.IsEmpty());

	TestTrue(TEXT("Chaos test stepper after slot 1 forced reinit exits safely without UAF"),
		AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	FUERLPhysicsState Slot0State;
	TestTrue(TEXT("slot 0 PT drive receives the new target after slot 1 rebuild"),
		PoleDriveHasTarget(Fixes[0], Model, -0.45f));
	TestTrue(TEXT("Untouched slot 0 ReadBatchState still succeeds"),
		Backend->ReadBatchState({ 0 }, Slot0State, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendConstraintRefFrameMismatchTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.RejectsSlotConstraintRefFrameMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendConstraintRefFrameMismatchTest::RunTest(const FString& Parameters)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	if (!TestNotNull(TEXT("mismatch preview world"), World))
	{
		return false;
	}

	FCartPoleFixture Fix0;
	FCartPoleFixture Fix1;
	FString Error;
	if (!SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(400.0, 0.0, 200.0), Fix1, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix0, Fix1 }, Plan, nullptr, true, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	const FBodyInstance* Pole = Fix0.Mesh->GetBodyInstance(FName(TEXT("pole")));
	const FPhysicsActorHandle Handle = Pole ? Pole->GetPhysicsActorHandle() : nullptr;
	auto* Particle = Handle ? Handle->GetParticle_LowLevel()->CastToRigidParticle() : nullptr;
	if (!TestNotNull(TEXT("slot 0 has a live pole particle"), Particle))
	{
		return false;
	}
	const int32 OriginalGroup = Particle->CollisionGroup();
	const auto OriginalSleep = Handle->GetGameThreadAPI().SleepType();
	if (!TestNotEqual(TEXT("binding would change the original group"), OriginalGroup, Plan.Profile(0).CollisionGroup()))
	{
		return false;
	}

	const int32 PerturbedIdx = Bindings[1].ConstraintIndices[0];
	FConstraintInstance* Constraint1 = Fix1.Mesh->GetConstraintInstanceByIndex(PerturbedIdx);
	if (!TestNotNull(TEXT("slot 1 constraint exists"), Constraint1))
	{
		return false;
	}
	FTransform PerturbedFrame1 = Constraint1->GetRefFrame(EConstraintFrame::Frame1);
	PerturbedFrame1.AddToTranslation(FVector(0.0, 0.0, 10.0));
	Constraint1->SetRefFrame(EConstraintFrame::Frame1, PerturbedFrame1);

	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	FString BindError;
	TestFalse(TEXT("BindSlots rejects slot 1 constraint Frame1 mismatch"),
		Backend->BindSlots(Model, Bindings, BindError));
	TestTrue(TEXT("BindSlots reports the slot 1 reference frame mismatch"),
		BindError.Contains(TEXT("reference frame mismatch on Slot 1")));
	TestEqual(TEXT("failed BindSlots preserves slot 0 collision group"), Particle->CollisionGroup(), OriginalGroup);
	TestTrue(TEXT("failed BindSlots preserves slot 0 sleep type"), Handle->GetGameThreadAPI().SleepType() == OriginalSleep);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosAsyncUnregisterDestroySafetyTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.AsyncUnregisterAndDestroySafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosAsyncUnregisterDestroySafetyTest::RunTest(const FString& Parameters)
{
	struct FAsyncPhysicsGuard
	{
		UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
		bool bOldTickAsync = false;
		float OldAsyncDt = 0.0f;
		bool bOldSubstepping = false;
		bool bOldSubsteppingAsync = false;

		FAsyncPhysicsGuard()
		{
			bOldTickAsync = Settings->bTickPhysicsAsync;
			OldAsyncDt = Settings->AsyncFixedTimeStepSize;
			bOldSubstepping = Settings->bSubstepping;
			bOldSubsteppingAsync = Settings->bSubsteppingAsync;
			Settings->bTickPhysicsAsync = true;
			Settings->AsyncFixedTimeStepSize = 0.005f;
			Settings->bSubstepping = false;
			Settings->bSubsteppingAsync = false;
		}

		~FAsyncPhysicsGuard()
		{
			Settings->bTickPhysicsAsync = bOldTickAsync;
			Settings->AsyncFixedTimeStepSize = OldAsyncDt;
			Settings->bSubstepping = bOldSubstepping;
			Settings->bSubsteppingAsync = bOldSubsteppingAsync;
		}
	};

	FAsyncPhysicsGuard PhysicsGuard;
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	if (!TestNotNull(TEXT("async unregister preview world"), World))
	{
		return false;
	}

	FCartPoleFixture Fix0;
	FCartPoleFixture Fix1;
	FString Error;
	if (!SpawnCartPoleFixture(*World, FVector(0.0, 0.0, 200.0), Fix0, Error)
		|| !SpawnCartPoleFixture(*World, FVector(400.0, 0.0, 200.0), Fix1, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLSlotCollisionPlan Plan;
	FUERLPhysicsModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix0, Fix1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	auto* Solver = World->GetPhysicsScene() ? World->GetPhysicsScene()->GetSolver() : nullptr;
	if (!TestTrue(TEXT("test solver uses async physics"), Solver && Solver->IsUsingAsyncResults())
		|| !TestTrue(TEXT("CartPole exposes a revolute drive"), AddPoleDrive(Model)))
	{
		return false;
	}
	TUniquePtr<IUERLPhysicsBackend> Backend = CreateUERLChaosPhysicsBackend(World);
	if (!TestTrue(TEXT("async unregister BindSlots succeeds"), Backend->BindSlots(Model, Bindings, Error)))
	{
		AddError(Error);
		return false;
	}

	FUERLPhysicsControl Control;
	Control.NumSlots = 2;
	Control.TargetsPerSlot = 1;
	Control.JointTargets = { 0.35f, -0.35f };
	TestTrue(TEXT("async initial WriteControl succeeds"), Backend->WriteControl(Control, Error));

	for (int32 TickIdx = 0; TickIdx < 6; ++TickIdx)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;
	}

	Solver->WaitOnPendingTasks_External();
	TestTrue(TEXT("async slot 0 PT drive receives the positive command"), PoleDriveHasTarget(Fix0, Model, 0.35f));
	TestTrue(TEXT("async slot 1 PT drive receives the negative command"), PoleDriveHasTarget(Fix1, Model, -0.35f));

	Control.JointTargets = { -0.45f, 0.45f };
	TestTrue(TEXT("async queued WriteControl before immediate unregister succeeds"), Backend->WriteControl(Control, Error));
	Backend->UnbindSlots();
	if (Fix0.Owner)
	{
		Fix0.Owner->Destroy();
	}
	if (Fix1.Owner)
	{
		Fix1.Owner->Destroy();
	}

	for (int32 TickIdx = 0; TickIdx < 10; ++TickIdx)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;
	}
	TestTrue(TEXT("async post-unregister substeps exit cleanly"),
		AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	Solver->WaitOnPendingTasks_External();

	return true;
}

#endif
