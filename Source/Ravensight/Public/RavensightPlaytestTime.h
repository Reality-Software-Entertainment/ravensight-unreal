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

/**
 * The game's 3D view for a Ravensight playtest (PAUSE_HOOK_CONTRACT.md section
 * 9), in Unreal units: centimetres, Z up. The SDK converts to the contract's
 * metres with Y up. Only the local runner that launched the game reads it;
 * nothing is sent to Ravensight.
 */
struct FRavensightView3d
{
	FVector CameraLocation = FVector::ZeroVector;
	/** Need not be unit length; the SDK scales it. */
	FVector CameraForward = FVector::ForwardVector;
	FVector CameraUp = FVector::UpVector;
	/** Solid geometry within the near clip distance, not counting the pawn or what the camera rides on. */
	bool bCameraObstructed = false;
	FString ObstructedBy;
	bool bHasPlayer = false;
	FString PlayerName;
	FVector PlayerLocation = FVector::ZeroVector;
	/** Centimetres per second. */
	FVector PlayerVelocity = FVector::ZeroVector;
	bool bPlayerGrounded = false;
	/** The last move was blocked by a wall; false when the game cannot tell. */
	bool bPlayerAgainstWall = false;
	bool bHasWorld = false;
	/** The bounds of the level's static solid geometry. */
	FBox WorldBounds = FBox(ForceInit);
	/** The game's own pause (a pause menu), never the playtest's pause. */
	bool bGamePaused = false;
};

/** Fill the view and return true; return false when there is no 3D view right now. */
DECLARE_DELEGATE_RetVal_OneParam(bool, FRavensightPlaytestView3d, FRavensightView3d&);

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
	/**
	 * Set false to keep the pause hook but offer no 3D view. By default the
	 * runner can read the first player's camera manager and pawn (see
	 * RavensightPlaytestTime.cpp) to find a player stuck or fallen out of the
	 * world, a camera inside a wall or upside down, and moves that get nowhere.
	 */
	static bool bView3dEnabled;
	/** A game with another camera rig or player answers the view itself. */
	static FRavensightPlaytestView3d OnPlaytestView3d;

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
	/** The engine's (or the game's) view, in the contract's units; false for none. */
	bool ReadView(FRavensightView3d& Out);
	/** Each tick while the hook runs: whether the pawn's movement input is pushing into a wall. */
	void SampleWall();
	FBox LevelBounds(UWorld* World);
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
	bool bView3dOffered = false;
	float InitialDilation = 1.0f;
	/** A wall blocked the pawn's input since the runner last read the view. */
	bool bWallSinceRead = false;
	TWeakObjectPtr<UWorld> BoundsWorld;
	int32 BoundsLevels = -1;
	FBox Bounds = FBox(ForceInit);
};
