// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// Automation spec for URavensightSubsystem itself: a real game instance, a
// real subsystem, and the transport seam in RavensightTransport.h in place of
// the network. Every request the subsystem makes is recorded instead of sent,
// so a case can count requests, read their verb, URL, headers and body, and
// answer them with a fake response.
//
//   UnrealEditor-Cmd <YourProject>.uproject -ExecCmds="Automation RunTests Ravensight.Subsystem; Quit" -unattended -nopause -nullrhi
//
// The project's Ravensight settings and the saved [Ravensight] keys in
// GameUserSettings.ini are put back after every case.
//
// The fake response implements IHttpResponse as Unreal Engine 5.8 declares
// it. That interface changes between engine versions, so this spec only
// compiles on 5.8 or newer. The other two specs have no such limit.

#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Interfaces/IHttpRequest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/ConfigCacheIni.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "RavensightSettings.h"
#include "RavensightSpecListener.h"
#include "RavensightSubsystem.h"
#include "RavensightTransport.h"
#include "RavensightDelivery.h"
#include "HAL/FileManager.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RavensightLogCapture.h"
#include "RavensightPositions.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	const TCHAR* const SpecKey = TEXT("gt_live_spec_key");
	const TCHAR* const SaveSection = TEXT("Ravensight");
	const TCHAR* const TrackingEnabledKey = TEXT("TrackingEnabled");
	const TCHAR* const DeviceIdKey = TEXT("DeviceId");
	const TCHAR* const OptInKey = TEXT("OptIn");
	const TCHAR* const IdentityKey = TEXT("Identity");

	/** The identify vectors' test salt and the wire of account "12345" under it. */
	const TCHAR* const IdentifySalt = TEXT("a3f1c9e07b2d48c6915e2f7a0d4b8c3e6f1a9d2c7e5b0f4a8d3c6e9b1f2a7d40");
	const TCHAR* const IdentifyWire12345 = TEXT("90728679b55680f484c23b06f119e6c3e91f74b51c8b39bda4541cec8b05ae50");

	/** Every POST /identify among Requests, in order. */
	TArray<FHttpRequestPtr> IdentifyRequests(const TArray<FHttpRequestPtr>& All)
	{
		TArray<FHttpRequestPtr> Found;
		for (const FHttpRequestPtr& Request : All)
		{
			if (Request->GetURL().EndsWith(TEXT("/api/v1/identify")))
			{
				Found.Add(Request);
			}
		}
		return Found;
	}

	/** A campaign link id, and the same id in upper case as a game might pass it. */
	const TCHAR* const LinkId = TEXT("64b0000000000000000000a1");
	const TCHAR* const LinkIdUpper = TEXT("64B0000000000000000000A1");
	const TCHAR* const OtherLinkId = TEXT("64b0000000000000000000b2");

	/** Every POST /session among Requests, in order. */
	TArray<FHttpRequestPtr> SessionRequests(const TArray<FHttpRequestPtr>& All)
	{
		TArray<FHttpRequestPtr> Found;
		for (const FHttpRequestPtr& Request : All)
		{
			if (Request->GetURL().EndsWith(TEXT("/api/v1/session")))
			{
				Found.Add(Request);
			}
		}
		return Found;
	}

	/** A canned answer, as the HTTP module would hand it to a completion delegate. */
	class FRavensightFakeResponse final : public IHttpResponse
	{
	public:
		FRavensightFakeResponse(int32 InCode, const FString& InBody, const FString& InEffectiveUrl = FString())
			: Code(InCode)
			, Body(InBody)
			, EffectiveUrl(InEffectiveUrl)
		{
			const FTCHARToUTF8 Utf8(*Body);
			Content.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		}

		virtual const FString& GetURL() const override { return Url; }
		virtual const FString& GetEffectiveURL() const override { return EffectiveUrl; }
		virtual EHttpRequestStatus::Type GetStatus() const override { return EHttpRequestStatus::Succeeded; }
		virtual EHttpFailureReason GetFailureReason() const override { return EHttpFailureReason::None; }
		virtual FString GetURLParameter(const FString& /*ParameterName*/) const override { return FString(); }
		virtual FString GetHeader(const FString& /*HeaderName*/) const override { return FString(); }
		virtual TArray<FString> GetAllHeaders() const override { return TArray<FString>(); }
		virtual FString GetContentType() const override { return TEXT("application/json"); }
		virtual uint64 GetContentLength() const override { return static_cast<uint64>(Content.Num()); }
		virtual const TArray<uint8>& GetContent() const override { return Content; }
		virtual TArray<uint8> TakeContent() override { return MoveTemp(Content); }
		virtual int32 GetResponseCode() const override { return Code; }
		virtual FString GetContentAsString() const override { return Body; }
		virtual FUtf8StringView GetContentAsUtf8StringView() const override
		{
			return FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Content.GetData()), Content.Num());
		}

	private:
		int32 Code = 0;
		FString Body;
		FString Url;
		FString EffectiveUrl;
		TArray<uint8> Content;
	};

	FString BodyOf(const FHttpRequestPtr& Request)
	{
		TArray<uint8> Bytes = Request->GetContent();
		if (Request->GetHeader(TEXT("Content-Encoding")) == TEXT("gzip") && Bytes.Num() >= 4)
		{
			// The gzip trailer's last four bytes are the plain size.
			const int32 Size = Bytes[Bytes.Num() - 4] | (Bytes[Bytes.Num() - 3] << 8) | (Bytes[Bytes.Num() - 2] << 16) | (Bytes[Bytes.Num() - 1] << 24);
			TArray<uint8> Plain;
			Plain.SetNumUninitialized(Size);
			if (FCompression::UncompressMemory(NAME_Gzip, Plain.GetData(), Size, Bytes.GetData(), Bytes.Num()))
			{
				Bytes = Plain;
			}
		}
		const auto Text = StringCast<TCHAR>(reinterpret_cast<const UTF8CHAR*>(Bytes.GetData()), Bytes.Num());
		return FString::ConstructFromPtrSize(Text.Get(), Text.Length());
	}

	TSharedPtr<FJsonObject> JsonOf(const FHttpRequestPtr& Request)
	{
		TSharedPtr<FJsonObject> Object;
		const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(BodyOf(Request));
		FJsonSerializer::Deserialize(Reader, Object);
		return Object;
	}

	/** The campaignLink of every POST /session among Requests, in order, "-" where one carries none. */
	FString SentLinks(const TArray<FHttpRequestPtr>& All)
	{
		TArray<FString> Links;
		for (const FHttpRequestPtr& Request : SessionRequests(All))
		{
			const TSharedPtr<FJsonObject> Body = JsonOf(Request);
			FString Link;
			Links.Add(Body.IsValid() && Body->TryGetStringField(TEXT("campaignLink"), Link) ? Link : FString(TEXT("-")));
		}
		return FString::Join(Links, TEXT(","));
	}

	/** The persisted queue files, removed before and after every case so no case reads another's queue. */
	void DeleteQueueFiles()
	{
		TArray<FString> Files;
		const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Ravensight"));
		IFileManager::Get().FindFiles(Files, *FPaths::Combine(Directory, TEXT("queue-*.json")), true, false);
		for (const FString& File : Files)
		{
			IFileManager::Get().Delete(*FPaths::Combine(Directory, File), false, true, true);
		}
		GConfig->RemoveKey(TEXT("Ravensight"), TEXT("AttributionSentFor"), GGameUserSettingsIni);
	}

	/** The data of the last event with this name in a batch request, or null. */
	TSharedPtr<FJsonObject> EventDataOf(const FHttpRequestPtr& Request, const FString& Name)
	{
		TSharedPtr<FJsonObject> Found;
		const TSharedPtr<FJsonObject> Body = JsonOf(Request);
		const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
		if (Body.IsValid() && Body->TryGetArrayField(TEXT("events"), Events) && Events)
		{
			for (const TSharedPtr<FJsonValue>& Event : *Events)
			{
				if (Event->AsObject()->GetStringField(TEXT("event")) == Name) Found = Event->AsObject();
			}
		}
		return Found;
	}

	/** The event names of a batch request, in order. */
	TArray<FString> EventNamesOf(const FHttpRequestPtr& Request)
	{
		TArray<FString> Names;
		const TSharedPtr<FJsonObject> Body = JsonOf(Request);
		const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
		if (Body.IsValid() && Body->TryGetArrayField(TEXT("events"), Events) && Events)
		{
			for (const TSharedPtr<FJsonValue>& Event : *Events)
			{
				Names.Add(Event->AsObject()->GetStringField(TEXT("event")));
			}
		}
		return Names;
	}

	/** The rs_event_id of each event in a batch request, in order. */
	TArray<FString> EventIdsOf(const FHttpRequestPtr& Request)
	{
		TArray<FString> Ids;
		const TSharedPtr<FJsonObject> Body = JsonOf(Request);
		const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
		if (Body.IsValid() && Body->TryGetArrayField(TEXT("events"), Events) && Events)
		{
			for (const TSharedPtr<FJsonValue>& Event : *Events)
			{
				FString Id;
				Event->AsObject()->GetObjectField(TEXT("data"))->TryGetStringField(TEXT("rs_event_id"), Id);
				Ids.Add(Id);
			}
		}
		return Ids;
	}

	/** The data of every event in a batch request with this name, in order. */
	TArray<TSharedPtr<FJsonObject>> EventDataNamed(const FHttpRequestPtr& Request, const FString& Name)
	{
		TArray<TSharedPtr<FJsonObject>> Found;
		const TSharedPtr<FJsonObject> Body = JsonOf(Request);
		const TArray<TSharedPtr<FJsonValue>>* Events = nullptr;
		if (Body.IsValid() && Body->TryGetArrayField(TEXT("events"), Events) && Events)
		{
			for (const TSharedPtr<FJsonValue>& Event : *Events)
			{
				if (Event->AsObject()->GetStringField(TEXT("event")) == Name)
				{
					Found.Add(Event->AsObject()->GetObjectField(TEXT("data")));
				}
			}
		}
		return Found;
	}

	/** Every batch request among Requests, in order. */
	TArray<FHttpRequestPtr> Batches(const TArray<FHttpRequestPtr>& All)
	{
		TArray<FHttpRequestPtr> Found;
		for (const FHttpRequestPtr& Request : All)
		{
			if (Request->GetURL().EndsWith(TEXT("/track/batch")))
			{
				Found.Add(Request);
			}
		}
		return Found;
	}

	/** The last batch request among Requests, or null. */
	FHttpRequestPtr LastBatch(const TArray<FHttpRequestPtr>& All)
	{
		for (int32 Index = All.Num() - 1; Index >= 0; --Index)
		{
			if (All[Index]->GetURL().EndsWith(TEXT("/track/batch")))
			{
				return All[Index];
			}
		}
		return nullptr;
	}

	/** ^[A-Za-z0-9_-]{1,64}$ */
	bool IsEventIdShape(const FString& Id)
	{
		if (Id.Len() < 1 || Id.Len() > 64)
		{
			return false;
		}
		for (int32 Index = 0; Index < Id.Len(); ++Index)
		{
			const TCHAR Char = Id[Index];
			const bool bOk = (Char >= TCHAR('a') && Char <= TCHAR('z')) || (Char >= TCHAR('A') && Char <= TCHAR('Z'))
				|| (Char >= TCHAR('0') && Char <= TCHAR('9')) || Char == TCHAR('_') || Char == TCHAR('-');
			if (!bOk)
			{
				return false;
			}
		}
		return true;
	}

	bool HasSavedKey(const TCHAR* Key)
	{
		FString Value;
		return GConfig->GetString(SaveSection, Key, Value, GGameUserSettingsIni) && !Value.IsEmpty();
	}
}

