#pragma once

#include "CoreMinimal.h"
#include "UERLProtocolGenerated.h"

namespace UERLProtocol
{
	struct FFrameHeader
	{
		uint16 ProtocolMajor = Major;
		uint16 ProtocolMinor = Minor;
		EMessage Message = EMessage::Error;
		uint16 Flags = 0;
		uint32 PayloadLength = 0;
		uint64 Sequence = 0;
		FGuid Session;
		uint64 LayoutId = 0;

		bool IsControl() const;
		bool Validate(FString& OutError) const;
		void Encode(uint8 OutBytes[FrameHeaderSize]) const;
		static bool Decode(const uint8 Bytes[FrameHeaderSize], FFrameHeader& OutHeader, FString& OutError);
	};
}
