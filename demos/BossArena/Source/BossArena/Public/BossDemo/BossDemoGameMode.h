#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "BossDemoGameMode.generated.h"

class ABossDemoSpiderActor;

UCLASS()
class BOSSARENA_API ABossDemoGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ABossDemoGameMode();

	virtual void InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage) override;

	ABossDemoSpiderActor* FindActiveBoss() const;
	void ResetArena();

private:
	FTransform InitialBossTransform = FTransform(FVector(800.0f, 0.0f, 52.0f));
	bool bCapturedInitialBossTransform = false;
};
