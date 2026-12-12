#include "UERLTransportAdapter.h"

#include "IPAddress.h"
#include "HAL/PlatformTime.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

namespace
{
	class FUERLSocketBridgeTransport final : public IUERLTransport
	{
	public:
		virtual ~FUERLSocketBridgeTransport() override { Close(); }

		virtual bool Listen(int32 Port, FString& OutError) override
		{
			BoundPort = 0;
			bInterrupted.Store(false);
			if (Port < 0 || Port > 65535)
			{
				OutError = FString::Printf(TEXT("SocketBridge port %d is out of range"), Port);
				return false;
			}
			Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
			if (!Subsystem) { OutError = TEXT("socket subsystem unavailable"); return false; }
			TSharedRef<FInternetAddr> Address = Subsystem->CreateInternetAddr();
			bool bIpValid = false;
			Address->SetIp(TEXT("127.0.0.1"), bIpValid);
			Address->SetPort(Port);
			if (!bIpValid) { OutError = TEXT("invalid loopback address"); return false; }
			Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("uerl-socket-bridge-listener"), false);
			if (!Listener) { OutError = TEXT("cannot create listener socket"); return false; }
			Listener->SetReuseAddr(true);
			if (!Listener->Bind(*Address) || !Listener->Listen(1))
			{
				OutError = FString::Printf(TEXT("SocketBridge bind/listen failed on port %d"), Port);
				Close();
				return false;
			}
			const int32 ActualPort = Listener->GetPortNo();
			if (ActualPort <= 0 || ActualPort > 65535)
			{
				OutError = FString::Printf(TEXT("SocketBridge resolved invalid bound port %d"), ActualPort);
				Close();
				return false;
			}
			BoundPort = ActualPort;
			return true;
		}

		virtual int32 GetBoundPort() const override { return BoundPort; }

		virtual bool Accept(uint32 TimeoutMs, const FThreadSafeBool& StopRequested, FString& OutError) override
		{
			const double Deadline = FPlatformTime::Seconds() + TimeoutMs / 1000.0;
			const FTimespan WaitSlice = FTimespan::FromMilliseconds(10);
			while (!bInterrupted.Load() && !StopRequested && FPlatformTime::Seconds() < Deadline)
			{
				bool bPending = false;
				if (Listener && Listener->WaitForPendingConnection(bPending, WaitSlice) && bPending)
				{
					if (bInterrupted.Load() || StopRequested) { break; }
					Connection = Listener->Accept(TEXT("uerl-socket-bridge-session"));
					if (Connection)
					{
						Connection->SetNonBlocking(true);
						Connection->SetNoDelay(true);
						return true;
					}
				}
			}
			OutError = (bInterrupted.Load() || StopRequested)
				? TEXT("transport stopped")
				: TEXT("accept deadline expired");
			return false;
		}

		bool IsWouldBlock() const
		{
			return Subsystem && Subsystem->GetLastErrorCode() == SE_EWOULDBLOCK;
		}

		enum class ETransferStep : uint8
		{
			Progress,
			WouldBlock,
			Failed,
		};

		template <typename StepFn>
		bool TransferExact(ESocketWaitConditions::Type Condition, int32 NumBytes, double DeadlineSeconds,
			const FThreadSafeBool& StopRequested, StepFn&& Step)
		{
			if (!Connection) { return false; }
			const FTimespan WaitSlice = FTimespan::FromMilliseconds(10);
			int32 Total = 0;
			while (Total < NumBytes && !bInterrupted.Load() && !StopRequested && FPlatformTime::Seconds() < DeadlineSeconds)
			{
				int32 Moved = 0;
				const ETransferStep Result = Step(Total, NumBytes - Total, Moved);
				if (Result == ETransferStep::Progress)
				{
					Total += Moved;
					continue;
				}
				if (Result == ETransferStep::Failed) { return false; }
				Connection->Wait(Condition, WaitSlice);
			}
			return Total == NumBytes;
		}

		virtual bool ReadExact(uint8* Buffer, int32 NumBytes, double DeadlineSeconds,
			const FThreadSafeBool& StopRequested) override
		{
			return TransferExact(ESocketWaitConditions::WaitForRead, NumBytes, DeadlineSeconds, StopRequested,
				[this, Buffer](int32 Offset, int32 Remaining, int32& OutMoved)
				{
					if (!Connection->Recv(Buffer + Offset, Remaining, OutMoved)) { return ETransferStep::Failed; }
					return OutMoved > 0 ? ETransferStep::Progress : ETransferStep::WouldBlock;
				});
		}

