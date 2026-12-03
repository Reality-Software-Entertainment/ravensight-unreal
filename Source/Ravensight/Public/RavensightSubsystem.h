// Copyright 2026 Reality Software Entertainment. MIT licensed.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Engine/TimerHandle.h"
#include "Interfaces/IHttpRequest.h"
#include "RavensightErrorCapture.h"
#include "RavensightIdentify.h"
#include "RavensightPositions.h"
#include "RavensightProtocol.h"
#include "RavensightQueue.h"
#include "RavensightQueueFile.h"
#include "RavensightSettings.h"
#include "RavensightTypedEvents.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Templates/Function.h"
#include "RavensightSubsystem.generated.h"

class FJsonObject;
class FRavensightLogCapture;
class FJsonValue;
class UWorld;

struct FRavensightPreparedReport
{
    FString Payload, Token, SubmissionId;
    TArray<uint8> Image;
    int32 Generation = 0;
    bool bUploaded = false, bBusy = false;
};
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FRavensightReportResult, const FString&, Handle, const FString&, Status, const FString&, ReportId, const FString&, Error);

DECLARE_LOG_CATEGORY_EXTERN(LogRavensight, Log, All);

/**
 * The Blueprint form of a position getter for SamplePositionsWithDelegate.
 * Fill X, Y (the game's units) and Level and return true, or return false
 * when there is nothing to sample (a menu, a cutscene).
 */
DECLARE_DYNAMIC_DELEGATE_RetVal_ThreeParams(bool, FRavensightPositionDelegate, double&, X, double&, Y, FString&, Level);

/** Fired once a session token has been issued and events can go out. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FRavensightSessionReady);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightConfigReady, bool, bFresh);

/** Fired when session creation fails. Reason is a server error code where one was given. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightSessionFailed, const FString&, Reason);

/**
 * Fired once when tracking stops for the rest of the run: "server" for the
 * kill switch (from GET /settings or a 403 tracking_disabled),
 * "playtest_job_closed" when a Playtest run's job has ended, or "key" when
 * the settings check or POST /session refused the ingest key.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightTrackingDisabled, const FString&, Source);

/**
 * Fired whenever the status reason changes. Empty means ready; otherwise one
 * of no_key, disabled, invalid_key, tracking_disabled, offline, rate_limited,
 * session_failed or playtest_job_closed.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightStatusChanged, const FString&, Reason);

/** Fired after a batch is accepted by the server. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightEventsFlushed, int32, Count);

/**
 * Fired when a batch flush fails. The SDK retries on its own, so this is
 * informational. "event_too_large": one event's data was over 8,192 bytes as
 * JSON, and it was dropped before it was queued, never sent.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRavensightFlushFailed, const FString&, Reason);

/** Fired with the result of SubmitFeedback. Reason is empty on success. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRavensightFeedbackResult, bool, bSuccess, const FString&, Reason);

/**
 * Fired with the result of FetchSuggestions. Each entry is one suggestion
 * serialized as a JSON object string, because the shape is still evolving
 * server side and a USTRUCT would pin it prematurely.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRavensightSuggestionsReceived, bool, bSuccess, const TArray<FString>&, Suggestions);

/**
 * The Ravensight entry point.
 *
 * A game instance subsystem, so it exists for the whole run, survives level
 * loads, and is reachable from Blueprint with a single Get Ravensight
 * Subsystem node.
 *
 * With an ingest key set in Project Settings > Plugins > Ravensight it starts
 * itself: it reads the player's saved choice, reads the kill switch, opens a
 * session and flushes on a timer. Nothing else is required.
 */
