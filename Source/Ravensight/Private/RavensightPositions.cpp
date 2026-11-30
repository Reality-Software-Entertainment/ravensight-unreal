// Copyright 2026 Reality Software Entertainment. MIT licensed.

#include "RavensightPositions.h"

#include <cmath>

namespace RavensightPositions
{
	const TCHAR* EventName()
	{
		return TEXT("rs_position");
	}

	int32 IntervalFromAnswer(bool bPresent, double Seconds)
	{
		if (!bPresent)
		{
			return 0;
		}
		static constexpr int32 Allowed[] = { 2, 5, 10, 30, 60 };
		for (const int32 Value : Allowed)
		{
			if (Seconds == static_cast<double>(Value))
			{
				return Value;
			}
		}
		return 0;
	}

	bool IsUsable(const FRavensightPosition& Position)
	{
		return std::isfinite(Position.X) && std::isfinite(Position.Y) && !Position.Level.IsEmpty();
	}
}

void FRavensightPositionSampler::SetInterval(int32 Seconds, double Now)
{
	IntervalSeconds = Seconds > 0 ? Seconds : 0;
	Sync(Now);
}

void FRavensightPositionSampler::SetHasGetter(bool bHas, double Now)
{
	bHasGetter = bHas;
	Sync(Now);
}

void FRavensightPositionSampler::Dispose()
{
	bDisposed = true;
	bHasGetter = false;
	RunningSeconds = 0;
	NextAt = 0.0;
}

void FRavensightPositionSampler::Sync(double Now)
{
	const bool bWant = bHasGetter && IntervalSeconds > 0 && !bDisposed;
	if (!bWant)
	{
		RunningSeconds = 0;
		NextAt = 0.0;
		return;
	}
	if (RunningSeconds == IntervalSeconds)
	{
		return;
	}
	RunningSeconds = IntervalSeconds;
	NextAt = Now + static_cast<double>(IntervalSeconds);
}

bool FRavensightPositionSampler::ConsumeDue(double Now)
{
	if (RunningSeconds <= 0 || Now < NextAt)
	{
		return false;
	}
	NextAt = Now + static_cast<double>(RunningSeconds);
	return true;
}

bool FRavensightPositionSampler::HasRoom(int32 SessionEpoch)
{
	if (CountedEpoch != SessionEpoch)
	{
		CountedEpoch = SessionEpoch;
		SampleCount = 0;
	}
	return SampleCount < RavensightPositions::MaxSamplesPerSession;
}

void FRavensightPositionSampler::CountSample(int32 SessionEpoch)
{
	if (CountedEpoch != SessionEpoch)
	{
		CountedEpoch = SessionEpoch;
		SampleCount = 0;
	}
	++SampleCount;
}

bool FRavensightPositionSampler::ClaimShapeWarning()
{
	if (bShapeWarned)
	{
		return false;
	}
	bShapeWarned = true;
	return true;
}

bool FRavensightPositionSampler::ClaimGetterWarning()
{
	if (bGetterWarned)
	{
		return false;
	}
	bGetterWarned = true;
	return true;
}