		virtual bool WriteExact(const uint8* Buffer, int32 NumBytes, double DeadlineSeconds,
			const FThreadSafeBool& StopRequested) override
		{
			return TransferExact(ESocketWaitConditions::WaitForWrite, NumBytes, DeadlineSeconds, StopRequested,
				[this, Buffer](int32 Offset, int32 Remaining, int32& OutMoved)
				{
					if (Connection->Send(Buffer + Offset, Remaining, OutMoved))
					{
						return OutMoved > 0 ? ETransferStep::Progress : ETransferStep::Failed;
					}
					return IsWouldBlock() ? ETransferStep::WouldBlock : ETransferStep::Failed;
				});
		}

		virtual void WaitForPeerClose(uint32 TimeoutMs, const FThreadSafeBool& StopRequested) override
		{
			const double Deadline = FPlatformTime::Seconds() + TimeoutMs / 1000.0;
			const FTimespan WaitSlice = FTimespan::FromMilliseconds(10);
			uint8 Probe = 0;
			while (Connection && !bInterrupted.Load() && !StopRequested && FPlatformTime::Seconds() < Deadline)
			{
				if (!Connection->Wait(ESocketWaitConditions::WaitForRead, WaitSlice))
				{
					continue;
				}
				if (bInterrupted.Load() || StopRequested)
				{
					return;
				}
				int32 Read = 0;
				if (!Connection->Recv(&Probe, 1, Read) || Read <= 0)
				{
					return;
				}
			}
		}

		virtual void Interrupt() override
		{
			bInterrupted.Store(true);
		}

		virtual void Close() override
		{
			bInterrupted.Store(true);
			if (Connection && Subsystem)
			{
				Connection->SetLinger(true, 1);
				Connection->Close();
				Subsystem->DestroySocket(Connection);
			}
			if (Listener && Subsystem)
			{
				Listener->Close();
				Subsystem->DestroySocket(Listener);
			}
			Connection = nullptr;
			Listener = nullptr;
			Subsystem = nullptr;
			BoundPort = 0;
		}

	private:
		ISocketSubsystem* Subsystem = nullptr;
		FSocket* Listener = nullptr;
		FSocket* Connection = nullptr;
		int32 BoundPort = 0;
		TAtomic<bool> bInterrupted{ false };
	};
}

TUniquePtr<IUERLTransport> MakeUERLSocketTransport()
{
	return MakeUnique<FUERLSocketBridgeTransport>();
}

bool FUERLInMemoryTransport::Listen(int32 Port, FString& OutError)
{
	bInterrupted.Store(false);
	ReadOffset = 0;
	if (Port < 0 || Port > 65535)
	{
		BoundPort = 0;
		return false;
	}
	BoundPort = Port == 0 ? 1 : Port;
	return true;
}

bool FUERLInMemoryTransport::Accept(uint32 TimeoutMs, const FThreadSafeBool& StopRequested, FString& OutError)
{
	return !StopRequested && !bInterrupted.Load();
}

bool FUERLInMemoryTransport::ReadExact(
	uint8* Buffer, int32 NumBytes, double DeadlineSeconds, const FThreadSafeBool& StopRequested)
{
	if (bInterrupted.Load() || StopRequested || NumBytes < 0 || Incoming.Num() - ReadOffset < NumBytes) { return false; }
	FMemory::Memcpy(Buffer, Incoming.GetData() + ReadOffset, NumBytes);
	ReadOffset += NumBytes;
	return true;
}

bool FUERLInMemoryTransport::WriteExact(
	const uint8* Buffer, int32 NumBytes, double DeadlineSeconds, const FThreadSafeBool& StopRequested)
{
	if (bInterrupted.Load() || StopRequested || NumBytes < 0) { return false; }
	Outgoing.Append(Buffer, NumBytes);
	return true;
}

void FUERLInMemoryTransport::Close()
{
	Incoming.Reset();
	Outgoing.Reset();
	ReadOffset = 0;
	BoundPort = 0;
	bInterrupted.Store(true);
}

TArray<uint8> FUERLInMemoryTransport::DrainWritten()
{
	TArray<uint8> Result = MoveTemp(Outgoing);
	Outgoing.Reset();
	return Result;
}
