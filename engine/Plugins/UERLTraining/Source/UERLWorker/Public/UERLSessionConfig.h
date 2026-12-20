#pragma once

#include "CoreMinimal.h"
#include "UERLBridgeServer.h"

enum class EUERLPresentationMode : uint8
{
	None,
	Viewport,
	Gameplay,
};

enum class EUERLSessionOwnership : uint8
{
	Process,
	Attached,
};

enum class EUERLSessionEndReason : uint8
{
	GracefulShutdown,
	BridgeDisconnected,
	WorkerFatal,
};

enum class EUERLCommandLineParseResult : uint8
{
	Inactive,
	Valid,
	Invalid,
};

namespace UERLProcessExitCode
{
	constexpr uint8 Success = 0;
	constexpr uint8 RuntimeFailure = 1;
	constexpr uint8 StartupFailure = 2;
}

struct FUERLWorkerLaunchConfig
{
	FUERLBridgeServerConfig Bridge;
	EUERLPresentationMode PresentationMode = EUERLPresentationMode::None;
	EUERLSessionOwnership Ownership = EUERLSessionOwnership::Process;
	FString PortFilePath;
	bool bAutoReattach = false;

	bool IsValid() const
	{
		return Bridge.IsValid() && (!bAutoReattach || Ownership == EUERLSessionOwnership::Attached);
	}
};
