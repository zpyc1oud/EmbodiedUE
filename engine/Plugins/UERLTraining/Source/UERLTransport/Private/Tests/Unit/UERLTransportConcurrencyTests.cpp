#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IPAddress.h"
#include "Misc/AutomationTest.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "Dom/JsonObject.h"
#include "UERLBridgeServer.h"
#include "UERLJson.h"
#include "UERLProtocol.h"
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

	class FShutdownOkBridgeHandler final : public IBridgeRequestHandler
	{
	public:
		virtual void SubmitAndWait(FUERLBridgeRequest& InOutRequest) override
		{
			if (InOutRequest.Type == EUERLBridgeRequestType::Shutdown)
			{
				InOutRequest.bOk = true;
				return;
			}
			InOutRequest.Fail(UERLBridgeError::ShuttingDown, TEXT("unexpected request"));
		}
		virtual void NotifyBridgeDisconnected() override {}
		virtual void NotifyBridgeShutdownComplete() override {}
	};

	bool SendAllLoopback(FSocket* Client, const uint8* Data, int32 NumBytes)
	{
		int32 Total = 0;
		while (Total < NumBytes)
		{
			int32 Sent = 0;
			if (!Client->Send(Data + Total, NumBytes - Total, Sent) || Sent <= 0)
			{
				return false;
			}
			Total += Sent;
		}
		return true;
	}

	bool RecvAllLoopback(FSocket* Client, uint8* Data, int32 NumBytes, double TimeoutSeconds)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		int32 Total = 0;
		while (Total < NumBytes && FPlatformTime::Seconds() < Deadline)
		{
			if (!Client->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(20)))
			{
				continue;
			}
			int32 Read = 0;
			if (!Client->Recv(Data + Total, NumBytes - Total, Read) || Read <= 0)
			{
				return false;
			}
			Total += Read;
		}
		return Total == NumBytes;
	}

	bool SendProtocolFrame(
		FSocket* Client,
		uint16 ProtocolMajor,
		uint16 ProtocolMinor,
		UERLProtocol::EMessage Message,
		uint64 Sequence,
		const FGuid& SessionId,
		const TArray<uint8>& Payload)
	{
		UERLProtocol::FFrameHeader Header;
		Header.ProtocolMajor = ProtocolMajor;
		Header.ProtocolMinor = ProtocolMinor;
		Header.Message = Message;
		Header.Flags = UERLProtocol::Request;
		Header.PayloadLength = Payload.Num();
		Header.Sequence = Sequence;
		Header.Session = SessionId;
		Header.LayoutId = 0;
		uint8 HeaderBytes[UERLProtocol::FrameHeaderSize];
		Header.Encode(HeaderBytes);
		return SendAllLoopback(Client, HeaderBytes, UERLProtocol::FrameHeaderSize)
			&& (Payload.IsEmpty() || SendAllLoopback(Client, Payload.GetData(), Payload.Num()));
	}

	bool RecvProtocolFrame(
		FSocket* Client,
		UERLProtocol::FFrameHeader& OutHeader,
		TArray<uint8>& OutPayload,
		double TimeoutSeconds,
		FString& OutError)
	{
		uint8 HeaderBytes[UERLProtocol::FrameHeaderSize];
		if (!RecvAllLoopback(Client, HeaderBytes, UERLProtocol::FrameHeaderSize, TimeoutSeconds))
		{
			OutError = TEXT("timed out reading response header");
			return false;
		}
		if (!UERLProtocol::FFrameHeader::Decode(HeaderBytes, OutHeader, OutError))
		{
			return false;
		}
		OutPayload.SetNumUninitialized(OutHeader.PayloadLength);
		if (OutHeader.PayloadLength > 0
			&& !RecvAllLoopback(Client, OutPayload.GetData(), OutPayload.Num(), TimeoutSeconds))
		{
			OutError = TEXT("timed out reading response payload");
			return false;
		}
		return true;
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
	Server.Stop();
	DestroyClientSocket(Client);
	TestEqual(TEXT("GetBoundPort resets to 0 after Stop"), Server.GetBoundPort(), 0);
	AddInfo(TEXT("[VERIFY] PR-3: Port=0 binds OS ephemeral port, exposes GetBoundPort(), and resets on Stop()"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSocketReusableReceiveBufferTest,
	"UERL.Unit.Transport.SocketReusableReceiveBuffer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSocketReusableReceiveBufferTest::RunTest(const FString& Parameters)
{
	using namespace UERLTransportConcurrencyTestsPrivate;

	FShutdownOkBridgeHandler Handler;
	FUERLBridgeCapabilities Capabilities;
	FUERLBridgeServerConfig Config;
	Config.Port = 0;
	Config.HandshakeTimeoutMs = 5000;
	Config.RequestTimeoutMs = 5000;

	FUERLBridgeServer Server;
	FString Error;
	if (!TestTrue(TEXT("SocketBridge starts"), Server.Start(Config, Capabilities, Handler, Error)))
	{
		AddError(Error);
		return false;
	}

	FSocket* Client = ConnectLoopbackClient(Server.GetBoundPort());
	if (!TestNotNull(TEXT("loopback client connected"), Client))
	{
		Server.Stop();
		return false;
	}

	const FGuid SessionId(0x11223344u, 0x55664778u, 0x899aabbcu, 0xddeeff00u);
	const FString Padding = FString::ChrN(512, TEXT('x'));
	const FString HelloJson = FString::Printf(
		TEXT("{\"supported_protocols\":[{\"major\":%d,\"min_minor\":%d,\"max_minor\":%d}],")
		TEXT("\"client_name\":\"test\",\"client_version\":\"1.0\",\"extensions\":{\"pad\":\"%s\"}}"),
		UERLProtocol::Major,
		UERLProtocol::Minor,
		UERLProtocol::Minor,
		*Padding);
	const TArray<uint8> HelloPayload = UERLJson::ToUtf8(HelloJson);
	const TArray<uint8> ShutdownPayload = UERLJson::ToUtf8(TEXT("{\"reason\":\"ok\"}"));
	TestTrue(TEXT("Hello frame is strictly larger than following Shutdown frame"),
		HelloPayload.Num() > ShutdownPayload.Num() * 10);

	const bool bSentHello = SendProtocolFrame(
		Client, 0, 0, UERLProtocol::EMessage::Hello, 1, SessionId, HelloPayload);
	TestTrue(TEXT("large Hello frame sent"), bSentHello);

	UERLProtocol::FFrameHeader HelloRespHeader;
	TArray<uint8> HelloRespPayload;
	const bool bGotHello = bSentHello && RecvProtocolFrame(Client, HelloRespHeader, HelloRespPayload, 2.0, Error);
	TestTrue(TEXT("Hello response received"), bGotHello);
	if (bGotHello)
	{
		TestEqual(TEXT("Hello response message type"), HelloRespHeader.Message, UERLProtocol::EMessage::Hello);
		TestEqual(TEXT("Hello response flags"), HelloRespHeader.Flags, UERLProtocol::Response);
		TestEqual(TEXT("Hello response sequence"), HelloRespHeader.Sequence, static_cast<uint64>(1));
	}

	const bool bSentShutdown = bGotHello && SendProtocolFrame(
		Client, UERLProtocol::Major, UERLProtocol::Minor, UERLProtocol::EMessage::Shutdown, 2, SessionId, ShutdownPayload);
	TestTrue(TEXT("short Shutdown frame sent after large Hello"), bSentShutdown);

	UERLProtocol::FFrameHeader ShutdownRespHeader;
	TArray<uint8> ShutdownRespPayload;
	const bool bGotShutdown = bSentShutdown
		&& RecvProtocolFrame(Client, ShutdownRespHeader, ShutdownRespPayload, 2.0, Error);
	TestTrue(TEXT("Shutdown response received without stale tail bytes"), bGotShutdown);
	if (bGotShutdown)
	{
		TestEqual(TEXT("Shutdown response message type"), ShutdownRespHeader.Message, UERLProtocol::EMessage::Shutdown);
		TestEqual(TEXT("Shutdown response flags"), ShutdownRespHeader.Flags, UERLProtocol::Response);
		TestEqual(TEXT("Shutdown response sequence"), ShutdownRespHeader.Sequence, static_cast<uint64>(2));
		TSharedPtr<FJsonObject> ParsedShutdown;
		FString ParseError;
		TestTrue(TEXT("Shutdown response JSON parses cleanly"),
			UERLJson::ParseStrictObject(ShutdownRespPayload, ParsedShutdown, ParseError));
	}

	Server.Stop();
	DestroyClientSocket(Client);
	AddInfo(TEXT("[VERIFY] PR-4: consecutive variable-length frames reuse ReceiveBuffer with zero stale tail bytes"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLSocketImmediateCloseWithoutStopTest,
	"UERL.Unit.Transport.SocketImmediateCloseWithoutStop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLSocketImmediateCloseWithoutStopTest::RunTest(const FString& Parameters)
{
	using namespace UERLTransportConcurrencyTestsPrivate;

	FNoopBridgeHandler Handler;
	FUERLBridgeCapabilities Capabilities;
	FUERLBridgeServerConfig Config;
	Config.Port = 0;
	Config.HandshakeTimeoutMs = 200;
	Config.RequestTimeoutMs = 200;

	FUERLBridgeServer Server;
	FString Error;
	if (!TestTrue(TEXT("SocketBridge starts"), Server.Start(Config, Capabilities, Handler, Error)))
	{
		AddError(Error);
		return false;
	}

	FSocket* Client = ConnectLoopbackClient(Server.GetBoundPort());
	if (!TestNotNull(TEXT("loopback client connected"), Client))
	{
		Server.Stop();
		return false;
	}

	// Send an incomplete frame header and keep the server running without calling Stop().
	AddExpectedError(TEXT("SocketBridge receive failed: deadline, disconnect, or partial header"), EAutomationExpectedErrorFlags::Contains, 1);
	uint8 PartialHeader[17] = {};
	TestTrue(TEXT("partial header sent"), SendAllLoopback(Client, PartialHeader, sizeof(PartialHeader)));

	const double WaitStart = FPlatformTime::Seconds();
	const double Deadline = WaitStart + 1.5;
	bool bObservedPeerClose = false;
	uint8 Probe = 0;
	while (FPlatformTime::Seconds() < Deadline)
	{
		if (!Client->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(20)))
		{
			continue;
		}
		int32 Read = 0;
		if (!Client->Recv(&Probe, 1, Read) || Read <= 0)
		{
			bObservedPeerClose = true;
			break;
		}
	}
	const double CloseElapsed = FPlatformTime::Seconds() - WaitStart;

	TestTrue(TEXT("peer socket closes without waiting for Server.Stop()"), bObservedPeerClose);
	TestTrue(TEXT("peer close completes promptly after handshake deadline"), CloseElapsed < 1.5);
	TestEqual(TEXT("GetBoundPort resets to 0 once IO loop closes transport"), Server.GetBoundPort(), 0);

	Server.Stop();
	DestroyClientSocket(Client);
	return bObservedPeerClose && CloseElapsed < 1.5;
}

#endif