UCLASS()
class RAVENSIGHT_API URavensightSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	// --- UGameInstanceSubsystem -------------------------------------------

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

    /** Copies encoded PNG/JPEG/WebP bytes (<=1 MB). Empty bytes means text-only. No network. */
    UFUNCTION(BlueprintCallable, Category = "Ravensight|Player Reports")
    FString PrepareReport(const FString& ClientId, const FString& Message, const FString& Category, const TArray<uint8>& Screenshot);
    /** Explicit submit/retry. Retain the same handle; processing means accepted, not delivered. */
    UFUNCTION(BlueprintCallable, Category = "Ravensight|Player Reports")
    void SubmitReport(const FString& Handle);
    UFUNCTION(BlueprintCallable, Category = "Ravensight|Player Reports")
    void GetReportStatus(const FString& Handle);
    UFUNCTION(BlueprintCallable, Category = "Ravensight|Player Reports")
    void CancelReport(const FString& Handle);
    /** Release a finished handle from memory. Does not delete a delivered report. */
    UFUNCTION(BlueprintCallable, Category = "Ravensight|Player Reports")
    void ForgetReport(const FString& Handle);
    UPROPERTY(BlueprintAssignable, Category = "Ravensight|Player Reports")
    FRavensightReportResult OnReportResult;

	// --- Access ------------------------------------------------------------

	/** Blueprint friendly accessor. Returns null outside a live game instance. */
	UFUNCTION(BlueprintPure, Category = "Ravensight", meta = (WorldContext = "WorldContextObject", DisplayName = "Get Ravensight"))
	static URavensightSubsystem* Get(const UObject* WorldContextObject);

	// --- Setup -------------------------------------------------------------

	/**
	 * Configures and starts the SDK. Only needed when you turned off
	 * Auto Initialize, for example to wait on a consent prompt, or when the
	 * key comes from somewhere other than Project Settings.
	 *
	 * Leave ApiUrl or GameVersion empty to keep the configured value.
	 * Calling this twice is a no-op after the first success.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void Init(const FString& InIngestKey, const FString& InApiUrl = FString(), const FString& InGameVersion = FString());

	/**
	 * The player's opt in and opt out, for a privacy toggle in your options
	 * menu. The choice is saved to GameUserSettings.ini straight away and read
	 * back on every launch before anything is sent, so an opted out player's
	 * machine never contacts Ravensight. Turning it off discards anything
	 * queued and stops the timer. A saved opt out wins over the Enabled
	 * setting. Ignored, with one log line, during a Playtest run.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void SetTrackingEnabled(bool bEnabled);

	/**
	 * Writes the player's choice without a running subsystem, for code that
	 * runs before the game instance exists. The subsystem reads it when it
	 * starts. With the Consent setting on Opt In, a yes also saves
	 * [Ravensight] OptIn; a no always removes it. The device id is kept.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	static void SaveTrackingEnabled(bool bEnabled);

	/**
	 * The saved player choice for the project's Consent setting. Opt Out:
	 * true when nothing has been saved. Opt In: true only once the player
	 * said yes. Use it for the starting state of a settings checkbox.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	static bool LoadTrackingEnabled();

	/**
	 * The developer switch, the runtime side of the Enabled project setting.
	 * Not saved. While off, no request of any kind is made.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void SetEnabled(bool bInEnabled);

	/**
	 * Forgets this install's analytics identity: mints and saves a new device
	 * id, clears the queue and drops the session, so the next event opens a
	 * session under the new id. Returns the new id. Ignored, with one log
	 * line, during a Playtest run.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	FString ResetDeviceId();

	/**
	 * Links this device to your game's own account id after the player signs
	 * in, so one person on two devices, or before and after sign-in, counts as
	 * one player. Only a salted hash of the id is sent, once per session with
	 * the session token; the raw id is never sent or saved. Returns false, with
	 * one warning, and changes nothing for an empty id, one over 256 UTF-8
	 * bytes, or one containing '@' (emails and handles). Used exactly as given.
	 * Signing in as another account calls ResetIdentity first. Callable before
	 * Init; without a key, or before consent, the id waits in memory.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Identity")
	bool Identify(const FString& AccountId);

	/**
	 * For sign-out: forgets the saved identity and switches to a fresh device
	 * id exactly as ResetDeviceId does, so the next player on this device is
	 * not linked to the account. Sends nothing. With nothing saved or waiting
	 * it does nothing.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Identity")
	void ResetIdentity();

	/** True while an identity is saved, or an Identify waits for the session. The account id itself can never be read back. */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Identity")
	bool IsIdentified() const;

	/**
	 * Sends a Ravensight campaign link id with the next session the SDK
	 * opens, so the Campaign links page counts this player and session for
	 * that link. Call it from the deep link, universal link, App Link or
	 * install referrer handler you already have, with the rs_link value of
	 * the incoming address (CampaignLinkFromUrl reads it). Returns true when
	 * the id is 24 hex characters (any case; sent lower case) and now waits
	 * for a session, replacing any earlier one; false, changing nothing,
	 * otherwise. Best called before the first session; a later call goes with
	 * the next session the SDK opens. Never saved. Without a key, or before
	 * consent, it waits in memory; a Playtest run never sends it. Callable
	 * before Init.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Campaign Links")
	bool SetCampaignLink(const FString& LinkId);

	/**
	 * The campaign link id (rs_link) in an incoming address, such as a deep
	 * link, universal link or App Link, or in a query string such as an
	 * install referrer: lower cased, or empty when there is none or it is not
	 * a link id. Pass the result to SetCampaignLink.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Campaign Links")
	static FString CampaignLinkFromUrl(const FString& Url);

	/**
	 * Marks this run as a Ravensight Playtest run. Call it before Init (turn
	 * Auto Initialize off), for platforms where the runner cannot set
	 * environment variables or a command line. Desktop builds read
	 * RAVENSIGHT_PLAYTEST_TOKEN and RAVENSIGHT_PLAYTEST_RUN_ID on their own.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void SetPlaytestContext(const FString& Token, const FString& RunId, const FString& JobId, const FString& Persona);

	// --- Tracking ----------------------------------------------------------

	/**
	 * Queues an event with string valued properties, which is what Blueprint
	 * can express directly. Safe to call before the session is ready: events
	 * are held and sent once one exists.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight", meta = (AutoCreateRefTerm = "Data"))
	void TrackEvent(const FString& EventName, const TMap<FString, FString>& Data);

	/**
	 * Queues an event whose payload is a JSON object literal, for numbers,
	 * bools, arrays or nesting. An unparseable string is sent as an empty
	 * object and logged.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void TrackEventJson(const FString& EventName, const FString& JsonData);

	// --- Typed events -------------------------------------------------------
	//
	// Each helper only builds the reserved rs_ properties and sends them as a
	// JSON object through TrackEventJson, so numbers stay numbers and queueing,
	// batching, opt out and the Playtest path are unchanged. Extra is merged
	// first, so the reserved keys win. An empty EventName uses the default
	// name. Nothing is validated beyond what is passed through: a wrong value
	// becomes a flagged event on the dashboard's Implementation health card.

	/**
	 * A real money purchase. AmountMinor is whole minor units (499 is 4.99 in
	 * USD). Currency is a 3 letter code and is upper cased. Cart and
	 * TransactionId are optional. Default event name "purchase".
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Typed Events", meta = (AutoCreateRefTerm = "Extra"))
	void TrackPurchase(int64 AmountMinor, const FString& Currency, const FString& ItemType, const FString& ItemId,
		const FString& Cart, const FString& TransactionId, const TMap<FString, FString>& Extra, const FString& EventName);

	/**
	 * The same purchase for an amount you hold as a digit string, such as
	 * "1234567890123". Sent as a string, untouched.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Typed Events", meta = (AutoCreateRefTerm = "Extra"))
	void TrackPurchaseText(const FString& AmountMinor, const FString& Currency, const FString& ItemType, const FString& ItemId,
		const FString& Cart, const FString& TransactionId, const TMap<FString, FString>& Extra, const FString& EventName);

	/**
	 * An in game resource flow. Flow is "source" (gained) or "sink" (spent).
	 * ItemType and ItemId are optional. Default event name "resource_source"
	 * or "resource_sink".
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Typed Events", meta = (AutoCreateRefTerm = "Extra"))
	void TrackResource(const FString& Flow, const FString& Resource, double Amount, const FString& ItemType,
		const FString& ItemId, const TMap<FString, FString>& Extra, const FString& EventName);

	/**
	 * A progression step. Status is "start", "complete" or "fail". P1 is
	 * required; P2 and P3 narrow it (world, level, area). The score is only
	 * sent when bHasScore is true. Default event name "progression_start",
	 * "progression_complete" or "progression_fail".
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Typed Events", meta = (AutoCreateRefTerm = "Extra"))
	void TrackProgression(const FString& Status, const FString& P1, const FString& P2, const FString& P3,
		bool bHasScore, double Score, const TMap<FString, FString>& Extra, const FString& EventName);

	/**
	 * An error. Severity is debug, info, warning, error or critical. Message
	 * is cut to 200 characters and Stack to 2000. Default event name "error".
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Typed Events", meta = (AutoCreateRefTerm = "Extra"))
	void TrackError(const FString& Severity, const FString& Message, const FString& Stack,
		const TMap<FString, FString>& Extra, const FString& EventName);

	/**
	 * True while automatic error capture is installed: a key, the player's
	 * consent, the Error Capture setting, and the game's switch not off.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Typed Events")
	bool IsErrorCaptureActive() const;

	/** The engine-free capture state, for tests and debug overlays. */
	const FRavensightErrorPipeline& GetErrorPipeline() const { return ErrorPipeline; }

	// --- Sampled positions (Level heatmaps) ------------------------------

	/**
	 * Samples where the player is, at the interval the studio sets in the
	 * game's settings (positionSampling on the settings and session answers;
	 * absent or 0 is off, so nothing is sent until it is turned on). The
	 * getter runs on the game thread, from the core ticker, once per
	 * interval, and returns the position or an unset TOptional when there is
	 * nothing to sample. Each sample is one rs_position event with rs_kind
	 * position, rs_x, rs_y and level, queued like any other event, so
	 * consent and batching apply. At most 3,600 a session; none without a
	 * key or consent, while tracking is off, or while the app is in the
	 * background. A position with X or Y not finite, or no level name, is
	 * not sent and logs one warning. Calling it again replaces the getter.
	 * Returns false for an unset getter or once the subsystem is shutting down.
	 */
	bool SamplePositions(TFunction<TOptional<FRavensightPosition>()> GetPosition);

	/**
	 * The Blueprint form of SamplePositions. An unbound delegate (its object
	 * gone) sends nothing and logs one warning.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Heatmaps", meta = (DisplayName = "Sample Positions"))
	bool SamplePositionsWithDelegate(FRavensightPositionDelegate GetPosition);

	/** Stops sampling positions. Safe to call at any time. */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Heatmaps")
	void StopSamplingPositions();

	/** True while a getter is set and the server's interval is on. */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Heatmaps")
	bool IsSamplingPositions() const;

	/** The interval the server gave, in seconds; 0 is off. */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Heatmaps")
	int32 GetPositionSampleInterval() const;

	/**
	 * One step of the sampling timer at NowSeconds (FPlatformTime::Seconds).
	 * The core ticker calls it; it is public so a game or a test can drive it
	 * from its own tick. Game thread only. True when a sample was queued.
	 */
	bool TickPositionSampling(double NowSeconds);

	/** The engine-free sampling state, for tests and debug overlays. */
	const FRavensightPositionSampler& GetPositionSampler() const { return PositionSampler; }

	/** Sends queued events now, ignoring the retry window. */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void Flush();

	/**
	 * One ad lifecycle step. Format: banner, interstitial, rewarded, native,
	 * app_open or other. Result: shown, clicked, failed or rewarded.
	 * RevenueMicros is whole micros of Currency as a digit string ("1500" is
	 * 0.0015), sent only with shown. Returns false, sending nothing, for a
	 * value the server would flag, such as revenue without a currency.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Ads")
	bool TrackAd(const FString& Network, const FString& Format, const FString& Result,
		const FString& Placement, const FString& RevenueMicros, const FString& Currency);

	/** A paid impression: TrackAd(Network, Format, "shown", Placement, RevenueMicros, Currency). */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Ads")
	bool TrackAdRevenue(const FString& Network, const FString& Format, const FString& Placement,
		const FString& RevenueMicros, const FString& Currency);

	/**
	 * From a mediation impression callback that reports revenue as a double
	 * in major units (AppLovin MAX, LevelPlay, TopOn): the format name is
	 * mapped and the double converted on its digits, never multiplied.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Ads")
	bool TrackAdRevenueFromMediation(const FString& Network, const FString& FormatName, const FString& Placement,
		double Revenue, const FString& Currency);

	/**
	 * Where this install came from. Sent once per device id: a flag saved
	 * beside the device id makes later calls return false, across restarts.
	 * TouchTimeMs is epoch milliseconds of the click or open, 0 for none.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Ads")
	bool SetAttribution(const FString& Source, const FString& Network, const FString& Campaign,
		const FString& Adset, const FString& Creative, int64 TouchTimeMs);

	// --- Feedback and suggestions -----------------------------------------

	/**
	 * Posts free form player feedback. Category is optional and one of
	 * GetFeedbackCategories(); pass a Rating of 1 to 5 if you collected one,
	 * or 0 to omit it. A bad category or rating fails locally with
	 * invalid_category or invalid_rating and sends nothing. The result
	 * arrives on OnFeedbackResult.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight")
	void SubmitFeedback(const FString& Message, const FString& FeedbackCategory = FString(), int32 Rating = 0);

	/** bug, suggestion, complaint, praise, playtest, other. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	static TArray<FString> GetFeedbackCategories();

	/**
	 * EXPERIMENTAL. Requests AI generated design suggestions for this game.
	 * Empty until the game has enough data for a weekly digest, and the shape
	 * of each entry may change, so do not build game logic on it. The result
	 * arrives on OnSuggestionsReceived; while tracking is off it arrives at
	 * once as a failure with an empty list and no request is made.
	 */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Experimental")
	void FetchSuggestions();

	/** Public game values only. Fetch starts automatically for every new session. */
	UFUNCTION(BlueprintCallable, Category = "Ravensight|Config")
	void FetchConfig();
	UFUNCTION(BlueprintPure, Category = "Ravensight|Config")
	bool GetConfigBool(const FString& Key, bool Fallback = false) const;
	UFUNCTION(BlueprintPure, Category = "Ravensight|Config")
	double GetConfigNumber(const FString& Key, double Fallback = 0.0) const;
	UFUNCTION(BlueprintPure, Category = "Ravensight|Config")
	FString GetConfigString(const FString& Key, const FString& Fallback = TEXT("")) const;
	/** Object or array JSON; scalar values return Fallback. */
	UFUNCTION(BlueprintPure, Category = "Ravensight|Config")
	FString GetConfigJson(const FString& Key, const FString& Fallback = TEXT("{}")) const;
	/** Game-thread callback. False retains cached values after a failed fetch. */
	UPROPERTY(BlueprintAssignable, Category = "Ravensight|Config")
	FRavensightConfigReady OnConfigReady;

	// --- State -------------------------------------------------------------

	/** True once a session token exists and has not expired. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	bool IsSessionReady() const;

	/** True when the Enabled setting, the server kill switch and the player's choice all allow tracking. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	bool IsTrackingActive() const;

	/**
	 * True only while the plugin is running and collecting: it was started
	 * with a key, and nobody switched it off (the Enabled setting, the
	 * player, the server, or a refused key). False before Init and while
	 * inert. Use it to skip work that only feeds analytics.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	bool IsEnabled() const;

	/** The distribution label sent on the session, or empty when none is sent. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	FString GetDistribution() const { return Distribution; }

	/**
	 * Why the SDK is not ready. Empty when ready or not started; otherwise
	 * no_key, disabled, invalid_key, tracking_disabled, offline, rate_limited,
	 * session_failed or playtest_job_closed. OnStatusChanged fires on change.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	FString GetStatusReason() const;

	/**
	 * The current session token, empty until a session opens. Hand it to
	 * your game server as joinToken so its events join this player's session.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	FString GetSessionToken() const;

	/** True when this run is a Ravensight Playtest run. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	bool IsPlaytest() const;

	/** How many events are waiting to be sent. */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	int32 GetQueuedEventCount() const;

	/**
	 * The generated, non advertising device identifier this install reports.
	 * Empty before Init, while inert, and with Consent on Opt In before the
	 * first yes.
	 */
	UFUNCTION(BlueprintPure, Category = "Ravensight")
	FString GetDeviceId() const;

	// --- Events ------------------------------------------------------------

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightSessionReady OnSessionReady;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightSessionFailed OnSessionFailed;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightTrackingDisabled OnTrackingDisabled;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightStatusChanged OnStatusChanged;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightEventsFlushed OnEventsFlushed;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightFlushFailed OnFlushFailed;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight")
	FRavensightFeedbackResult OnFeedbackResult;

	UPROPERTY(BlueprintAssignable, Category = "Ravensight|Experimental")
	FRavensightSuggestionsReceived OnSuggestionsReceived;

	// --- Escape hatch ------------------------------------------------------

	/** The protocol state machine, for tests and debug overlays. */
	const FRavensightQueue& GetQueue() const { return Queue; }

	/** Accepts a bare host or a full /api/v1 base and always returns the versioned base. */
	static FString NormalizeApiUrl(const FString& InUrl);

	/** The plugin version, "0.8.0". */
	static FString GetSdkVersion() { return RavensightVersion::Sdk; }

