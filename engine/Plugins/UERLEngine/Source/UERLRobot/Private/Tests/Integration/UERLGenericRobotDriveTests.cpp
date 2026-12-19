#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"

#include "Chaos/RigidParticles.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PreviewScene.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"

#include "UERLBatchBinding.h"
#include "UERLGenericRobotCommandApplier.h"
#include "UERLGenericRobotKinematics.h"
#include "UERLGenericRobotProvider.h"
#include "UERLRegistry.h"
#include "UERLSkeletalMeshRobotRuntime.h"
#include "UERLSlotCollisionPlan.h"

#include "UERLGenericRobotTestFixtures.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyGroundSamplingTest,
	"UERL.Integration.Policy.Ground.AC_UE_INT_POLICY_GROUND_001_005.RootRelativeCaching",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyGroundSamplingTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotTestsPrivate;
	TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FString Error;
	FUERLProviderConfig Input;
	Input.AssetPath = CartPoleRobotAsset;
	FUERLProviderConfig Effective;
	if (!Factory->ValidateConfig(Input, Effective, Error))
	{
		AddError(Error);
		return false;
	}
	const FUERLRobotTopology& ReflectedTopology = Factory->Describe().Topology;
	const int32 CartJointIndex = ReflectedTopology.Joints.IndexOfByPredicate(
		[](const FUERLJointTopology& Joint)
		{
			return Joint.CoordinateType == EUERLJointCoordinateType::Prismatic;
		});
	TestTrue(TEXT("ground test exposes a scalar prismatic actuator"), CartJointIndex != INDEX_NONE);
	if (CartJointIndex == INDEX_NONE)
	{
		return false;
	}
	const FUERLJointTopology& CartJoint = ReflectedTopology.Joints[CartJointIndex];
	Input.Actuators.Add(FUERLActuatorConfig{
		0, CartJointIndex, CartJoint.Name, TEXT("prismatic"), TEXT("linear_x"), TEXT("N"), TEXT("effort"),
		0.0, 1.0, 100.0, 0.0 });
	if (!Factory->ValidateConfig(Input, Effective, Error))
	{
		AddError(Error);
		return false;
	}
	const FUERLRobotDescriptor& Descriptor = Factory->Describe();
	const FUERLRobotTopology& Topology = Descriptor.Topology;
	const FUERLFieldDescriptor* TerrainField = Descriptor.StateFields.FindByPredicate(
		[&Topology](const FUERLFieldDescriptor& Field)
		{
			return Field.Observation.Type == EUERLObservationType::TerrainHeight
				&& Field.Observation.BodyIndex == Topology.RootBodyIndex;
		});
	const FUERLFieldDescriptor* RootClearanceField = Descriptor.StateFields.FindByPredicate(
		[&Topology](const FUERLFieldDescriptor& Field)
		{
			return Field.Observation.Type == EUERLObservationType::GroundClearance
				&& Field.Observation.BodyIndex == Topology.RootBodyIndex;
		});
	const int32 CartBodyIndex = Topology.BodyNames.IndexOfByKey(FName(TEXT("cart")));
	const FUERLFieldDescriptor* CartClearanceField = Descriptor.StateFields.FindByPredicate(
		[CartBodyIndex](const FUERLFieldDescriptor& Field)
		{
			return CartBodyIndex != INDEX_NONE
				&& Field.Observation.Type == EUERLObservationType::GroundClearance
				&& Field.Observation.BodyIndex == CartBodyIndex;
		});
	const FUERLFieldDescriptor* RootPoseField = Descriptor.StateFields.FindByPredicate(
		[&Topology](const FUERLFieldDescriptor& Field)
		{
			return Field.Observation.Type == EUERLObservationType::BodyPose
				&& Field.Observation.BodyIndex == Topology.RootBodyIndex;
		});
	TestNotNull(TEXT("ground test publishes root terrain height"), TerrainField);
	TestNotNull(TEXT("ground test publishes root clearance"), RootClearanceField);
	TestNotNull(TEXT("ground test publishes cart clearance"), CartClearanceField);
	TestNotNull(TEXT("ground test publishes root pose"), RootPoseField);
	if (!TerrainField || !RootClearanceField || !CartClearanceField || !RootPoseField)
	{
		return false;
	}

	const TArray<FUERLFieldDescriptor> SelectedStateFields = {
		*TerrainField, *RootClearanceField, *CartClearanceField, *RootPoseField };
	TUniquePtr<IUERLRobot> Robot = Factory->Create(Effective);
	TestTrue(TEXT("ground test prepares selected State plan"),
		Robot->PrepareState(SelectedStateFields, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}
	FUERLBatchSchema Schema;
	int32 StateColumn = 0;
	for (const FUERLFieldDescriptor& Field : SelectedStateFields)
	{
		Schema.StateFields.Add(FUERLBatchFieldBinding{ Field, StateColumn });
		StateColumn += Field.Width;
	}
	Schema.StateWidth = StateColumn;
	Schema.ActionFields.Add(FUERLBatchFieldBinding{ Descriptor.ActionFields[0], 0 });
	Schema.ActionWidth = Descriptor.ActionFields[0].Width;
	FUERLBatchBinding Binding;
	TestTrue(TEXT("ground test schema compiles with the provider action contract"),
		Binding.Compile(Schema, Descriptor.ActionFields, Descriptor.StateFields, Error));
	if (!Binding.IsCompiled())
	{
		AddError(Error);
		return false;
	}
	const FUERLBatchFieldBinding* TerrainBinding = Binding.FindState(TerrainField->Name);
	const FUERLBatchFieldBinding* RootClearanceBinding = Binding.FindState(RootClearanceField->Name);
	const FUERLBatchFieldBinding* CartClearanceBinding = Binding.FindState(CartClearanceField->Name);
	const FUERLBatchFieldBinding* RootPoseBinding = Binding.FindState(RootPoseField->Name);
	if (!TerrainBinding || !RootClearanceBinding || !CartClearanceBinding || !RootPoseBinding)
	{
		AddError(TEXT("ground test selected State bindings are incomplete"));
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld* World = PreviewScene->GetWorld();
	TestNotNull(TEXT("ground sampling world created"), World);
	if (!World)
	{
		return false;
	}

	const FVector TrainingOrigin(-1000.0, 0.0, 100.0);
	const FVector DeploymentOrigin(1000.0, 0.0, 100.0);
	AActor* TrainingBase = SpawnWorldStaticBox(*World, FVector(-1000.0, 0.0, -25.0), FVector(10.0, 10.0, 0.5));
	AActor* TrainingStep = SpawnWorldStaticBox(*World, FVector(-925.0, 0.0, 25.0), FVector(3.0, 10.0, 0.5));
	AActor* DeploymentBase = SpawnWorldStaticBox(*World, FVector(1000.0, 0.0, -25.0), FVector(10.0, 10.0, 0.5));
	AActor* DeploymentStep = SpawnWorldStaticBox(*World, FVector(1075.0, 0.0, 25.0), FVector(3.0, 10.0, 0.5));
	TestNotNull(TEXT("training base fixture created"), TrainingBase);
	TestNotNull(TEXT("training step fixture created"), TrainingStep);
	TestNotNull(TEXT("deployment base fixture created"), DeploymentBase);
	TestNotNull(TEXT("deployment step fixture created"), DeploymentStep);
	if (!TrainingBase || !TrainingStep || !DeploymentBase || !DeploymentStep)
	{
		return false;
	}

	FUERLSlotCollisionPlan CollisionPlan;
	TestTrue(TEXT("shared-world ground collision plan compiles"), CollisionPlan.Compile(
		2, EUERLEnvironmentCollisionScope::SharedWorld, Error));
	TArray<FUERLSlotContext> Slots;
	Slots.SetNum(2);
	Slots[0].SlotId = 0;
	Slots[0].Origin = TrainingOrigin;
	Slots[0].GroundHeight = TrainingOrigin.Z;
	Slots[0].GroundNormal = FVector::UpVector;
	Slots[0].TerrainQueryActors = { TrainingBase, TrainingStep };
	Slots[0].TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	Slots[0].CollisionProfile = CollisionPlan.Profile(0);
	Slots[1].SlotId = 1;
	Slots[1].Origin = DeploymentOrigin;
	Slots[1].GroundHeight = DeploymentOrigin.Z;
	Slots[1].GroundNormal = FVector(0.0, 1.0, 1.0).GetSafeNormal();
	Slots[1].TerrainQueryPurpose = EUERLTerrainQueryPurpose::DeploymentWorldStatic;
	Slots[1].CollisionProfile = CollisionPlan.Profile(1);
	TestTrue(TEXT("training and deployment Robots spawn into the shared World"),
		Robot->SpawnIntoSlots(*World, Slots, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	FUERLResetBatch InitialReset;
	for (const FUERLSlotContext& Slot : Slots)
	{
		FUERLResetRow& Row = InitialReset.Rows.AddDefaulted_GetRef();
		Row.SlotId = Slot.SlotId;
		Row.Origin = Slot.Origin;
		Row.GroundHeight = Slot.GroundHeight;
		Row.GroundNormal = Slot.GroundNormal;
	}
	TestTrue(TEXT("initial reset clears the two observation caches before sampling"),
		Robot->ResetSlots(InitialReset, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<float> StateData;
	StateData.SetNumZeroed(Schema.StateWidth * 2);
	FUERLNamedStateWriter Writer(Binding, { StateData.GetData(), 2, Schema.StateWidth });
	TestTrue(TEXT("training and deployment collect the initial terrain State"),
		Robot->TryCollectState({ 0, 1 }, Writer, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}
	const TArray<float> InitialState = StateData;
	bool bTerrainEqual = true;
	for (int32 Index = 0; Index < UERLTerrainHeightScanWidth; ++Index)
	{
		bTerrainEqual &= FMath::IsNearlyEqual(
			InitialState[TerrainBinding->Column + Index],
			InitialState[Schema.StateWidth + TerrainBinding->Column + Index],
			1.0e-4f);
	}
	TestTrue(TEXT("training and deployment emit the same root-relative 35-point scan"), bTerrainEqual);
	bool bDeploymentHasLowAndHighSamples = false;
	bool bDeploymentHasHighSample = false;
	bool bDeploymentHasLowSample = false;
	constexpr int32 StepSampleIndex = 12;
	for (int32 Index = 0; Index < UERLTerrainHeightScanWidth; ++Index)
	{
		const float Value = InitialState[Schema.StateWidth + TerrainBinding->Column + Index];
		bDeploymentHasHighSample |= Value > -0.75f;
		bDeploymentHasLowSample |= Value < -0.9f;
	}
	bDeploymentHasLowAndHighSamples = bDeploymentHasHighSample && bDeploymentHasLowSample;
	TestTrue(TEXT("the 35-point fixture observes a mixed-height step instead of all-zero terrain"),
		bDeploymentHasLowAndHighSamples);
	TestTrue(TEXT("deployment root pose preserves a non-horizontal world-up posture"),
		FMath::Abs(InitialState[Schema.StateWidth + RootPoseBinding->Column + 3]) > 1.0e-3f
			|| FMath::Abs(InitialState[Schema.StateWidth + RootPoseBinding->Column + 4]) > 1.0e-3f);

	TUniquePtr<IUERLRobot> FilteredRobot = Factory->Create(Effective);
	TestTrue(TEXT("training-filter Robot prepares the same State plan"),
		FilteredRobot->PrepareState(SelectedStateFields, Error));
	TArray<FUERLSlotContext> FilteredSlots;
	FilteredSlots.SetNum(1);
	FilteredSlots[0].SlotId = 0;
	FilteredSlots[0].Origin = TrainingOrigin;
	FilteredSlots[0].GroundHeight = TrainingOrigin.Z;
	FilteredSlots[0].GroundNormal = FVector::UpVector;
	FilteredSlots[0].TerrainQueryActors = { TrainingBase };
	FilteredSlots[0].TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	FilteredSlots[0].CollisionProfile = CollisionPlan.Profile(0);
	TestTrue(TEXT("training-filter Robot spawns"),
		FilteredRobot->SpawnIntoSlots(*World, FilteredSlots, Error));
	FUERLResetBatch FilteredReset;
	FilteredReset.Rows.Add(FUERLResetRow{ 0, 0, TrainingOrigin, TrainingOrigin.Z, FVector::UpVector, {} });
	TestTrue(TEXT("training-filter Robot resets"), FilteredRobot->ResetSlots(FilteredReset, Error));
	TArray<float> FilteredState;
	FilteredState.SetNumZeroed(Schema.StateWidth);
	FUERLNamedStateWriter FilteredWriter(Binding, { FilteredState.GetData(), 1, Schema.StateWidth });
	TestTrue(TEXT("training owner filter collects its owned base"),
		FilteredRobot->TryCollectState({ 0 }, FilteredWriter, Error));
	TestTrue(TEXT("training owner filter excludes an unowned WorldStatic step"),
		FilteredState[TerrainBinding->Column + StepSampleIndex]
			< InitialState[Schema.StateWidth + TerrainBinding->Column + StepSampleIndex] - 0.2f);
	FilteredRobot->DestroySlots();

	TUniquePtr<IUERLRobot> EmptyTrainingRobot = Factory->Create(Effective);
	TestTrue(TEXT("empty-owner training Robot prepares"),
		EmptyTrainingRobot->PrepareState(SelectedStateFields, Error));
	FilteredSlots[0].TerrainQueryActors.Reset();
	TestTrue(TEXT("empty-owner training Robot spawns"),
		EmptyTrainingRobot->SpawnIntoSlots(*World, FilteredSlots, Error));
	TestTrue(TEXT("empty-owner training Robot resets"), EmptyTrainingRobot->ResetSlots(FilteredReset, Error));
	FilteredState.SetNumZeroed(Schema.StateWidth);
	TestFalse(TEXT("empty training owner list fails instead of widening the query"),
		EmptyTrainingRobot->TryCollectState({ 0 }, FilteredWriter, Error));
	TestTrue(TEXT("empty training owner error is explicit"), Error.Contains(TEXT("no training terrain owner")));
	EmptyTrainingRobot->DestroySlots();

	USkeletalMeshComponent* DeploymentComponent = nullptr;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (USkeletalMeshComponent* Candidate = It->FindComponentByClass<USkeletalMeshComponent>())
		{
			if (Candidate->GetFName() == FName(TEXT("RobotSkeletalMesh"))
				&& Candidate->GetComponentLocation().X > 0.0)
			{
				DeploymentComponent = Candidate;
				break;
			}
		}
	}
	TestNotNull(TEXT("deployment Robot component is available for cache isolation"), DeploymentComponent);
	if (!DeploymentComponent)
	{
		Robot->DestroySlots();
		return false;
	}
	FBodyInstance* DeploymentCart = DeploymentComponent->GetBodyInstance(FName(TEXT("cart")));
	TestNotNull(TEXT("deployment cart body is available for cache isolation"), DeploymentCart);
	if (!DeploymentCart)
	{
		Robot->DestroySlots();
		return false;
	}
	const float InitialRootClearance = InitialState[Schema.StateWidth + RootClearanceBinding->Column];
	const float InitialCartClearance = InitialState[Schema.StateWidth + CartClearanceBinding->Column];
	DeploymentBase->Destroy();
	DeploymentStep->Destroy();
	FTransform RaisedCart = DeploymentCart->GetUnrealWorldTransform();
	RaisedCart.AddToTranslation(FVector(0.0, 0.0, 100.0));
	DeploymentCart->SetBodyTransform(RaisedCart, ETeleportType::TeleportPhysics, false);
	StateData.SetNumZeroed(Schema.StateWidth * 2);
	TestTrue(TEXT("lost ground uses the deployment cache and current body position"),
		Robot->TryCollectState({ 1 }, Writer, Error));
	const float CachedRootClearance = StateData[Schema.StateWidth + RootClearanceBinding->Column];
	const float ReprojectedCartClearance = StateData[Schema.StateWidth + CartClearanceBinding->Column];
	TestTrue(TEXT("root clearance cache stays tied to its own body"),
		FMath::IsNearlyEqual(CachedRootClearance, InitialRootClearance, 1.0e-3f));
	TestTrue(TEXT("cart clearance cache reprojects against the current cart body"),
		FMath::IsNearlyEqual(ReprojectedCartClearance, InitialCartClearance + 1.0f, 2.0e-2f));

	FUERLResetBatch NoGroundReset;
	NoGroundReset.Rows.Add(FUERLResetRow{ 1, 0, FVector(2000.0, 0.0, 100.0), 100.0, FVector::UpVector, {} });
	TestTrue(TEXT("deployment reset clears cached terrain hits"), Robot->ResetSlots(NoGroundReset, Error));
	StateData.SetNumZeroed(Schema.StateWidth * 2);
	TestFalse(TEXT("post-reset collection fails without an initial WorldStatic hit"),
		Robot->TryCollectState({ 1 }, Writer, Error));
	TestTrue(TEXT("missing initial hit returns a descriptive error"), Error.Contains(TEXT("initial hit")));

	Robot->DestroySlots();
	if (TrainingBase)
	{
		TrainingBase->Destroy();
	}
	if (TrainingStep)
	{
		TrainingStep->Destroy();
	}
	PreviewScene.Reset();
	AddInfo(TEXT(
		"[VERIFY] AC-UE-INT-POLICY-GROUND-001..005: root-relative 35-point terrain, explicit training/deployment filters, "
		"per-body cache reprojection, reset invalidation, and initial-hit errors"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotIdleDriveTargetTest,
	"UERL.Integration.Robot.GenericSkeletalMesh.AC_UE_E2E_ROBOT_CONTENT_004.IdleRobotFollowsNewDriveTargets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotIdleDriveTargetTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotTestsPrivate;
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld* World = PreviewScene->GetWorld();
	AActor* Ground = World ? SpawnGround(*World) : nullptr;
	TestNotNull(TEXT("idle-drive WorldStatic ground created"), Ground);
	if (!Ground)
	{
		return false;
	}

	FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
	Config.Observations.Add({ EUERLObservationType::JointPosition, FName(TEXT("thigh_rf")) });
	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	if (!Runtime.Initialize(*World, Config, Error))
	{
		AddError(FString::Printf(TEXT("PhantomX runtime initialization failed: %s"), *Error));
		return false;
	}
	USkeletalMeshComponent* Mesh = FindSpawnedRobotMesh(*World);
	TestNotNull(TEXT("spawned PhantomX mesh is available"), Mesh);
	if (!Mesh)
	{
		return false;
	}

	TArray<float> Targets;
	for (const FUERLSkeletalMeshRuntimeActuator& Actuator : Config.Actuators)
	{
		Targets.Add(static_cast<float>(Actuator.DefaultPosition));
	}
	constexpr float PhysicsDt = 0.005f;
	constexpr int32 ControlDecimation = 7;
	for (int32 Frame = 0; Frame < 800; ++Frame)
	{
		if (Frame % ControlDecimation == 0 && !Runtime.ApplyActuatorTargets(Targets, Error))
		{
			AddError(Error);
			return false;
		}
		World->Tick(ELevelTick::LEVELTICK_All, PhysicsDt);
		++GFrameCounter;
	}
	int32 SleepingBodies = 0;
	for (const FBodyInstance* Body : Mesh->Bodies)
	{
		SleepingBodies += Body && Body->IsValidBodyInstance() && !Body->IsInstanceAwake() ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("[VERIFY] idle PhantomX sleeping bodies=%d/%d after 4 s"), SleepingBodies, Mesh->Bodies.Num()));
	TestEqual(TEXT("an idle standing robot keeps every body awake"), SleepingBodies, 0);

	TArray<float> State;
	if (!Runtime.CollectState(State, Error) || State.Num() != 1)
	{
		AddError(Error);
		return false;
	}
	const float IdleThigh = State[0];
	for (int32 Index = 0; Index < Config.Actuators.Num(); ++Index)
	{
		if (Config.Actuators[Index].JointName.ToString().StartsWith(TEXT("thigh_")))
		{
			Targets[Index] += 0.5f;
		}
	}
	if (!Runtime.ApplyActuatorTargets(Targets, Error))
	{
		AddError(Error);
		return false;
	}
	for (int32 Frame = 0; Frame < 200; ++Frame)
	{
		World->Tick(ELevelTick::LEVELTICK_All, PhysicsDt);
		++GFrameCounter;
	}
	if (!Runtime.CollectState(State, Error) || State.Num() != 1)
	{
		AddError(Error);
		return false;
	}
	AddInfo(FString::Printf(TEXT("[VERIFY] thigh_rf idle=%.4f after new target=%.4f (target %.4f)"),
		IdleThigh, State[0], IdleThigh + 0.5f));
	TestTrue(TEXT("a changed drive target moves the idle joint toward it"), State[0] - IdleThigh > 0.2f);
	Runtime.Reset();

	AActor* ClaimHost = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(FVector(300.0, 0.0, 0.0)));
	USkeletalMeshComponent* AuthoredMesh = NewObject<USkeletalMeshComponent>(ClaimHost);
	AuthoredMesh->SetSkeletalMesh(LoadObject<USkeletalMesh>(nullptr, PhantomXRobotAsset));
	ClaimHost->SetRootComponent(AuthoredMesh);
	AuthoredMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	AuthoredMesh->RegisterComponent();
	AuthoredMesh->SetSimulatePhysics(true);
	if (!TestEqual(TEXT("authored claim fixture has all physical bodies before capture"), AuthoredMesh->Bodies.Num(), 19)
		|| !TestEqual(TEXT("authored claim fixture has all joints before capture"), AuthoredMesh->Constraints.Num(), 18))
	{
		return false;
	}
	auto CountBodiesWithSleepType = [AuthoredMesh](Chaos::ESleepType SleepType)
	{
		int32 Count = 0;
		for (FBodyInstance* Body : AuthoredMesh->Bodies)
		{
			const FPhysicsActorHandle Handle = Body ? Body->GetPhysicsActorHandle() : nullptr;
			Count += Handle && Handle->GetGameThreadAPI().SleepType() == SleepType ? 1 : 0;
		}
		return Count;
	};
	TArray<FIntVector> AuthoredIterations;
	TArray<bool> AuthoredIterationOverrides;
	for (int32 Index = 0; Index < AuthoredMesh->Bodies.Num(); ++Index)
	{
		FBodyInstance* Body = AuthoredMesh->Bodies[Index];
		if (!Body) { AddError(TEXT("missing authored iteration body")); return false; }
		Body->SetPositionSolverIterationCount(Index % 2 == 0 ? 16 : 48);
		Body->SetVelocitySolverIterationCount(Index % 2 == 0 ? 2 : 12);
		Body->SetProjectionSolverIterationCount(Index % 2);
		Body->SetOverrideIterationCounts(Index % 3 != 0);
		AuthoredIterations.Add(FIntVector(Body->PositionSolverIterationCount,
			Body->VelocitySolverIterationCount, Body->ProjectionSolverIterationCount));
		AuthoredIterationOverrides.Add(Body->GetPositionSolverIterationCount() >= 0);
	}
	TArray<bool> AuthoredProjection;
	for (int32 Index = 0; Index < AuthoredMesh->Constraints.Num(); ++Index)
	{
		FConstraintInstance* C = AuthoredMesh->Constraints[Index];
		if (!C) { AddError(TEXT("missing authored claim constraint")); return false; }
		if (Index % 2 == 0) { C->EnableProjection(); } else { C->DisableProjection(); }
		AuthoredProjection.Add(C->IsProjectionEnabled());
	}
	TWeakObjectPtr<UPhysicalMaterial> AuthoredMaterial = NewObject<UPhysicalMaterial>(GetTransientPackage());
	AuthoredMesh->SetPhysMaterialOverride(AuthoredMaterial.Get());
	FUERLSkeletalMeshRobotRuntimeConfig ClaimConfig = PhantomXRuntimeConfig(FVector(300.0, 0.0, -25.0));
	ClaimConfig.Observations = Config.Observations;
	ClaimConfig.bClaimAuthoredActor = true;
	ClaimConfig.ClaimedMesh = AuthoredMesh;
	if (!Runtime.Initialize(*World, ClaimConfig, Error))
	{
		AddError(FString::Printf(TEXT("claimed PhantomX runtime initialization failed: %s"), *Error));
		return false;
	}
	TestTrue(TEXT("claimed robot has physics bodies"), AuthoredMesh->Bodies.Num() > 0);
	for (const FConstraintInstance* C : AuthoredMesh->Constraints)
	{
		TestTrue(TEXT("claimed Robot disables position projection while controlled"), C && !C->IsProjectionEnabled());
	}
	for (int32 Index = 0; Index < AuthoredMesh->Bodies.Num(); ++Index)
	{
		const FBodyInstance* Body = AuthoredMesh->Bodies[Index];
		TestTrue(TEXT("claim enforces minimum solver accuracy"), Body
			&& Body->GetPositionSolverIterationCount() >= 32 && Body->GetVelocitySolverIterationCount() >= 8);
		if (Body && AuthoredIterationOverrides[Index])
		{
			TestEqual(TEXT("claim preserves larger authored position count"),
				Body->GetPositionSolverIterationCount(), FMath::Max(32, AuthoredIterations[Index].X));
			TestEqual(TEXT("claim preserves larger authored velocity count"),
				Body->GetVelocitySolverIterationCount(), FMath::Max(8, AuthoredIterations[Index].Y));
			TestEqual(TEXT("claim preserves authored projection count"),
				Body->GetProjectionSolverIterationCount(), AuthoredIterations[Index].Z);
		}
	}
	TestEqual(TEXT("claimed robot bodies never sleep while controlled"),
		CountBodiesWithSleepType(Chaos::ESleepType::NeverSleep), AuthoredMesh->Bodies.Num());
	AuthoredMesh->SetPhysMaterialOverride(NewObject<UPhysicalMaterial>(GetTransientPackage()));
	CollectGarbage(RF_NoFlags);
	TestTrue(TEXT("claimed original material survives garbage collection"), AuthoredMaterial.IsValid());
	Runtime.Reset();
	TestTrue(TEXT("claim release restores the original material after garbage collection"),
		AuthoredMaterial.IsValid() && AuthoredMesh->GetPhysicsMaterialOverride() == AuthoredMaterial.Get());
	for (int32 Index = 0; Index < AuthoredProjection.Num(); ++Index)
	{
		const FConstraintInstance* C = AuthoredMesh->GetConstraintInstanceByIndex(Index);
		TestTrue(TEXT("claim release restores each authored projection setting"),
			C && C->IsProjectionEnabled() == AuthoredProjection[Index]);
	}
	for (int32 Index = 0; Index < AuthoredMesh->Bodies.Num(); ++Index)
	{
		const FBodyInstance* Body = AuthoredMesh->Bodies[Index];
		TestTrue(TEXT("claim release restores authored iteration counts and override state"), Body
			&& Body->PositionSolverIterationCount == AuthoredIterations[Index].X
			&& Body->VelocitySolverIterationCount == AuthoredIterations[Index].Y
			&& Body->ProjectionSolverIterationCount == AuthoredIterations[Index].Z
			&& (Body->GetPositionSolverIterationCount() >= 0) == AuthoredIterationOverrides[Index]);
	}
	TestEqual(TEXT("release restores the authored material sleep type"),
		CountBodiesWithSleepType(Chaos::ESleepType::MaterialSleep), AuthoredMesh->Bodies.Num());

	PreviewScene.Reset();
	AddInfo(TEXT("[VERIFY] AC-UE-E2E-ROBOT-CONTENT-004: idle PhantomX stays awake, follows a changed drive target, and claim release restores sleep"));
	return true;
}

namespace UERLGenericRobotDriveTestsPrivate
{
	struct FFiveMillisecondPhysicsGuard
	{
		explicit FFiveMillisecondPhysicsGuard(bool bSubstepping = true)
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			OldTickAsync = Settings->bTickPhysicsAsync;
			OldSubstepping = Settings->bSubstepping;
			OldSubsteppingAsync = Settings->bSubsteppingAsync;
			OldSubstep = Settings->MaxSubstepDeltaTime;
			OldMaxSubsteps = Settings->MaxSubsteps;
			Settings->bTickPhysicsAsync = false;
			Settings->bSubstepping = bSubstepping;
			Settings->bSubsteppingAsync = false;
			Settings->MaxSubstepDeltaTime = 0.005f;
			Settings->MaxSubsteps = 7;
		}

		~FFiveMillisecondPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			Settings->bTickPhysicsAsync = OldTickAsync;
			Settings->bSubstepping = OldSubstepping;
			Settings->bSubsteppingAsync = OldSubsteppingAsync;
			Settings->MaxSubstepDeltaTime = OldSubstep;
			Settings->MaxSubsteps = OldMaxSubsteps;
		}

		bool OldTickAsync = false;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldSubstep = 0.0f;
		int32 OldMaxSubsteps = 0;
	};

	UStaticMeshComponent* AddTestCube(AActor& Owner, const FVector& Location, bool bSimulate)
	{
		UStaticMeshComponent* Cube = NewObject<UStaticMeshComponent>(&Owner);
		Cube->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		Cube->SetMobility(EComponentMobility::Movable);
		Cube->SetWorldLocation(Location);
		Cube->SetWorldScale3D(FVector(0.1));
		Cube->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Owner.AddInstanceComponent(Cube);
		Cube->RegisterComponent();
		Cube->SetEnableGravity(false);
		Cube->SetSimulatePhysics(bSimulate);
		return Cube;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotRevoluteDriveCoordinateTest,
	"UERL.Integration.Robot.GenericDrive.AC_UE_INT_ROBOT_DRIVE_001.RevoluteDriveEnablesTheUnlockedAxis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotRevoluteDriveCoordinateTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotDriveTestsPrivate;
	FFiveMillisecondPhysicsGuard Guard;
	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld* World = PreviewScene->GetWorld();

	struct FCase
	{
		EUERLJointCoordinate Coordinate;
		UStaticMeshComponent* Parent = nullptr;
		UStaticMeshComponent* Child = nullptr;
		UPhysicsConstraintComponent* Joint = nullptr;
	};
	TArray<FCase> Cases = {
		{ EUERLJointCoordinate::Twist },
		{ EUERLJointCoordinate::Swing1 },
		{ EUERLJointCoordinate::Swing2 },
	};
	for (int32 Index = 0; Index < Cases.Num(); ++Index)
	{
		FCase& Case = Cases[Index];
		const FVector Location(300.0 * Index, 0.0, 500.0);
		AActor* Owner = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(Location));
		Case.Parent = AddTestCube(*Owner, Location, false);
		Case.Child = AddTestCube(*Owner, Location, true);
		Case.Joint = NewObject<UPhysicsConstraintComponent>(Owner);
		Case.Joint->SetWorldLocation(Location);
		Case.Joint->SetLinearXLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
		Case.Joint->SetLinearYLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
		Case.Joint->SetLinearZLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
		Case.Joint->SetAngularTwistLimit(Case.Coordinate == EUERLJointCoordinate::Twist
			? EAngularConstraintMotion::ACM_Free : EAngularConstraintMotion::ACM_Locked, 0.0f);
		Case.Joint->SetAngularSwing1Limit(Case.Coordinate == EUERLJointCoordinate::Swing1
			? EAngularConstraintMotion::ACM_Free : EAngularConstraintMotion::ACM_Locked, 0.0f);
		Case.Joint->SetAngularSwing2Limit(Case.Coordinate == EUERLJointCoordinate::Swing2
			? EAngularConstraintMotion::ACM_Free : EAngularConstraintMotion::ACM_Locked, 0.0f);
		Owner->AddInstanceComponent(Case.Joint);
		Case.Joint->RegisterComponent();
		Case.Joint->SetConstrainedComponents(Case.Child, NAME_None, Case.Parent, NAME_None);
		Case.Child->SetEnableGravity(false);
		Case.Child->SetAngularDamping(0.0f);
		Case.Child->WakeAllRigidBodies();

		FUERLActuatorConfig Actuator;
		Actuator.CoordinateType = TEXT("revolute");
		Actuator.Coordinate = UERLJointCoordinateName(Case.Coordinate);
		Actuator.TargetMode = TEXT("position");
		Actuator.Stiffness = 25.0;
		Actuator.Damping = 0.5;
		Actuator.EffortLimit = 2.8;
		ConfigureGenericRobotRevoluteAngularDrive(Case.Joint->ConstraintInstance, Actuator);
		bool bTwistDrive = false;
		bool bSwingDrive = false;
		Case.Joint->ConstraintInstance.GetOrientationDriveTwistAndSwing(bTwistDrive, bSwingDrive);
		const bool bExpectTwist = Case.Coordinate == EUERLJointCoordinate::Twist;
		TestEqual(TEXT("twist position drive follows the joint coordinate"), bTwistDrive, bExpectTwist);
		TestEqual(TEXT("swing position drive follows the joint coordinate"), bSwingDrive, !bExpectTwist);
	}
	PreviewScene.Reset();
	AddInfo(TEXT("[VERIFY] AC-UE-INT-ROBOT-DRIVE-001: a revolute position drive enables twist or swing to match the unlocked coordinate"));
	return true;
}

namespace UERLGenericRobotDriveTestsPrivate
{
	TUniquePtr<FPreviewScene> MakePhysicsPreviewScene()
	{
		return MakeUnique<FPreviewScene>(
			FPreviewScene::ConstructionValues()
				.SetCreateDefaultLighting(false)
				.SetCreatePhysicsScene(true)
				.ShouldSimulatePhysics(true)
				.SetTransactional(false)
				.SetEditor(false));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotDeployedEffortSolverStepTest,
	"UERL.Integration.Robot.GenericSkeletalMesh.AC_UE_E2E_ROBOT_CONTENT_005.DeployedEffortActuatorMatchesTrainingPerSolverStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotDeployedEffortSolverStepTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;
	constexpr double CartDamping = 1.0;
	constexpr double CartEffortLimit = 100.0;
	constexpr float CartEffort = 20.0f;
	constexpr int32 SolverSteps = 9;
	const FVector Origin(0.0, 0.0, 200.0);

	TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FUERLProviderConfig Input;
	Input.AssetPath = CartPoleRobotAsset;
	FUERLProviderConfig Effective;
	FString Error;
	if (!Factory->ValidateConfig(Input, Effective, Error))
	{
		AddError(Error);
		return false;
	}
	const int32 CartJointIndex = Factory->Describe().Topology.Joints.IndexOfByPredicate(
		[](const FUERLJointTopology& Joint) { return Joint.CoordinateType == EUERLJointCoordinateType::Prismatic; });
	if (CartJointIndex == INDEX_NONE)
	{
		AddError(TEXT("CartPole has no prismatic cart joint"));
		return false;
	}
	const FName CartJointName = Factory->Describe().Topology.Joints[CartJointIndex].Name;
	Input.Actuators.Add(FUERLActuatorConfig{
		0, CartJointIndex, CartJointName, TEXT("prismatic"), TEXT("linear_x"), TEXT("N"), TEXT("effort"),
		0.0, CartDamping, CartEffortLimit, 0.0 });
	if (!Factory->ValidateConfig(Input, Effective, Error))
	{
		AddError(Error);
		return false;
	}
	const FUERLRobotDescriptor& Descriptor = Factory->Describe();
	TArray<FUERLFieldDescriptor> CartFields;
	for (const EUERLObservationType Type : { EUERLObservationType::JointPosition, EUERLObservationType::JointVelocity })
	{
		const FUERLFieldDescriptor* Field = Descriptor.StateFields.FindByPredicate(
			[CartJointIndex, Type](const FUERLFieldDescriptor& Candidate)
			{
				return Candidate.Observation.JointIndex == CartJointIndex && Candidate.Observation.Type == Type;
			});
		if (!Field)
		{
			AddError(TEXT("CartPole cart joint State is unavailable"));
			return false;
		}
		CartFields.Add(*Field);
	}
	FUERLBatchSchema Schema;
	Schema.ActionFields.Add(FUERLBatchFieldBinding{ Descriptor.ActionFields[0], 0 });
	Schema.ActionWidth = 1;
	Schema.StateFields.Add(FUERLBatchFieldBinding{ CartFields[0], 0 });
	Schema.StateFields.Add(FUERLBatchFieldBinding{ CartFields[1], 1 });
	Schema.StateWidth = 2;
	FUERLBatchBinding Binding;
	if (!Binding.Compile(Schema, Descriptor.ActionFields, Descriptor.StateFields, Error))
	{
		AddError(Error);
		return false;
	}

	float TrainingPosition = 0.0f;
	float TrainingVelocity = 0.0f;
	{
		FFiveMillisecondPhysicsGuard Lockstep(false);
		TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
		UWorld* World = PreviewScene->GetWorld();
		TUniquePtr<IUERLRobot> Robot = Factory->Create(Effective);
		FUERLSlotCollisionPlan CollisionPlan;
		TArray<FUERLSlotContext> Slots = { FUERLSlotContext{ 0, Origin, 0.0, FVector::UpVector, {} } };
		if (!Robot->PrepareState(CartFields, Error)
			|| !CollisionPlan.Compile(1, EUERLEnvironmentCollisionScope::SharedWorld, Error))
		{
			AddError(Error);
			return false;
		}
		Slots[0].CollisionProfile = CollisionPlan.Profile(0);
		FUERLResetBatch Reset;
		Reset.Rows.Add(FUERLResetRow{ 0, 0, Origin, 0.0, FVector::UpVector, {} });
		if (!Robot->SpawnIntoSlots(*World, Slots, Error) || !Robot->ResetSlots(Reset, Error))
		{
			AddError(Error);
			return false;
		}
		TestTrue(TEXT("the training robot asks its host to re-apply effort every frame"),
			Robot->RequiresCommandsEveryPhysicsFrame());
		const float ActionData[] = { CartEffort };
		const FUERLNamedActionReader Reader(Binding, { ActionData, 1, 1 });
		for (int32 Step = 0; Step < SolverSteps; ++Step)
		{
			TestTrue(TEXT("training command applies"), Robot->ApplyCommands(Reader, Error));
			World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
			++GFrameCounter;
		}
		float StateData[2] = {};
		FUERLNamedStateWriter Writer(Binding, { StateData, 1, 2 });
		TestTrue(TEXT("training State collects"), Robot->TryCollectState({ 0 }, Writer, Error));
		TrainingPosition = StateData[0];
		TrainingVelocity = StateData[1];
		Robot->DestroySlots();
	}

	FFiveMillisecondPhysicsGuard Substepped(true);
	TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
	UWorld* World = PreviewScene->GetWorld();
	FUERLSkeletalMeshRobotRuntimeConfig Config;
	Config.AssetPath = CartPoleRobotAsset;
	Config.bClaimAuthoredActor = false;
	Config.GroundOrigin = Origin;
	FUERLSkeletalMeshRuntimeActuator& Cart = Config.Actuators.AddDefaulted_GetRef();
	Cart.JointName = CartJointName;
	Cart.TargetMode = TEXT("effort");
	Cart.Coordinate = TEXT("linear_x");
	Cart.Axis = TEXT("x");
	Cart.Unit = TEXT("N");
	Cart.Damping = CartDamping;
	Cart.EffortLimit = CartEffortLimit;
	Config.Observations.Add({ EUERLObservationType::JointPosition, CartJointName });
	Config.Observations.Add({ EUERLObservationType::JointVelocity, CartJointName });
	FUERLSkeletalMeshRobotRuntime Runtime;
	if (!Runtime.Initialize(*World, Config, Error))
	{
		AddError(FString::Printf(TEXT("zero-stiffness CartPole deployment runtime failed: %s"), *Error));
		return false;
	}
	const float Targets[] = { CartEffort };
	TestTrue(TEXT("deployment effort target applies once"), Runtime.ApplyActuatorTargets(Targets, Error));
	for (int32 Frame = 0; Frame < SolverSteps / 3; ++Frame)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.015f);
		++GFrameCounter;
	}
	TArray<float> State;
	TestTrue(TEXT("deployment State collects"), Runtime.CollectState(State, Error) && State.Num() == 2);
	if (State.Num() == 2)
	{
		AddInfo(FString::Printf(
			TEXT("[VERIFY] cart after %d solver steps: training position=%.6f velocity=%.6f deployment position=%.6f velocity=%.6f"),
			SolverSteps, TrainingPosition, TrainingVelocity, State[0], State[1]));
		TestTrue(TEXT("the training reference accelerates the cart"), TrainingVelocity > 0.05f);
		TestTrue(TEXT("deployment holds the effort for every substep like training"),
			FMath::IsNearlyEqual(State[1], TrainingVelocity, 0.01f * TrainingVelocity));
		TestTrue(TEXT("deployment cart displacement matches training"),
			FMath::IsNearlyEqual(State[0], TrainingPosition, 0.01f * FMath::Abs(TrainingPosition) + 1.0e-5f));
	}
	Runtime.Reset();
	PreviewScene.Reset();
	AddInfo(TEXT("[VERIFY] AC-UE-E2E-ROBOT-CONTENT-005: a zero-stiffness deployed actuator starts and re-applies its effort every Chaos substep"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDeploymentOverheadGroundTest,
	"UERL.Integration.Policy.Ground.AC_UE_INT_POLICY_GROUND_006.OverheadWorldStaticIsNotGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDeploymentOverheadGroundTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;
	TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
	UWorld* World = PreviewScene->GetWorld();
	AActor* Ground = SpawnGround(*World);
	TestNotNull(TEXT("overhead-test WorldStatic ground created"), Ground);
	if (!Ground)
	{
		return false;
	}
	FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
	Config.Observations.Add({ EUERLObservationType::TerrainHeight, FName(TEXT("base_link")) });
	Config.Observations.Add({ EUERLObservationType::GroundClearance, FName(TEXT("base_link")) });
	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	if (!Runtime.Initialize(*World, Config, Error))
	{
		AddError(FString::Printf(TEXT("PhantomX runtime initialization failed: %s"), *Error));
		return false;
	}
	TArray<float> OpenSky;
	FTransform StartPose;
	if (!Runtime.CollectState(OpenSky, Error) || !Runtime.GetPrimaryActorTransform(StartPose, Error)
		|| OpenSky.Num() != UERLTerrainHeightScanWidth + 1)
	{
		AddError(Error);
		return false;
	}

	AActor* Ceiling = SpawnWorldStaticBox(
		*World, StartPose.GetLocation() + FVector(0.0, 0.0, 250.0), FVector(5.0, 5.0, 0.1));
	TestNotNull(TEXT("overhead WorldStatic slab created"), Ceiling);
	TArray<float> UnderCeiling;
	if (!Ceiling || !Runtime.CollectState(UnderCeiling, Error))
	{
		AddError(Error);
		return false;
	}
	if (!TestEqual(TEXT("overhead observation preserves all 36 channels"), UnderCeiling.Num(), 36))
	{
		return false;
	}
	bool bSameObservation = UnderCeiling.Num() == OpenSky.Num();
	for (int32 Index = 0; bSameObservation && Index < OpenSky.Num(); ++Index)
	{
		bSameObservation = FMath::IsNearlyEqual(UnderCeiling[Index], OpenSky[Index], 1.0e-4f);
	}
	AddInfo(FString::Printf(TEXT("[VERIFY] root clearance open=%.4f under ceiling=%.4f; scan under root open=%.4f under ceiling=%.4f"),
		OpenSky.Last(), UnderCeiling.Last(), OpenSky[12], UnderCeiling[12]));
	TestTrue(TEXT("terrain scan and clearance ignore WorldStatic geometry overhead"), bSameObservation);

	TestTrue(TEXT("reference-pose reset succeeds under the slab"), Runtime.ResetToReferencePose(Error));
	FTransform ResetPose;
	TestTrue(TEXT("reset pose is readable"), Runtime.GetPrimaryActorTransform(ResetPose, Error));
	AddInfo(FString::Printf(TEXT("[VERIFY] root Z start=%.2f after reset=%.2f"),
		StartPose.GetLocation().Z, ResetPose.GetLocation().Z));
	TestTrue(TEXT("reset snaps to the floor, not onto the slab"),
		FMath::Abs(ResetPose.GetLocation().Z - StartPose.GetLocation().Z) < 2.0);

	Runtime.Reset();
	PreviewScene.Reset();
	AddInfo(TEXT("[VERIFY] AC-UE-INT-POLICY-GROUND-006: deployment terrain, clearance and pose reset stay on the floor under a ceiling"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLDeploymentCollisionAndChannelTest,
	"UERL.Integration.Robot.GenericSkeletalMesh.DeploymentPreservesCollisionAndUsesGroundChannel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLDeploymentCollisionAndChannelTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;
	FFiveMillisecondPhysicsGuard PhysicsGuard(true);

	TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("world"), World)) { return false; }

	AActor* Floor = SpawnWorldStaticBox(*World, FVector(0.0, 0.0, -50.0), FVector(20.0, 20.0, 0.5));
	if (!TestNotNull(TEXT("dynamic ground"), Floor)) { return false; }
	UStaticMeshComponent* FloorComp = Cast<UStaticMeshComponent>(Floor->GetRootComponent());
	FloorComp->SetMobility(EComponentMobility::Movable);
	FloorComp->SetCollisionObjectType(ECC_WorldDynamic);
	FloorComp->SetCollisionResponseToAllChannels(ECR_Ignore);
	FloorComp->SetCollisionResponseToChannel(ECC_GameTraceChannel1, ECR_Block);
	FloorComp->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
	FloorComp->SetCollisionResponseToChannel(ECC_PhysicsBody, ECR_Block);
	FloorComp->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);

	AActor* ClaimHost = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(FVector(0.0, 0.0, -25.0 + 18.0)));
	USkeletalMeshComponent* AuthoredMesh = NewObject<USkeletalMeshComponent>(ClaimHost);
	AuthoredMesh->SetSkeletalMesh(LoadObject<USkeletalMesh>(nullptr, PhantomXRobotAsset));
	ClaimHost->SetRootComponent(AuthoredMesh);
	AuthoredMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	AuthoredMesh->SetCollisionObjectType(ECC_Pawn);
	AuthoredMesh->SetCollisionResponseToAllChannels(ECR_Block);
	AuthoredMesh->SetCollisionResponseToChannel(ECC_Visibility, ECR_Overlap);
	AuthoredMesh->RegisterComponent();
	AuthoredMesh->SetSimulatePhysics(true);

	FUERLSkeletalMeshRobotRuntimeConfig DeployConfig = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
	DeployConfig.bClaimAuthoredActor = true;
	DeployConfig.ClaimedMesh = AuthoredMesh;
	DeployConfig.bPreserveAuthoredCollisionProfile = true;
	DeployConfig.GroundTraceChannel = ECC_GameTraceChannel1;
	DeployConfig.Observations.Add({ EUERLObservationType::Contact, FName(TEXT("tibia_rf")) });
	DeployConfig.Observations.Add({ EUERLObservationType::GroundClearance, FName(TEXT("base_link")) });

	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("deployment runtime initializes with custom collision & trace channel"),
		Runtime.Initialize(*World, DeployConfig, Error)))
	{
		AddError(Error);
		return false;
	}

	TestEqual(TEXT("deployment preserves authored object type"), AuthoredMesh->GetCollisionObjectType(), ECC_Pawn);
	TestEqual(TEXT("deployment preserves Visibility overlap response"),
		AuthoredMesh->GetCollisionResponseToChannel(ECC_Visibility), ECR_Overlap);
	TestEqual(TEXT("deployment preserves WorldDynamic block response"),
		AuthoredMesh->GetCollisionResponseToChannel(ECC_WorldDynamic), ECR_Block);
	TestTrue(TEXT("deployment leaves authored instance components unchanged"), ClaimHost->GetInstanceComponents().IsEmpty());

	TArray<float> Targets;
	for (const FUERLSkeletalMeshRuntimeActuator& Actuator : DeployConfig.Actuators)
	{
		Targets.Add(static_cast<float>(Actuator.DefaultPosition));
	}
	TestTrue(TEXT("initial targets apply"), Runtime.ApplyActuatorTargets(Targets, Error));
	for (int32 Frame = 0; Frame < 40; ++Frame)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.005f);
		++GFrameCounter;
	}
	Runtime.SamplePhysicsContacts(0.005);
	TArray<float> State;
	if (!TestTrue(TEXT("state collects after settling on dynamic channel floor"), Runtime.CollectState(State, Error))
		|| State.Num() != 2)
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("foot support trace detects ground on GroundTraceChannel"), State[0] >= 0.5f);
	TestTrue(TEXT("deployment ResetToReferencePose finds ground on GroundTraceChannel"),
		Runtime.ResetToReferencePose(Error));

	Runtime.Reset();

	TSharedRef<IUERLRobotFactory> Factory = UERLGenericRobot::MakeFactory();
	FUERLProviderConfig InputConfig;
	InputConfig.AssetPath = PhantomXRobotAsset;
	FUERLProviderConfig EffectiveConfig;
	if (!TestTrue(TEXT("training provider validates"), Factory->ValidateConfig(InputConfig, EffectiveConfig, Error)))
	{
		AddError(Error);
		return false;
	}
	TUniquePtr<IUERLRobot> TrainingRobot = Factory->Create(EffectiveConfig);
	FUERLSlotCollisionPlan SlotPlan;
	if (!TestTrue(TEXT("isolated slot plan compiles"), SlotPlan.Compile(1, EUERLEnvironmentCollisionScope::SlotIsolated, Error)))
	{
		AddError(Error);
		return false;
	}
	FUERLSlotContext TrainSlot;
	TrainSlot.SlotId = 0;
	TrainSlot.Origin = FVector(300.0, 0.0, 0.0);
	TrainSlot.GroundHeight = 0.0;
	TrainSlot.GroundNormal = FVector::UpVector;
	TrainSlot.CollisionProfile = SlotPlan.Profile(0);
	TrainSlot.EnvironmentActors = { Floor };
	TrainSlot.bPreserveAuthoredCollisionProfile = false;
	if (!TestTrue(TEXT("training robot spawns"), TrainingRobot->SpawnIntoSlots(*World, { TrainSlot }, Error)))
	{
		AddError(Error);
		return false;
	}
	USkeletalMeshComponent* TrainMesh = FindSpawnedRobotMesh(*World);
	TestNotNull(TEXT("training mesh spawned"), TrainMesh);
	if (TrainMesh)
	{
		TestEqual(TEXT("training isolation resets unrelated channels to ECR_Ignore"),
			TrainMesh->GetCollisionResponseToChannel(ECC_Visibility), ECR_Ignore);
		TestEqual(TEXT("training isolation assigns slot channel"),
			TrainMesh->GetCollisionObjectType(), SlotPlan.Profile(0).Channel());
	}
	TrainingRobot->DestroySlots();
	PreviewScene.Reset();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLAsyncAndSyncPhysicsThreadDrivesTest,
	"UERL.Integration.Robot.GenericDrive.AsyncAndSyncPhysicsThreadDrives",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLAsyncAndSyncPhysicsThreadDrivesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;

	struct FAsyncSyncPhysicsGuard
	{
		FAsyncSyncPhysicsGuard(bool bAsync, float FixedAsyncDt, bool bSubstepping, float SubstepDt, int32 MaxSubsteps)
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			OldTickAsync = Settings->bTickPhysicsAsync;
			OldAsyncDt = Settings->AsyncFixedTimeStepSize;
			OldSubstepping = Settings->bSubstepping;
			OldSubsteppingAsync = Settings->bSubsteppingAsync;
			OldMaxSubstepDt = Settings->MaxSubstepDeltaTime;
			OldMaxSubsteps = Settings->MaxSubsteps;

			Settings->bTickPhysicsAsync = bAsync;
			Settings->AsyncFixedTimeStepSize = FixedAsyncDt;
			Settings->bSubstepping = bSubstepping;
			Settings->bSubsteppingAsync = false;
			Settings->MaxSubstepDeltaTime = SubstepDt;
			Settings->MaxSubsteps = MaxSubsteps;
		}

		~FAsyncSyncPhysicsGuard()
		{
			UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
			Settings->bTickPhysicsAsync = OldTickAsync;
			Settings->AsyncFixedTimeStepSize = OldAsyncDt;
			Settings->bSubstepping = OldSubstepping;
			Settings->bSubsteppingAsync = OldSubsteppingAsync;
			Settings->MaxSubstepDeltaTime = OldMaxSubstepDt;
			Settings->MaxSubsteps = OldMaxSubsteps;
		}

		bool OldTickAsync = false;
		float OldAsyncDt = 0.0f;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldMaxSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
	};

	auto RunDriveScenario = [this](
		const TCHAR* Label,
		bool bAsync,
		float FixedAsyncDt,
		bool bSubstepping,
		float SubstepDt,
		int32 MaxSubsteps,
		float FrameDt,
		int32 SettleFrames,
		int32 MoveFrames) -> bool
	{
		FAsyncSyncPhysicsGuard PhysicsGuard(bAsync, FixedAsyncDt, bSubstepping, SubstepDt, MaxSubsteps);
		TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
		UWorld* World = PreviewScene->GetWorld();
		if (!TestNotNull(FString::Printf(TEXT("%s world"), Label), World))
		{
			return false;
		}
		AActor* Ground = SpawnGround(*World);
		if (!TestNotNull(FString::Printf(TEXT("%s ground"), Label), Ground))
		{
			return false;
		}

		FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
		Config.Observations.Add({ EUERLObservationType::JointPosition, FName(TEXT("thigh_rf")) });
		FUERLSkeletalMeshRobotRuntime Runtime;
		FString Error;
		if (!TestTrue(FString::Printf(TEXT("%s runtime initializes"), Label), Runtime.Initialize(*World, Config, Error)))
		{
			AddError(Error);
			return false;
		}

		int32 ThighActuatorIndex = INDEX_NONE;
		TArray<float> Targets;
		for (int32 Index = 0; Index < Config.Actuators.Num(); ++Index)
		{
			Targets.Add(static_cast<float>(Config.Actuators[Index].DefaultPosition));
			if (Config.Actuators[Index].JointName == FName(TEXT("thigh_rf")))
			{
				ThighActuatorIndex = Index;
			}
		}
		if (!TestTrue(FString::Printf(TEXT("%s found thigh_rf actuator"), Label), ThighActuatorIndex != INDEX_NONE))
		{
			Runtime.Reset();
			return false;
		}

		if (!TestTrue(FString::Printf(TEXT("%s initial targets apply"), Label), Runtime.ApplyActuatorTargets(Targets, Error)))
		{
			AddError(Error);
			Runtime.Reset();
			return false;
		}

		FUERLSolverClockSnapshot PrevClock;
		if (!TestTrue(FString::Printf(TEXT("%s initial clock readable"), Label), Runtime.ReadCompletedSolverClock(PrevClock, Error)))
		{
			AddError(Error);
			Runtime.Reset();
			return false;
		}
		for (int32 Frame = 0; Frame < SettleFrames; ++Frame)
		{
			World->Tick(ELevelTick::LEVELTICK_All, FrameDt);
			++GFrameCounter;
			FUERLSolverClockSnapshot CurrentClock;
			if (!TestTrue(FString::Printf(TEXT("%s settle clock readable"), Label),
				Runtime.ReadCompletedSolverClock(CurrentClock, Error)))
			{
				AddError(Error);
				Runtime.Reset();
				return false;
			}
			TestTrue(FString::Printf(TEXT("%s clock frame monotonic"), Label), CurrentClock.Frame >= PrevClock.Frame);
			TestTrue(FString::Printf(TEXT("%s clock time monotonic"), Label), CurrentClock.SolverTime + 1.0e-9 >= PrevClock.SolverTime);
			PrevClock = CurrentClock;
		}
		TestTrue(FString::Printf(TEXT("%s solver steps completed during settle"), Label),
			PrevClock.Frame > 0 && PrevClock.SolverTime > 0.0 && PrevClock.LastDt > 0.0);

		TArray<float> SettledState;
		if (!TestTrue(FString::Printf(TEXT("%s settled state collects"), Label), Runtime.CollectState(SettledState, Error))
			|| SettledState.Num() != 1 || !FMath::IsFinite(SettledState[0]))
		{
			AddError(Error);
			Runtime.Reset();
			return false;
		}
		const float SettledThigh = SettledState[0];

		Targets[ThighActuatorIndex] = SettledThigh + 0.5f;
		if (!TestTrue(FString::Printf(TEXT("%s shifted targets apply"), Label), Runtime.ApplyActuatorTargets(Targets, Error)))
		{
			AddError(Error);
			Runtime.Reset();
			return false;
		}
		for (int32 Frame = 0; Frame < MoveFrames; ++Frame)
		{
			World->Tick(ELevelTick::LEVELTICK_All, FrameDt);
			++GFrameCounter;
		}
		TArray<float> MovedState;
		if (!TestTrue(FString::Printf(TEXT("%s moved state collects"), Label), Runtime.CollectState(MovedState, Error))
			|| MovedState.Num() != 1 || !FMath::IsFinite(MovedState[0]))
		{
			AddError(Error);
			Runtime.Reset();
			return false;
		}
		const float MovedThigh = MovedState[0];
		AddInfo(FString::Printf(TEXT("[VERIFY] %s PT drive thigh_rf settled=%.4f moved=%.4f target=%.4f steps=%d time=%.4f last_dt=%.5f"),
			Label, SettledThigh, MovedThigh, Targets[ThighActuatorIndex], PrevClock.Frame, PrevClock.SolverTime, PrevClock.LastDt));
		TestTrue(FString::Printf(TEXT("%s thigh_rf tracks +0.5 rad target on PT"), Label),
			MovedThigh - SettledThigh > 0.15f);

		TestTrue(FString::Printf(TEXT("%s TorqueScale=0 applies"), Label), Runtime.SetTorqueScale(0.0f, Error));
		for (int32 Frame = 0; Frame < 10; ++Frame)
		{
			World->Tick(ELevelTick::LEVELTICK_All, FrameDt);
			++GFrameCounter;
		}
		TArray<float> RagdollState;
		TestTrue(FString::Printf(TEXT("%s state finite during TorqueScale=0"), Label),
			Runtime.CollectState(RagdollState, Error) && RagdollState.Num() == 1 && FMath::IsFinite(RagdollState[0]));

		TestTrue(FString::Printf(TEXT("%s TorqueScale=1 restores"), Label), Runtime.SetTorqueScale(1.0f, Error));
		Targets[ThighActuatorIndex] = SettledThigh;
		TestTrue(FString::Printf(TEXT("%s return targets apply after TorqueScale=1"), Label),
			Runtime.ApplyActuatorTargets(Targets, Error));
		for (int32 Frame = 0; Frame < MoveFrames; ++Frame)
		{
			World->Tick(ELevelTick::LEVELTICK_All, FrameDt);
			++GFrameCounter;
		}
		TArray<float> RestoredState;
		if (!TestTrue(FString::Printf(TEXT("%s state finite after TorqueScale=1 restore"), Label),
			Runtime.CollectState(RestoredState, Error) && RestoredState.Num() == 1 && FMath::IsFinite(RestoredState[0])))
		{
			Runtime.Reset();
			PreviewScene.Reset();
			return false;
		}
		TestTrue(FString::Printf(TEXT("%s TorqueScale=1 restores active PT tracking back toward settled target"), Label),
			MovedThigh - RestoredState[0] > 0.10f);

		Runtime.Reset();
		PreviewScene.Reset();
		return true;
	};

	if (!RunDriveScenario(TEXT("Sync5ms"), false, 0.016667f, true, 0.005f, 7, 0.020f, 30, 30))
	{
		return false;
	}

	if (!RunDriveScenario(TEXT("Async5ms"), true, 0.005f, false, 0.005f, 6, 0.010f, 60, 60))
	{
		return false;
	}

	{
		FAsyncSyncPhysicsGuard PhysicsGuard(true, 1.0f / 30.0f, false, 0.016667f, 6);
		TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
		UWorld* World = PreviewScene->GetWorld();
		if (!TestNotNull(TEXT("Async120HzGT world"), World))
		{
			return false;
		}
		AActor* Ground = SpawnGround(*World);
		if (!TestNotNull(TEXT("Async120HzGT ground"), Ground))
		{
			return false;
		}
		FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
		Config.Observations.Add({ EUERLObservationType::JointPosition, FName(TEXT("thigh_rf")) });
		FUERLSkeletalMeshRobotRuntime Runtime;
		FString Error;
		if (!TestTrue(TEXT("Async120HzGT runtime initializes"), Runtime.Initialize(*World, Config, Error)))
		{
			AddError(Error);
			return false;
		}
		TArray<float> Targets;
		for (const FUERLSkeletalMeshRuntimeActuator& Actuator : Config.Actuators)
		{
			Targets.Add(static_cast<float>(Actuator.DefaultPosition));
		}
		TestTrue(TEXT("Async120HzGT targets apply"), Runtime.ApplyActuatorTargets(Targets, Error));

		FUERLSolverClockSnapshot PrevClock;
		TestTrue(TEXT("Async120HzGT initial clock readable"), Runtime.ReadCompletedSolverClock(PrevClock, Error));
		int32 ZeroStepFrames = 0;
		int32 AdvancedFrames = 0;
		for (int32 Frame = 0; Frame < 40; ++Frame)
		{
			World->Tick(ELevelTick::LEVELTICK_All, 1.0f / 120.0f);
			++GFrameCounter;
			FUERLSolverClockSnapshot Clock;
			if (!TestTrue(TEXT("Async120HzGT clock readable"), Runtime.ReadCompletedSolverClock(Clock, Error)))
			{
				AddError(Error);
				Runtime.Reset();
				return false;
			}
			TestTrue(TEXT("Async120HzGT clock monotonic"),
				Clock.Frame >= PrevClock.Frame && Clock.SolverTime + 1.0e-9 >= PrevClock.SolverTime);
			if (Clock.Frame == PrevClock.Frame)
			{
				++ZeroStepFrames;
			}
			else
			{
				++AdvancedFrames;
			}
			PrevClock = Clock;
		}
		AddInfo(FString::Printf(TEXT("[VERIFY] Async120HzGT/30HzPT zero_step_frames=%d advanced_frames=%d total_steps=%d solver_time=%.4f last_dt=%.5f"),
			ZeroStepFrames, AdvancedFrames, PrevClock.Frame, PrevClock.SolverTime, PrevClock.LastDt));
		TestTrue(TEXT("Async120HzGT observed zero-substep GT frames"), ZeroStepFrames > 0);
		TestTrue(TEXT("Async120HzGT completed PT steps"), AdvancedFrames > 0 && PrevClock.Frame > 0);
		Runtime.Reset();
		PreviewScene.Reset();
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPureRayObservationRefreshTest,
	"UERL.Integration.Robot.GenericRobot.PureRayObservationRefreshesAcrossFrames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPureRayObservationRefreshTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;

	TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("pure ray preview world"), World))
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	if (!TestNotNull(TEXT("pure ray ground"), Ground))
	{
		return false;
	}

	FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
	Config.Observations.Reset();
	Config.InitialRootHeightMeters = 0.60;

	FUERLResolvedInput RayInput;
	RayInput.Spec.Name = TEXT("probe");
	RayInput.Spec.ProviderId = TEXT("uerl.ray_ground");
	RayInput.Spec.Attachment = TEXT("root");
	RayInput.Spec.ParametersJson = TEXT("{\"offsets_m\":[[0,0]],\"output\":\"clearance\"}");
	Config.Inputs.Add(MoveTemp(RayInput));
	Config.StateFieldNames = { FName(TEXT("input.probe.clearance")) };

	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("pure ray runtime initializes"), Runtime.Initialize(*World, Config, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("pure ray runtime state width"), Runtime.StateWidth(), 1);

	TArray<float> State0;
	if (!TestTrue(TEXT("pure ray collects initial state"), Runtime.CollectState(State0, Error)))
	{
		AddError(Error);
		Runtime.Reset();
		return false;
	}
	if (!TestEqual(TEXT("pure ray initial state width"), State0.Num(), 1))
	{
		Runtime.Reset();
		return false;
	}
	TestTrue(TEXT("pure ray initial clearance reflects elevated spawn"),
		FMath::IsFinite(State0[0]) && State0[0] > 0.35f);

	for (int32 Frame = 0; Frame < 30; ++Frame)
	{
		World->Tick(ELevelTick::LEVELTICK_All, 0.01f);
		++GFrameCounter;
	}

	TArray<float> State1;
	if (!TestTrue(TEXT("pure ray collects refreshed post-drop state"), Runtime.CollectState(State1, Error)))
	{
		AddError(Error);
		Runtime.Reset();
		return false;
	}
	if (!TestEqual(TEXT("pure ray refreshed state width"), State1.Num(), 1))
	{
		Runtime.Reset();
		return false;
	}
	TestTrue(TEXT("pure ray clearance decreases across frames without robot.* state fields"),
		FMath::IsFinite(State1[0]) && (State0[0] - State1[0] > 0.15f));

	Runtime.Reset();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLNonRootComponentLeaseReleaseTest,
	"UERL.Integration.Robot.GenericRobot.NonRootComponentLeasePreservesOwnerAndSocketAndLinearDrive",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLNonRootComponentLeaseReleaseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;

	TUniquePtr<FPreviewScene> PreviewScene = MakePhysicsPreviewScene();
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("non-root lease world"), World))
	{
		return false;
	}
	AActor* Ground = SpawnGround(*World);
	if (!TestNotNull(TEXT("non-root lease ground"), Ground))
	{
		return false;
	}

	const FTransform InitialOwnerTransform(FVector(100.0, 50.0, 100.0));
	AActor* Owner = World->SpawnActor<AActor>(AActor::StaticClass(), InitialOwnerTransform);
	USkeletalMesh* MeshAsset = LoadObject<USkeletalMesh>(nullptr, PhantomXRobotAsset);
	if (!TestNotNull(TEXT("non-root lease owner"), Owner) || !TestNotNull(TEXT("non-root lease mesh asset"), MeshAsset))
	{
		return false;
	}

	USkeletalMeshComponent* ParentMesh = NewObject<USkeletalMeshComponent>(Owner);
	ParentMesh->SetSkeletalMesh(MeshAsset);
	Owner->SetRootComponent(ParentMesh);
	ParentMesh->RegisterComponent();

	const FName SocketName(TEXT("c1_rf"));
	const FTransform AuthoredRelTransform(FRotator(0.0, 15.0, 0.0).Quaternion(), FVector(5.0, -3.0, 8.0));
	USkeletalMeshComponent* ChildMesh = NewObject<USkeletalMeshComponent>(Owner);
	ChildMesh->SetSkeletalMesh(MeshAsset);
	ChildMesh->SetupAttachment(ParentMesh, SocketName);
	ChildMesh->SetRelativeTransform(AuthoredRelTransform);
	ChildMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	ChildMesh->RegisterComponent();
	ChildMesh->SetSimulatePhysics(false);

	if (!TestTrue(TEXT("child fixture has constraints"), ChildMesh->Constraints.Num() == 18))
	{
		return false;
	}
	FConstraintInstance* C0 = ChildMesh->GetConstraintInstanceByIndex(0);
	if (!TestNotNull(TEXT("child constraint 0"), C0))
	{
		return false;
	}
	C0->SetLinearPositionDrive(true, false, true);
	C0->SetLinearVelocityDrive(false, true, false);
	C0->SetLinearDriveParams(12.0f, 3.0f, 45.0f);
	C0->SetLinearPositionTarget(FVector(1.0, 2.0, 3.0));
	C0->SetLinearVelocityTarget(FVector(0.5, 0.0, -0.5));
	C0->SetLinearDriveAccelerationMode(false);
	C0->SetAngularDriveMode(EAngularDriveMode::TwistAndSwing);
	C0->SetOrientationDriveTwistAndSwing(true, true);
	C0->SetAngularVelocityDriveTwistAndSwing(true, false);
	C0->SetAngularDriveParams(18.0f, 2.5f, 33.0f);

	FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector(0.0, 0.0, -25.0));
	Config.Observations.Add({ EUERLObservationType::JointPosition, FName(TEXT("thigh_rf")) });
	Config.bClaimAuthoredActor = true;
	Config.ClaimedMesh = ChildMesh;

	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("non-root claim initializes"), Runtime.Initialize(*World, Config, Error)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("claim enables physics on child mesh"), ChildMesh->IsSimulatingPhysics());
	TestFalse(TEXT("claim disables authored linear position drive"), C0->ProfileInstance.LinearDrive.IsPositionDriveEnabled());
	TestFalse(TEXT("claim disables authored linear velocity drive"), C0->ProfileInstance.LinearDrive.IsVelocityDriveEnabled());

	const FTransform MovedOwnerTransform(FRotator(0.0, 45.0, 0.0).Quaternion(), FVector(420.0, -180.0, 150.0));
	Owner->SetActorTransform(MovedOwnerTransform, false, nullptr, ETeleportType::TeleportPhysics);

	Runtime.Reset();

	TestTrue(TEXT("release preserves moved non-root owner actor transform"),
		Owner->GetActorTransform().Equals(MovedOwnerTransform, 1.0e-3));
	TestEqual(TEXT("release reattaches child to original parent"), ChildMesh->GetAttachParent(), static_cast<USceneComponent*>(ParentMesh));
	TestEqual(TEXT("release restores original attach socket name"), ChildMesh->GetAttachSocketName(), SocketName);
	TestTrue(TEXT("release restores original relative transform"),
		ChildMesh->GetRelativeTransform().Equals(AuthoredRelTransform, 1.0e-3));
	TestFalse(TEXT("release restores non-simulating state"), ChildMesh->IsSimulatingPhysics());

	const FConstraintInstance* RestoredC0 = ChildMesh->GetConstraintInstanceByIndex(0);
	if (!TestNotNull(TEXT("restored constraint 0"), RestoredC0))
	{
		return false;
	}
	TestTrue(TEXT("release restores linear position drive flags"),
		RestoredC0->ProfileInstance.LinearDrive.XDrive.bEnablePositionDrive == 1
		&& RestoredC0->ProfileInstance.LinearDrive.YDrive.bEnablePositionDrive == 0
		&& RestoredC0->ProfileInstance.LinearDrive.ZDrive.bEnablePositionDrive == 1);
	TestTrue(TEXT("release restores linear velocity drive flags"),
		RestoredC0->ProfileInstance.LinearDrive.XDrive.bEnableVelocityDrive == 0
		&& RestoredC0->ProfileInstance.LinearDrive.YDrive.bEnableVelocityDrive == 1
		&& RestoredC0->ProfileInstance.LinearDrive.ZDrive.bEnableVelocityDrive == 0);
	TestTrue(TEXT("release restores linear drive stiffness and max force"),
		FMath::IsNearlyEqual(RestoredC0->ProfileInstance.LinearDrive.XDrive.Stiffness, 12.0f, 1.0e-4f)
		&& FMath::IsNearlyEqual(RestoredC0->ProfileInstance.LinearDrive.YDrive.Damping, 3.0f, 1.0e-4f)
		&& FMath::IsNearlyEqual(RestoredC0->ProfileInstance.LinearDrive.ZDrive.MaxForce, 45.0f, 1.0e-4f));
	TestTrue(TEXT("release restores linear drive targets and force mode"),
		RestoredC0->ProfileInstance.LinearDrive.PositionTarget.Equals(FVector(1.0, 2.0, 3.0), 1.0e-4)
		&& RestoredC0->ProfileInstance.LinearDrive.VelocityTarget.Equals(FVector(0.5, 0.0, -0.5), 1.0e-4)
		&& !RestoredC0->ProfileInstance.LinearDrive.bAccelerationMode);
	TestTrue(TEXT("release restores angular drive flags and stiffness"),
		RestoredC0->ProfileInstance.AngularDrive.TwistDrive.bEnablePositionDrive == 1
		&& RestoredC0->ProfileInstance.AngularDrive.SwingDrive.bEnablePositionDrive == 1
		&& FMath::IsNearlyEqual(RestoredC0->ProfileInstance.AngularDrive.TwistDrive.Stiffness, 18.0f, 1.0e-4f));

	for (const bool bChangeAsset : { false, true })
	{
		UPhysicsAsset* Asset = ChildMesh->GetPhysicsAsset();
		if (!TestNotNull(TEXT("fixture physics asset"), Asset))
		{
			return false;
		}
		FConstraintInstance* Original = ChildMesh->GetConstraintInstanceByIndex(0);
		if (!TestNotNull(TEXT("constraint before re-claim"), Original))
		{
			return false;
		}
		Original->EnableProjection();
		Original->SetLinearPositionTarget(FVector(1.0, 2.0, 3.0));
		Original->SetAngularDriveParams(18.0f, 2.5f, 33.0f);
		if (!Runtime.Initialize(*World, Config, Error))
		{
			AddError(Error);
			return false;
		}
		UPhysicsAsset* Replacement = bChangeAsset ? DuplicateObject<UPhysicsAsset>(Asset, GetTransientPackage()) : Asset;
		ChildMesh->SetPhysicsAsset(Replacement, true);
		FConstraintInstance* Rebuilt = ChildMesh->GetConstraintInstanceByIndex(0);
		if (!TestNotNull(TEXT("rebuilt constraint"), Rebuilt))
		{
			return false;
		}
		Rebuilt->DisableProjection();
		Rebuilt->SetLinearPositionTarget(FVector(7.0, 8.0, 9.0));
		Rebuilt->SetAngularDriveMode(EAngularDriveMode::TwistAndSwing);
		Rebuilt->SetAngularDriveParams(42.0f, 4.0f, 77.0f);
		Runtime.Reset();
		const FConstraintInstance* Live = ChildMesh->GetConstraintInstanceByIndex(0);
		if (!TestNotNull(TEXT("live constraint after stale lease release"), Live))
		{
			return false;
		}
		TestTrue(bChangeAsset ? TEXT("release preserves constraints on a different asset")
			: TEXT("release preserves constraints rebuilt on the same asset"),
			!Live->IsProjectionEnabled()
			&& Live->ProfileInstance.LinearDrive.PositionTarget.Equals(FVector(7.0, 8.0, 9.0))
			&& FMath::IsNearlyEqual(Live->ProfileInstance.AngularDrive.TwistDrive.Stiffness, 42.0f, 1.0e-4f));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLGenericRobotMissingClaimedMeshRejectedTest,
	"UERL.Integration.Robot.GenericRobot.ClaimedAuthoredRequiresExplicitClaimedMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLGenericRobotMissingClaimedMeshRejectedTest::RunTest(const FString& Parameters)
{
	using namespace UERLGenericRobotTestsPrivate;
	using namespace UERLGenericRobotDriveTestsPrivate;
	USkeletalMesh* MeshAsset = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX"));
	if (!TestNotNull(TEXT("load PhantomX mesh"), MeshAsset))
	{
		return false;
	}

	TUniquePtr<FPreviewScene> PreviewScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true)
			.SetTransactional(false)
			.SetEditor(false));
	UWorld* World = PreviewScene->GetWorld();
	if (!TestNotNull(TEXT("preview world"), World))
	{
		return false;
	}

	AActor* UnclaimedActor = World->SpawnActor<AActor>(
		AActor::StaticClass(), FVector(0.0, 0.0, 20.0), FRotator::ZeroRotator);
	USkeletalMeshComponent* UnclaimedMesh = NewObject<USkeletalMeshComponent>(UnclaimedActor);
	UnclaimedActor->SetRootComponent(UnclaimedMesh);
	UnclaimedMesh->SetSkeletalMesh(MeshAsset);
	UnclaimedMesh->RegisterComponent();

	FUERLSkeletalMeshRobotRuntimeConfig Config = PhantomXRuntimeConfig(FVector::ZeroVector);
	Config.Observations.Add({ EUERLObservationType::JointPosition, FName(TEXT("thigh_rf")) });
	Config.bClaimAuthoredActor = true;
	Config.ClaimedMesh = nullptr;

	FUERLSkeletalMeshRobotRuntime Runtime;
	FString Error;
	TestFalse(
		TEXT("bClaimAuthoredActor without ClaimedMesh rejects instead of scanning World actors"),
		Runtime.Initialize(*World, Config, Error));
	TestTrue(TEXT("rejection mentions ClaimedMesh"), Error.Contains(TEXT("ClaimedMesh")));
	TestFalse(TEXT("runtime remains uninitialized on rejection"), Runtime.IsInitialized());
	return true;
}

#endif
