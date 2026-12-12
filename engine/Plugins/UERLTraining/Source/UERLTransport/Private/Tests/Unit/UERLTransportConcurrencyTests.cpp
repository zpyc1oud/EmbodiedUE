#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IPAddress.h"
#include "Misc/AutomationTest.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "UERLBridgeServer.h"
#include "UERLTransportAdapter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLTransportConcurrencyTestsPrivate
{
	class FNoopBridgeHandler final : public IBridgeRequestHandler
	{
	public:
		virtual void SubmitAndWait(FUERLBridgeRequest& InOutRequest) override
		{
			InOutRequest.Fail(UERLBridgeError::ShuttingDown, TEXT("noop test handler"));
		}
		virtual void NotifyBridgeDisconnected() override {}
		virtual void NotifyBridgeShutdownComplete() override {}
	};

	int32 AllocateLoopbackPort()
	{
		ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		if (!Subsystem) { return 0; }
		TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr();
		bool bValid = false;
		Addr->SetIp(TEXT("127.0.0.1"), bValid);
		Addr->SetPort(0);
		if (!bValid) { return 0; }
		FSocket* Probe = Subsystem->CreateSocket(NAME_Stream, TEXT("uerl-concurrency-port-probe"), false);
		if (!Probe) { return 0; }
		int32 Port = 0;
		if (Probe->Bind(*Addr))
		{
			Port = Probe->GetPortNo();
		}
		Probe->Close();
		Subsystem->DestroySocket(Probe);
		return Port;
	}

	FSocket* ConnectLoopbackClient(int32 Port)
	{
		ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		if (!Subsystem || Port <= 0) { return nullptr; }
		TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr();
		bool bValid = false;
		Addr->SetIp(TEXT("127.0.0.1"), bValid);
		Addr->SetPort(Port);
		if (!bValid) { return nullptr; }
		FSocket* Client = Subsystem->CreateSocket(NAME_Stream, TEXT("uerl-concurrency-test-client"), false);
		if (!Client) { return nullptr; }
		if (!Client->Connect(*Addr))
		{
			Client->Close();
			Subsystem->DestroySocket(Client);
			return nullptr;
		}
		return Client;
	}

	void DestroyClientSocket(FSocket* Client)
	{
		if (!Client) { return; }
		if (ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
		{
			Client->Close();
			Subsystem->DestroySocket(Client);
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSocketAcceptInterruptStressTest,
	"UERL.Unit.Transport.SocketAcceptInterruptStress",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSocketAcceptInterruptStressTest::RunTest(const FString& Parameters)
{
	using namespace UERLTransportConcurrencyTestsPrivate;

	FNoopBridgeHandler Handler;
	FUERLBridgeCapabilities Capabilities;
	constexpr int32 Iterations = 10;
	for (int32 Index = 0; Index < Iterations; ++Index)
	{
		const int32 Port = AllocateLoopbackPort();
		if (!TestTrue(TEXT("allocated ephemeral loopback port"), Port > 0)) { return false; }

		FUERLBridgeServerConfig Config;
		Config.Port = Port;
		Config.HandshakeTimeoutMs = 5000;
		Config.RequestTimeoutMs = 5000;

		FUERLBridgeServer Server;
		FString Error;
		if (!TestTrue(TEXT("SocketBridge starts"), Server.Start(Config, Capabilities, Handler, Error)))
		{
			AddError(Error);
			return false;
		}
		FPlatformProcess::Sleep(0.005f);
		const double StopStart = FPlatformTime::Seconds();
		Server.Stop();
		const double StopElapsed = FPlatformTime::Seconds() - StopStart;
		TestFalse(TEXT("SocketBridge stopped after Accept interrupt"), Server.IsRunning());
		TestTrue(TEXT("Accept interrupt completes well below handshake timeout"), StopElapsed < 2.0);
	}
	AddInfo(TEXT("[VERIFY] PR-2: repeated Start/Interrupt/Shutdown during active Accept completes cleanly"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSocketReadExactInterruptStressTest,
	"UERL.Unit.Transport.SocketReadExactInterruptStress",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSocketReadExactInterruptStressTest::RunTest(const FString& Parameters)
{
	using namespace UERLTransportConcurrencyTestsPrivate;

	FNoopBridgeHandler Handler;
	FUERLBridgeCapabilities Capabilities;
	constexpr int32 Iterations = 10;
	for (int32 Index = 0; Index < Iterations; ++Index)
	{
		const int32 Port = AllocateLoopbackPort();
		if (!TestTrue(TEXT("allocated ephemeral loopback port"), Port > 0)) { return false; }

		FUERLBridgeServerConfig Config;
		Config.Port = Port;
		Config.HandshakeTimeoutMs = 5000;
		Config.RequestTimeoutMs = 5000;

		FUERLBridgeServer Server;
		FString Error;
		if (!TestTrue(TEXT("SocketBridge starts"), Server.Start(Config, Capabilities, Handler, Error)))
		{
			AddError(Error);
			return false;
		}

		FSocket* Client = ConnectLoopbackClient(Port);
		if (!TestNotNull(TEXT("loopback client connected"), Client))
		{
			Server.Stop();
			return false;
		}
		// Let the I/O thread accept the socket and block inside ReadExact waiting for Hello.
		FPlatformProcess::Sleep(0.015f);
		const double StopStart = FPlatformTime::Seconds();
		Server.Stop();
		const double StopElapsed = FPlatformTime::Seconds() - StopStart;
		DestroyClientSocket(Client);

		TestFalse(TEXT("SocketBridge stopped after ReadExact interrupt"), Server.IsRunning());
		TestTrue(TEXT("ReadExact interrupt completes well below handshake timeout"), StopElapsed < 2.0);
	}
	AddInfo(TEXT("[VERIFY] PR-2: repeated Start/Interrupt/Shutdown during active ReadExact completes cleanly"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSocketEphemeralPortTest,
	"UERL.Unit.Transport.SocketEphemeralPort",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSocketEphemeralPortTest::RunTest(const FString& Parameters)
{
	using namespace UERLTransportConcurrencyTestsPrivate;

	FNoopBridgeHandler Handler;
	FUERLBridgeCapabilities Capabilities;

	FUERLBridgeServerConfig Config;
	Config.Port = 0;
	Config.HandshakeTimeoutMs = 5000;
	Config.RequestTimeoutMs = 5000;
	TestTrue(TEXT("Config with Port=0 is valid"), Config.IsValid());

	FUERLBridgeServer Server;
	TestEqual(TEXT("GetBoundPort is 0 before Start"), Server.GetBoundPort(), 0);

	FString Error;
	if (!TestTrue(TEXT("SocketBridge starts on ephemeral port 0"), Server.Start(Config, Capabilities, Handler, Error)))
	{
		AddError(Error);
		return false;
	}

	const int32 BoundPort = Server.GetBoundPort();
	TestTrue(TEXT("ephemeral port resolves to valid positive port"), BoundPort > 0 && BoundPort <= 65535);

	FSocket* Client = ConnectLoopbackClient(BoundPort);
	TestNotNull(TEXT("loopback client connects to resolved ephemeral port"), Client);
	DestroyClientSocket(Client);

	Server.Stop();
	TestEqual(TEXT("GetBoundPort resets to 0 after Stop"), Server.GetBoundPort(), 0);
	AddInfo(TEXT("[VERIFY] PR-3: Port=0 binds OS ephemeral port, exposes GetBoundPort(), and resets on Stop()"));
	return true;
}

#endif
