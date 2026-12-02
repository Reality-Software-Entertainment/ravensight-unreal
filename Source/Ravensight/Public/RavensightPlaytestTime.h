// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// The playtest pause hook for Unreal: lets a Ravensight playtest freeze the
// game's clock between the playtester's decisions. It starts only when the
// playtest runner launched a Windows, macOS or Linux game with
// RAVENSIGHT_PLAYTEST_CONTROL, RAVENSIGHT_PLAYTEST_TOKEN and
// RAVENSIGHT_PLAYTEST_RUN_ID set; never in the editor, a player's build,
// mobile or consoles. The game connects to the runner on 127.0.0.1 and both
// sides prove the per launch secret by challenge and response (the secret is
// never sent); nothing is obeyed before the runner has proved it. A pause
// always ends: after its timeout, and at once if the runner goes away.
// Nothing is sent to Ravensight.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Tickable.h"
#include "RavensightPlaytestTime.generated.h"

class FSocket;
namespace RavensightPlaytest { class Channel; }

/** Called with the scale to run at (0 means paused); return true when applied. */
DECLARE_DELEGATE_RetVal_OneParam(bool, FRavensightPlaytestTimeScale, float);

UCLASS()
class RAVENSIGHT_API URavensightPlaytestTimeSubsystem : public UGameInstanceSubsystem, public FTickableGameObject
{
	GENERATED_BODY()

public:
	/** Set false before the game instance starts to switch the hook off. */
	static bool bEnabled;
	/** A game with its own clock takes over from SetGamePaused and time dilation. */
	static FRavensightPlaytestTimeScale OnPlaytestTimeScale;
	/** With OnPlaytestTimeScale: true when nothing on real time moves while paused. */
	static bool bUnscaledTimeStops;

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	bool IsConnectedToRunner() const;

	// FTickableGameObject
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(URavensightPlaytestTimeSubsystem, STATGROUP_Tickables); }
	virtual bool IsTickable() const override { return Channel.IsValid(); }
	virtual bool IsTickableWhenPaused() const override { return true; }
	virtual ETickableTickType GetTickableTickType() const override { return IsTemplate() ? ETickableTickType::Never : ETickableTickType::Conditional; }

private:
	bool Apply(double Scale);
	bool Pump();
	void CloseSocket();

	TSharedPtr<RavensightPlaytest::Channel> Channel;
	FSocket* Socket = nullptr;
	int32 Port = 0;
	int32 Attempts = 0;
	double NextAttempt = 0.0;
	double LastSeconds = 0.0;
	bool bConnected = false;
	bool bCallback = false;
	float InitialDilation = 1.0f;
};
