#include "BossDemo/BossDemoGameMode.h"

#include "BossDemo/BossDemoHUD.h"
#include "BossDemo/BossDemoPlayerCharacter.h"
#include "BossDemo/BossDemoSpiderActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"

ABossDemoGameMode::ABossDemoGameMode()
{
	DefaultPawnClass = ABossDemoPlayerCharacter::StaticClass();
	HUDClass = ABossDemoHUD::StaticClass();
}

ABossDemoSpiderActor* ABossDemoGameMode::FindActiveBoss() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	for (TActorIterator<ABossDemoSpiderActor> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			return *It;
		}
	}
	return nullptr;
}

void ABossDemoGameMode::ResetArena()
{
	if (ABossDemoSpiderActor* Boss = FindActiveBoss())
	{
		if (!bCapturedInitialBossTransform)
		{
			InitialBossTransform = Boss->GetActorTransform();
			bCapturedInitialBossTransform = true;
		}
		Boss->ResetBoss(InitialBossTransform);
	}
	if (UWorld* World = GetWorld())
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (AActor* Start = FindPlayerStart(PC))
			{
				if (APawn* Pawn = PC->GetPawn())
				{
					Pawn->SetActorLocationAndRotation(
						Start->GetActorLocation(),
						Start->GetActorRotation(),
						false,
						nullptr,
						ETeleportType::TeleportPhysics);
					PC->SetControlRotation(Start->GetActorRotation());
				}
			}
		}
	}
}
