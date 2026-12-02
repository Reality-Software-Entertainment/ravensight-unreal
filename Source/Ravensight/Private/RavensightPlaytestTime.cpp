// Copyright 2026 Reality Software Entertainment. MIT licensed.
// See RavensightPlaytestTime.h. Every protocol rule lives in
// RavensightPlaytestCore.h (checked by the host check); this file moves bytes
// and applies the scale.

#include "RavensightPlaytestTime.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "IPAddress.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/EngineVersion.h"
#include "RavensightPlaytestCore.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

bool URavensightPlaytestTimeSubsystem::bEnabled = true;
bool URavensightPlaytestTimeSubsystem::bUnscaledTimeStops = false;
FRavensightPlaytestTimeScale URavensightPlaytestTimeSubsystem::OnPlaytestTimeScale;

namespace
{
std::string EnvVar(const char* Name)
{
	return std::string(TCHAR_TO_UTF8(*FPlatformMisc::GetEnvironmentVariable(UTF8_TO_TCHAR(Name))));
}
}

void URavensightPlaytestTimeSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
#if (PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX) && !WITH_EDITOR
	const std::string Platform = "desktop";
#else
	const std::string Platform = "other";
#endif
	if (!RavensightPlaytest::ShouldActivate(&EnvVar, Platform, !bEnabled)) return;
	int ParsedPort = 0;
	std::string Nonce;
	if (!RavensightPlaytest::ParseControl(EnvVar("RAVENSIGHT_PLAYTEST_CONTROL"), ParsedPort, Nonce)) return;
	Port = ParsedPort;
	bCallback = OnPlaytestTimeScale.IsBound();
	const UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	InitialDilation = World ? UGameplayStatics::GetGlobalTimeDilation(World) : 1.0f;
	if (InitialDilation <= 0.0f) InitialDilation = 1.0f;
	auto Core = std::make_shared<RavensightPlaytest::TimeCore>(InitialDilation, [this](double Scale) { return Apply(Scale); });
	Channel = MakeShareable(new RavensightPlaytest::Channel(Nonce, EnvVar("RAVENSIGHT_PLAYTEST_RUN_ID"), RavensightPlaytest::NewChallenge(), Core,
		[this](const std::string& Line)
		{
			if (!Socket) return;
			int32 Sent = 0;
			if (!Socket->Send(reinterpret_cast<const uint8*>(Line.data()), static_cast<int32>(Line.size()), Sent) || Sent != static_cast<int32>(Line.size()))
			{
				if (Channel.IsValid()) Channel->Close();
			}
		}));
	LastSeconds = FPlatformTime::Seconds();
}

bool URavensightPlaytestTimeSubsystem::Apply(double Scale)
{
	if (bCallback) return OnPlaytestTimeScale.IsBound() && OnPlaytestTimeScale.Execute(static_cast<float>(Scale));
	UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	if (!World) return false;
	if (Scale <= 0.0)
	{
		return UGameplayStatics::SetGamePaused(World, true);
	}
	UGameplayStatics::SetGamePaused(World, false);
	// The engine clamps dilation at 0.0001 and above.
	UGameplayStatics::SetGlobalTimeDilation(World, static_cast<float>(Scale));
	return true;
}

bool URavensightPlaytestTimeSubsystem::Pump()
{
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (!Subsystem) { Channel->Close(); return false; }
	const double Now = FPlatformTime::Seconds();
	if (!Socket)
	{
		if (Now < NextAttempt) return true;
		if (Attempts >= RavensightPlaytest::ConnectAttempts) { Channel->Close(); return false; }
		++Attempts;
		NextAttempt = Now + RavensightPlaytest::ConnectIntervalMs / 1000.0;
		Socket = Subsystem->CreateSocket(NAME_Stream, TEXT("RavensightPlaytestTime"), false);
		if (!Socket) return true;
		Socket->SetNonBlocking(true);
		Socket->SetNoDelay(true);
		TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr();
		Addr->SetLoopbackAddress();
		Addr->SetPort(Port);
		Socket->Connect(*Addr);
		return true;
	}
	if (!bConnected)
	{
		const ESocketConnectionState State = Socket->GetConnectionState();
		if (State == SCS_Connected)
		{
			bConnected = true;
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("Ravensight"));
			const FString Version = Plugin.IsValid() ? Plugin->GetDescriptor().VersionName : FString(TEXT("unknown"));
			Channel->SayHello("unreal", TCHAR_TO_UTF8(*Version),
				std::string("Unreal ") + TCHAR_TO_UTF8(*FEngineVersion::Current().ToString(EVersionComponent::Patch)),
				bCallback ? "callback" : "engine", bCallback && bUnscaledTimeStops ? "stops" : "keeps_running");
			return !Channel->Closed;
		}
		if (State == SCS_ConnectionError || Now >= NextAttempt)
		{
			CloseSocket();
		}
		return true;
	}
	uint32 Pending = 0;
	while (Socket->HasPendingData(Pending) && Pending > 0)
	{
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(FMath::Min<uint32>(Pending, 65536));
		int32 Read = 0;
		if (!Socket->Recv(Bytes.GetData(), Bytes.Num(), Read) || Read <= 0) { Channel->Close(); return false; }
		Channel->Receive(std::string(reinterpret_cast<const char*>(Bytes.GetData()), static_cast<std::size_t>(Read)));
		if (Channel->Closed) return false;
	}
	if (Socket->GetConnectionState() != SCS_Connected) { Channel->Close(); return false; }
	return true;
}

void URavensightPlaytestTimeSubsystem::Tick(float /*DeltaTime*/)
{
	if (!Channel.IsValid() || Channel->Closed) return;
	const double Now = FPlatformTime::Seconds();
	const double RealMs = (Now - LastSeconds) * 1000.0;
	LastSeconds = Now;
	if (Pump()) Channel->Tick(RealMs);
	if (Channel->Closed)
	{
		CloseSocket();
		Channel.Reset();
	}
}

bool URavensightPlaytestTimeSubsystem::IsConnectedToRunner() const
{
	return Channel.IsValid() && Channel->Authenticated && !Channel->Closed;
}

void URavensightPlaytestTimeSubsystem::CloseSocket()
{
	if (Socket)
	{
		Socket->Close();
		if (ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)) Subsystem->DestroySocket(Socket);
		Socket = nullptr;
	}
	bConnected = false;
}

void URavensightPlaytestTimeSubsystem::Deinitialize()
{
	if (Channel.IsValid()) Channel->Close();
	Channel.Reset();
	CloseSocket();
	Super::Deinitialize();
}