private:
	// --- Start and stop ----------------------------------------------------

	/** Starts the timer, queues game_started once and runs the settings check, when allowed. */
	void StartIfAllowed();

	/** Stops for the rest of the run: kill switch or Playtest stop. */
	void StopForRun(const FString& Reason, const FString& Source);

	/** A later batch refused the key: automatic retries stop, the queue is kept. */
	void RefuseKey();

	/**
	 * The settings check or POST /session refused the key (revoked, rotated
	 * or wrong). A retry cannot help: the run ends, the queue is cleared and
	 * a later SetTrackingEnabled(true) restarts nothing.
	 */
	void EndRunForKey();

	/** The next rs_event_id for this launch. */
	FString NextEventId();

	/** The saved choice for a consent mode. */
	static bool LoadTrackingChoice(ERavensightConsent InConsent);

	void SetStatusReason(const FString& Reason);
	/** bAtFront puts it ahead of events the game tracked before Init. */
	void QueueGameStartedOnce(bool bAtFront = false);

	/** Sends a typed event as a JSON object through TrackEventJson. */
	void SendTyped(const FRavensightTypedEvent& Event);

	/** Once a second: samples the frame rate into the health reservoir. */
	bool OnHealthTick(float DeltaTime);
	void StartHealthSampling();
	void StopHealthSampling();

	/** Sends the one health event of this session, if sampling is on and any sample exists. */
	void SendHealthOnce();

	/**
	 * Validates, tags and queues one event. TrackEventJson and the lifecycle
	 * events share it. bError marks an automatic capture: queued behind
	 * gameplay and dropped silently when too large.
	 */
	void EnqueueEvent(const FString& EventName, const FString& JsonData, bool bAtFront, bool bError = false);

	/** A typed event's properties as a JSON object literal. */
	static FString TypedJson(const FRavensightTypedEvent& Event);

	// --- Automatic error capture ------------------------------------------

	/** Installs the log device and hooks when the gate, the setting and the game's switch allow. */
	void StartErrorCapture();

	/** Uninstalls them. bForget also drops anything held and the trail. */
	void StopErrorCapture(bool bForget);

	/** Reads errorCapture { enabled, trail } from a settings or session answer. Absent means on. */
	void ApplyErrorCaptureAnswer(const TSharedPtr<FJsonObject>& Answer);

	/** Reads positionSampling { intervalSeconds } from a settings or session answer. Absent or unknown is off. */
	void ApplyPositionSamplingAnswer(const TSharedPtr<FJsonObject>& Answer);

	/** Adds or removes the core ticker to match the sampler. */
	void SyncPositionTicker();
	bool OnPositionTick(float DeltaTime);

	/** Calls the getter and queues one sample. Never crashes on a bad answer. */
	bool SamplePositionNow();

	/** Moves what the hooks saw through the caps into the queue. Game thread. */
	void DrainErrors();
	bool OnErrorTick(float DeltaTime);

	/** The pure start gate (RavensightProtocol::DecideGate) over the current state. */
	FRavensightGate CurrentGate(bool bExplicitAttempt = false) const;

	/** Anything already in flight belongs to an older queue and its answer is ignored. */
	void BumpQueueGeneration();
	void ReadPlaytestSources();

	// --- Requests ----------------------------------------------------------

	void CheckServerSettings();
	void HandleSettingsResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);
	void AfterSettingsChecked();

	void EnsureSession(bool bExplicit = false);
	/** SentCampaignLink: the campaignLink this session request carried, empty when none. */
	void HandleSessionResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully, int32 Generation, FString SentCampaignLink);

	void FlushInternal(bool bForce, bool bExplicit = false);
	void SendBatch(const TArray<FRavensightEvent>& Batch);
	void HandleBatchResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully, int32 BatchSize, int32 Generation, bool bCompressed);

	void HandleFeedbackResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);
	void HandleConfigResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully, int32 Generation);
	void LoadConfigCache();
	FString ConfigCachePath() const;
	bool ApplyConfigDocument(const FString& Body);
	TSharedPtr<FJsonValue> ConfigValue(const FString& Key) const;
	void HandleSuggestionsResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);

	/** One POST /track/batch carrying only game_exited under a given session token. One attempt, no retry. */
	void SendExitUnderToken(const FString& Token, double ExitedAtSeconds);

	// --- Persisted queue, origin and signing (DELIVERY_CONTRACT.md) ----------
	FString QueueFilePath() const;
	RavensightQueueFile::FOps QueueFileOps() const;
	/** Deletes the queue file and any temporary file a write left behind. */
	void DeleteQueueFiles() const;
	bool QueueFileAllowed() const;
	void LoadPersistedQueue();
	void PersistQueueSoon();
	void PersistQueueNow();
	void AdoptSessionAnswer(const TSharedPtr<FJsonObject>& Parsed);

	// --- Identify (docs/identify/CONTRACT.md) ------------------------------
	/** A key, consent and not switched off: an identity may be saved and sent. */
	bool MayStoreIdentity() const;
	/** At Init: reads the saved identity, or deletes it while the player is opted out. */
	void AdoptSavedIdentity();
	/** Applies what FRavensightIdentity asked for: delete, fresh device, save, send. */
	void ApplyIdentityEffects(const FRavensightIdentityEffects& Effects);
	/** One POST /identify for the open session, when one is due. */
	void SendIdentify();
	void HandleIdentifyResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully, int32 Generation, FString SessionToken);
	TSharedRef<FJsonObject> DeviceFields() const;
	static int64 NowMs();

	// --- Experiment exposure (EXPOSURE_CONTRACT.md) -----------------------
	/** A typed config read: exposes the session to every running experiment, once per session. */
	void MarkExposed() const;


	/** Builds a request with the shared timeout, verb and Playtest header already applied. */
	FHttpRequestRef MakeRequest(const FString& Verb, const FString& Path) const;

	/** Classifies an answer with the shared table in RavensightProtocol. */
	static FRavensightResponseVerdict Classify(ERavensightEndpoint Endpoint, const FHttpResponsePtr& Response, bool bConnectedSuccessfully, int32 BatchSize = 0, int32 InConsecutiveBatchUnauthorized = 0, int32 RefusedIndex = -1, bool bCompressed = false);

	/** Holds the quit for at most ExitFlushBudgetSeconds while a session or batch request is in flight. */
	void PumpUntilIdle(double BudgetSeconds);

	/**
	 * iOS: the background flush runs inside a UIKit background task, ended
	 * once no settings, session or batch request is in flight, on return to
	 * the foreground, or on quit. Does nothing on other platforms.
	 */
	void BeginBackgroundTask();
	void EndBackgroundTask();
	void EndBackgroundTaskIfIdle();

	// --- Timers ------------------------------------------------------------

	void StartFlushTimer();
	void StopTimers();
	void ScheduleRetry();
	void OnFlushTimer();
	void OnRetryTimer();

	// --- Lifecycle hooks ---------------------------------------------------

	void BindApplicationDelegates();
	void UnbindApplicationDelegates();
	void OnApplicationWillDeactivate();
	void OnApplicationWillEnterBackground();
	void OnApplicationEnteredForeground();
	void OnWorldBeginTearDown(UWorld* World);

	/** iOS and Android: the background marker that lets a swipe killed app report its exit next launch. */
	void WriteBackgroundMarker();
	void DeleteBackgroundMarker();
	void ReportMarkerExitFromLastRun();

	// --- Helpers -----------------------------------------------------------

	static double NowSeconds();
	static FString ResolveDeviceId();
	static FString GenerateDeviceId();
	static FString ResolveGameVersion();
	static bool IsMobilePlatform();
	void Log(const FString& Message) const;

	static TSharedPtr<FJsonObject> ParseJsonObject(const FString& Body);
	static FString ExtractError(const FString& Body, const FString& Fallback);
	static double ParseRetryAfterSeconds(const FHttpResponsePtr& Response);
	static FString ResponseBody(const FHttpResponsePtr& Response);

	// --- State -------------------------------------------------------------

	FRavensightQueue Queue;
	FRavensightLifecycleGuards Lifecycle;

	FString IngestKey;
	FString ApiUrl;
	FString GameVersion;
	FString Platform;
	FString DeviceId;
	FString StatusReason;
	TSharedPtr<FJsonObject> RemoteValues;
	TMap<FString, FString> RemoteExperiments;
	FString RemoteETag;
	bool bConfigRequestPending = false;
	bool bConfigCacheLoaded = false;

	/** Sent on POST /session when not empty. Validated by RavensightProtocol::ValidDistribution. */
	FString Distribution;

	/** The Consent project setting, read once in Initialize. */
	ERavensightConsent Consent = ERavensightConsent::OptOut;

	/** rs_event_id parts: the launch time, a secure random nonce and a counter. */
	int64 StartUnixSeconds = 0;
	FString EventNonce;
	int64 EventCounter = 0;

	/** Playtest context. Token empty outside a Playtest run. */
	FString PlaytestToken;
	FString PlaytestRunId;
	FString PlaytestJobId;
	FString PlaytestPersona;

	bool bInitialized = false;

	/** Started with no ingest key: every call is a no-op until an Init with a key. */
	bool bNoKey = false;
	bool bStarted = false;
	bool bSettingsChecked = false;
	bool bSettingsRequestPending = false;
	bool bSessionRequestPending = false;
	bool bShuttingDown = false;

	/** Kill switch or Playtest stop. Nothing more is sent this run. */
	bool bStoppedForRun = false;

	/** The key was refused. Only an explicit Flush makes another attempt. */
	bool bKeyRefused = false;
	bool bKeyRefusedLogged = false;
	bool bDroppedEventLogged = false;
	bool bTooLargeLogged = false;
	bool bMarkerChecked = false;

	/** Shrinks after a 400 on /track/batch, back to MaxBatchSize after a 202. */
	int32 BatchLimit = RavensightLimits::MaxBatchSize;

	/** 401s on /track/batch since the last 202. */
	int32 ConsecutiveBatchUnauthorized = 0;

	/** The current session's origin as received (JSON object text) and its session id. Kept with the queue only. */
	FString CurrentOriginJson;
	FString CurrentOriginSession;

	/** A signing session's secret, memory only, and serverTime minus the device clock in seconds. */
	FString SigningSecret;
	int64 SigningOffsetSeconds = 0;

	/** The persisted queue was read back this run; a change is waiting to be written. */
	bool bQueueLoaded = false;
	bool bQueueDirty = false;
	/** One backup exclusion warning a run. */
	mutable bool bBackupWarned = false;
	double LastQueueWriteSeconds = 0.0;

	/** The next batch goes out uncompressed once, after a 415. */
	bool bSendPlainOnce = false;

	/** Analytics sessions in this run, for exposure; a break already counted before the next session opened. */
	int32 SessionEpoch = 1;
	int32 SessionsOpened = 0;
	bool bSessionBreakCounted = false;
	mutable int32 ExposedEpoch = 0;
	mutable TSet<FString> ExposedKeys;

	/**
	 * Bumped whenever the queue or the session is thrown away (opt out,
	 * Enabled off, ResetDeviceId, stop for the run). A batch or session
	 * answer from an older generation is ignored.
	 */
	int32 QueueGeneration = 0;

	/** Identify: the raw account id lives only in here, in memory, until it is hashed. */
	FRavensightIdentity Identity;
	bool bIdentifyBugLogged = false;

	/**
	 * The campaign link id waiting for the next session, lower case; empty
	 * when none. Memory only. Cleared only when POST /session answers 201
	 * with a token for a request that carried it.
	 */
	FString PendingCampaignLink;

	/** iOS: a background task is running for the background flush. */
	bool bBackgroundTaskActive = false;

	/** iOS and Android: when the app last went to the background, 0 when in the foreground. */
	double BackgroundedAtSeconds = 0.0;

	float FlushIntervalSeconds = 5.0f;
	float RequestTimeoutSeconds = 15.0f;
	float SessionTimeoutSeconds = 1800.0f;
	bool bTrackLifecycleEvents = true;
	bool bTrackPauseEvents = false;
	bool bVerboseLogging = false;

	/** Opt in performance sampling (the bPerformance setting). */
	bool bPerformance = false;
	FRavensightHealthSampler HealthSampler;
	FTSTicker::FDelegateHandle HealthTickerHandle;

	/** The Error Capture project setting. */
	bool bErrorCapture = true;
	FRavensightErrorPipeline ErrorPipeline;
	bool bErrorPipelineStarted = false;
	TSharedPtr<FRavensightLogCapture> LogCapture;
	FTSTicker::FDelegateHandle ErrorTickerHandle;

	/** Sampled positions: the game's getter (C++ or Blueprint), the engine-free state and the ticker. */
	TFunction<TOptional<FRavensightPosition>()> PositionGetter;
	FRavensightPositionDelegate PositionDelegate;
	FRavensightPositionSampler PositionSampler;
	FTSTicker::FDelegateHandle PositionTickerHandle;

	/** True between ApplicationWillEnterBackground and ApplicationHasEnteredForeground, on every platform. */
	bool bAppInBackground = false;

	/** Milliseconds from process start to Init, or 0 when unknown. */
	double BootMs = 0.0;

	FTimerHandle FlushTimerHandle;
	FTimerHandle RetryTimerHandle;

	FDelegateHandle DeactivateHandle;
	FDelegateHandle BackgroundHandle;
	FDelegateHandle ForegroundHandle;
	FDelegateHandle TearDownHandle;
    TMap<FString, TSharedPtr<FRavensightPreparedReport>> PreparedReports;
    void ReportCommand(const FString& Handle, const FString& Operation);
    void SendReportStep(const FString& Handle, const TSharedPtr<FRavensightPreparedReport>& Report, const FString& Step);
    bool CanSendReport(const TSharedPtr<FRavensightPreparedReport>& Report) const;

};
