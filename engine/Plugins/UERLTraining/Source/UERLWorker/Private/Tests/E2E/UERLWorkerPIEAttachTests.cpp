#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#include "PhysicsEngine/PhysicsSettings.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "UERLBatchBinding.h"
#include "UERLFrameGate.h"
#include "UERLSafetyMonitor.h"
#include "UERLTerrainGenerator.h"
#include "UERLSessionSubsystem.h"
#include "UERLWorkerRuntime.h"

#include "Engine/Engine.h"
#include "Misc/App.h"

#include <limits>

#if WITH_EDITOR
#include "Editor.h"
#include "Engine/GameInstance.h"
#include "Tests/AutomationEditorCommon.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS


#if WITH_EDITOR

DEFINE_LATENT_AUTOMATION_COMMAND_THREE_PARAMETER(
	FStartUERLPIEAttachCommand,
	FAutomationTestBase*, Test,
	int32, Port,
	double, DeadlineSeconds);

bool FStartUERLPIEAttachCommand::Update()
{
	UWorld* PlayWorld = GEditor ? GEditor->PlayWorld : nullptr;
	UGameInstance* GameInstance = PlayWorld ? PlayWorld->GetGameInstance() : nullptr;
	UUERLSessionSubsystem* Session = GameInstance
		? GameInstance->GetSubsystem<UUERLSessionSubsystem>()
		: nullptr;
	if (!Session)
	{
		if (FPlatformTime::Seconds() >= DeadlineSeconds)
		{
			Test->AddError(TEXT("PIE GameInstance SessionSubsystem did not become available"));
			return true;
		}
		return false;
	}

	FUERLWorkerLaunchConfig Config;
	Config.Bridge.Port = Port;
	Config.PresentationMode = EUERLPresentationMode::None;
	FString Error;
	if (!Session->StartAttached(Config, Error))
	{
		Test->AddError(FString::Printf(TEXT("PIE StartAttached failed: %s"), *Error));
		return true;
	}
	Test->AddInfo(FString::Printf(TEXT("[VERIFY] AC-U5-PIE-001: PIE StartAttached listening port=%d"), Port));
	return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_THREE_PARAMETER(
	FVerifyUERLPIEAttachClosedCommand,
	FAutomationTestBase*, Test,
	int32, Port,
	double, DeadlineSeconds);

bool FVerifyUERLPIEAttachClosedCommand::Update()
{
	UWorld* PlayWorld = GEditor ? GEditor->PlayWorld : nullptr;
	UGameInstance* GameInstance = PlayWorld ? PlayWorld->GetGameInstance() : nullptr;
	UUERLSessionSubsystem* Session = GameInstance
		? GameInstance->GetSubsystem<UUERLSessionSubsystem>()
		: nullptr;
	if (!Session || Session->IsSessionActive())
	{
		if (FPlatformTime::Seconds() >= DeadlineSeconds)
		{
			Test->AddError(TEXT("attached PIE Session did not close before the deadline"));
			return true;
		}
		return false;
	}

	Test->TestNotNull(TEXT("PIE World survives attached Shutdown"), PlayWorld);
	Test->TestTrue(TEXT("attached Shutdown removes the Frame Gate"), !GEngine || GEngine->GetCustomTimeStep() == nullptr);

	FUERLWorkerLaunchConfig Config;
	Config.Bridge.Port = Port;
	Config.PresentationMode = EUERLPresentationMode::None;
	FString Error;
	if (!Session->StartAttached(Config, Error))
	{
		Test->AddError(FString::Printf(TEXT("second PIE StartAttached failed: %s"), *Error));
		return true;
	}
	Session->Shutdown();
	Test->TestFalse(TEXT("second attached Session cleans up without ending PIE"), Session->IsSessionActive());

	UUERLFrameGate* HostTimeStep = NewObject<UUERLFrameGate>(Session);
	GEngine->SetCustomTimeStep(HostTimeStep);
	Error.Reset();
	Test->TestFalse(TEXT("attach rejects a host-owned CustomTimeStep"), Session->StartAttached(Config, Error));
	Test->TestTrue(TEXT("rejected attach preserves the host-owned CustomTimeStep"),
		GEngine->GetCustomTimeStep() == HostTimeStep);
	GEngine->SetCustomTimeStep(nullptr);
	Test->AddInfo(TEXT("[VERIFY] AC-U5-PIE-002: PIE host supports cleanup and reattach"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPIEAttachIntegrationTest,
	"UERL.Harness.Worker.PIEAttach",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPIEAttachIntegrationTest::RunTest(const FString& Parameters)
{
	int32 Port = 0;
	if (!FParse::Value(FCommandLine::Get(), TEXT("uerltestpieattachport="), Port) || Port <= 0)
	{
		AddError(TEXT("-uerltestpieattachport is required"));
		return false;
	}
	ADD_LATENT_AUTOMATION_COMMAND(FStartPIECommand(false));
	ADD_LATENT_AUTOMATION_COMMAND(FStartUERLPIEAttachCommand(this, Port, FPlatformTime::Seconds() + 60.0));
	ADD_LATENT_AUTOMATION_COMMAND(FVerifyUERLPIEAttachClosedCommand(this, Port, FPlatformTime::Seconds() + 180.0));
	ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
	return true;
}

#endif

#endif
