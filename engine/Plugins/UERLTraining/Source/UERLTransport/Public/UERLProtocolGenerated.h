#pragma once

// Generated from protocol/bridge_protocol.json. DO NOT EDIT.
// Regenerate with: uv run python scripts/generate_protocol.py

#include "CoreMinimal.h"

namespace UERLProtocol
{
	/** Define protocol constants and payload limits for the SocketBridge frame boundary. */
	constexpr uint32 Magic = 0x5545524C;
	constexpr uint16 Major = 2;
	constexpr uint16 Minor = 0;
	constexpr int32 FrameHeaderSize = 48;
	constexpr uint32 MaxControlPayloadBytes = 1048576;
	constexpr uint32 MaxDataPayloadBytes = 67108864;

	/** Identify the payload semantics carried by a frame. */
	enum class EMessage : uint16
	{
		Hello = 0x0001,
		Initialize = 0x0002,
		InitialState = 0x0003,
		Ready = 0x0004,
		Shutdown = 0x0005,
		Error = 0x00FF,
		Step = 0x0101,
		Reset = 0x0102,
		Event = 0x0103,
	};

	/** Identify the direction and transaction flags carried by a frame. */
	enum EFlags : uint16
	{
		Request = 0x0001,
		Response = 0x0002,
		Error = 0x0004,
		MoreFrames = 0x0008,
	};

	constexpr uint16 KnownFlags = Request | Response | Error | MoreFrames;

	/** Return whether a message opcode is defined by the protocol schema. */
	constexpr bool IsKnownMessage(EMessage Message)
	{
		switch (Message)
		{
		case EMessage::Hello:
		case EMessage::Initialize:
		case EMessage::InitialState:
		case EMessage::Ready:
		case EMessage::Shutdown:
		case EMessage::Error:
		case EMessage::Step:
		case EMessage::Reset:
		case EMessage::Event:
			return true;
		default:
			return false;
		}
	}

	/** Return whether a message uses the control-plane payload limit. */
	constexpr bool IsControlMessage(EMessage Message)
	{
		switch (Message)
		{
		case EMessage::Hello:
		case EMessage::Initialize:
		case EMessage::Ready:
		case EMessage::Shutdown:
		case EMessage::Error:
		case EMessage::Event:
			return true;
		default:
			return false;
		}
	}
}

/** Define stable Worker error categories returned through the Bridge seam. */
namespace UERLBridgeError
{
	constexpr int32 Ok = 0;
	constexpr int32 VersionMismatch = 1;
	constexpr int32 ConfigRejected = 2;
	constexpr int32 TransportFailure = 3;
	constexpr int32 ProtocolViolation = 4;
	constexpr int32 PhysicsInvalid = 5;
	constexpr int32 WorkerFatal = 6;
	constexpr int32 NotReady = 7;
	constexpr int32 AlreadyInflight = 8;
	constexpr int32 ShuttingDown = 9;
}
