#include "Misc/AutomationTest.h"

#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PreviewScene.h"
#include "UERLSlotCollisionPlan.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSlotCollisionPlanTest,
	"UERL.Unit.Worker.SlotCollision.AC_UE_UNIT_SLOT_COLLISION_001.Plan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSlotCollisionPlanTest::RunTest(const FString& Parameters)
{
	constexpr int32 NumSlots = 64;
	FUERLSlotCollisionPlan Plan;
	FString Error;
	TestTrue(TEXT("64 Slot collision profiles compile"), Plan.Compile(
		NumSlots, EUERLEnvironmentCollisionScope::SlotIsolated, Error));
	if (!Plan.IsCompiled())
	{
		AddError(Error);
		return false;
	}
	TSet<ECollisionChannel> Channels;
	for (int32 SlotId = 0; SlotId < NumSlots; ++SlotId)
	{
		Channels.Add(Plan.Profile(SlotId).Channel());
	}
	TestEqual(TEXT("every Slot channel is unique"), Channels.Num(), 64);

	UStaticMeshComponent* First = NewObject<UStaticMeshComponent>();
	UStaticMeshComponent* Last = NewObject<UStaticMeshComponent>();
	Plan.Profile(0).ApplyRobot(*First);
	Plan.Profile(63).ApplyRobot(*Last);
	TestNotEqual(TEXT("different Slots use different object channels"),
		First->GetCollisionObjectType(), Last->GetCollisionObjectType());
	TestEqual(TEXT("Slot blocks its own channel"),
		First->GetCollisionResponseToChannel(Plan.Profile(0).Channel()), ECR_Block);
	TestEqual(TEXT("Slot ignores another Slot channel"),
		First->GetCollisionResponseToChannel(Plan.Profile(63).Channel()), ECR_Ignore);
	TestFalse(TEXT("a 65th Slot cannot be represented by the Chaos channel plan"),
		Plan.Compile(65, EUERLEnvironmentCollisionScope::SlotIsolated, Error));
	TestFalse(TEXT("failed recompile clears the plan"), Plan.IsCompiled());
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-SLOT-COLLISION-001: 64 unique Slot channels compile with self-only blocking"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSharedWorldCollisionPlanTest,
	"UERL.Unit.Worker.SlotCollision.AC_UE_UNIT_SHARED_WORLD_COLLISION_001.Plan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSharedWorldCollisionPlanTest::RunTest(const FString& Parameters)
{
	constexpr int32 NumSlots = 512;
	FUERLSlotCollisionPlan Plan;
	FString Error;
	TestTrue(TEXT("512 shared-world profiles compile"), Plan.Compile(
		NumSlots, EUERLEnvironmentCollisionScope::SharedWorld, Error));
	if (!Plan.IsCompiled())
	{
		AddError(Error);
		return false;
	}
	TSet<int32> Groups;
	for (int32 SlotId = 0; SlotId < NumSlots; ++SlotId)
	{
		const FUERLSlotCollisionProfile& Profile = Plan.Profile(SlotId);
		Groups.Add(Profile.CollisionGroup());
		TestTrue(TEXT("shared-world group is non-zero"), Profile.CollisionGroup() > 0);
	}
	TestEqual(TEXT("every shared-world Robot group is unique"), Groups.Num(), NumSlots);

	UStaticMeshComponent* Robot = NewObject<UStaticMeshComponent>();
	Plan.Profile(0).ApplyRobot(*Robot);
	TestEqual(TEXT("shared-world Robot uses PhysicsBody object type"),
		Robot->GetCollisionObjectType(), ECC_PhysicsBody);
	TestEqual(TEXT("shared-world Robot blocks WorldStatic map"),
		Robot->GetCollisionResponseToChannel(ECC_WorldStatic), ECR_Block);
	TestEqual(TEXT("shared-world Robot preserves same-Robot body response"),
		Robot->GetCollisionResponseToChannel(ECC_PhysicsBody), ECR_Block);

	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.SetTransactional(false)
			.SetEditor(false));
	AActor* Owner = Scene->GetWorld()->SpawnActor<AActor>();
	UBoxComponent* BodyComponent = NewObject<UBoxComponent>(Owner);
	Owner->SetRootComponent(BodyComponent);
	BodyComponent->SetBoxExtent(FVector(25.0));
	Plan.Profile(7).ApplyRobot(*BodyComponent);
	BodyComponent->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	BodyComponent->RegisterComponent();
	BodyComponent->SetSimulatePhysics(true);
	FBodyInstance* Body = BodyComponent->GetBodyInstance();
	TestNotNull(TEXT("shared-world fixture creates a physics body"), Body);
	if (Body)
	{
		TestTrue(TEXT("shared-world group applies to the initialized Chaos body"),
			Plan.Profile(7).ApplyRobotBody(*Body));
		FPhysicsActorHandle Handle = Body->GetPhysicsActorHandle();
		Chaos::FPBDRigidParticle* Particle = Handle
			? Handle->GetParticle_LowLevel()->CastToRigidParticle()
			: nullptr;
		TestNotNull(TEXT("shared-world fixture has a rigid Chaos particle"), Particle);
		if (Particle)
		{
			TestEqual(TEXT("Chaos body stores the Slot collision group"),
				Particle->CollisionGroup(), Plan.Profile(7).CollisionGroup());
		}
	}
	AddInfo(TEXT("[VERIFY] AC-UE-UNIT-SHARED-WORLD-COLLISION-001: 512 unique Robot groups preserve map and self response"));
	return true;
}


#endif
