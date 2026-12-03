// Copyright 2026 Reality Software Entertainment. MIT licensed.
// See RavensightPlaytestTime.h. Every protocol rule lives in
// RavensightPlaytestCore.h (checked by the host check); this file moves bytes
// and applies the scale.

#include "RavensightPlaytestTime.h"

#include "Camera/PlayerCameraManager.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "IPAddress.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/EngineVersion.h"
#include "Modules/ModuleManager.h"
#include "RavensightPlaytestCore.h"
#include "RavensightSubsystem.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

#if RAVENSIGHT_PLAYTEST_CRYPTO
#include "IPlatformCrypto.h"
#include "PlatformCryptoTypes.h"
#endif

bool URavensightPlaytestTimeSubsystem::bEnabled = true;
bool URavensightPlaytestTimeSubsystem::bUnscaledTimeStops = false;
FRavensightPlaytestTimeScale URavensightPlaytestTimeSubsystem::OnPlaytestTimeScale;
bool URavensightPlaytestTimeSubsystem::bView3dEnabled = true;
FRavensightPlaytestView3d URavensightPlaytestTimeSubsystem::OnPlaytestView3d;

namespace
{
std::string EnvVar(const char* Name)
{
	return std::string(TCHAR_TO_UTF8(*FPlatformMisc::GetEnvironmentVariable(UTF8_TO_TCHAR(Name))));
}

/**
 * 32 bytes for the game challenge from the engine's cryptographic source: the
 * PlatformCrypto plugin's FEncryptionContext::CreateRandomBytes, on Windows,
 * macOS and Linux a cryptographic generator the engine seeds from the
 * operating system. False when the engine has none; the hook then stays off.
 */
bool CryptoRandomBytes(std::array<std::uint8_t, 32>& Out)
{
#if RAVENSIGHT_PLAYTEST_CRYPTO
	IPlatformCrypto* Crypto = FModuleManager::LoadModulePtr<IPlatformCrypto>(TEXT("PlatformCrypto"));
	if (!Crypto) return false;
	TUniquePtr<FEncryptionContext> Context = Crypto->CreateContext();
	return Context.IsValid() && Context->CreateRandomBytes(TArrayView<uint8>(Out.data(), static_cast<int32>(Out.size()))) == EPlatformCryptoResult::Success;
#else
	return false;
#endif
}

/** The static, colliding actors the level bounds read at most, once per level change. */
constexpr int32 MaxWorldActors = 4096;
/** How far ahead of the pawn a wall counts as blocking its input, in centimetres. */
constexpr double WallProbeCm = 10.0;

std::string Utf8(const FString& S)
{
	return std::string(TCHAR_TO_UTF8(*S));
}

/** The game's view in the contract's metres with Y up (RavensightPlaytestCore.h UnrealToContract). */
RavensightPlaytest::View3d ToContract(const FRavensightView3d& V)
{
	auto Place = [](const FVector& P) { return RavensightPlaytest::UnrealToContract(P.X, P.Y, P.Z, false); };
	auto Direction = [](const FVector& D) { return RavensightPlaytest::UnrealToContract(D.X, D.Y, D.Z, true); };
	RavensightPlaytest::View3d Out;
	Out.CameraPosition = Place(V.CameraLocation);
	Out.CameraForward = Direction(V.CameraForward);
	Out.CameraUp = Direction(V.CameraUp);
	Out.Obstructed = V.bCameraObstructed;
	Out.ObstructedBy = Utf8(V.ObstructedBy);
	Out.HasPlayer = V.bHasPlayer;
	Out.PlayerName = Utf8(V.PlayerName);
	Out.PlayerPosition = Place(V.PlayerLocation);
	Out.PlayerVelocity = Place(V.PlayerVelocity);
	Out.Grounded = V.bPlayerGrounded;
	Out.AgainstWall = V.bPlayerAgainstWall;
	Out.HasWorld = V.bHasWorld && V.WorldBounds.IsValid;
	Out.WorldMin = Place(V.WorldBounds.Min);
	Out.WorldMax = Place(V.WorldBounds.Max);
	Out.GamePaused = V.bGamePaused;
	return Out;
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
	std::array<std::uint8_t, 32> ChallengeBytes{};
	if (!CryptoRandomBytes(ChallengeBytes))
	{
		UE_LOG(LogRavensight, Warning, TEXT("Ravensight: the playtest pause hook is off, the engine gave no cryptographic random bytes."));
		return;
	}
	Port = ParsedPort;
	bCallback = OnPlaytestTimeScale.IsBound();
	const UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	InitialDilation = World ? UGameplayStatics::GetGlobalTimeDilation(World) : 1.0f;
	if (InitialDilation <= 0.0f) InitialDilation = 1.0f;
	auto Core = std::make_shared<RavensightPlaytest::TimeCore>(InitialDilation, [this](double Scale) { return Apply(Scale); });
	// The 3D view (contract section 9): offered unless the game switched it off.
	bView3dOffered = bView3dEnabled;
	if (bView3dOffered)
	{
		Core->ViewProvider = [this]() -> std::optional<RavensightPlaytest::View3d>
		{
			FRavensightView3d View;
			if (!ReadView(View)) return std::nullopt;
			return ToContract(View);
		};
	}
	Channel = MakeShareable(new RavensightPlaytest::Channel(Nonce, EnvVar("RAVENSIGHT_PLAYTEST_RUN_ID"), RavensightPlaytest::ChallengeFromBytes(ChallengeBytes), Core,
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
				RavensightPlaytest::WithView3d(RavensightPlaytest::HelloMode(true, bCallback, bUnscaledTimeStops), bView3dOffered));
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
	if (Pump())
	{
		SampleWall();
		Channel->Tick(RealMs);
	}
	if (Channel->Closed)
	{
		CloseSocket();
		Channel.Reset();
	}
}

bool URavensightPlaytestTimeSubsystem::ReadView(FRavensightView3d& Out)
{
	const bool bHeldByPlaytest = Channel.IsValid() && Channel->Core && Channel->Core->Paused;
	const bool bWall = bWallSinceRead;
	bWallSinceRead = false;
	if (OnPlaytestView3d.IsBound()) return OnPlaytestView3d.Execute(Out);
	UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
	APlayerCameraManager* Camera = Controller ? Controller->PlayerCameraManager.Get() : nullptr;
	if (!Camera) return false;
	const FVector Location = Camera->GetCameraLocation();
	const FRotationMatrix Axes(Camera->GetCameraRotation());
	Out.CameraLocation = Location;
	Out.CameraForward = Axes.GetScaledAxis(EAxis::X);
	Out.CameraUp = Axes.GetScaledAxis(EAxis::Z);
	APawn* Pawn = Controller->GetPawn();
	// Solid geometry within the near clip distance; the pawn and what the camera rides on are not walls.
	FCollisionQueryParams Params(SCENE_QUERY_STAT(RavensightPlaytestView), false);
	if (Pawn) Params.AddIgnoredActor(Pawn);
	if (AActor* Target = Camera->GetViewTarget()) Params.AddIgnoredActor(Target);
	TArray<FOverlapResult> Overlaps;
	World->OverlapMultiByChannel(Overlaps, Location, FQuat::Identity, ECC_Camera, FCollisionShape::MakeSphere(FMath::Max(GNearClippingPlane, 1.0f)), Params);
	for (const FOverlapResult& Overlap : Overlaps)
	{
		if (!Overlap.bBlockingHit) continue;
		Out.bCameraObstructed = true;
		if (const AActor* Actor = Overlap.GetActor()) Out.ObstructedBy = Actor->GetName();
		break;
	}
	if (Pawn)
	{
		Out.bHasPlayer = true;
		Out.PlayerName = Pawn->GetName();
		Out.PlayerLocation = Pawn->GetActorLocation();
		Out.PlayerVelocity = Pawn->GetVelocity();
		if (const UCharacterMovementComponent* Movement = Cast<UCharacterMovementComponent>(Pawn->GetMovementComponent())) Out.bPlayerGrounded = Movement->IsMovingOnGround();
		else if (const UPawnMovementComponent* Other = Pawn->GetMovementComponent()) Out.bPlayerGrounded = Other->IsMovingOnGround();
		Out.bPlayerAgainstWall = bWall;
	}
	// The game's own pause, never the pause this hook holds.
	Out.bGamePaused = UGameplayStatics::IsGamePaused(World) && !bHeldByPlaytest;
	const FBox Level = LevelBounds(World);
	if (Level.IsValid)
	{
		Out.bHasWorld = true;
		Out.WorldBounds = Level;
	}
	return true;
}

void URavensightPlaytestTimeSubsystem::SampleWall()
{
	if (!bView3dOffered || bWallSinceRead || OnPlaytestView3d.IsBound()) return;
	UWorld* World = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
	APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
	APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
	const UPrimitiveComponent* Root = Pawn ? Cast<UPrimitiveComponent>(Pawn->GetRootComponent()) : nullptr;
	if (!Root) return;
	FVector Input = Pawn->GetLastMovementInputVector();
	Input.Z = 0.0;
	if (Input.IsNearlyZero()) return;
	// A short sweep of the pawn's own shape along its input: a hit within 45 degrees of level is a wall.
	FCollisionQueryParams Params(SCENE_QUERY_STAT(RavensightPlaytestWall), false, Pawn);
	FHitResult Hit;
	const FVector Start = Pawn->GetActorLocation();
	if (World->SweepSingleByChannel(Hit, Start, Start + Input.GetSafeNormal() * WallProbeCm, Pawn->GetActorQuat(), Root->GetCollisionObjectType(), Root->GetCollisionShape(), Params)
		&& FMath::Abs(Hit.ImpactNormal.Z) < 0.7071)
	{
		bWallSinceRead = true;
	}
}

FBox URavensightPlaytestTimeSubsystem::LevelBounds(UWorld* World)
{
	const int32 Levels = World->GetLevels().Num();
	if (BoundsWorld.Get() == World && BoundsLevels == Levels) return Bounds;
	BoundsWorld = World;
	BoundsLevels = Levels;
	Bounds = FBox(ForceInit);
	int32 Taken = 0;
	for (TActorIterator<AActor> It(World); It && Taken < MaxWorldActors; ++It)
	{
		const AActor* Actor = *It;
		if (!Actor || Cast<APawn>(Actor) || !Actor->GetActorEnableCollision() || !Actor->IsRootComponentStatic()) continue;
		const FBox Box = Actor->GetComponentsBoundingBox(false);
		if (!Box.IsValid) continue;
		Bounds += Box;
		++Taken;
	}
	return Bounds;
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
