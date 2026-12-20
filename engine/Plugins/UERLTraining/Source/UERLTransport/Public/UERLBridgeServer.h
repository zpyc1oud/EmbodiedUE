#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLBridgeTypes.h"

struct FUERLBridgeServerConfig
{
	int32 Port = 0;
	uint32 HandshakeTimeoutMs = 30000;
	uint32 RequestTimeoutMs = 30000;
	FString PerformancePath;

	bool IsValid() const
	{
		return Port >= 0 && Port <= 65535 && HandshakeTimeoutMs > 0 && RequestTimeoutMs > 0;
	}
};

struct FUERLBridgeCapabilities
{
	bool bHeadless = true;
	bool bViewport = true;
	FString ActivePresentationMode = TEXT("none");
};

class UERLTRANSPORT_API FUERLBridgeServer
{
public:
	FUERLBridgeServer();
	~FUERLBridgeServer();

	FUERLBridgeServer(const FUERLBridgeServer&) = delete;
	FUERLBridgeServer& operator=(const FUERLBridgeServer&) = delete;

	bool Start(
		const FUERLBridgeServerConfig& Config,
		const FUERLBridgeCapabilities& Capabilities,
		IBridgeRequestHandler& Handler,
		FString& OutError);
	void Stop();
	bool IsRunning() const;
	int32 GetBoundPort() const;

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
