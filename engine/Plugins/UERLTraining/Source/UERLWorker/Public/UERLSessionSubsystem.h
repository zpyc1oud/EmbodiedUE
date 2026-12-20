#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "UERLSessionConfig.h"
#include "UERLSessionSubsystem.generated.h"

class UUERLFrameGate;

/** GameInstance entry point for launch/attach-independent Worker assembly. */
UCLASS()
class UERLWORKER_API UUERLSessionSubsystem final : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	static EUERLCommandLineParseResult ParseCommandLine(
		const TCHAR* CommandLine,
		FUERLWorkerLaunchConfig& OutConfig,
		FString& OutError);

	bool StartFromCommandLine();
	bool StartAttached(const FUERLWorkerLaunchConfig& Config, FString& OutError);
	void Shutdown();
	bool IsSessionActive() const { return bSessionActivated; }
	const FUERLWorkerLaunchConfig& GetActiveConfig() const { return ActiveConfig; }

private:
	bool StartSession(const FUERLWorkerLaunchConfig& Config, FString& OutError);
	void HandleFirstBeginFrame();
	void HandleSessionEnded(EUERLSessionEndReason Reason);
	void ShutdownSession();

	bool bSessionActivated = false;
	bool bDeinitializing = false;
	FUERLWorkerLaunchConfig ActiveConfig;
	FDelegateHandle FirstBeginFrameHandle;

	UPROPERTY(Transient)
	TObjectPtr<UUERLFrameGate> FrameGate = nullptr;
};