BEGIN_DEFINE_SPEC(
	FRavensightSubsystemSpec,
	"Ravensight.Subsystem",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

	/** Every request the subsystem tried to send, in order. None of them reached the network. */
	TArray<FHttpRequestPtr> Requests;
	TArray<FHttpRequestPtr> ConfigRequests;

	TArray<UGameInstance*> GameInstances;
	URavensightSpecListener* Listener = nullptr;

	/** The project's settings, put back in AfterEach. */
	bool bSavedAutoInitialize = true;
	bool bSavedEnabled = true;
	bool bSavedTrackLifecycleEvents = true;
	float SavedFlushIntervalSeconds = 5.0f;
	FString SavedIngestKey;
	FString SavedDistribution;
	bool bSavedOptional = false;
	ERavensightConsent SavedConsent = ERavensightConsent::OptOut;
	bool bSavedErrorCapture = true;

	/** The saved [Ravensight] keys, put back in AfterEach. */
	bool bHadTrackingEnabled = false;
	bool bSavedTrackingEnabled = true;
	bool bHadDeviceId = false;
	FString SavedDeviceId;
	bool bHadOptIn = false;
	bool bSavedOptIn = false;

	/** Init, then answers the settings check and the session as a healthy server would. */
	URavensightSubsystem* StartReady();

	/** A new game instance with its own new subsystem, as a launch would create it. */
	URavensightSubsystem* StartInstance();

	/** Shuts one game instance down, which deinitializes its subsystem, and destroys its world. */
	void StopInstance(URavensightSubsystem* Subsystem);

	/** Answers a recorded request as the server would. EffectiveUrl, when set, is where the HTTP module says the request ended. */
	void Answer(const FHttpRequestPtr& Request, int32 Code, const FString& Body, const FString& EffectiveUrl = FString());

	/** Binds the listener to a subsystem's feedback and suggestion delegates. */
	void Listen(URavensightSubsystem* Subsystem);

	FString SavedDeviceIdNow() const;

	/** Accepts every batch sent so far, flushes, accepts again, and returns the data of every "error" event sent. */
	TArray<TSharedPtr<FJsonObject>> FlushErrors(URavensightSubsystem* Subsystem);

	/** As FlushErrors, for every event with this name. */
	TArray<TSharedPtr<FJsonObject>> FlushNamed(URavensightSubsystem* Subsystem, const FString& Name);

	/** Init, answers the settings check and the session with these bodies, and returns the subsystem. */
	URavensightSubsystem* StartWith(const FString& SettingsBody, const FString& SessionBody);

	/** Answers the batches in flight, then ResetDeviceId and a flush open a new session, answered with SessionBody. */
	void OpenNewSession(URavensightSubsystem* Subsystem, const FString& SessionBody);
	TSet<IHttpRequest*> AnsweredBatches;

END_DEFINE_SPEC(FRavensightSubsystemSpec)

URavensightSubsystem* FRavensightSubsystemSpec::StartInstance()
{
	UGameInstance* GameInstance = NewObject<UGameInstance>(GEngine);
	GameInstance->AddToRoot();
	GameInstance->InitializeStandalone();
	GameInstances.Add(GameInstance);
	return GameInstance->GetSubsystem<URavensightSubsystem>();
}

void FRavensightSubsystemSpec::StopInstance(URavensightSubsystem* Subsystem)
{
	UGameInstance* GameInstance = Subsystem ? Subsystem->GetGameInstance() : nullptr;
	if (!GameInstance || !GameInstances.Contains(GameInstance))
	{
		return;
	}

	GameInstances.Remove(GameInstance);
	UWorld* World = GameInstance->GetWorld();
	GameInstance->Shutdown();
	if (World)
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	}
	GameInstance->RemoveFromRoot();
}

void FRavensightSubsystemSpec::Answer(const FHttpRequestPtr& Request, int32 Code, const FString& Body, const FString& EffectiveUrl)
{
	const FHttpResponsePtr Response = MakeShared<FRavensightFakeResponse>(Code, Body, EffectiveUrl);
	Request->OnProcessRequestComplete().ExecuteIfBound(Request, Response, true);
}

void FRavensightSubsystemSpec::Listen(URavensightSubsystem* Subsystem)
{
	Subsystem->OnFeedbackResult.AddDynamic(Listener, &URavensightSpecListener::HandleFeedbackResult);
	Subsystem->OnSuggestionsReceived.AddDynamic(Listener, &URavensightSpecListener::HandleSuggestions);
}

URavensightSubsystem* FRavensightSubsystemSpec::StartReady()
{
	URavensightSubsystem* Subsystem = StartInstance();
	Subsystem->Init(SpecKey);
	if (Requests.Num() >= 1)
	{
		Answer(Requests.Last(), 200, TEXT("{\"trackingEnabled\":true}"));
	}
	if (Requests.Num() >= 2)
	{
		Answer(Requests.Last(), 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));
	}
	return Subsystem;
}

TArray<TSharedPtr<FJsonObject>> FRavensightSubsystemSpec::FlushNamed(URavensightSubsystem* Subsystem, const FString& Name)
{
	TArray<TSharedPtr<FJsonObject>> Found;
	TSet<IHttpRequest*> Seen;
	for (int32 Round = 0; Round < 3; ++Round)
	{
		for (const FHttpRequestPtr& Batch : Batches(Requests))
		{
			if (Seen.Contains(Batch.Get()))
			{
				continue;
			}
			Seen.Add(Batch.Get());
			Found.Append(EventDataNamed(Batch, Name));
			Answer(Batch, 202, TEXT("{\"accepted\":1}"));
		}
		Subsystem->Flush();
	}
	return Found;
}

URavensightSubsystem* FRavensightSubsystemSpec::StartWith(const FString& SettingsBody, const FString& SessionBody)
{
	URavensightSubsystem* Subsystem = StartInstance();
	Subsystem->Init(SpecKey);
	if (Requests.Num() >= 1 && Requests.Last()->GetURL().EndsWith(TEXT("/api/v1/settings")))
	{
		Answer(Requests.Last(), 200, SettingsBody);
	}
	if (Requests.Num() >= 1 && Requests.Last()->GetURL().EndsWith(TEXT("/api/v1/session")))
	{
		Answer(Requests.Last(), 201, SessionBody);
	}
	return Subsystem;
}

void FRavensightSubsystemSpec::OpenNewSession(URavensightSubsystem* Subsystem, const FString& SessionBody)
{
	const int32 SessionsBefore = SessionRequests(Requests).Num();
	Subsystem->ResetDeviceId();
	Subsystem->TrackEvent(TEXT("after_reset"), TMap<FString, FString>());
	// A batch in flight holds the next flush back: answer each one once (an
	// answer from before the reset only ends that flight), then flush.
	for (int32 Round = 0; Round < 5 && SessionRequests(Requests).Num() == SessionsBefore; ++Round)
	{
		for (const FHttpRequestPtr& Batch : Batches(Requests))
		{
			if (AnsweredBatches.Contains(Batch.Get())) continue;
			AnsweredBatches.Add(Batch.Get());
			Answer(Batch, 202, TEXT("{\"accepted\":1}"));
		}
		Subsystem->Flush();
	}
	const TArray<FHttpRequestPtr> Sessions = SessionRequests(Requests);
	if (Sessions.Num() > SessionsBefore)
	{
		Answer(Sessions.Last(), 201, SessionBody);
	}
}

TArray<TSharedPtr<FJsonObject>> FRavensightSubsystemSpec::FlushErrors(URavensightSubsystem* Subsystem)
{
	TArray<TSharedPtr<FJsonObject>> Errors;
	TSet<IHttpRequest*> Seen;
	for (int32 Round = 0; Round < 3; ++Round)
	{
		for (const FHttpRequestPtr& Batch : Batches(Requests))
		{
			if (Seen.Contains(Batch.Get()))
			{
				continue;
			}
			Seen.Add(Batch.Get());
			Errors.Append(EventDataNamed(Batch, TEXT("error")));
			Answer(Batch, 202, TEXT("{\"accepted\":1}"));
		}
		Subsystem->Flush();
	}
	return Errors;
}

FString FRavensightSubsystemSpec::SavedDeviceIdNow() const
{
	FString Value;
	GConfig->GetString(SaveSection, DeviceIdKey, Value, GGameUserSettingsIni);
	return Value;
}

