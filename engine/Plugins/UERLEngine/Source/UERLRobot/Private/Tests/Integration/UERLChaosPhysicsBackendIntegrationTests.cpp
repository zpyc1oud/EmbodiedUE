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
#include "UERLBoundRobotBatch.h"
#include "UERLSkeletalMeshRobotRuntime.h"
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
		FUERLCompiledRobotModel& OutModel,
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
		OutModel = FUERLCompiledRobotModel();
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

	bool AddPoleDrive(FUERLCompiledRobotModel& Model)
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

	bool PoleDriveHasTarget(const FCartPoleFixture& Fix, const FUERLCompiledRobotModel& Model, float Target)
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

	const int32 OriginalCollisionGroup = 7;
	auto WithRigidParticle = [&](FBodyInstance* Body, bool bWrite, auto&& Callback) -> bool
	{
		FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
		FPhysScene* ScenePtr = Handle ? World->GetPhysicsScene() : nullptr;
		if (!ScenePtr)
		{
			return false;
		}
		bool bApplied = false;
		auto Dispatch = [&]()
		{
			Chaos::FGeometryParticle* Base = Handle->GetParticle_LowLevel();
			if (Chaos::FPBDRigidParticle* Particle = Base ? Base->CastToRigidParticle() : nullptr)
			{
				Callback(*Particle);
				bApplied = true;
			}
		};
		if (bWrite)
		{
			FPhysicsCommand::ExecuteWrite(ScenePtr, Dispatch);
		}
		else
		{
			FPhysicsCommand::ExecuteRead(ScenePtr, Dispatch);
		}
		return bApplied;
	};
	if (!TestTrue(TEXT("Set non-default original CollisionGroup on borrowed root body"),
		WithRigidParticle(RootBody, true, [&](Chaos::FPBDRigidParticle& Particle)
		{
			Particle.SetCollisionGroup(OriginalCollisionGroup);
		})))
	{
		return false;
	}

	FUERLSlotCollisionPlan Plan;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, true, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLBoundRobotBatch Batch(World);
	if (!TestTrue(TEXT("Bind succeeds on live world"), Batch.Bind(*World, Model, Bindings, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Freshly bound frame allocates 1 state slot"), Batch.LatestFrame().State.NumSlots, 1);
	TestEqual(TEXT("Freshly bound frame allocates 1 contact slot"), Batch.LatestFrame().Contacts.NumSlots, 1);

	int32 BoundCollisionGroup = INDEX_NONE;
	TestTrue(TEXT("Read bound CollisionGroup"),
		WithRigidParticle(RootBody, false, [&](const Chaos::FPBDRigidParticle& Particle)
		{
			BoundCollisionGroup = Particle.CollisionGroup();
		}));
	TestEqual(TEXT("Bind applies planned slot collision group"), BoundCollisionGroup, Plan.Profile(0).CollisionGroup());

	TestTrue(TEXT("Bind raises position iteration floor >= 32"), RootBody->GetPositionSolverIterationCount() >= 32);
	TestTrue(TEXT("Bind raises velocity iteration floor >= 8"), RootBody->GetVelocitySolverIterationCount() >= 8);
	TestEqual(TEXT("Bind preserves authored projection count 0"), RootBody->GetProjectionSolverIterationCount(), 0);

	if (!TestTrue(TEXT("CaptureState succeeds"), Batch.CaptureState({ 0 }, Error)))
	{
		AddError(Error);
		return false;
	}
	const FUERLPhysicsState& State = Batch.LatestFrame().State;
	TestEqual(TEXT("RootTransformValid is 1"), static_cast<int32>(State.RootTransformValid[0]), 1);
	const FVector RootPosM = State.BodyPosMeters[State.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Root position X is reported in SI metres"), FMath::IsNearlyEqual(RootPosM.X, 1.5, 0.25));

	FUERLSolverClockSnapshot ClockBefore;
	TestTrue(TEXT("ReadStepClock before stepping succeeds"), Batch.ReadStepClock(ClockBefore, Error));
	TestTrue(TEXT("Chaos test stepper advances Chaos solver"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.034f);
	++GFrameCounter;
	FUERLSolverClockSnapshot ClockAfter;
	TestTrue(TEXT("ReadStepClock after stepping succeeds"), Batch.ReadStepClock(ClockAfter, Error));
	TestTrue(TEXT("Solver clock advances after Chaos test stepper"),
		ClockAfter.Frame > ClockBefore.Frame && ClockAfter.SolverTime > ClockBefore.SolverTime);

	Batch.Unbind();
	TestEqual(TEXT("Unbind resets state slot buffer"), Batch.LatestFrame().State.NumSlots, 0);
	TestEqual(TEXT("Unbind resets contact slot buffer"), Batch.LatestFrame().Contacts.NumSlots, 0);
	TestEqual(TEXT("Unbind restores authored position iterations"), RootBody->GetPositionSolverIterationCount(), 12);
	TestEqual(TEXT("Unbind restores authored velocity iterations"), RootBody->GetVelocitySolverIterationCount(), 4);
	TestEqual(TEXT("Unbind restores authored projection iterations"), RootBody->GetProjectionSolverIterationCount(), 0);
	int32 RestoredCollisionGroup = INDEX_NONE;
	TestTrue(TEXT("Read restored CollisionGroup"),
		WithRigidParticle(RootBody, false, [&](const Chaos::FPBDRigidParticle& Particle)
		{
			RestoredCollisionGroup = Particle.CollisionGroup();
		}));
	TestEqual(TEXT("Unbind restores borrowed slot original collision group"), RestoredCollisionGroup, OriginalCollisionGroup);

	if (!TestTrue(TEXT("Re-bind succeeds for body lifetime guard check"), Batch.Bind(*World, Model, Bindings, Error)))
	{
		AddError(Error);
		return false;
	}
	Fix.Mesh->SetPhysicsAsset(Fix.Mesh->GetPhysicsAsset(), true);
	FBodyInstance* RebuiltRoot = Fix.Mesh->GetBodyInstance(FName(TEXT("pole")));
	if (!TestNotNull(TEXT("Rebuilt pole body exists after forced SetPhysicsAsset"), RebuiltRoot))
	{
		return false;
	}
	const int32 RebuiltGroup = 13;
	const float RebuiltMassScale = 2.5f;
	const uint8 RebuiltPosIters = 5;
	RebuiltRoot->MassScale = RebuiltMassScale;
	RebuiltRoot->UpdateMassProperties();
	RebuiltRoot->SetPositionSolverIterationCount(RebuiltPosIters);
	RebuiltRoot->SetOverrideIterationCounts(true);
	FPhysicsActorHandle RebuiltHandle = RebuiltRoot->GetPhysicsActorHandle();
	if (!TestNotNull(TEXT("Rebuilt pole handle exists after forced SetPhysicsAsset"), RebuiltHandle)
		|| !TestTrue(TEXT("Set CollisionGroup on rebuilt pole body"),
			WithRigidParticle(RebuiltRoot, true, [&](Chaos::FPBDRigidParticle& Particle)
			{
				Particle.SetCollisionGroup(RebuiltGroup);
			})))
	{
		return false;
	}
	RebuiltHandle->GetGameThreadAPI().SetSleepType(Chaos::ESleepType::MaterialSleep);
	Batch.Unbind();
	int32 LiveGroupAfterUnbind = INDEX_NONE;
	TestTrue(TEXT("Read rebuilt CollisionGroup after Unbind"),
		WithRigidParticle(RebuiltRoot, false, [&](const Chaos::FPBDRigidParticle& Particle)
		{
			LiveGroupAfterUnbind = Particle.CollisionGroup();
		}));
	TestEqual(TEXT("Stale lease release preserves rebuilt CollisionGroup"), LiveGroupAfterUnbind, RebuiltGroup);
	TestTrue(TEXT("Stale lease release preserves rebuilt MassScale"),
		FMath::IsNearlyEqual(RebuiltRoot->MassScale, RebuiltMassScale, 1.0e-5f));
	TestEqual(TEXT("Stale lease release preserves rebuilt PositionIterations"),
		RebuiltRoot->GetPositionSolverIterationCount(), static_cast<int32>(RebuiltPosIters));
	TestTrue(TEXT("Stale lease release preserves rebuilt SleepType"),
		RebuiltHandle->GetGameThreadAPI().SleepType() == Chaos::ESleepType::MaterialSleep);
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	Batch.CaptureState({ 0, 1 }, Error);
	const FVector Slot0Before = Batch.LatestFrame().State.BodyPosMeters[
		Batch.LatestFrame().State.BodyOffset(0, Model.RootBodyIndex)];

	FUERLSlotResetBatch BadBatch;
	FUERLSlotResetEntry GoodEntry;
	GoodEntry.SlotIndex = 0;
	GoodEntry.bResetOwnerTransform = true;
	GoodEntry.TargetOwnerWorld = FTransform(FVector(500.0, 0.0, 400.0));
	FUERLSlotResetEntry InvalidEntry;
	InvalidEntry.SlotIndex = 99;
	BadBatch.Entries = { GoodEntry, InvalidEntry };
	TestFalse(TEXT("ResetSlots rejects batch containing invalid slot index"), Batch.ResetSlots(BadBatch, Error));
	TestFalse(TEXT("ResetSlots failure populates OutError"), Error.IsEmpty());

	Batch.CaptureState({ 0 }, Error);
	const FVector Slot0AfterBad = Batch.LatestFrame().State.BodyPosMeters[
		Batch.LatestFrame().State.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Failed ResetSlots leaves Slot 0 unmutated"), Slot0AfterBad.Equals(Slot0Before, 1.0e-4));

	FUERLSlotResetBatch ValidBatch;
	GoodEntry.bResetComponentTransform = true;
	GoodEntry.TargetComponentWorld = FTransform(FVector(500.0, 0.0, 400.0));
	ValidBatch.Entries = { GoodEntry };
	TestTrue(TEXT("Valid ResetSlots succeeds"), Batch.ResetSlots(ValidBatch, Error));

	Batch.CaptureState({ 0 }, Error);
	const FVector Slot0AfterGood = Batch.LatestFrame().State.BodyPosMeters[
		Batch.LatestFrame().State.BodyOffset(0, Model.RootBodyIndex)];
	TestTrue(TEXT("Valid ResetSlots moves Slot 0 to X=5.0m"), FMath::IsNearlyEqual(Slot0AfterGood.X, 5.0, 0.25));

	TestTrue(TEXT("Step physics after reset"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;
	TestTrue(TEXT("CaptureState after solver advance succeeds"), Batch.CaptureState({ 0 }, Error));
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
	FUERLCompiledRobotModel Model;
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

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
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

	const int32 RootOff = Model.RootBodyIndex;
	StepAndTick();
	TestTrue(TEXT("First SampleContacts succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestEqual(TEXT("Root body grounded on WorldStatic floor via PT impulse"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 1);
	TestTrue(TEXT("Real PT contact produces positive upward net force"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].Z > 0.0);

	Batch.ClearContacts();
	TestEqual(TEXT("ClearContacts zeros bGroundSupported"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
	TestTrue(TEXT("ClearContacts zeros NetForceNewtons"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].IsNearlyZero());

	StepAndTick();
	TestTrue(TEXT("Second SampleContacts succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestEqual(TEXT("Second grounded step reports bGroundSupported=1"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 1);

	FUERLSlotResetBatch HoverBatch;
	FUERLSlotResetEntry HoverEntry;
	HoverEntry.SlotIndex = 0;
	HoverEntry.bResetOwnerTransform = true;
	HoverEntry.TargetOwnerWorld = FTransform(FVector(0.0, 0.0, 202.5));
	HoverEntry.bResetComponentTransform = true;
	HoverEntry.TargetComponentWorld = FTransform(FVector(0.0, 0.0, 202.5));
	HoverBatch.Entries = { HoverEntry };
	TestTrue(TEXT("ResetSlots hovers robot 2.5cm above floor"), Batch.ResetSlots(HoverBatch, Error));
	TestTrue(TEXT("SampleContacts while hovering succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestEqual(TEXT("Hovering 2.5cm above floor is NOT grounded"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
	TestTrue(TEXT("Hovering net force is zero"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].IsNearlyZero(1.0e-3));

	FUERLSlotResetBatch LiftBatch;
	FUERLSlotResetEntry LiftEntry;
	LiftEntry.SlotIndex = 0;
	LiftEntry.bResetOwnerTransform = true;
	LiftEntry.TargetOwnerWorld = FTransform(FVector(0.0, 0.0, 800.0));
	LiftEntry.bResetComponentTransform = true;
	LiftEntry.TargetComponentWorld = FTransform(FVector(0.0, 0.0, 800.0));
	LiftBatch.Entries = { LiftEntry };
	TestTrue(TEXT("ResetSlots lifts robot off ground"), Batch.ResetSlots(LiftBatch, Error));

	TestTrue(TEXT("SampleContacts in air succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestEqual(TEXT("Lifted robot is not grounded"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
	TestTrue(TEXT("Lifted robot net force is zero"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].IsNearlyZero(1.0e-3));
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, Floor, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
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
	TestTrue(TEXT("QueryBatchTerrain hits permitted WorldStatic floor"), Batch.QueryBatchTerrain(Req, Res, Error));
	TestEqual(TEXT("Terrain ray reports valid hit"), static_cast<int32>(Res.HitValid[0]), 1);
	TestTrue(TEXT("Terrain hit Z is near 0.0m"), FMath::IsNearlyEqual(Res.HitPointMeters[0].Z, 0.0, 0.02));

	Bindings[0].TerrainQueryActors.Reset();
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	Error.Reset();
	TestFalse(TEXT("SharedWorld TrainingOwned with no terrain owner rejects query"), Batch.QueryBatchTerrain(Req, Res, Error));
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("SetTorqueScales accepts valid DirtySlotIndices subset"),
		Batch.SetTorqueScales({ 1.0f, 0.0f }, { 0 }, Error));

	Error.Reset();
	TestFalse(TEXT("SetTorqueScales rejects out-of-range DirtySlotIndices"),
		Batch.SetTorqueScales({ 1.0f, 0.0f }, { 5 }, Error));
	TestFalse(TEXT("SetTorqueScales error populates OutError"), Error.IsEmpty());

	Model.Iterations.MinPositionIterations = 40;
	TestTrue(TEXT("UpdateModel updates solver floor in place"),
		Batch.UpdateModel(EUERLPhysicsModelFlags::Solver, Model, Error));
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("Full CaptureState succeeds"), Batch.CaptureState({ 0, 1 }, Error));
	const int32 RootOff1 = Batch.LatestFrame().State.BodyOffset(1, Model.RootBodyIndex);
	const FVector Slot1Initial = Batch.LatestFrame().State.BodyPosMeters[RootOff1];
	TestTrue(TEXT("Slot 1 initial X is +3.0m"), FMath::IsNearlyEqual(Slot1Initial.X, 3.0, 0.25));

	Slot1.Mesh->SetWorldLocation(FVector(900.0, 0.0, 200.0), false, nullptr, ETeleportType::TeleportPhysics);
	TestTrue(TEXT("Partial CaptureState({0}) succeeds"), Batch.CaptureState({ 0 }, Error));
	const FUERLPhysicsState& State = Batch.LatestFrame().State;
	const FVector Slot0After = State.BodyPosMeters[State.BodyOffset(0, Model.RootBodyIndex)];
	const FVector Slot1After = State.BodyPosMeters[RootOff1];
	TestTrue(TEXT("Slot 0 X is -3.0m"), FMath::IsNearlyEqual(Slot0After.X, -3.0, 0.25));
	TestTrue(TEXT("Slot 1 cached state preserved across partial capture of Slot 0"),
		Slot1After.Equals(Slot1Initial, 1.0e-6));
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, Floor, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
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
	TestTrue(TEXT("Live terrain owner hits floor"), Batch.QueryBatchTerrain(Req, Res, Error));
	TestEqual(TEXT("Live terrain ray hit is valid"), static_cast<int32>(Res.HitValid[0]), 1);

	Floor->Destroy();
	TestTrue(TEXT("Chaos test stepper stays safe on PT after terrain owner destruction"),
		AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;
	Error.Reset();
	TestFalse(TEXT("Destroyed terrain owner fails cleanly via weak pointer"),
		Batch.QueryBatchTerrain(Req, Res, Error));
	TestFalse(TEXT("Destroyed terrain error is populated"), Error.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLChaosBackendMeshVelocityTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.MeshOriginVelocityWithRotatingOffset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLChaosBackendMeshVelocityTest::RunTest(const FString& Parameters)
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
	FUERLCompiledRobotModel Model;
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
	Model.SlotRootCanonicalTransform[0] = FTransform(FQuat(FVector::UpVector, 0.4), FVector(41.0, -12.0, 7.0));
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error)) { AddError(Error); return false; }

	FBodyInstance* Body = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	if (!TestNotNull(TEXT("root exists"), Body)) { return false; }
	Body->SetLinearVelocity(FVector(100.0, -20.0, 30.0), false);
	Body->SetAngularVelocityInRadians(FVector(0.0, 0.0, 2.0), false);
	if (!Batch.CaptureState({ 0 }, Error)) { AddError(Error); return false; }
	const auto& State = Batch.LatestFrame().State;
	const int32 Root = State.BodyOffset(0, Model.RootBodyIndex);
	const FVector COMVelocity = Body->GetUnrealWorldVelocity() * 0.01;
	const FVector Offset = State.BodyPosMeters[Root] - Body->GetCOMPosition() * 0.01;
	const FVector Correction = FVector::CrossProduct(Body->GetUnrealWorldAngularVelocityInRadians(), Offset);
	TestTrue(TEXT("COM-only velocity is observably wrong"), Correction.Size() > 0.1);
	TestTrue(TEXT("velocity is evaluated at recovered mesh origin"),
		State.BodyLinVelMeters[Root].Equals(COMVelocity + Correction, 1.e-5));

	FUERLSlotResetBatch Reset;
	FUERLSlotResetEntry& Entry = Reset.Entries.AddDefaulted_GetRef();
	Entry.SlotIndex = 0;
	Entry.BodyLinVelMeters.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	Entry.BodyAngVelRad.Init(FVector::ZeroVector, Model.BodiesPerSlot);
	for (const FName Name : Model.BodyNames)
	{
		Entry.BodyWorldTransforms.Add(Fix.Mesh->GetBodyInstance(Name)->GetUnrealWorldTransform());
	}
	const FVector MeshVelocity(-0.5, 0.3, 0.1);
	const FVector Omega(1.0, -1.0, 2.0);
	const FTransform RootTM = Entry.BodyWorldTransforms[Model.RootBodyIndex];
	const FVector MeshOrigin = RecoverGenericRobotRootWorld(Model.SlotRootCanonicalTransform[0], RootTM).GetLocation();
	Entry.BodyLinVelMeters[Model.RootBodyIndex] = MeshVelocity
		+ FVector::CrossProduct(Omega, RootTM.GetLocation() - MeshOrigin) * 0.01;
	Entry.BodyAngVelRad[Model.RootBodyIndex] = Omega;
	if (!Batch.ResetSlots(Reset, Error) || !Batch.CaptureState({ 0 }, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("reset converts origin velocity to COM and back"),
		Batch.LatestFrame().State.BodyLinVelMeters[Root].Equals(MeshVelocity, 1.e-5));
	Batch.Unbind();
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
	FUERLCompiledRobotModel Model;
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
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	Error.Reset();
	TestFalse(TEXT("ApplyRootDeltaVelocity rejects mismatched array sizes"),
		Batch.ApplyRootDeltaVelocity({ 0 }, {}, Error));
	TestFalse(TEXT("ApplyRootDeltaVelocity error is populated"), Error.IsEmpty());

	TestTrue(TEXT("CaptureState before impulse succeeds"), Batch.CaptureState({ 0 }, Error));
	const int32 RootOff = Batch.LatestFrame().State.BodyOffset(0, Model.RootBodyIndex);
	const FVector VelBefore = Batch.LatestFrame().State.BodyLinVelMeters[RootOff];

	const FVector PosDeltaMps(2.5, 0.0, 0.0);
	TestTrue(TEXT("Positive ApplyRootDeltaVelocity succeeds"),
		Batch.ApplyRootDeltaVelocity({ 0 }, { PosDeltaMps }, Error));
	TestTrue(TEXT("Chaos test stepper advances after positive impulse"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	TestTrue(TEXT("CaptureState after positive impulse succeeds"), Batch.CaptureState({ 0 }, Error));
	const FVector VelAfterPos = Batch.LatestFrame().State.BodyLinVelMeters[RootOff];
	TestTrue(TEXT("Root linear velocity X increases by positive impulse"),
		(VelAfterPos.X - VelBefore.X) > 1.0);

	const FVector NegDeltaMps(-5.0, 0.0, 0.0);
	TestTrue(TEXT("Negative ApplyRootDeltaVelocity succeeds"),
		Batch.ApplyRootDeltaVelocity({ 0 }, { NegDeltaMps }, Error));
	TestTrue(TEXT("Chaos test stepper advances after negative impulse"), AdvanceUERLTestWorldChaosSubsteps(World, 1, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	TestTrue(TEXT("CaptureState after negative impulse succeeds"), Batch.CaptureState({ 0 }, Error));
	const FVector VelAfterNeg = Batch.LatestFrame().State.BodyLinVelMeters[RootOff];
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fix }, Plan, nullptr, false, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("First SetSlotFriction succeeds"),
		Batch.SetSlotFriction({ 0 }, { 0.85f }, { 0.45f }, Error));
	FBodyInstance* RootBody = Fix.Mesh->GetBodyInstance(Model.BodyNames[Model.RootBodyIndex]);
	UPhysicalMaterial* FirstMat = RootBody ? RootBody->GetSimplePhysicalMaterial() : nullptr;
	if (!TestNotNull(TEXT("First SetSlotFriction assigns physical material"), FirstMat))
	{
		return false;
	}
	TestTrue(TEXT("First static friction matches 0.85"), FMath::IsNearlyEqual(FirstMat->StaticFriction, 0.85f, 1.0e-4f));
	TestTrue(TEXT("First dynamic friction matches 0.45"), FMath::IsNearlyEqual(FirstMat->Friction, 0.45f, 1.0e-4f));

	TestTrue(TEXT("Second SetSlotFriction succeeds"),
		Batch.SetSlotFriction({ 0 }, { 1.35f }, { 0.65f }, Error));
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
	FUERLCompiledRobotModel Model;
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
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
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
		Batch.ApplyRootDeltaVelocity({ 0 }, { FVector(4.0, 0.0, 0.0) }, Error));
	TestTrue(TEXT("Chaos test stepper moves robot"), AdvanceUERLTestWorldChaosSubsteps(World, 4, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.02f);
	++GFrameCounter;

	TestTrue(TEXT("CaptureState after perturbation succeeds"), Batch.CaptureState({ 0 }, Error));
	const int32 RootOff = Batch.LatestFrame().State.BodyOffset(0, Model.RootBodyIndex);
	const FVector PerturbedVel = Batch.LatestFrame().State.BodyLinVelMeters[RootOff];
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
		Batch.ResetSlots(ResetBatch, Error));

	TestTrue(TEXT("CaptureState after reset succeeds"), Batch.CaptureState({ 0 }, Error));
	const FVector ResetPos = Batch.LatestFrame().State.BodyPosMeters[RootOff];
	const FVector ResetLinVel = Batch.LatestFrame().State.BodyLinVelMeters[RootOff];
	const FVector ResetAngVel = Batch.LatestFrame().State.BodyAngVelRad[RootOff];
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
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(2, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Slot0, Slot1 }, Plan, nullptr, true, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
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

	TestTrue(TEXT("UpdateModel(Mass) applies per-slot mass and COM overrides"),
		Batch.UpdateModel(EUERLPhysicsModelFlags::Mass, Model, Error));
	TestTrue(TEXT("Slot 0 pole mass roughly doubles"),
		FMath::IsNearlyEqual(Pole0->GetBodyMass(), OrigMass0 * 2.0f, OrigMass0 * 0.1f));
	TestTrue(TEXT("Slot 1 pole mass roughly halves"),
		FMath::IsNearlyEqual(Pole1->GetBodyMass(), OrigMass0 * 0.5f, OrigMass0 * 0.1f));
	TestTrue(TEXT("Slot 0 pole COM nudge converted to cm"),
		Pole0->COMNudge.Equals(FVector(5.0, 0.0, 0.0), 1.0e-3));

	TestTrue(TEXT("SetSlotFriction with restitution succeeds"),
		Batch.SetSlotFriction({ 0 }, { 0.9f }, { 0.45f }, Error, { 0.35f }));
	UPhysicalMaterial* Mat0 = Pole0->GetSimplePhysicalMaterial();
	TestTrue(TEXT("Slot 0 restitution matches 0.35"),
		Mat0 && FMath::IsNearlyEqual(Mat0->Restitution, 0.35f, 1.0e-4f));

	Batch.Unbind();
	TestTrue(TEXT("Unbind restores authored MassScale"),
		FMath::IsNearlyEqual(Pole0->MassScale, OrigScale0, 1.0e-4f));
	TestTrue(TEXT("Unbind restores authored COMNudge"),
		Pole0->COMNudge.Equals(OrigCom0, 1.0e-3));
	TestEqual(TEXT("Unbind restores authored PhysMaterialOverride"),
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
	FUERLCompiledRobotModel Model;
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

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("WriteTargets publishes targets"), Batch.WriteTargets({ 0.5f, 0.5f }, {}, Error));
	TestTrue(TEXT("Chaos test stepper advances Chaos solver"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	TestTrue(TEXT("CaptureState succeeds"), Batch.CaptureState({ 0, 1 }, Error));
	const FUERLPhysicsState& State = Batch.LatestFrame().State;
	const float Torque0 = State.JointAppliedTorque[State.JointOffset(0, 0)];
	const float Torque1 = State.JointAppliedTorque[State.JointOffset(1, 0)];
	TestTrue(TEXT("Slot 0 applied joint effort is non-zero"), FMath::Abs(Torque0) > 1.0f);
	TestTrue(TEXT("Slot 1 applied joint effort is non-zero"), FMath::Abs(Torque1) > 0.1f);
	TestTrue(TEXT("Higher per-slot stiffness produces larger applied effort"),
		FMath::Abs(Torque0) > FMath::Abs(Torque1) * 1.5f);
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
	FUERLCompiledRobotModel Model;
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

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("Chaos test stepper establishes ground contact"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	const int32 RootOff = Model.RootBodyIndex;
	TestTrue(TEXT("SampleContacts on permitted floor succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestEqual(TEXT("Permitted floor sets bGroundSupported=1"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 1);
	TestTrue(TEXT("Permitted floor supplies upward NetForce Z > 0"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].Z > 0.0);

	Bindings[0].TerrainQueryActors.Reset();
	Bindings[0].TerrainQueryPurpose = EUERLTerrainQueryPurpose::ExplicitBinding;
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Chaos test stepper establishes obstacle contact"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	TestTrue(TEXT("SampleContacts on unpermitted obstacle succeeds"), Batch.SampleContacts({ 0 }, 0.005, Error));
	TestTrue(TEXT("Unpermitted obstacle still carries physical NetForce Z > 0"),
		Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].Z > 0.0);
	TestEqual(TEXT("Unpermitted obstacle sets bGroundSupported=0"),
		static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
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
		FUERLCompiledRobotModel Model;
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

		FUERLBoundRobotBatch Batch(World);
		if (!Batch.Bind(*World, Model, Bindings, Error))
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

		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(TEXT("SampleContacts after airborne final step succeeds"),
			Batch.SampleContacts({ 0 }, 0.005, Error));
		TestEqual(TEXT("Final airborne step clears bGroundSupported"),
			static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
		TestTrue(TEXT("Final airborne step has zero NetForceNewtons (no cross-step sum)"),
			Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].IsNearlyZero(1.0e-3));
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
		FUERLCompiledRobotModel Model;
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

		FUERLBoundRobotBatch Batch(World);
		if (!Batch.Bind(*World, Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}

		TestTrue(TEXT("Apply +X velocity into ground wall"),
			Batch.ApplyRootDeltaVelocity({ 0 }, { FVector(2.0, 0.0, 0.0) }, Error));
		TestTrue(TEXT("Step physics against wall + obstacle floor"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
		++GFrameCounter;

		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(TEXT("SampleContacts for wall + obstacle floor succeeds"),
			Batch.SampleContacts({ 0 }, 0.005, Error));
		TestTrue(TEXT("Obstacle floor supplies upward NetForce Z > 0"),
			Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].Z > 0.1);
		TestEqual(TEXT("Wall + non-ground upward lift must NOT report bGroundSupported=1"),
			static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), 0);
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
	FUERLCompiledRobotModel Model;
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

	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("Apply distinct root velocities"),
		Batch.ApplyRootDeltaVelocity({ 0, 1, 2 }, { FVector(1.0, 0.0, 0.0), FVector(0.0, 1.5, 0.0), FVector(-1.0, 0.0, 0.0) }, Error));
	TestTrue(TEXT("Step 3 slots"), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
	++GFrameCounter;

	TestTrue(TEXT("Read state before middle-slot reset"), Batch.CaptureState({ 0, 1, 2 }, Error));
	const FUERLPhysicsState BeforeReset = Batch.LatestFrame().State;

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
	TestTrue(TEXT("ResetSlots on middle slot 1 succeeds"), Batch.ResetSlots(MidBatch, Error));

	TestTrue(TEXT("Read state after middle-slot reset"), Batch.CaptureState({ 0, 1, 2 }, Error));
	const FUERLPhysicsState& AfterMid = Batch.LatestFrame().State;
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
		Batch.ResetSlots(BadBatch, BadError));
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
		FUERLCompiledRobotModel Model;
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

		FUERLBoundRobotBatch Batch(World);
		if (!Batch.Bind(*World, Model, Bindings, Error))
		{
			AddError(Error);
			return false;
		}
		TestTrue(FString::Printf(TEXT("%s: Chaos test stepper succeeds"), Label), AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;

		const int32 RootOff = Model.RootBodyIndex;
		TestTrue(FString::Printf(TEXT("%s: SampleContacts succeeds"), Label),
			Batch.SampleContacts({ 0 }, 0.005, Error));
		TestTrue(FString::Printf(TEXT("%s: floor carries positive upward load"), Label),
			Batch.LatestFrame().Contacts.NetForceNewtons[RootOff].Z > 0.0);
		TestEqual(FString::Printf(TEXT("%s: bGroundSupported matches authorization"), Label),
			static_cast<int32>(Batch.LatestFrame().Contacts.bGroundSupported[RootOff]), bExpectSupported ? 1 : 0);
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
	FUERLCompiledRobotModel Model;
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
	FUERLBoundRobotBatch Batch(World);
	if (!Batch.Bind(*World, Model, Bindings, Error) || !Batch.WriteTargets({ 0.35f, -0.35f }, {}, Error))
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
		Batch.IsLiveBindingValid());

	FString WriteErr;
	TestFalse(TEXT("WriteTargets rejects stale slot 1 across batch before CaptureState"),
		Batch.WriteTargets({ -0.45f, 0.45f }, {}, WriteErr));
	TestFalse(TEXT("SetTorqueScales stale-binding error is non-empty"), WriteErr.IsEmpty());

	TestTrue(TEXT("WriteTargets on healthy slot 0 still succeeds"),
		Batch.WriteTargets({ -0.45f, 0.45f }, { 0 }, Error));
	TestTrue(TEXT("SetTorqueScales targeting only healthy slot 0 still succeeds"),
		Batch.SetTorqueScales({ 0.25f, 0.25f }, { 0 }, Error));

	FString ReadErr;
	TestFalse(TEXT("CaptureState rejects slot 1 with stale binding after forced PhysicsAsset reinit"),
		Batch.CaptureState({ 1 }, ReadErr));
	TestFalse(TEXT("CaptureState stale-binding error is non-empty"), ReadErr.IsEmpty());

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
		Batch.ResetSlots(MetaResetBatch, MetaResetErr));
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
		Batch.ResetSlots(BodyResetBatch, BodyResetErr));
	TestFalse(TEXT("Body-override ResetSlots populates stale-binding error"), BodyResetErr.IsEmpty());

	TestTrue(TEXT("Chaos test stepper after slot 1 forced reinit exits safely without UAF"),
		AdvanceUERLTestWorldChaosSubsteps(World, 2, 0.005, Error));
	World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
	++GFrameCounter;

	TestTrue(TEXT("slot 0 PT drive receives the new target after slot 1 rebuild"),
		PoleDriveHasTarget(Fixes[0], Model, -0.45f));
	TestTrue(TEXT("Untouched slot 0 CaptureState still succeeds"),
		Batch.CaptureState({ 0 }, Error));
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
	FUERLCompiledRobotModel Model;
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

	FUERLBoundRobotBatch Batch(World);
	FString BindError;
	TestFalse(TEXT("Bind rejects slot 1 constraint Frame1 mismatch"),
		Batch.Bind(*World, Model, Bindings, BindError));
	TestTrue(TEXT("Bind reports the slot 1 reference frame mismatch"),
		BindError.Contains(TEXT("reference frame mismatch on Slot 1")));
	TestEqual(TEXT("failed Bind preserves slot 0 collision group"), Particle->CollisionGroup(), OriginalGroup);
	TestTrue(TEXT("failed Bind preserves slot 0 sleep type"), Handle->GetGameThreadAPI().SleepType() == OriginalSleep);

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
	FUERLCompiledRobotModel Model;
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
	FUERLBoundRobotBatch Batch(World);
	if (!TestTrue(TEXT("async unregister Bind succeeds"), Batch.Bind(*World, Model, Bindings, Error)))
	{
		AddError(Error);
		return false;
	}

	TestTrue(TEXT("async initial SetTorqueScales succeeds"), Batch.SetTorqueScales({ 0.8f, 0.8f }, {}, Error));
	TestTrue(TEXT("async initial WriteTargets succeeds"), Batch.WriteTargets({ 0.35f, -0.35f }, {}, Error));

	for (int32 TickIdx = 0; TickIdx < 6; ++TickIdx)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;
	}

	Solver->WaitOnPendingTasks_External();
	TestTrue(TEXT("async slot 0 PT drive receives the positive command"), PoleDriveHasTarget(Fix0, Model, 0.35f));
	TestTrue(TEXT("async slot 1 PT drive receives the negative command"), PoleDriveHasTarget(Fix1, Model, -0.35f));
	TestTrue(TEXT("async queued WriteTargets before immediate Unbind succeeds"),
		Batch.WriteTargets({ -0.45f, 0.45f }, {}, Error));
	Batch.Unbind();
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLNativeDriveReconfigurationRejectsLayoutChangeTest,
	"UERL.Integration.Robot.ChaosPhysicsBackend.RejectedLayoutChangePreservesLiveNativeDrive",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLNativeDriveReconfigurationRejectsLayoutChangeTest::RunTest(const FString&)
{
	TUniquePtr<FPreviewScene> Scene = MakeBackendPreviewScene();
	UWorld* World = Scene->GetWorld();
	FCartPoleFixture Fixture;
	FString Error;
	if (!TestNotNull(TEXT("world"), World)
		|| !TestTrue(TEXT("spawn CartPole"), SpawnCartPoleFixture(*World, FVector(0, 0, 200), Fixture, Error)))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotCollisionPlan Plan;
	FUERLCompiledRobotModel Model;
	TArray<FUERLSlotRuntimeBinding> Bindings;
	if (!Plan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error)
		|| !BuildCartPoleModelAndBindings({ Fixture }, Plan, nullptr, true, Model, Bindings, Error)
		|| !TestTrue(TEXT("CartPole provides a revolute actuator"), AddPoleDrive(Model)))
	{
		AddError(Error);
		return false;
	}
	const FUERLActuatorConfig& Drive = Model.Actuators[0];
	FUERLSkeletalMeshRobotRuntimeConfig Config;
	Config.AssetPath = CartPoleMeshAsset;
	Config.bClaimAuthoredActor = true;
	Config.ClaimedMesh = Fixture.Mesh;
	Config.Actuators.Add({ Drive.JointName, Drive.TargetMode, Drive.Unit, Drive.Coordinate, UERLJointAxis(Drive.Coordinate),
		Drive.Stiffness, Drive.Damping, Drive.EffortLimit, 0.15 });
	Config.Observations.Add({ EUERLObservationType::JointPosition, Drive.JointName });
	FUERLSkeletalMeshRobotRuntime Runtime;
	if (!TestTrue(TEXT("live native drive starts"), Runtime.Initialize(*World, Config, Error))
		|| !TestTrue(TEXT("send an original nonzero target"), Runtime.ApplyActuatorTargets({ 0.35f }, Error)))
	{
		AddError(Error);
		return false;
	}

	const auto TickWorld = [&]()
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	};
	TickWorld();
	if (!TestTrue(TEXT("native PD applies the original target"), PoleDriveHasTarget(Fixture, Model, 0.35f)))
	{
		return false;
	}
	FUERLSkeletalMeshRobotRuntimeConfig Candidate = Config;
	Candidate.Actuators[0].Stiffness = 0.0;
	Candidate.Actuators[0].TargetMode = TEXT("effort");
	Candidate.Actuators[0].Unit = TEXT("N*m");
	TestFalse(TEXT("in-place reconfiguration rejects position to effort"), Runtime.ReconfigureInPlace(Candidate, Error));
	TickWorld();
	TestTrue(TEXT("original angular target survives until the next policy action"), PoleDriveHasTarget(Fixture, Model, 0.35f));
	TestTrue(TEXT("original policy can still command a new angle"), Runtime.ApplyActuatorTargets({ -0.2f }, Error));
	TickWorld();
	TestTrue(TEXT("the retained native drive accepts the next target"), PoleDriveHasTarget(Fixture, Model, -0.2f));

	TestTrue(TEXT("torque scale zero remains effective"), Runtime.SetTorqueScale(0.0f, Error));
	TickWorld();
	const FConstraintInstance* Constraint = Fixture.Mesh->FindConstraintInstance(Drive.JointName);
	if (!TestNotNull(TEXT("original native constraint still exists"), Constraint))
	{
		return false;
	}
	const FPhysicsConstraintHandle& Ref = Constraint->GetPhysicsConstraintRef();
	const auto* Proxy = Ref.IsValid() && Ref.Constraint->IsType(Chaos::EConstraintType::JointConstraintType)
		? static_cast<Chaos::FJointConstraint*>(Ref.Constraint)->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
	const auto* SolverJoint = Proxy ? Proxy->GetHandle() : nullptr;
	if (TestNotNull(TEXT("solver joint still exists"), SolverJoint))
	{
		const auto& Settings = SolverJoint->GetSettings();
		TestFalse(TEXT("no position drive remains on Twist after torque-off"), Settings.bAngularTwistPositionDriveEnabled);
		TestFalse(TEXT("no position drive remains on Swing after torque-off"), Settings.bAngularSwingPositionDriveEnabled);
	}
	return true;
}

#endif
