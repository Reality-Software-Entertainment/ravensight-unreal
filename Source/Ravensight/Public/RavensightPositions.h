// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// Sampled positions for Level heatmaps, engine free: the intervals a game's
// settings may give, what a usable position is, and the sampler's state (the
// timer, the per session cap and the warn once flags). The subsystem owns the
// game's getter and the ticker; it asks this sampler when a sample is due and
// whether one more fits in the session, then sends one rs_position event
// through TrackEventJson, so consent, the queue and batching apply.
//
// Nothing here touches UObject, JSON or HTTP, so RavensightPositions.spec.cpp
// runs in the host check as well as in the editor.

#pragma once

#include "CoreMinimal.h"

/** Where the player is: X and Y in the game's own units and the level's name. */
struct RAVENSIGHT_API FRavensightPosition
{
	double X = 0.0;
	double Y = 0.0;
	FString Level;

	FRavensightPosition() = default;
	FRavensightPosition(double InX, double InY, const FString& InLevel)
		: X(InX)
		, Y(InY)
		, Level(InLevel)
	{
	}
};

namespace RavensightPositions
{
	/** The most position samples one session sends. */
	inline constexpr int32 MaxSamplesPerSession = 3600;

	/** The event name of one sample. */
	RAVENSIGHT_API const TCHAR* EventName();

	/**
	 * The interval a settings or session answer gives, in whole seconds:
	 * 2, 5, 10, 30 or 60. bPresent false (no positionSampling, no
	 * intervalSeconds, or not a number), 0, 1 and anything else is 0, off.
	 */
	RAVENSIGHT_API int32 IntervalFromAnswer(bool bPresent, double Seconds);

	/** Finite X and Y and a level name that is not empty. */
	RAVENSIGHT_API bool IsUsable(const FRavensightPosition& Position);
}

/**
 * The sampling state of one client. Times are monotonic seconds from the
 * caller. Running needs a getter, an interval from the server and no
 * Dispose. A change of interval restarts the timer from that moment; the
 * timer never catches up on missed ticks.
 */
struct RAVENSIGHT_API FRavensightPositionSampler
{
	/** A settings or session answer. 0 stops the timer. */
	void SetInterval(int32 Seconds, double Now);

	/** The game handed over a getter (true) or stopped sampling (false). */
	void SetHasGetter(bool bHas, double Now);

	/** Stops for good: nothing runs again on this sampler. */
	void Dispose();

	bool IsRunning() const { return RunningSeconds > 0; }
	int32 GetInterval() const { return IntervalSeconds; }
	bool IsDisposed() const { return bDisposed; }

	/** True when an interval has passed since the last tick (or the start); moves the timer on. */
	bool ConsumeDue(double Now);

	/** True when one more sample fits in this session. A new SessionEpoch starts the count again. */
	bool HasRoom(int32 SessionEpoch);

	/** One sample was queued in this session. */
	void CountSample(int32 SessionEpoch);

	int32 GetSamplesThisSession() const { return SampleCount; }

	/** True the first time only: a getter gave a position that is not usable. */
	bool ClaimShapeWarning();

	/** True the first time only: the getter could not be called (an unbound Blueprint delegate). */
	bool ClaimGetterWarning();

private:
	void Sync(double Now);

	int32 IntervalSeconds = 0;
	int32 RunningSeconds = 0;
	double NextAt = 0.0;
	bool bHasGetter = false;
	bool bDisposed = false;
	int32 CountedEpoch = -1;
	int32 SampleCount = 0;
	bool bShapeWarned = false;
	bool bGetterWarned = false;
};