void FRavensightSubsystemSpec::Define()
{
	BeforeEach([this]()
	{
		DeleteQueueFiles();
		Requests.Reset();
		ConfigRequests.Reset();
		RavensightTransport::SetSenderForTests([this](const FHttpRequestRef& Request)
		{
			if (Request->GetURL().Contains(TEXT("/ingest/config?"))) ConfigRequests.Add(Request);
			else Requests.Add(Request);
			return true;
		});

		// Whatever the host project configured, every case starts the SDK
		// itself with Init, enabled, with lifecycle events on.
		URavensightSettings* Settings = GetMutableDefault<URavensightSettings>();
		bSavedAutoInitialize = Settings->bAutoInitialize;
		bSavedEnabled = Settings->bEnabled;
		bSavedTrackLifecycleEvents = Settings->bTrackLifecycleEvents;
		SavedFlushIntervalSeconds = Settings->FlushIntervalSeconds;
		SavedIngestKey = Settings->IngestKey;
		SavedDistribution = Settings->Distribution;
		bSavedOptional = Settings->bOptional;
		SavedConsent = Settings->Consent;
		bSavedErrorCapture = Settings->bErrorCapture;
		Settings->bAutoInitialize = false;
		Settings->bEnabled = true;
		Settings->bTrackLifecycleEvents = true;
		Settings->FlushIntervalSeconds = 5.0f;
		Settings->Distribution = FString();
		Settings->bOptional = false;
		Settings->Consent = ERavensightConsent::OptOut;

		// The older cases count requests and events exactly; the error
		// capture cases turn it back on themselves.
		Settings->bErrorCapture = false;

		bHadTrackingEnabled = GConfig->GetBool(SaveSection, TrackingEnabledKey, bSavedTrackingEnabled, GGameUserSettingsIni);
		bHadDeviceId = GConfig->GetString(SaveSection, DeviceIdKey, SavedDeviceId, GGameUserSettingsIni);
		bHadOptIn = GConfig->GetBool(SaveSection, OptInKey, bSavedOptIn, GGameUserSettingsIni);
		GConfig->RemoveKey(SaveSection, OptInKey, GGameUserSettingsIni);
		GConfig->RemoveKey(SaveSection, IdentityKey, GGameUserSettingsIni);
		URavensightSubsystem::SaveTrackingEnabled(true);

		Listener = NewObject<URavensightSpecListener>();
		Listener->AddToRoot();
	});

	AfterEach([this]()
	{
		AnsweredBatches.Reset();
		while (GameInstances.Num() > 0)
		{
			StopInstance(GameInstances.Last()->GetSubsystem<URavensightSubsystem>());
		}

		RavensightTransport::SetSenderForTests(nullptr);
		Requests.Reset();
		ConfigRequests.Reset();
		DeleteQueueFiles();

		Listener->RemoveFromRoot();
		Listener = nullptr;

		URavensightSettings* Settings = GetMutableDefault<URavensightSettings>();
		Settings->bAutoInitialize = bSavedAutoInitialize;
		Settings->bEnabled = bSavedEnabled;
		Settings->bTrackLifecycleEvents = bSavedTrackLifecycleEvents;
		Settings->FlushIntervalSeconds = SavedFlushIntervalSeconds;
		Settings->IngestKey = SavedIngestKey;
		Settings->Distribution = SavedDistribution;
		Settings->bOptional = bSavedOptional;
		Settings->Consent = SavedConsent;
		Settings->bErrorCapture = bSavedErrorCapture;

		if (bHadOptIn)
		{
			GConfig->SetBool(SaveSection, OptInKey, bSavedOptIn, GGameUserSettingsIni);
		}
		else
		{
			GConfig->RemoveKey(SaveSection, OptInKey, GGameUserSettingsIni);
		}

		GConfig->RemoveKey(SaveSection, IdentityKey, GGameUserSettingsIni);

		if (bHadTrackingEnabled)
		{
			GConfig->SetBool(SaveSection, TrackingEnabledKey, bSavedTrackingEnabled, GGameUserSettingsIni);
		}
		else
		{
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
		}
		if (bHadDeviceId)
		{
			GConfig->SetString(SaveSection, DeviceIdKey, *SavedDeviceId, GGameUserSettingsIni);
		}
		else
		{
			GConfig->RemoveKey(SaveSection, DeviceIdKey, GGameUserSettingsIni);
		}
		GConfig->Flush(false, GGameUserSettingsIni);
	});

	Describe("a start with the Enabled setting off", [this]()
	{
		It("makes no request of any kind", [this]()
		{
			GetMutableDefault<URavensightSettings>()->bEnabled = false;
			URavensightSubsystem* Subsystem = StartInstance();
			Listen(Subsystem);

			Subsystem->Init(SpecKey);
			Subsystem->TrackEvent(TEXT("level_completed"), TMap<FString, FString>());
			Subsystem->Flush();
			Subsystem->FetchSuggestions();
			Subsystem->SubmitFeedback(TEXT("hello"));

			TestEqual(TEXT("requests"), Requests.Num(), 0);
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("disabled")));
			TestFalse(TEXT("tracking active"), Subsystem->IsTrackingActive());
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), 0);
		});

		It("makes its first request, the settings check, once SetEnabled(true) is called", [this]()
		{
			GetMutableDefault<URavensightSettings>()->bEnabled = false;
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			TestEqual(TEXT("requests while off"), Requests.Num(), 0);

			Subsystem->SetEnabled(true);

			if (TestEqual(TEXT("requests after SetEnabled(true)"), Requests.Num(), 1))
			{
				TestEqual(TEXT("verb"), Requests[0]->GetVerb(), FString(TEXT("GET")));
				TestEqual(TEXT("url"), Requests[0]->GetURL(), FString(TEXT("https://api.ravensight.io/api/v1/settings")));
				TestEqual(TEXT("X-API-Key"), Requests[0]->GetHeader(TEXT("X-API-Key")), FString(SpecKey));
			}
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString());
		});
	});

	Describe("a saved opt-out", [this]()
	{
		It("carries into a new subsystem instance, which makes no request", [this]()
		{
			URavensightSubsystem* First = StartInstance();
			First->Init(SpecKey);
			First->SetTrackingEnabled(false);
			TestFalse(TEXT("saved choice after opting out"), URavensightSubsystem::LoadTrackingEnabled());
			StopInstance(First);

			Requests.Reset();
		ConfigRequests.Reset();

			URavensightSubsystem* Second = StartInstance();
			Listen(Second);
			Second->Init(SpecKey);
			Second->TrackEvent(TEXT("level_completed"), TMap<FString, FString>());
			Second->Flush();
			Second->FetchSuggestions();
			Second->SubmitFeedback(TEXT("hello"));

			TestEqual(TEXT("requests from the new instance"), Requests.Num(), 0);
			TestEqual(TEXT("status reason"), Second->GetStatusReason(), FString(TEXT("disabled")));
			TestEqual(TEXT("queued"), Second->GetQueuedEventCount(), 0);
			TestEqual(TEXT("feedback reason"), Listener->LastFeedbackReason, FString(TEXT("disabled")));
			TestEqual(TEXT("suggestion calls"), Listener->SuggestionCalls, 1);
		});

		It("opting back in saves the choice and starts with a settings check", [this]()
		{
			URavensightSubsystem::SaveTrackingEnabled(false);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			TestEqual(TEXT("requests while opted out"), Requests.Num(), 0);

			Subsystem->SetTrackingEnabled(true);

			TestTrue(TEXT("saved choice"), URavensightSubsystem::LoadTrackingEnabled());
			if (TestEqual(TEXT("requests after opting in"), Requests.Num(), 1))
			{
				TestTrue(TEXT("settings check"), Requests[0]->GetURL().EndsWith(TEXT("/api/v1/settings")));
			}
		});
	});

	Describe("while tracking is off", [this]()
	{
		It("FetchSuggestions answers at once with a failure and an empty list, and sends nothing", [this]()
		{
			URavensightSubsystem::SaveTrackingEnabled(false);
			URavensightSubsystem* Subsystem = StartInstance();
			Listen(Subsystem);
			Subsystem->Init(SpecKey);

			Subsystem->FetchSuggestions();

			TestEqual(TEXT("requests"), Requests.Num(), 0);
			TestEqual(TEXT("suggestion calls"), Listener->SuggestionCalls, 1);
			TestFalse(TEXT("success"), Listener->bLastSuggestionsSuccess);
			TestEqual(TEXT("suggestions"), Listener->LastSuggestionCount, 0);
		});

		It("SubmitFeedback fails with disabled and sends nothing", [this]()
		{
			GetMutableDefault<URavensightSettings>()->bEnabled = false;
			URavensightSubsystem* Subsystem = StartInstance();
			Listen(Subsystem);
			Subsystem->Init(SpecKey);

			Subsystem->SubmitFeedback(TEXT("the boss is too hard"), TEXT("complaint"), 2);

			TestEqual(TEXT("requests"), Requests.Num(), 0);
			TestEqual(TEXT("feedback calls"), Listener->FeedbackCalls, 1);
			TestFalse(TEXT("success"), Listener->bLastFeedbackSuccess);
			TestEqual(TEXT("reason"), Listener->LastFeedbackReason, FString(TEXT("disabled")));
		});

		It("a bad category or rating still fails locally first, also while tracking is on", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Listen(Subsystem);
			Subsystem->Init(SpecKey);
			const int32 Before = Requests.Num();

			Subsystem->SubmitFeedback(TEXT("hello"), TEXT("nonsense"));
			TestEqual(TEXT("category reason"), Listener->LastFeedbackReason, FString(TEXT("invalid_category")));

			Subsystem->SubmitFeedback(TEXT("hello"), FString(), 6);
			TestEqual(TEXT("rating reason"), Listener->LastFeedbackReason, FString(TEXT("invalid_rating")));

			TestEqual(TEXT("requests added"), Requests.Num() - Before, 0);
		});
	});

	Describe("a Playtest run", [this]()
	{
		It("sends the bare token in X-Ravensight-Playtest on every request", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetPlaytestContext(TEXT("pt_token_123"), TEXT("run42"), TEXT("job7"), TEXT("speedrunner"));
			TestTrue(TEXT("is playtest"), Subsystem->IsPlaytest());
			Subsystem->Init(SpecKey);
			TestEqual(TEXT("device id"), Subsystem->GetDeviceId(), FString(TEXT("pt-run42")));

			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1))
			{
				return;
			}
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));

			if (!TestEqual(TEXT("session request"), Requests.Num(), 2))
			{
				return;
			}
			TestTrue(TEXT("session url"), Requests[1]->GetURL().EndsWith(TEXT("/api/v1/session")));
			TestTrue(TEXT("session body device id"), BodyOf(Requests[1]).Contains(TEXT("\"deviceId\":\"pt-run42\"")));
			TestTrue(TEXT("session body platform"), BodyOf(Requests[1]).Contains(TEXT("\"platform\":\"ravensight-playtest\"")));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_pt\",\"expiresIn\":3600}"));

			TestTrue(TEXT("session ready"), Subsystem->IsSessionReady());
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3))
			{
				return;
			}
			TestTrue(TEXT("batch url"), Requests[2]->GetURL().EndsWith(TEXT("/api/v1/track/batch")));
			TestEqual(TEXT("batch session token"), Requests[2]->GetHeader(TEXT("X-Session-Token")), FString(TEXT("tok_pt")));
			const FString BatchBody = BodyOf(Requests[2]);
			TestTrue(TEXT("game_started in the batch"), BatchBody.Contains(TEXT("\"event\":\"game_started\"")));
			TestTrue(TEXT("run tag"), BatchBody.Contains(TEXT("\"pt_run\":\"run42\"")));
			TestTrue(TEXT("synthetic tag"), BatchBody.Contains(TEXT("\"synthetic\":true")));

			for (int32 Index = 0; Index < Requests.Num(); ++Index)
			{
				TestEqual(FString::Printf(TEXT("X-Ravensight-Playtest on request %d"), Index),
					Requests[Index]->GetHeader(TEXT("X-Ravensight-Playtest")), FString(TEXT("pt_token_123")));
			}
		});

		It("ignores a saved opt-out without changing it", [this]()
		{
			URavensightSubsystem::SaveTrackingEnabled(false);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetPlaytestContext(TEXT("pt_token_123"), TEXT("run42"), FString(), FString());
			Subsystem->Init(SpecKey);
			Subsystem->SetTrackingEnabled(true);

			TestEqual(TEXT("settings request"), Requests.Num(), 1);
			TestFalse(TEXT("saved choice unchanged"), URavensightSubsystem::LoadTrackingEnabled());
		});

		It("is absent outside a Playtest run", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);

			TestFalse(TEXT("is playtest"), Subsystem->IsPlaytest());
			if (TestEqual(TEXT("settings request"), Requests.Num(), 1))
			{
				TestEqual(TEXT("X-Ravensight-Playtest"), Requests[0]->GetHeader(TEXT("X-Ravensight-Playtest")), FString());
			}
		});
	});

	Describe("Identify", [this]()
	{
		It("sends the salted hash once per session with the key and the session token, after the events", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			TestTrue(TEXT("accepted before Init"), Subsystem->Identify(TEXT("12345")));
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			TestFalse(TEXT("no device id in the session body's identify"), BodyOf(Requests[1]).Contains(TEXT("accountHash")));
			Answer(Requests[1], 201, FString(TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600,\"identify\":{\"salt\":\"")) + IdentifySalt + TEXT("\"}}"));

			const TArray<FHttpRequestPtr> Sent = IdentifyRequests(Requests);
			if (!TestEqual(TEXT("one identify"), Sent.Num(), 1)) return;
			const FHttpRequestPtr Request = Sent[0];
			TestEqual(TEXT("verb"), Request->GetVerb(), FString(TEXT("POST")));
			TestEqual(TEXT("key"), Request->GetHeader(TEXT("X-API-Key")), FString(SpecKey));
			TestEqual(TEXT("session"), Request->GetHeader(TEXT("X-Session-Token")), FString(TEXT("tok_id")));
			TestEqual(TEXT("body"), BodyOf(Request), FString(TEXT("{\"accountHash\":\"")) + IdentifyWire12345 + TEXT("\"}"));
			TestFalse(TEXT("no device id"), BodyOf(Request).Contains(Subsystem->GetDeviceId()));
			const int32 BatchAt = Requests.IndexOfByPredicate([](const FHttpRequestPtr& R) { return R->GetURL().EndsWith(TEXT("/track/batch")); });
			if (BatchAt != INDEX_NONE)
			{
				TestTrue(TEXT("after the session's first batch"), BatchAt < Requests.Find(Request));
			}

			FString Saved;
			GConfig->GetString(SaveSection, IdentityKey, Saved, GGameUserSettingsIni);
			TestEqual(TEXT("saved salt and hash only"), Saved, FString(IdentifySalt) + TEXT(":") + IdentifyWire12345);

			Answer(Request, 200, TEXT("{\"playerId\":\"px_90728679b55680f484c23b06f119e6c3\",\"linked\":true,\"verified\":false,\"repeat\":false}"));
			TestTrue(TEXT("same account again"), Subsystem->Identify(TEXT("12345")));
			TestEqual(TEXT("nothing more this session"), IdentifyRequests(Requests).Num(), 1);
			TestTrue(TEXT("identified"), Subsystem->IsIdentified());
		});

		It("refuses an email: false, nothing saved or sent, the device id kept", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			const FString Device = Subsystem->GetDeviceId();
			TestFalse(TEXT("refused"), Subsystem->Identify(TEXT("player@example.com")));
			TestFalse(TEXT("refused empty"), Subsystem->Identify(FString()));
			TestFalse(TEXT("not identified"), Subsystem->IsIdentified());
			TestEqual(TEXT("nothing sent"), IdentifyRequests(Requests).Num(), 0);
			TestFalse(TEXT("nothing saved"), HasSavedKey(IdentityKey));
			TestEqual(TEXT("device kept"), Subsystem->GetDeviceId(), Device);
		});

		It("ResetIdentity deletes the saved identity and switches device, sending nothing", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, FString(TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600,\"identify\":{\"salt\":\"")) + IdentifySalt + TEXT("\"}}"));
			TestTrue(TEXT("identified"), Subsystem->Identify(TEXT("u1")));
			TestEqual(TEXT("sent at once in the open session"), IdentifyRequests(Requests).Num(), 1);
			TestTrue(TEXT("saved"), HasSavedKey(IdentityKey));

			const FString Device = Subsystem->GetDeviceId();
			const int32 Before = Requests.Num();
			Subsystem->ResetIdentity();
			TestFalse(TEXT("deleted"), HasSavedKey(IdentityKey));
			TestFalse(TEXT("not identified"), Subsystem->IsIdentified());
			TestNotEqual(TEXT("fresh device"), Subsystem->GetDeviceId(), Device);
			TestEqual(TEXT("no request"), Requests.Num(), Before);
			TestEqual(TEXT("session dropped"), Subsystem->GetSessionToken(), FString());
		});

		It("without a key holds the id in memory and makes no request", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(FString());
			TestTrue(TEXT("accepted"), Subsystem->Identify(TEXT("u1")));
			TestTrue(TEXT("held"), Subsystem->IsIdentified());
			Subsystem->ResetIdentity();
			TestEqual(TEXT("no request"), Requests.Num(), 0);
			TestFalse(TEXT("nothing saved"), HasSavedKey(IdentityKey));
		});

		It("drops a held id when the session answer has no salt", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Identify(TEXT("u1"));
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600}"));
			TestFalse(TEXT("dropped"), Subsystem->IsIdentified());
			TestEqual(TEXT("nothing sent"), IdentifyRequests(Requests).Num(), 0);
			TestFalse(TEXT("nothing saved"), HasSavedKey(IdentityKey));
		});

		It("the game's switch keeps the identity", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, FString(TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600,\"identify\":{\"salt\":\"")) + IdentifySalt + TEXT("\"}}"));
			Subsystem->Identify(TEXT("u1"));
			Subsystem->SetEnabled(false);
			TestTrue(TEXT("kept"), HasSavedKey(IdentityKey));
			TestTrue(TEXT("identified"), Subsystem->IsIdentified());
		});

		It("a Playtest run keeps it in memory and sends nothing", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetPlaytestContext(TEXT("pt_token"), TEXT("run1"), TEXT("job1"), TEXT("persona"));
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, FString(TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600,\"identify\":{\"salt\":\"")) + IdentifySalt + TEXT("\"}}"));
			TestTrue(TEXT("accepted"), Subsystem->Identify(TEXT("u1")));
			TestTrue(TEXT("held"), Subsystem->IsIdentified());
			TestEqual(TEXT("nothing sent"), IdentifyRequests(Requests).Num(), 0);
			TestFalse(TEXT("nothing saved"), HasSavedKey(IdentityKey));
		});

		It("opting out deletes the saved identity", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, FString(TEXT("{\"token\":\"tok_id\",\"expiresIn\":3600,\"identify\":{\"salt\":\"")) + IdentifySalt + TEXT("\"}}"));
			Subsystem->Identify(TEXT("u1"));
			TestTrue(TEXT("saved"), HasSavedKey(IdentityKey));
			Subsystem->SetTrackingEnabled(false);
			TestFalse(TEXT("deleted"), HasSavedKey(IdentityKey));
			TestFalse(TEXT("not identified"), Subsystem->IsIdentified());
		});
	});

	Describe("campaign links", [this]()
	{
		It("sends a valid id lower cased on the first session only", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			TestTrue(TEXT("accepted before Init"), Subsystem->SetCampaignLink(LinkIdUpper));
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			TestEqual(TEXT("same key"), Requests[1]->GetHeader(TEXT("X-API-Key")), FString(SpecKey));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_1\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3)) return;

			// The session is refused on the batch: the client opens a new one.
			Answer(Requests[2], 401, TEXT("{\"error\":\"invalid_session\"}"));
			TestEqualSensitive(TEXT("once, lower case"), SentLinks(Requests), FString::Printf(TEXT("%s,-"), LinkId));
		});

		It("refuses an id that is not 24 hex characters and keeps the earlier one", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			TestTrue(TEXT("valid"), Subsystem->SetCampaignLink(LinkId));
			const TArray<FString> Invalid = { FString(), TEXT("aaaaaaaaaaaaaaaaaaaaaaa"), TEXT("aaaaaaaaaaaaaaaaaaaaaaaaa"),
				TEXT("gggggggggggggggggggggggg"), FString(TEXT(" ")) + LinkId, FString(LinkId) + TEXT(" ") };
			for (const FString& Id : Invalid)
			{
				TestFalse(*FString::Printf(TEXT("refused '%s'"), *Id), Subsystem->SetCampaignLink(Id));
			}
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			TestEqualSensitive(TEXT("the earlier link"), SentLinks(Requests), FString(LinkId));
		});

		It("sends nothing for an invalid id alone, and a valid call replaces the pending one", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			TestFalse(TEXT("refused"), Subsystem->SetCampaignLink(TEXT("abc")));
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			TestEqualSensitive(TEXT("none"), SentLinks(Requests), FString(TEXT("-")));
			StopInstance(Subsystem);
			Requests.Reset();

			URavensightSubsystem* Second = StartInstance();
			TestTrue(TEXT("first"), Second->SetCampaignLink(LinkId));
			TestTrue(TEXT("second"), Second->SetCampaignLink(OtherLinkId));
			Second->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			TestEqualSensitive(TEXT("the later link"), SentLinks(Requests), FString(OtherLinkId));
		});

		It("keeps the link after a failed session and after a 201 without a token", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetCampaignLink(LinkId);
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 500, TEXT("{\"error\":\"internal_error\"}"));
			TestFalse(TEXT("no session"), Subsystem->IsSessionReady());

			Subsystem->Flush();
			if (!TestEqual(TEXT("second session request"), Requests.Num(), 3)) return;
			Answer(Requests[2], 201, TEXT("{}"));
			TestFalse(TEXT("no session without a token"), Subsystem->IsSessionReady());

			Subsystem->Flush();
			if (!TestEqual(TEXT("third session request"), Requests.Num(), 4)) return;
			Answer(Requests[3], 201, TEXT("{\"token\":\"tok_3\",\"expiresIn\":3600}"));
			TestTrue(TEXT("session ready"), Subsystem->IsSessionReady());
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 5)) return;
			Answer(Requests[4], 401, TEXT("{\"error\":\"invalid_session\"}"));

			TestEqualSensitive(TEXT("kept until the 201 with a token, then cleared"), SentLinks(Requests),
				FString::Printf(TEXT("%s,%s,%s,-"), LinkId, LinkId, LinkId));
		});

		It("a link set while the session is on the wire waits for the next session", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetCampaignLink(LinkId);
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			TestTrue(TEXT("a new link meanwhile"), Subsystem->SetCampaignLink(OtherLinkId));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_1\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3)) return;
			Answer(Requests[2], 401, TEXT("{\"error\":\"invalid_session\"}"));
			if (!TestEqual(TEXT("next session request"), Requests.Num(), 4)) return;
			Answer(Requests[3], 201, TEXT("{\"token\":\"tok_2\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("next batch request"), Requests.Num(), 5)) return;
			// Accepted, so the next 401 opens a session again.
			Answer(Requests[4], 202, TEXT("{\"accepted\":1}"));
			Subsystem->TrackEvent(TEXT("later"), TMap<FString, FString>());
			Subsystem->Flush();
			if (!TestEqual(TEXT("a later batch"), Requests.Num(), 6)) return;
			Answer(Requests[5], 401, TEXT("{\"error\":\"invalid_session\"}"));

			TestEqualSensitive(TEXT("each link once"), SentLinks(Requests), FString::Printf(TEXT("%s,%s,-"), LinkId, OtherLinkId));
		});

		It("waits for the yes with Consent on Opt In, and an opted-out player sends nothing", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetCampaignLink(LinkId);
			Subsystem->Init(SpecKey);
			Subsystem->Flush();
			TestEqual(TEXT("nothing before the yes"), Requests.Num(), 0);

			Subsystem->SetTrackingEnabled(true);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			TestEqualSensitive(TEXT("with the first session after the yes"), SentLinks(Requests), FString(LinkId));
			StopInstance(Subsystem);
			Requests.Reset();

			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptOut;
			URavensightSubsystem::SaveTrackingEnabled(false);
			URavensightSubsystem* OptedOut = StartInstance();
			TestTrue(TEXT("accepted"), OptedOut->SetCampaignLink(LinkId));
			OptedOut->Init(SpecKey);
			OptedOut->Flush();
			TestEqual(TEXT("opted out: no request"), Requests.Num(), 0);
		});

		It("without a key makes no request", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			TestTrue(TEXT("accepted"), Subsystem->SetCampaignLink(LinkId));
			Subsystem->Init(FString());
			Subsystem->Flush();
			TestEqual(TEXT("no request"), Requests.Num(), 0);
		});

		It("a Playtest run never sends it", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetPlaytestContext(TEXT("pt_token"), TEXT("run1"), TEXT("job1"), TEXT("persona"));
			Subsystem->SetCampaignLink(LinkId);
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_pt\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3)) return;
			Answer(Requests[2], 401, TEXT("{\"error\":\"invalid_session\"}"));
			TestEqualSensitive(TEXT("never"), SentLinks(Requests), FString(TEXT("-,-")));
		});

		It("is never saved", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetCampaignLink(LinkId);
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			TestEqualSensitive(TEXT("sent"), SentLinks(Requests), FString(LinkId));
			Subsystem->SetCampaignLink(OtherLinkId);
			GConfig->Flush(false, GGameUserSettingsIni);

			TArray<FString> Saved;
			GConfig->GetSection(SaveSection, Saved, GGameUserSettingsIni);
			for (const FString& Line : Saved)
			{
				TestFalse(*FString::Printf(TEXT("saved line '%s'"), *Line), Line.Contains(TEXT("64b0000000000000000000")));
			}
		});

		It("reads rs_link out of an incoming address", [this]()
		{
			TestEqualSensitive(TEXT("universal link"),
				URavensightSubsystem::CampaignLinkFromUrl(FString(TEXT("https://play.example.com/open?rs_link=")) + LinkIdUpper), FString(LinkId));
			TestEqualSensitive(TEXT("non-ASCII path"),
				URavensightSubsystem::CampaignLinkFromUrl(FString(TEXT("https://example.com/café?rs_link=")) + LinkId), FString(LinkId));
			TestEqualSensitive(TEXT("none"), URavensightSubsystem::CampaignLinkFromUrl(TEXT("https://example.com/open?ref=x")), FString());
		});
	});

	Describe("ResetDeviceId", [this]()
	{
		It("saves a new id, empties the queue, ignores the old session's answer and opens a session under the new id", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			const FString OldId = Subsystem->GetDeviceId();
			TestTrue(TEXT("old id format"), OldId.StartsWith(TEXT("dev_")));

			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1))
			{
				return;
			}
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2))
			{
				return;
			}
			const FHttpRequestPtr OldSessionRequest = Requests[1];
			TestTrue(TEXT("old session under the old id"), BodyOf(OldSessionRequest).Contains(OldId));

			Subsystem->TrackEvent(TEXT("before_reset"), TMap<FString, FString>());
			TestTrue(TEXT("queued before reset"), Subsystem->GetQueuedEventCount() > 0);

			const FString NewId = Subsystem->ResetDeviceId();

			TestNotEqual(TEXT("new id"), NewId, OldId);
			TestEqual(TEXT("GetDeviceId"), Subsystem->GetDeviceId(), NewId);
			TestEqual(TEXT("saved id"), SavedDeviceIdNow(), NewId);
			TestEqual(TEXT("queued after reset"), Subsystem->GetQueuedEventCount(), 0);

			// The answer to the session opened under the old id arrives late.
			Answer(OldSessionRequest, 201, TEXT("{\"token\":\"tok_old\",\"expiresIn\":3600}"));
			TestFalse(TEXT("old session not adopted"), Subsystem->IsSessionReady());
			TestEqual(TEXT("session token"), Subsystem->GetSessionToken(), FString());

			const int32 Before = Requests.Num();
			Subsystem->TrackEvent(TEXT("after_reset"), TMap<FString, FString>());
			Subsystem->Flush();

			if (TestEqual(TEXT("one new request"), Requests.Num() - Before, 1))
			{
				const FHttpRequestPtr NewSessionRequest = Requests.Last();
				TestTrue(TEXT("a session request"), NewSessionRequest->GetURL().EndsWith(TEXT("/api/v1/session")));
				TestTrue(TEXT("under the new id"), BodyOf(NewSessionRequest).Contains(NewId));
				TestFalse(TEXT("not under the old id"), BodyOf(NewSessionRequest).Contains(OldId));
			}
		});

		It("is ignored during a Playtest run and leaves the saved id alone", [this]()
		{
			GConfig->SetString(SaveSection, DeviceIdKey, TEXT("dev_saved_before_the_run"), GGameUserSettingsIni);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->SetPlaytestContext(TEXT("pt_token_123"), TEXT("run42"), FString(), FString());
			Subsystem->Init(SpecKey);

			TestEqual(TEXT("returned id"), Subsystem->ResetDeviceId(), FString(TEXT("pt-run42")));
			TestEqual(TEXT("saved id"), SavedDeviceIdNow(), FString(TEXT("dev_saved_before_the_run")));
		});
	});
	Describe("a start with no ingest key", [this]()
	{
		It("is inert: no request, no saved device id, every call a no-op, status no_key", [this]()
		{
			URavensightSettings* Settings = GetMutableDefault<URavensightSettings>();
			Settings->IngestKey = FString();
			Settings->bAutoInitialize = true;
			GConfig->RemoveKey(SaveSection, DeviceIdKey, GGameUserSettingsIni);

			URavensightSubsystem* Subsystem = StartInstance();
			Listen(Subsystem);
			Subsystem->TrackEvent(TEXT("level_completed"), TMap<FString, FString>());
			Subsystem->Flush();
			Subsystem->FetchSuggestions();
			Subsystem->SubmitFeedback(TEXT("hello"));

			TestEqual(TEXT("requests"), Requests.Num(), 0);
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("no_key")));
			TestFalse(TEXT("IsEnabled"), Subsystem->IsEnabled());
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), 0);
			TestTrue(TEXT("no device id"), Subsystem->GetDeviceId().IsEmpty());
			TestFalse(TEXT("no saved device id"), HasSavedKey(DeviceIdKey));
		});

		It("Init with an empty key is inert, and a later Init with a key starts", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->TrackEvent(TEXT("early"), TMap<FString, FString>());
			Subsystem->Init(FString());

			TestEqual(TEXT("requests while inert"), Requests.Num(), 0);
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("no_key")));
			TestEqual(TEXT("queued while inert"), Subsystem->GetQueuedEventCount(), 0);

			Subsystem->Init(SpecKey);
			if (TestEqual(TEXT("requests after a real Init"), Requests.Num(), 1))
			{
				TestTrue(TEXT("settings check"), Requests[0]->GetURL().EndsWith(TEXT("/api/v1/settings")));
			}
			TestTrue(TEXT("IsEnabled"), Subsystem->IsEnabled());
		});
	});

	Describe("Consent on Opt In", [this]()
	{
		It("before the yes makes no device id, sends nothing and drops events", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
			GConfig->RemoveKey(SaveSection, DeviceIdKey, GGameUserSettingsIni);

			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Subsystem->TrackEvent(TEXT("before_yes"), TMap<FString, FString>());
			Subsystem->Flush();

			TestEqual(TEXT("requests"), Requests.Num(), 0);
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), 0);
			TestTrue(TEXT("no device id"), Subsystem->GetDeviceId().IsEmpty());
			TestFalse(TEXT("no saved device id"), HasSavedKey(DeviceIdKey));
			TestFalse(TEXT("saved choice"), URavensightSubsystem::LoadTrackingEnabled());
			TestFalse(TEXT("IsEnabled"), Subsystem->IsEnabled());
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("disabled")));
		});

		It("the yes is saved, makes the id, and events right after it wait for the settings check", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
			GConfig->RemoveKey(SaveSection, DeviceIdKey, GGameUserSettingsIni);

			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Subsystem->SetTrackingEnabled(true);

			bool bOptIn = false;
			GConfig->GetBool(SaveSection, OptInKey, bOptIn, GGameUserSettingsIni);
			TestTrue(TEXT("OptIn saved"), bOptIn);
			TestTrue(TEXT("saved choice"), URavensightSubsystem::LoadTrackingEnabled());
			TestTrue(TEXT("device id made"), Subsystem->GetDeviceId().StartsWith(TEXT("dev_")));
			TestEqual(TEXT("device id saved"), SavedDeviceIdNow(), Subsystem->GetDeviceId());

			Subsystem->TrackEvent(TEXT("after_yes"), TMap<FString, FString>());
			if (!TestEqual(TEXT("only the settings check so far"), Requests.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("queued while the check runs"), Subsystem->GetQueuedEventCount(), 2);

			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2))
			{
				return;
			}
			TestTrue(TEXT("session under the new id"), BodyOf(Requests[1]).Contains(Subsystem->GetDeviceId()));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_yes\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3))
			{
				return;
			}
			const TArray<FString> Names = EventNamesOf(Requests[2]);
			TestTrue(TEXT("game_started first"), Names.Num() == 2 && Names[0] == TEXT("game_started") && Names[1] == TEXT("after_yes"));
		});

		It("saying no again keeps the device id; the next launch does not read it before a yes", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
			GConfig->RemoveKey(SaveSection, DeviceIdKey, GGameUserSettingsIni);

			URavensightSubsystem* First = StartInstance();
			First->Init(SpecKey);
			First->SetTrackingEnabled(true);
			const FString Id = First->GetDeviceId();
			First->SetTrackingEnabled(false);

			TestFalse(TEXT("OptIn removed"), HasSavedKey(OptInKey));
			TestEqual(TEXT("device id kept"), SavedDeviceIdNow(), Id);
			StopInstance(First);
			Requests.Reset();
		ConfigRequests.Reset();

			URavensightSubsystem* Second = StartInstance();
			Second->Init(SpecKey);
			TestTrue(TEXT("not read before a yes"), Second->GetDeviceId().IsEmpty());
			TestEqual(TEXT("no request"), Requests.Num(), 0);

			Second->SetTrackingEnabled(true);
			TestEqual(TEXT("the same id after a new yes"), Second->GetDeviceId(), Id);
		});
	});

	Describe("the Distribution setting", [this]()
	{
		It("is sent on the session body", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Distribution = TEXT("native-release");
			StartReady();
			if (TestTrue(TEXT("session request"), Requests.Num() >= 2))
			{
				TestTrue(TEXT("distribution"), BodyOf(Requests[1]).Contains(TEXT("\"distribution\":\"native-release\"")));
			}
		});

		It("is not sent when unset, too long or holding a control character", [this]()
		{
			const TArray<FString> Labels = { FString(), TEXT("12345678901234567890123456789012345678901"), TEXT("web\ndemo") };
			for (const FString& Label : Labels)
			{
				GetMutableDefault<URavensightSettings>()->Distribution = Label;
				Requests.Reset();
		ConfigRequests.Reset();
				URavensightSubsystem* Subsystem = StartReady();
				if (TestTrue(TEXT("session request"), Requests.Num() >= 2))
				{
					TestFalse(TEXT("no distribution"), BodyOf(Requests[1]).Contains(TEXT("distribution")));
				}
				StopInstance(Subsystem);
			}
		});
	});

	Describe("a refused key", [this]()
	{
		It("on the settings check ends the run: queue cleared, nothing more sent", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->OnTrackingDisabled.AddDynamic(Listener, &URavensightSpecListener::HandleTrackingDisabled);
			Subsystem->Init(SpecKey);
			Subsystem->TrackEvent(TEXT("queued_before_the_answer"), TMap<FString, FString>());
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1))
			{
				return;
			}
			Answer(Requests[0], 401, TEXT("{\"error\":\"invalid_api_key\"}"));

			Subsystem->TrackEvent(TEXT("after"), TMap<FString, FString>());
			Subsystem->Flush();
			Subsystem->SetTrackingEnabled(true);

			TestEqual(TEXT("requests"), Requests.Num(), 1);
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("invalid_key")));
			TestFalse(TEXT("IsEnabled"), Subsystem->IsEnabled());
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), 0);
			TestTrue(TEXT("tracking disabled by the key"), Listener->TrackingDisabledSources.Contains(FString(TEXT("key"))));
		});

		It("on POST /session ends the run too", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2))
			{
				return;
			}
			Answer(Requests[1], 403, TEXT("{\"error\":\"game_inactive_key\"}"));

			Subsystem->TrackEvent(TEXT("after"), TMap<FString, FString>());
			Subsystem->Flush();

			TestEqual(TEXT("requests"), Requests.Num(), 2);
			TestEqual(TEXT("status reason"), Subsystem->GetStatusReason(), FString(TEXT("invalid_key")));
			TestFalse(TEXT("IsEnabled"), Subsystem->IsEnabled());
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), 0);
		});

		It("a batch 401 still opens a new session first", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3))
			{
				return;
			}
			Answer(Requests[2], 401, TEXT("{\"error\":\"invalid_session\"}"));

			if (TestEqual(TEXT("a new session request"), Requests.Num(), 4))
			{
				TestTrue(TEXT("session"), Requests[3]->GetURL().EndsWith(TEXT("/api/v1/session")));
			}
			TestTrue(TEXT("IsEnabled"), Subsystem->IsEnabled());
			TestTrue(TEXT("still queued"), Subsystem->GetQueuedEventCount() > 0);
		});
	});

	Describe("rs_event_id", [this]()
	{
		It("is on every event, well formed, unique and led by the device id", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->TrackEvent(TEXT("before_init"), TMap<FString, FString>());
			Subsystem->Init(SpecKey);
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			Subsystem->TrackEvent(TEXT("after_init"), TMap<FString, FString>());
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3))
			{
				return;
			}

			const TArray<FString> Ids = EventIdsOf(Requests[2]);
			TestEqual(TEXT("three events"), Ids.Num(), 3);
			const FString Prefix = Subsystem->GetDeviceId().Left(16) + TEXT("-");
			TSet<FString> Unique;
			for (const FString& Id : Ids)
			{
				TestTrue(*FString::Printf(TEXT("shape of %s"), *Id), IsEventIdShape(Id));
				TestTrue(*FString::Printf(TEXT("prefix of %s"), *Id), Id.StartsWith(Prefix));
				Unique.Add(Id);
			}
			TestEqual(TEXT("unique"), Unique.Num(), Ids.Num());
		});

		It("a batch sent again after a failure carries the same ids", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			if (!TestEqual(TEXT("batch request"), Requests.Num(), 3))
			{
				return;
			}
			const TArray<FString> First = EventIdsOf(Requests[2]);
			Answer(Requests[2], 500, TEXT("{\"error\":\"internal\"}"));

			Subsystem->Flush();
			if (!TestEqual(TEXT("resent"), Requests.Num(), 4))
			{
				return;
			}
			TestTrue(TEXT("same ids"), EventIdsOf(Requests[3]) == First && First.Num() > 0);
		});
	});

	Describe("an event over 8,192 bytes", [this]()
	{
		It("is dropped before it is queued, with OnFlushFailed(event_too_large)", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->OnFlushFailed.AddDynamic(Listener, &URavensightSpecListener::HandleFlushFailed);
			Subsystem->Init(SpecKey);
			const int32 Before = Subsystem->GetQueuedEventCount();

			const FString Big = FString::ChrN(RavensightProtocol::MaxEventBytes, TCHAR('x'));
			Subsystem->TrackEventJson(TEXT("huge"), FString::Printf(TEXT("{\"blob\":\"%s\"}"), *Big));
			Subsystem->TrackEventJson(TEXT("huge_again"), FString::Printf(TEXT("{\"blob\":\"%s\"}"), *Big));
			TestEqual(TEXT("not queued"), Subsystem->GetQueuedEventCount(), Before);
			TestEqual(TEXT("two failures"), Listener->FlushFailedReasons.Num(), 2);
			TestTrue(TEXT("reason"), Listener->FlushFailedReasons.Num() > 0 && Listener->FlushFailedReasons[0] == TEXT("event_too_large"));

			const FString Fits = FString::ChrN(7000, TCHAR('y'));
			Subsystem->TrackEventJson(TEXT("fits"), FString::Printf(TEXT("{\"blob\":\"%s\"}"), *Fits));
			TestEqual(TEXT("queued"), Subsystem->GetQueuedEventCount(), Before + 1);
		});
	});
	Describe("remote configuration", [this]()
	{
		It("fetches at session start and keeps strict typed fallback values and ETags", [this]()
		{
			auto* Subsystem = StartReady();
			if (!TestEqual(TEXT("automatic fetch"), ConfigRequests.Num(), 1)) return;
			const FString Tag = FString(TEXT("\"")) + FString::ChrN(64, TCHAR('a')) + TEXT("\"");
			const auto Document = MakeShared<FJsonObject>();
			const auto Values = MakeShared<FJsonObject>(); Values->SetNumberField(TEXT("speed"), 2); Values->SetBoolField(TEXT("enabled"), true);
			Document->SetObjectField(TEXT("values"), Values); Document->SetArrayField(TEXT("experiments"), TArray<TSharedPtr<FJsonValue>>()); Document->SetStringField(TEXT("etag"), Tag);
			FString Body; const auto Writer = TJsonWriterFactory<TCHAR>::Create(&Body); FJsonSerializer::Serialize(Document, Writer);
			Answer(ConfigRequests.Last(), 200, Body);
			TestEqual(TEXT("number"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 2.0);
			TestEqual(TEXT("wrong type"), Subsystem->GetConfigNumber(TEXT("enabled"), 9), 9.0);
			Subsystem->FetchConfig();
			TestEqual(TEXT("validator"), ConfigRequests.Last()->GetHeader(TEXT("If-None-Match")), Tag);
			Answer(ConfigRequests.Last(), 304, FString());
			TestEqual(TEXT("304 retains"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 2.0);
			Subsystem->FetchConfig(); const auto OldRequest = ConfigRequests.Last();
			Subsystem->ResetDeviceId(); Answer(OldRequest, 200, Body);
			TestEqual(TEXT("old identity refused"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 9.0);
			Subsystem->SetTrackingEnabled(false); const int32 Count = ConfigRequests.Num(); Subsystem->FetchConfig();
			TestEqual(TEXT("no opted-out request"), ConfigRequests.Num(), Count);
		});
		It("tags only after a typed read, sends one rs_exposure, and keeps a well formed tag of the game's own", [this]()
		{
			auto* Subsystem = StartReady();
			if (!TestEqual(TEXT("fetch pending"), ConfigRequests.Num(), 1)) return;
			const FString Tag = FString(TEXT("\"")) + FString::ChrN(64, TCHAR('b')) + TEXT("\"");
			const auto Document = MakeShared<FJsonObject>(); const auto Values = MakeShared<FJsonObject>(); Values->SetNumberField(TEXT("speed"), 3);
			const auto Experiment = MakeShared<FJsonObject>(); Experiment->SetStringField(TEXT("key"), TEXT("difficulty")); Experiment->SetStringField(TEXT("variant"), TEXT("easy"));
			TArray<TSharedPtr<FJsonValue>> Assignments; Assignments.Add(MakeShared<FJsonValueObject>(Experiment));
			Document->SetObjectField(TEXT("values"), Values); Document->SetArrayField(TEXT("experiments"), Assignments); Document->SetStringField(TEXT("etag"), Tag);
			FString Body; const auto Writer = TJsonWriterFactory<TCHAR>::Create(&Body); FJsonSerializer::Serialize(Document, Writer);
			const auto InitialBatch = Requests.Last();
			Answer(ConfigRequests.Last(), 200, Body); Answer(InitialBatch, 202, TEXT("{}"));

			Subsystem->TrackEventJson(TEXT("before"), FString());
			TestEqual(TEXT("read"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 3.0);
			Subsystem->GetConfigNumber(TEXT("speed"), 9);
			Subsystem->TrackEventJson(TEXT("after"), FString());
			Subsystem->TrackEventJson(TEXT("own"), TEXT("{\"rs_exp_difficulty\":\"mine\"}"));
			Subsystem->Flush();
			const auto Batch = Requests.Last();
			TestFalse(TEXT("a fetch alone tags nothing"), EventDataOf(Batch, TEXT("before"))->GetObjectField(TEXT("data"))->HasField(TEXT("rs_exp_difficulty")));
			TestEqual(TEXT("one exposure"), EventNamesOf(Batch).FilterByPredicate([](const FString& Name) { return Name == TEXT("rs_exposure"); }).Num(), 1);
			TestEqual(TEXT("exposure tagged"), EventDataOf(Batch, TEXT("rs_exposure"))->GetObjectField(TEXT("data"))->GetStringField(TEXT("rs_exp_difficulty")), FString(TEXT("easy")));
			TestEqual(TEXT("later events tagged"), EventDataOf(Batch, TEXT("after"))->GetObjectField(TEXT("data"))->GetStringField(TEXT("rs_exp_difficulty")), FString(TEXT("easy")));
			TestEqual(TEXT("own tag kept"), EventDataOf(Batch, TEXT("own"))->GetObjectField(TEXT("data"))->GetStringField(TEXT("rs_exp_difficulty")), FString(TEXT("mine")));
			Subsystem->FetchConfig(); Answer(ConfigRequests.Last(), 200, TEXT("{\"values\":{\"speed\":99}}"));
			TestEqual(TEXT("bad document retains snapshot"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 3.0);
		});

		It("makes no config request without opt-in consent", [this]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			auto* Subsystem = StartInstance(); Subsystem->Init(SpecKey); Subsystem->FetchConfig();
			TestEqual(TEXT("no network"), ConfigRequests.Num(), 0);
			TestEqual(TEXT("fallback"), Subsystem->GetConfigNumber(TEXT("speed"), 9), 9.0);
		});
	});

	Describe("the delivery contract", [this]()
	{
		It("stores the queue with its origin and the next launch sends it under that origin", [this]()
		{
			URavensightSubsystem* First = StartInstance();
			First->Init(SpecKey);
			Answer(Requests.Last(), 200, TEXT("{\"trackingEnabled\":true}"));
			Answer(Requests.Last(), 201, TEXT("{\"token\":\"tok_1\",\"expiresIn\":3600,\"origin\":{\"session\":\"ses_1\",\"build\":\"1\",\"platform\":\"Mac\",\"stamp\":\"o1.s1\"}}"));
			First->TrackEventJson(TEXT("pickup"), FString());
			First->Flush();
			const TArray<FString> Ids = EventIdsOf(Requests.Last());
			Answer(Requests.Last(), 503, TEXT("{\"error\":\"busy\"}"));
			// The process ends here without a clean quit: the next launch is a
			// second instance reading the same queue file.

			URavensightSubsystem* Second = StartInstance();
			Second->Init(SpecKey);
			Answer(Requests.Last(), 200, TEXT("{\"trackingEnabled\":true}"));
			Answer(Requests.Last(), 201, TEXT("{\"token\":\"tok_2\",\"expiresIn\":3600,\"origin\":{\"session\":\"ses_2\",\"build\":\"1\",\"platform\":\"Mac\",\"stamp\":\"o1.s2\"}}"));
			Second->Flush();
			const auto Batch = Requests.Last();
			if (!TestTrue(TEXT("a batch body"), JsonOf(Batch).IsValid())) return;
			const TSharedPtr<FJsonObject> Pickup = EventDataOf(Batch, TEXT("pickup"));
			if (!TestTrue(TEXT("restored and sent"), Pickup.IsValid())) return;
			TestEqual(TEXT("origin verbatim"), Pickup->GetObjectField(TEXT("origin"))->GetStringField(TEXT("stamp")), FString(TEXT("o1.s1")));
			TestTrue(TEXT("same id"), EventIdsOf(Batch).Contains(Ids.Num() > 0 ? Ids.Last() : FString()));
			TestTrue(TEXT("milliseconds"), Pickup->GetNumberField(TEXT("timestamp")) > 1e11);
			int32 FreshStarts = 0;
			// Held in a local: the array is a reference into the parsed body.
			const TSharedPtr<FJsonObject> Parsed = JsonOf(Batch);
			for (const TSharedPtr<FJsonValue>& Event : Parsed->GetArrayField(TEXT("events")))
			{
				if (Event->AsObject()->GetStringField(TEXT("event")) == TEXT("game_started") && !Event->AsObject()->HasField(TEXT("origin"))) ++FreshStarts;
			}
			TestEqual(TEXT("this run's game_started carries no origin"), FreshStarts, 1);
		});

		It("rule 3: never writes rs_trail, keeps the capture flag, and opt-out or id reset delete persisted captures", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			Answer(Requests.Last(), 202, TEXT("{}"));
			FRavensightEvent Capture(TEXT("error"), TEXT("{\"rs_kind\":\"error\",\"rs_message\":\"boom\",\"rs_trail\":\"+10 info secret line\"}"), 1767225600000, true);
			const_cast<FRavensightQueue&>(Subsystem->GetQueue()).Enqueue(Capture);
			Subsystem->Flush();
			Answer(Requests.Last(), 503, TEXT("{\"error\":\"busy\"}"));

			TArray<FString> Files;
			const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Ravensight"));
			IFileManager::Get().FindFiles(Files, *FPaths::Combine(Directory, TEXT("queue-*.json")), true, false);
			if (!TestEqual(TEXT("one queue file"), Files.Num(), 1)) return;
			const FString Path = FPaths::Combine(Directory, Files[0]);
			FString Text;
			FFileHelper::LoadFileToString(Text, *Path);
			TestTrue(TEXT("the capture is stored"), Text.Contains(TEXT("boom")));
			TestTrue(TEXT("with its flag"), Text.Contains(TEXT("\"auto\":true")));
			TestFalse(TEXT("never its trail"), Text.Contains(TEXT("rs_trail")) || Text.Contains(TEXT("secret line")));
			TestTrue(TEXT("the trail stays in memory"), Subsystem->GetQueue().GetEvents().Last().DataJson.Contains(TEXT("rs_trail")));

			Subsystem->ResetDeviceId();
			FString AfterReset;
			const bool bExists = FFileHelper::LoadFileToString(AfterReset, *Path);
			TestFalse(TEXT("id reset deletes the persisted capture"), bExists && AfterReset.Contains(TEXT("boom")));

			Subsystem->TrackEventJson(TEXT("play"), FString());
			const_cast<FRavensightQueue&>(Subsystem->GetQueue()).Enqueue(Capture);
			FFileHelper::SaveStringToFile(TEXT("partial"), *(Path + TEXT(".tmp")));
			Subsystem->SetTrackingEnabled(false);
			TestFalse(TEXT("opt-out deletes it"), IFileManager::Get().FileExists(*Path));
			TestFalse(TEXT("and any temporary file a write left"), IFileManager::Get().FileExists(*(Path + TEXT(".tmp"))));
		});

		It("drops rs_trail from a capture restored from an older file", [this]()
		{
			URavensightSubsystem* First = StartReady();
			Answer(Requests.Last(), 202, TEXT("{}"));
			TArray<FString> Files;
			const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Ravensight"));
			First->TrackEventJson(TEXT("play"), FString());
			First->Flush();
			Answer(Requests.Last(), 503, TEXT("{\"error\":\"busy\"}"));
			IFileManager::Get().FindFiles(Files, *FPaths::Combine(Directory, TEXT("queue-*.json")), true, false);
			if (!TestEqual(TEXT("one queue file"), Files.Num(), 1)) return;
			const FString Path = FPaths::Combine(Directory, Files[0]);
			const FString Old = FString::Printf(TEXT("{\"version\":2,\"groups\":[{\"events\":[{\"event\":\"error\",\"timestamp\":%lld,\"data\":{\"rs_kind\":\"error\",\"rs_message\":\"old\",\"rs_trail\":\"x\"},\"auto\":true}]}]}"),
				static_cast<long long>(FDateTime::UtcNow().ToUnixTimestamp()) * 1000);
			FFileHelper::SaveStringToFile(Old, *Path);

			URavensightSubsystem* Second = StartInstance();
			Second->Init(SpecKey);
			bool bFound = false;
			for (const FRavensightEvent& Event : Second->GetQueue().GetEvents())
			{
				if (Event.DataJson.Contains(TEXT("\"old\"")))
				{
					bFound = true;
					TestTrue(TEXT("still a capture"), Event.bError);
					TestFalse(TEXT("no trail"), Event.DataJson.Contains(TEXT("rs_trail")));
				}
			}
			TestTrue(TEXT("restored"), bFound);
		});

		It("signs every batch over the plain body and gzips a body of 1 KB or more", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests.Last(), 200, TEXT("{\"trackingEnabled\":true}"));
			const FString Now = FString::Printf(TEXT("%lld"), static_cast<long long>(FDateTime::UtcNow().ToUnixTimestamp()));
			Answer(Requests.Last(), 201, TEXT("{\"token\":\"tok_s\",\"expiresIn\":3600,\"signing\":{\"algorithm\":\"HMAC-SHA256\",\"version\":1,\"secret\":\"spec-secret\",\"serverTime\":") + Now + TEXT("}}"));
			Answer(Requests.Last(), 202, TEXT("{}"));
			Subsystem->TrackEventJson(TEXT("big"), TEXT("{\"pad\":\"") + FString::ChrN(2000, TCHAR('x')) + TEXT("\"}"));
			Subsystem->Flush();
			const auto Batch = Requests.Last();
			TestEqual(TEXT("gzip"), Batch->GetHeader(TEXT("Content-Encoding")), FString(TEXT("gzip")));
			const FString Plain = BodyOf(Batch);
			const FString Timestamp = Batch->GetHeader(TEXT("X-Ravensight-Timestamp"));
			const FTCHARToUTF8 PlainUtf8(*Plain);
			const std::string Expected = RavensightDelivery::SignRequest("spec-secret", FCString::Atoi64(*Timestamp), std::string(PlainUtf8.Get(), PlainUtf8.Length()));
			TestEqual(TEXT("signature"), Batch->GetHeader(TEXT("X-Ravensight-Signature")), FString(UTF8_TO_TCHAR(Expected.c_str())));
		});

		It("keeps a refused batch for the next launch", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			Answer(Requests.Last(), 403, TEXT("{\"error\":\"origin_refused\"}"));
			const int32 Count = Requests.Num();
			Subsystem->TrackEventJson(TEXT("later"), FString());
			Subsystem->Flush();
			TestEqual(TEXT("nothing more sent"), Requests.Num(), Count);
			TestEqual(TEXT("kept"), Subsystem->GetQueuedEventCount(), 2);
		});

		It("sends the device fields on the session", [this]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests.Last(), 200, TEXT("{\"trackingEnabled\":true}"));
			const TSharedPtr<FJsonObject> Session = JsonOf(Requests.Last());
			const TSharedPtr<FJsonObject>* Device = nullptr;
			if (!TestTrue(TEXT("device object"), Session->TryGetObjectField(TEXT("device"), Device) && Device)) return;
			for (const auto& Pair : (*Device)->Values)
			{
				TestTrue(TEXT("only the three fields"), Pair.Key == TEXT("model") || Pair.Key == TEXT("osVersion") || Pair.Key == TEXT("gpu"));
				TestTrue(TEXT("at most 128"), Pair.Value->AsString().Len() <= 128);
			}
		});

		It("sends an ad with micros as a digit string and attribution once per device", [this]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			Answer(Requests.Last(), 202, TEXT("{}"));
			TestFalse(TEXT("revenue without currency"), Subsystem->TrackAdRevenue(TEXT("admob"), TEXT("rewarded"), TEXT("x"), TEXT("1500"), FString()));
			TestTrue(TEXT("ad"), Subsystem->TrackAdRevenueFromMediation(TEXT("applovin"), TEXT("REWARDED"), TEXT("level_end"), 0.0015, TEXT("usd")));
			TestTrue(TEXT("attribution"), Subsystem->SetAttribution(TEXT("store_referrer"), TEXT("google"), TEXT("spring"), FString(), FString(), 0));
			TestFalse(TEXT("once"), Subsystem->SetAttribution(TEXT("organic"), FString(), FString(), FString(), FString(), 0));
			Subsystem->Flush();
			const TSharedPtr<FJsonObject> Ad = EventDataOf(Requests.Last(), TEXT("rs_ad"))->GetObjectField(TEXT("data"));
			TestEqual(TEXT("micros"), Ad->GetStringField(TEXT("rs_revenue_micros")), FString(TEXT("1500")));
			TestEqual(TEXT("currency"), Ad->GetStringField(TEXT("rs_currency")), FString(TEXT("USD")));
			TestEqual(TEXT("format"), Ad->GetStringField(TEXT("rs_ad_format")), FString(TEXT("rewarded")));
			const TSharedPtr<FJsonObject> Attribution = EventDataOf(Requests.Last(), TEXT("rs_attribution"))->GetObjectField(TEXT("data"));
			TestEqual(TEXT("source"), Attribution->GetStringField(TEXT("rs_attr_source")), FString(TEXT("store_referrer")));
		});
	});

    Describe("prepared Player Reports", [this]()
    {
        It("copies screenshot bytes, uploads without credentials and retries by receipt", [this]()
        {
            auto* Subsystem = StartReady();
            TArray<uint8> Image = {137,80,78,71,0,1,2};
            const FString Handle = Subsystem->PrepareReport(TEXT("stable-report"), TEXT("Door blocked"), TEXT("bug"), Image);
            TestFalse(TEXT("prepared"), Handle.IsEmpty()); Image.Reset();
            Subsystem->SubmitReport(Handle);
            TestEqual(TEXT("create"), Requests.Last()->GetVerb(), FString(TEXT("POST")));
            TestEqual(TEXT("pinned session"), Requests.Last()->GetHeader(TEXT("X-Session-Token")), FString(TEXT("tok_spec")));
            Answer(Requests.Last(),201,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"pending\"}"));
            Answer(Requests.Last(),200,TEXT("{\"url\":\"https://files.ravensight.io/reports/\",\"fields\":{\"key\":\"staging/test\"}}"));
            TestEqual(TEXT("storage"),Requests.Last()->GetURL(),FString(TEXT("https://files.ravensight.io/reports/")));
            TestTrue(TEXT("no session"),Requests.Last()->GetHeader(TEXT("X-Session-Token")).IsEmpty());
            TestTrue(TEXT("no ingest key"),Requests.Last()->GetHeader(TEXT("X-API-Key")).IsEmpty());
            TestTrue(TEXT("binary content"),Requests.Last()->GetContent().Contains(137));
            Answer(Requests.Last(),204,TEXT(""),TEXT("https://files.ravensight.io/reports/"));
            TestTrue(TEXT("finalize"),Requests.Last()->GetURL().EndsWith(TEXT("/finalize")));
            Answer(Requests.Last(),202,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"processing\"}"));
            Subsystem->SubmitReport(Handle); TestEqual(TEXT("retry polls"),Requests.Last()->GetVerb(),FString(TEXT("GET")));
            Answer(Requests.Last(),200,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"complete\"}"));
            Subsystem->ResetDeviceId(); const int32 Before=Requests.Num(); Subsystem->SubmitReport(Handle);
            TestEqual(TEXT("old identity refused"),Requests.Num(),Before);
        });
        It("rejects invalid images and sends nothing while opted out", [this]()
        {
            auto* Subsystem=StartReady(); const TArray<uint8> Bad={1,2,3}; const TArray<uint8> Empty;
            TestTrue(TEXT("bad image"),Subsystem->PrepareReport(TEXT("stable-id"),TEXT("message"),TEXT("bug"),Bad).IsEmpty());
            const FString Handle=Subsystem->PrepareReport(TEXT("stable-id"),TEXT("message"),TEXT("bug"),Empty);
            Subsystem->SetTrackingEnabled(false); const int32 Before=Requests.Num(); Subsystem->SubmitReport(Handle);
            TestEqual(TEXT("no request"),Requests.Num(),Before);
        });
        It("refuses an upload address outside the upload host check with nothing sent", [this]()
        {
            const TCHAR* Refused[] = {
                TEXT("http://files.ravensight.io/reports/"), TEXT("https://user:secret@files.ravensight.io/reports/"), TEXT("x"),
                TEXT("https://storage.example.test/"), TEXT("https://files.ravensight.io.example.com/"),
                TEXT("https://files.ravensight.io:443/reports/"), TEXT("https://files.ravensight.io./reports/"),
                TEXT("https://a.files.ravensight.io/"), TEXT("https://files.ravensight.io/reports/#x"),
                TEXT("https://f\u0456les.ravensight.io/reports/") };
            auto* Subsystem = StartReady();
            Subsystem->OnReportResult.AddDynamic(Listener, &URavensightSpecListener::HandleReportResult);
            const TArray<uint8> Image = {137,80,78,71,0,1,2};
            int32 Index = 0;
            for (const TCHAR* Url : Refused)
            {
                Listener->LastReportError.Reset();
                const FString Handle = Subsystem->PrepareReport(FString::Printf(TEXT("refused-report-%d"), ++Index), TEXT("Door blocked"), TEXT("bug"), Image);
                TestFalse(TEXT("prepared"), Handle.IsEmpty());
                Subsystem->SubmitReport(Handle);
                Answer(Requests.Last(),201,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"pending\"}"));
                TestTrue(TEXT("asks for the upload"),Requests.Last()->GetURL().EndsWith(TEXT("/upload")));
                const int32 Before = Requests.Num();
                TSharedRef<FJsonObject> Grant = MakeShared<FJsonObject>();
                Grant->SetStringField(TEXT("url"), Url); Grant->SetObjectField(TEXT("fields"), MakeShared<FJsonObject>());
                FString GrantText; const auto Writer = TJsonWriterFactory<TCHAR>::Create(&GrantText); FJsonSerializer::Serialize(Grant, Writer);
                Answer(Requests.Last(),200,GrantText);
                TestEqual(*FString::Printf(TEXT("nothing sent for %s"), Url),Requests.Num(),Before);
                TestEqual(*FString::Printf(TEXT("invalid_upload for %s"), Url),Listener->LastReportError,FString(TEXT("invalid_upload")));
            }
        });
        It("treats a redirect on the upload as a failed upload and never finalizes", [this]()
        {
            auto* Subsystem = StartReady();
            Subsystem->OnReportResult.AddDynamic(Listener, &URavensightSpecListener::HandleReportResult);
            const TArray<uint8> Image = {137,80,78,71,0,1,2};
            const FString Handle = Subsystem->PrepareReport(TEXT("stable-report"), TEXT("Door blocked"), TEXT("bug"), Image);
            Subsystem->SubmitReport(Handle);
            Answer(Requests.Last(),201,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"pending\"}"));
            Answer(Requests.Last(),200,TEXT("{\"url\":\"https://files.ravensight.io/reports/\",\"fields\":{}}"));
            TestEqual(TEXT("upload sent"),Requests.Last()->GetURL(),FString(TEXT("https://files.ravensight.io/reports/")));
            int32 Before = Requests.Num();
            Answer(Requests.Last(),302,TEXT(""));
            TestEqual(TEXT("a 3xx is a failed upload"),Listener->LastReportError,FString(TEXT("upload_failed")));
            TestEqual(TEXT("no finalize after a 3xx"),Requests.Num(),Before);

            // The HTTP module followed a redirect on its own: a 2xx that ended elsewhere.
            Listener->LastReportError.Reset();
            Subsystem->SubmitReport(Handle);
            Answer(Requests.Last(),200,TEXT("{\"id\":\"0123456789abcdef01234567\",\"status\":\"pending\"}"));
            TestTrue(TEXT("asks again"),Requests.Last()->GetURL().EndsWith(TEXT("/upload")));
            Answer(Requests.Last(),200,TEXT("{\"url\":\"https://files.ravensight.io/reports/\",\"fields\":{}}"));
            Before = Requests.Num();
            Answer(Requests.Last(),204,TEXT(""),TEXT("https://example.com/elsewhere"));
            TestEqual(TEXT("a followed redirect is a failed upload"),Listener->LastReportError,FString(TEXT("upload_failed")));
            TestEqual(TEXT("no finalize after a followed redirect"),Requests.Num(),Before);
        });
    });


	Describe("automatic error capture", [this]()
	{
		BeforeEach([this]()
		{
			GetMutableDefault<URavensightSettings>()->bErrorCapture = true;
		});

		// Lines go straight to GLog, as any engine or game line does once it
		// leaves GWarn. A UE_LOG Error or Warning passes the test framework's
		// filter first, which turns an expected message into a Verbose one
		// before GLog sees it, so the hook would never see it in a test.

		It("installs with a key and consent before the answer, holds a boot error and sends it behind gameplay once capture is on", [this]()
		{
			AddExpectedMessagePlain(TEXT("Boot door 7"), EAutomationExpectedMessageFlags::Contains, 0);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			TestTrue(TEXT("installed before the answer"), Subsystem->IsErrorCaptureActive());

			GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Error, TEXT("Boot door 7 failed for bob@example.com"));
			Subsystem->TrackEvent(TEXT("level_completed"), TMap<FString, FString>());

			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true,\"errorCapture\":{\"enabled\":true,\"trail\":false}}"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));

			const FHttpRequestPtr Batch = LastBatch(Requests);
			if (!TestTrue(TEXT("a batch went out"), Batch.IsValid())) return;
			const TArray<FString> Names = EventNamesOf(Batch);
			AddInfo(FString::Join(Names, TEXT(",")));
			TestTrue(TEXT("gameplay first"), Names.Num() == 3 && Names[0] == TEXT("game_started") && Names[1] == TEXT("level_completed") && Names[2] == TEXT("error"));

			const TArray<TSharedPtr<FJsonObject>> Errors = EventDataNamed(Batch, TEXT("error"));
			if (!TestEqual(TEXT("one error"), Errors.Num(), 1)) return;
			TestEqual(TEXT("kind"), Errors[0]->GetStringField(TEXT("rs_kind")), FString(TEXT("error")));
			TestEqual(TEXT("source"), Errors[0]->GetStringField(TEXT("rs_source")), FString(TEXT("log")));
			// A log line at Error is severity error, as the Godot SDK sends for an engine ERROR line (0.6.1).
			TestEqual(TEXT("severity"), Errors[0]->GetStringField(TEXT("rs_severity")), FString(TEXT("error")));
			TestEqual(TEXT("type"), Errors[0]->GetStringField(TEXT("rs_error_type")), FString(TEXT("LogTemp")));
			TestEqual(TEXT("scrubbed"), Errors[0]->GetStringField(TEXT("rs_message")), FString(TEXT("Boot door 7 failed for [email]")));
			TestFalse(TEXT("no trail with the switch off"), Errors[0]->HasField(TEXT("rs_trail")));
			TestFalse(TEXT("no fingerprint from the device"), Errors[0]->HasField(TEXT("rs_fp")));
		});

		It("discards held errors unsent and uninstalls when the game's switch is off", [this]()
		{
			AddExpectedMessagePlain(TEXT("held then discarded"), EAutomationExpectedMessageFlags::Contains, 0);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Error, TEXT("held then discarded"));

			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true,\"errorCapture\":{\"enabled\":false,\"trail\":true}}"));
			TestFalse(TEXT("uninstalled"), Subsystem->IsErrorCaptureActive());

			GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Error, TEXT("held then discarded"));
			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600,\"errorCapture\":{\"enabled\":false,\"trail\":false}}"));
			TestEqual(TEXT("no error sent"), FlushErrors(Subsystem).Num(), 0);
			TestFalse(TEXT("still uninstalled"), Subsystem->IsErrorCaptureActive());
		});

		It("installs nothing without a key, before an Opt In yes, or with the setting off", [this]()
		{
			URavensightSubsystem* NoKey = StartInstance();
			NoKey->Init(FString());
			TestFalse(TEXT("no key"), NoKey->IsErrorCaptureActive());

			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			URavensightSubsystem* NoConsent = StartInstance();
			NoConsent->Init(SpecKey);
			TestFalse(TEXT("no consent"), NoConsent->IsErrorCaptureActive());
			TestEqual(TEXT("no request before consent"), Requests.Num(), 0);
			NoConsent->SetTrackingEnabled(true);
			TestTrue(TEXT("after the yes"), NoConsent->IsErrorCaptureActive());
			NoConsent->SetTrackingEnabled(false);
			TestFalse(TEXT("opt out uninstalls"), NoConsent->IsErrorCaptureActive());

			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptOut;
			GetMutableDefault<URavensightSettings>()->bErrorCapture = false;
			URavensightSubsystem* SettingOff = StartInstance();
			SettingOff->Init(SpecKey);
			TestFalse(TEXT("setting off"), SettingOff->IsErrorCaptureActive());
		});

		It("never captures its own log lines, and keeps the trail only when the switch is on", [this]()
		{
			AddExpectedMessagePlain(TEXT("own line"), EAutomationExpectedMessageFlags::Contains, 0);
			AddExpectedMessagePlain(TEXT("the real failure"), EAutomationExpectedMessageFlags::Contains, 0);
			AddExpectedMessagePlain(TEXT("low ammo"), EAutomationExpectedMessageFlags::Contains, 0);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true,\"errorCapture\":{\"enabled\":true,\"trail\":true}}"));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));

			GLog->Log(LogRavensight.GetCategoryName(), ELogVerbosity::Error, TEXT("own line"));
			GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Warning, TEXT("low ammo"));
			GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Error, TEXT("the real failure"));

			const TArray<TSharedPtr<FJsonObject>> Errors = FlushErrors(Subsystem);
			if (!TestEqual(TEXT("one error, not its own"), Errors.Num(), 1)) return;
			TestEqual(TEXT("message"), Errors[0]->GetStringField(TEXT("rs_message")), FString(TEXT("the real failure")));
			FString Trail;
			TestTrue(TEXT("trail present"), Errors[0]->TryGetStringField(TEXT("rs_trail"), Trail));
			TestTrue(TEXT("trail holds the warning"), Trail.Contains(TEXT("warning LogTemp: low ammo")));
			TestFalse(TEXT("trail never holds its own line"), Trail.Contains(TEXT("own line")));
		});

		It("stays inside the device caps in an error storm", [this]()
		{
			AddExpectedMessagePlain(TEXT("storm "), EAutomationExpectedMessageFlags::Contains, 0);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));

			for (int32 Index = 0; Index < 200; ++Index)
			{
				GLog->Log(LogTemp.GetCategoryName(), ELogVerbosity::Error, FString::Printf(TEXT("storm %d"), Index));
			}
			TestTrue(TEXT("at most 3 of one error"), FlushErrors(Subsystem).Num() <= RavensightErrors::MaxPerKey);
		});

		It("reports an ensure once, with its stack", [this]()
		{
			// An ensure writes a block of error lines the test framework would count as failures.
			AddExpectedMessage(TEXT(".*"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true}"));
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_spec\",\"expiresIn\":3600}"));

			const bool bHeld = false;
			ensureMsgf(bHeld, TEXT("spec ensure"));

			int32 Ensures = 0;
			const TArray<TSharedPtr<FJsonObject>> Errors = FlushErrors(Subsystem);
			for (const TSharedPtr<FJsonObject>& Error : Errors)
			{
				AddInfo(Error->GetStringField(TEXT("rs_error_type")) + TEXT(": ") + Error->GetStringField(TEXT("rs_message")));
				if (Error->GetStringField(TEXT("rs_error_type")) == TEXT("Ensure"))
				{
					++Ensures;
					TestTrue(TEXT("message"), Error->GetStringField(TEXT("rs_message")).Contains(TEXT("spec ensure")));
					if (FRavensightLogCapture::HasEnsureHook())
					{
						TestTrue(TEXT("stack"), Error->HasField(TEXT("rs_stack")));
					}
				}
			}
			TestEqual(TEXT("one ensure event"), Ensures, 1);
			TestEqual(TEXT("nothing else from the ensure block"), Errors.Num(), 1);
		});
	});


	Describe("sampled positions", [this]()
	{
		const FString Plain = TEXT("{\"trackingEnabled\":true}");
		const FString SessionEvery5 = TEXT("{\"token\":\"tok_pos\",\"expiresIn\":3600,\"positionSampling\":{\"intervalSeconds\":5}}");
		auto Here = []() -> TOptional<FRavensightPosition> { return FRavensightPosition(10.5, -2, TEXT("cave_2")); };

		It("is off by default: no interval from the server, no sample", [this, Here]()
		{
			URavensightSubsystem* Subsystem = StartReady();
			TestEqual(TEXT("interval"), Subsystem->GetPositionSampleInterval(), 0);
			TestTrue(TEXT("getter taken"), Subsystem->SamplePositions(Here));
			TestFalse(TEXT("not sampling"), Subsystem->IsSamplingPositions());
			const double Now = FPlatformTime::Seconds();
			TestFalse(TEXT("no tick"), Subsystem->TickPositionSampling(Now + 600));
			TestEqual(TEXT("none sent"), FlushNamed(Subsystem, TEXT("rs_position")).Num(), 0);
		});

		It("turns on from the session answer and sends exactly rs_position with rs_kind, rs_x, rs_y and level", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			TestEqual(TEXT("interval"), Subsystem->GetPositionSampleInterval(), 5);
			Subsystem->SamplePositions(Here);
			TestTrue(TEXT("sampling"), Subsystem->IsSamplingPositions());
			const double Now = FPlatformTime::Seconds();
			TestFalse(TEXT("not before the interval"), Subsystem->TickPositionSampling(Now + 4));
			TestTrue(TEXT("at the interval"), Subsystem->TickPositionSampling(Now + 5.5));

			const TArray<TSharedPtr<FJsonObject>> Sent = FlushNamed(Subsystem, TEXT("rs_position"));
			if (!TestEqual(TEXT("one sample"), Sent.Num(), 1)) return;
			const TSharedPtr<FJsonObject>& Data = Sent[0];
			TestEqual(TEXT("kind"), Data->GetStringField(TEXT("rs_kind")), FString(TEXT("position")));
			TestEqual(TEXT("x"), Data->GetNumberField(TEXT("rs_x")), 10.5);
			TestEqual(TEXT("y"), Data->GetNumberField(TEXT("rs_y")), -2.0);
			TestEqual(TEXT("level"), Data->GetStringField(TEXT("level")), FString(TEXT("cave_2")));
			TestTrue(TEXT("an event id"), Data->HasField(TEXT("rs_event_id")));
			TestEqual(TEXT("nothing else"), Data->Values.Num(), 5);
		});

		It("turns on from the settings answer, restarts on a new interval and stops on 0", [this, Here]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			if (!TestEqual(TEXT("settings request"), Requests.Num(), 1)) return;
			Answer(Requests[0], 200, TEXT("{\"trackingEnabled\":true,\"positionSampling\":{\"intervalSeconds\":10}}"));
			TestEqual(TEXT("on from settings"), Subsystem->GetPositionSampleInterval(), 10);
			Subsystem->SamplePositions(Here);
			TestTrue(TEXT("sampling"), Subsystem->IsSamplingPositions());

			if (!TestEqual(TEXT("session request"), Requests.Num(), 2)) return;
			Answer(Requests[1], 201, TEXT("{\"token\":\"tok_a\",\"expiresIn\":3600,\"positionSampling\":{\"intervalSeconds\":30}}"));
			TestEqual(TEXT("the session's interval"), Subsystem->GetPositionSampleInterval(), 30);
			const double Now = FPlatformTime::Seconds();
			TestFalse(TEXT("restarted: not at 10"), Subsystem->TickPositionSampling(Now + 11));
			TestTrue(TEXT("at 30"), Subsystem->TickPositionSampling(Now + 31));

			// A new session (a new device id) whose answer says 0.
			OpenNewSession(Subsystem, TEXT("{\"token\":\"tok_b\",\"expiresIn\":3600,\"positionSampling\":{\"intervalSeconds\":0}}"));
			if (!TestEqual(TEXT("a second session"), SessionRequests(Requests).Num(), 2)) return;
			TestEqual(TEXT("off"), Subsystem->GetPositionSampleInterval(), 0);
			TestFalse(TEXT("stopped"), Subsystem->IsSamplingPositions());
			TestFalse(TEXT("no tick"), Subsystem->TickPositionSampling(Now + 600));
		});

		It("treats 1 and every value outside the set as off", [this, Plain, Here]()
		{
			const TCHAR* Answers[] = {
				TEXT("{\"intervalSeconds\":1}"), TEXT("{\"intervalSeconds\":3}"), TEXT("{\"intervalSeconds\":0.5}"),
				TEXT("{\"intervalSeconds\":-5}"), TEXT("{\"intervalSeconds\":120}"), TEXT("{\"intervalSeconds\":\"5\"}"),
				TEXT("{\"intervalSeconds\":null}"), TEXT("{}"), TEXT("\"yes\""), TEXT("5"),
			};
			for (const TCHAR* Value : Answers)
			{
				Requests.Reset();
				URavensightSubsystem* Subsystem = StartWith(Plain,
					FString(TEXT("{\"token\":\"tok_x\",\"expiresIn\":3600,\"positionSampling\":")) + Value + TEXT("}"));
				Subsystem->SamplePositions(Here);
				TestEqual(Value, Subsystem->GetPositionSampleInterval(), 0);
				TestFalse(Value, Subsystem->IsSamplingPositions());
			}
		});

		It("sends at most 3,600 a session and counts again in a new session", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			Subsystem->SamplePositions(Here);
			double Now = FPlatformTime::Seconds();
			int32 Sent = 0;
			for (int32 Index = 0; Index < RavensightPositions::MaxSamplesPerSession + 5; ++Index)
			{
				Now += 5.0;
				if (Subsystem->TickPositionSampling(Now)) ++Sent;
			}
			TestEqual(TEXT("3,600"), Sent, 3600);
			TestEqual(TEXT("counted"), Subsystem->GetPositionSampler().GetSamplesThisSession(), 3600);

			OpenNewSession(Subsystem, SessionEvery5);
			if (!TestEqual(TEXT("a second session"), SessionRequests(Requests).Num(), 2)) return;
			Now += 5.0;
			TestTrue(TEXT("a new session starts a new count"), Subsystem->TickPositionSampling(Now));
			TestEqual(TEXT("one this session"), Subsystem->GetPositionSampler().GetSamplesThisSession(), 1);
		});

		It("sends nothing before an Opt In yes", [this, Here]()
		{
			GetMutableDefault<URavensightSettings>()->Consent = ERavensightConsent::OptIn;
			GConfig->RemoveKey(SaveSection, TrackingEnabledKey, GGameUserSettingsIni);
			GConfig->RemoveKey(SaveSection, OptInKey, GGameUserSettingsIni);
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(SpecKey);
			Subsystem->SamplePositions(Here);
			TestFalse(TEXT("no sample"), Subsystem->TickPositionSampling(FPlatformTime::Seconds() + 600));
			TestEqual(TEXT("no request before the yes"), Requests.Num(), 0);
			TestEqual(TEXT("nothing queued"), Subsystem->GetQueuedEventCount(), 0);
		});

		It("stops sending when the player opts out", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			Subsystem->SamplePositions(Here);
			const double Now = FPlatformTime::Seconds();
			TestTrue(TEXT("sends while opted in"), Subsystem->TickPositionSampling(Now + 5.5));
			Subsystem->SetTrackingEnabled(false);
			TestFalse(TEXT("opted out"), Subsystem->TickPositionSampling(Now + 11));
		});

		It("sends nothing without a key", [this, Here]()
		{
			URavensightSubsystem* Subsystem = StartInstance();
			Subsystem->Init(FString());
			Subsystem->SamplePositions(Here);
			TestFalse(TEXT("no key"), Subsystem->TickPositionSampling(FPlatformTime::Seconds() + 600));
			TestEqual(TEXT("no request"), Requests.Num(), 0);
		});

		It("sends nothing while the game has switched it off, and again once it is back on", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			Subsystem->SamplePositions(Here);
			const double Now = FPlatformTime::Seconds();
			Subsystem->SetEnabled(false);
			TestFalse(TEXT("disabled"), Subsystem->TickPositionSampling(Now + 5.5));
			Subsystem->SetEnabled(true);
			AddInfo(FString::Printf(TEXT("after SetEnabled(true): IsTrackingActive=%d IsEnabled=%d status=%s"),
				Subsystem->IsTrackingActive() ? 1 : 0, Subsystem->IsEnabled() ? 1 : 0, *Subsystem->GetStatusReason()));
			TestTrue(TEXT("enabled again"), Subsystem->TickPositionSampling(Now + 11));
		});

		It("sends nothing once the server switches tracking off", [this, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(
				TEXT("{\"trackingEnabled\":false,\"positionSampling\":{\"intervalSeconds\":5}}"), FString());
			Subsystem->SamplePositions(Here);
			TestFalse(TEXT("tracking off"), Subsystem->TickPositionSampling(FPlatformTime::Seconds() + 600));
			TestEqual(TEXT("no batch"), Batches(Requests).Num(), 0);
		});

		It("sends nothing while the app is in the background", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			Subsystem->SamplePositions(Here);
			const double Now = FPlatformTime::Seconds();
			FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Broadcast();
			TestFalse(TEXT("in the background"), Subsystem->TickPositionSampling(Now + 5.5));
			FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Broadcast();
			TestTrue(TEXT("back"), Subsystem->TickPositionSampling(Now + 11));
		});

		It("sends nothing and does not warn for an unset answer from the getter", [this, Plain, SessionEvery5]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			Subsystem->SamplePositions([]() { return TOptional<FRavensightPosition>(); });
			const double Now = FPlatformTime::Seconds();
			TestFalse(TEXT("nothing"), Subsystem->TickPositionSampling(Now + 5.5));
			TestFalse(TEXT("still nothing"), Subsystem->TickPositionSampling(Now + 11));
			TestEqual(TEXT("none sent"), FlushNamed(Subsystem, TEXT("rs_position")).Num(), 0);
		});

		It("sends nothing for a bad position and warns once", [this, Plain, SessionEvery5]()
		{
			AddExpectedMessagePlain(TEXT("SamplePositions: the getter must give"), EAutomationExpectedMessageFlags::Contains, 1);
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			const FRavensightPosition Bad[] = {
				FRavensightPosition(TNumericLimits<double>::Max() * 2.0, 0, TEXT("a")),
				FRavensightPosition(1, 2, FString()),
				FRavensightPosition(),
			};
			double Now = FPlatformTime::Seconds();
			for (const FRavensightPosition& Value : Bad)
			{
				Subsystem->SamplePositions([Value]() { return TOptional<FRavensightPosition>(Value); });
				Now += 5.5;
				TestFalse(TEXT("not sent"), Subsystem->TickPositionSampling(Now));
			}
			TestEqual(TEXT("none sent"), FlushNamed(Subsystem, TEXT("rs_position")).Num(), 0);
		});

		It("treats a Blueprint delegate whose object is gone as no sample and warns once", [this, Plain, SessionEvery5]()
		{
			AddExpectedMessagePlain(TEXT("the position delegate is no longer bound"), EAutomationExpectedMessageFlags::Contains, 1);
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			FRavensightPositionDelegate Unbound;
			TestFalse(TEXT("an unbound delegate is refused"), Subsystem->SamplePositionsWithDelegate(Unbound));

			URavensightSpecListener* Owner = NewObject<URavensightSpecListener>();
			FRavensightPositionDelegate Bound;
			Bound.BindUFunction(Owner, TEXT("HandlePosition"));
			TestTrue(TEXT("a bound delegate is taken"), Subsystem->SamplePositionsWithDelegate(Bound));
			double Now = FPlatformTime::Seconds() + 5.5;
			TestTrue(TEXT("sampled through the delegate"), Subsystem->TickPositionSampling(Now));

			Owner->MarkAsGarbage();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			Now += 5.5;
			TestFalse(TEXT("gone: nothing"), Subsystem->TickPositionSampling(Now));
			Now += 5.5;
			TestFalse(TEXT("still nothing"), Subsystem->TickPositionSampling(Now));
			const TArray<TSharedPtr<FJsonObject>> Sent = FlushNamed(Subsystem, TEXT("rs_position"));
			if (!TestEqual(TEXT("one sample"), Sent.Num(), 1)) return;
			TestEqual(TEXT("level from the delegate"), Sent[0]->GetStringField(TEXT("level")), FString(TEXT("bp_level")));
		});

		It("stops on StopSamplingPositions and for good when the subsystem shuts down", [this, Plain, SessionEvery5, Here]()
		{
			URavensightSubsystem* Subsystem = StartWith(Plain, SessionEvery5);
			TestFalse(TEXT("an unset getter is refused"), Subsystem->SamplePositions(TFunction<TOptional<FRavensightPosition>()>()));
			Subsystem->SamplePositions(Here);
			TestTrue(TEXT("sampling"), Subsystem->IsSamplingPositions());
			Subsystem->StopSamplingPositions();
			TestFalse(TEXT("stopped"), Subsystem->IsSamplingPositions());
			TestFalse(TEXT("no tick"), Subsystem->TickPositionSampling(FPlatformTime::Seconds() + 600));

			Subsystem->SamplePositions(Here);
			TestTrue(TEXT("again"), Subsystem->IsSamplingPositions());
			StopInstance(Subsystem);
			TestFalse(TEXT("shut down"), Subsystem->IsSamplingPositions());
			TestFalse(TEXT("refused after shutdown"), Subsystem->SamplePositions(Here));
		});
	});

}

#endif
