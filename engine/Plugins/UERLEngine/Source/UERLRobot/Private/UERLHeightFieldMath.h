#pragma once

// UE-independent arithmetic shared by the offline bake and runtime grid reader.
namespace UERLHeightFieldMath
{
	struct FInterval { double Low; double High; };
	inline constexpr double ContactToleranceCm = 0.01;

	// Caller guarantees Width * Height fits an int. Rejected samples never touch a border cell.
	inline int CellIndex(double GX, double GY, int Width, int Height)
	{
		if (!(GX >= 0.0 && GX < Width && GY >= 0.0 && GY < Height)) { return -1; }
		return static_cast<int>(GY) * Width + static_cast<int>(GX);
	}

	// Sorted by low endpoint. Touching solids form a staircase, a gap is a second floor.
	inline bool FindSingleTop(const FInterval* Sorted, int Count, double& Top)
	{
		if (Count <= 0) { return false; }
		Top = Sorted[0].High;
		for (int I = 1; I < Count; ++I)
		{
			if (Sorted[I].Low > Top + ContactToleranceCm) { return false; }
			if (Sorted[I].High > Top) { Top = Sorted[I].High; }
		}
		return true;
	}
}
