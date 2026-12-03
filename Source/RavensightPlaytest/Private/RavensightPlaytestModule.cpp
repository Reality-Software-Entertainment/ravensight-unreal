// Copyright 2026 Reality Software Entertainment. MIT licensed.

// Local playtest frames and input for the ravensight-playtest CLI.
//
// When the CLI starts a packaged game for a local playtest it passes an open
// pipe as a file descriptor and -RavensightPlaytestFd=<fd>. The requests (the
// parser is RavensightPlaytestPipe.h):
//
//   "frame <seq>" asks for the game's own rendered viewport (Slate UI
//   included) as a PNG, answered with
//   "RSPT1 frame <seq> <width> <height> <bytes>\n" and <bytes> of PNG.
//
//   "pointer <seq> <move|down|up> <left|right|middle> <x> <y>" moves or
//   presses the mouse at a pixel of that frame, through Slate, as the game's
//   own mouse input.
//
//   Version 3:
//   "look <seq> <dx> <dy>" moves the mouse by an amount, as a captured mouse
//   does: the viewport's MouseX and MouseY axes, so mouse look turns the
//   camera even when the game hides and captures the pointer.
//   "wheel <seq> <x> <y> <milli>" turns the wheel at a pixel of the frame.
//   "pad <seq> <buttons> <lx> <ly> <rx> <ry>" sets a virtual gamepad's whole
//   state: buttons pressed and released, sticks and triggers as the game's
//   own FKeyEvent and FAnalogInputEvent.
//   "names <seq>" lists the tags of the game's tagged actors, and
//   "locate <seq> <name>" says where the actor with that tag is and where the
//   camera is and faces, in the pause hook's units (metres, Y up), so the CLI
//   can turn the view onto it with mouse moves it measures.
//
// Answers: "RSPT1 ok <seq>", "RSPT1 names <seq> <count> <name>...",
// "RSPT1 at <seq> <tx> <ty> <tz> <cx> <cy> <cz> <fx> <fy> <fz> <radius>" or
// "RSPT1 error <seq> <reason>". That is all it does: no keyboard, no console
// commands, nothing over the network, no file and no analytics.
// None of it ever moves the system cursor or reaches another window or
// application. Without the switch, or when the descriptor is not an open pipe
// or socket, it does nothing at all. Only the process that launched the game
// holds the other end of the pipe, so nothing else on the machine can ask for
// a frame or send input. The pipe is inherited, so this also works in a
// sandboxed Mac Shipping build.

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Containers/Ticker.h"
#include "Containers/Queue.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HAL/PlatformTime.h"
#include "Async/Async.h"
#include "UnrealClient.h"
#include "Engine/GameViewportClient.h"
#include "ImageUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "Slate/SceneViewport.h"
#include "Widgets/SWindow.h"
#include "InputCoreTypes.h"
#include "InputKeyEventArgs.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "EngineUtils.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Misc/App.h"
#include "Widgets/SViewport.h"
#include <atomic>

#if PLATFORM_MAC || PLATFORM_LINUX
#include <errno.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#define RAVENSIGHT_PLAYTEST_PIPES 1
#else
#define RAVENSIGHT_PLAYTEST_PIPES 0
#endif

#if RAVENSIGHT_PLAYTEST_PIPES

#include "RavensightPlaytestPipe.h"

namespace RavensightPlaytestLocal
{
	using RavensightPlaytestPipe::EKind;
	using RavensightPlaytestPipe::FRequest;
	using RavensightPlaytestPipe::MaxLine;
	using RavensightPlaytestPipe::ParseRequest;

	// A frame that is not rendered within this long is answered with an error,
	// so a minimised or hidden window never hangs the CLI.
	static constexpr double CaptureTimeoutSeconds = 3.0;

	class FPipe
	{
	public:
		explicit FPipe(int32 InFd) : Fd(InFd) {}

		// Writes all of Data, retrying short writes. False once the CLI is gone.
		bool WriteAll(const uint8* Data, int64 Size)
		{
			FScopeLock Lock(&WriteLock);
			while (Size > 0)
			{
				const ssize_t Written = ::write(Fd, Data, (size_t)FMath::Min<int64>(Size, 1 << 20));
				if (Written < 0)
				{
					if (errno == EINTR)
					{
						continue;
					}
					return false;
				}
				Data += Written;
				Size -= Written;
			}
			return true;
		}

		bool WriteLine(const FString& Line)
		{
			FTCHARToUTF8 Utf8(*(Line + TEXT("\n")));
			return WriteAll((const uint8*)Utf8.Get(), Utf8.Length());
		}

		int32 Fd;
		FCriticalSection WriteLock;
	};

	// Reads request lines on its own thread and queues them for the game thread.
	class FReader : public FRunnable
	{
	public:
		FReader(int32 InFd, TQueue<FRequest, EQueueMode::Mpsc>& InRequests) : Fd(InFd), Requests(InRequests) {}

		virtual uint32 Run() override
		{
			char Line[MaxLine + 1];
			int32 Length = 0;
			bool bDiscarding = false;
			char Byte = 0;
			while (!bStop)
			{
				// Wake every 200 ms so shutdown can join this thread.
				pollfd Wait{Fd, POLLIN, 0};
				const int Ready = ::poll(&Wait, 1, 200);
				if (Ready == 0 || (Ready < 0 && errno == EINTR))
				{
					continue;
				}
				if (Ready < 0)
				{
					break;
				}
				const ssize_t Count = ::read(Fd, &Byte, 1);
				if (Count == 0)
				{
					break; // The CLI closed the pipe.
				}
				if (Count < 0)
				{
					if (errno == EINTR)
					{
						continue;
					}
					break;
				}
				if (Byte != '\n')
				{
					if (Length < MaxLine)
					{
						Line[Length++] = Byte;
					}
					else
					{
						bDiscarding = true; // Too long to be a request: drop the line.
					}
					continue;
				}
				Line[Length] = 0;
				FRequest Request;
				if (!bDiscarding && ParseRequest(Line, Request))
				{
					Requests.Enqueue(Request);
				}
				Length = 0;
				bDiscarding = false;
			}
			return 0;
		}

		virtual void Stop() override { bStop = true; }

		int32 Fd;
		TQueue<FRequest, EQueueMode::Mpsc>& Requests;
		std::atomic<bool> bStop{false};
	};
}

class FRavensightPlaytestModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		int32 Fd = -1;
		if (!FParse::Value(FCommandLine::Get(), TEXT("RavensightPlaytestFd="), Fd) || Fd < 3 || Fd > 1023)
		{
			return;
		}
		struct stat Info;
		if (::fstat(Fd, &Info) != 0 || !(S_ISFIFO(Info.st_mode) || S_ISSOCK(Info.st_mode)))
		{
			return; // Only a pipe or socket the launcher handed over, never a file.
		}
		Pipe = MakeShared<RavensightPlaytestLocal::FPipe, ESPMode::ThreadSafe>(Fd);
		Reader = MakeUnique<RavensightPlaytestLocal::FReader>(Fd, Requests);
		ReaderThread.Reset(FRunnableThread::Create(Reader.Get(), TEXT("RavensightPlaytestFrames"), 64 * 1024, TPri_BelowNormal));
		TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FRavensightPlaytestModule::Tick), 0.0f);
		// Version 2 adds pointer requests; version 3 mouse look, the wheel, a
		// virtual gamepad and named actors.
		Pipe->WriteLine(TEXT("RSPT1 hello 3"));
	}

	virtual void ShutdownModule() override
	{
		if (TickHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
			TickHandle.Reset();
		}
		Unbind();
		ReleasePad();
		if (ReaderThread)
		{
			ReaderThread->Kill(true); // Stop() and join; the reader polls every 200 ms.
			ReaderThread.Reset();
		}
		Reader.Reset();
	}

private:
	bool Tick(float)
	{
		if (InFlight >= 0)
		{
			if (FPlatformTime::Seconds() - RequestedAt > RavensightPlaytestLocal::CaptureTimeoutSeconds)
			{
				Unbind();
				FScreenshotRequest::Reset();
				Pipe->WriteLine(FString::Printf(TEXT("RSPT1 error %d not_rendered"), InFlight));
				InFlight = -1;
			}
			return true;
		}
		// One request per tick, so a press and its release land in different frames.
		RavensightPlaytestLocal::FRequest Request;
		if (!Requests.Dequeue(Request))
		{
			return true;
		}
		switch (Request.Kind)
		{
		case RavensightPlaytestLocal::EKind::Frame:
			break;
		case RavensightPlaytestLocal::EKind::Names:
			Pipe->WriteLine(Names(Request.Seq));
			return true;
		case RavensightPlaytestLocal::EKind::Locate:
			Pipe->WriteLine(Locate(Request));
			return true;
		default:
		{
			const TCHAR* Error = Request.Kind == RavensightPlaytestLocal::EKind::Look ? InjectLook(Request)
				: Request.Kind == RavensightPlaytestLocal::EKind::Wheel ? InjectWheel(Request)
				: Request.Kind == RavensightPlaytestLocal::EKind::Pad ? InjectPad(Request)
				: InjectPointer(Request);
			Pipe->WriteLine(Error ? FString::Printf(TEXT("RSPT1 error %d %s"), Request.Seq, Error) : FString::Printf(TEXT("RSPT1 ok %d"), Request.Seq));
			return true;
		}
		}
		const int32 Seq = Request.Seq;
		InFlight = Seq;
		RequestedAt = FPlatformTime::Seconds();
		CaptureHandle = UGameViewportClient::OnScreenshotCaptured().AddRaw(this, &FRavensightPlaytestModule::OnCaptured);
		// Slate UI included, so a UMG menu is in the frame the persona sees.
		FScreenshotRequest::RequestScreenshot(true, true);
		return true;
	}

	void OnCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors)
	{
		Unbind();
		const int32 Seq = InFlight;
		InFlight = -1;
		if (Seq < 0 || Width <= 0 || Height <= 0 || Colors.Num() != Width * Height)
		{
			if (Seq >= 0)
			{
				Pipe->WriteLine(FString::Printf(TEXT("RSPT1 error %d empty_frame"), Seq));
			}
			return;
		}
		// Encode and send off the game thread; the pipe write lock keeps
		// header and bytes together.
		TSharedPtr<RavensightPlaytestLocal::FPipe, ESPMode::ThreadSafe> Out = Pipe;
		Async(EAsyncExecution::ThreadPool, [Out, Seq, Width, Height, Pixels = TArray<FColor>(Colors)]()
		{
			TArray64<uint8> Png;
			FImageUtils::PNGCompressImageArray(Width, Height, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Png);
			if (Png.Num() == 0)
			{
				Out->WriteLine(FString::Printf(TEXT("RSPT1 error %d encode_failed"), Seq));
				return;
			}
			FScopeLock Lock(&Out->WriteLock);
			FTCHARToUTF8 Header(*FString::Printf(TEXT("RSPT1 frame %d %d %d %lld\n"), Seq, Width, Height, (long long)Png.Num()));
			if (Out->WriteAll((const uint8*)Header.Get(), Header.Length()))
			{
				Out->WriteAll(Png.GetData(), Png.Num());
			}
		});
	}

	// The mouse, as the game's own Slate input at a pixel of the frame. Null on success.
	const TCHAR* InjectPointer(const RavensightPlaytestLocal::FRequest& Request)
	{
		if (!FSlateApplication::IsInitialized() || !GEngine || !GEngine->GameViewport)
		{
			return TEXT("no_viewport");
		}
		UGameViewportClient* Client = GEngine->GameViewport;
		FSceneViewport* Viewport = Client->GetGameViewport();
		TSharedPtr<SWindow> Window = Client->GetWindow();
		if (!Viewport || !Window.IsValid())
		{
			return TEXT("no_viewport");
		}
		const FIntPoint Size = Viewport->GetSizeXY();
		if (Size.X <= 0 || Size.Y <= 0 || Request.X >= Size.X || Request.Y >= Size.Y)
		{
			return TEXT("outside_viewport");
		}
		const FGeometry& Geometry = Viewport->GetCachedGeometry();
		const FVector2D LocalSize = FVector2D(Geometry.GetLocalSize());
		const FVector2D Local((Request.X + 0.5) * LocalSize.X / Size.X, (Request.Y + 0.5) * LocalSize.Y / Size.Y);
		const FVector2D Screen = FVector2D(Geometry.LocalToAbsolute(Local));
		const FKey Button = Request.Button == 1 ? EKeys::RightMouseButton : Request.Button == 2 ? EKeys::MiddleMouseButton : EKeys::LeftMouseButton;
		FSlateApplication& Slate = FSlateApplication::Get();
		TSet<FKey> Pressed = Slate.GetPressedMouseButtons();
		if (Request.Kind == RavensightPlaytestLocal::EKind::Down)
		{
			Pressed.Add(Button);
		}
		else if (Request.Kind == RavensightPlaytestLocal::EKind::Up)
		{
			Pressed.Remove(Button);
		}
		const FPointerEvent Event(Slate.GetUserIndexForMouse(), FSlateApplicationBase::CursorPointerIndex, Screen, LastPointer.IsSet() ? LastPointer.GetValue() : Screen,
			Pressed, Request.Kind == RavensightPlaytestLocal::EKind::Move ? EKeys::Invalid : Button, 0.0f, FModifierKeysState());
		LastPointer = Screen;
		switch (Request.Kind)
		{
		case RavensightPlaytestLocal::EKind::Move:
			Slate.ProcessMouseMoveEvent(Event);
			break;
		case RavensightPlaytestLocal::EKind::Down:
			Slate.ProcessMouseButtonDownEvent(Window->GetNativeWindow(), Event);
			break;
		default:
			Slate.ProcessMouseButtonUpEvent(Event);
			break;
		}
		return nullptr;
	}

	/** The game's viewport, its client and its Slate window, or why not. */
	const TCHAR* GameViewport(UGameViewportClient*& Client, FSceneViewport*& Viewport) const
	{
		if (!FSlateApplication::IsInitialized() || !GEngine || !GEngine->GameViewport)
		{
			return TEXT("no_viewport");
		}
		Client = GEngine->GameViewport;
		Viewport = Client->GetGameViewport();
		return Viewport ? nullptr : TEXT("no_viewport");
	}

	/** A pixel of the frame as a point on the screen Slate measures, or why not. */
	const TCHAR* ScreenOf(FSceneViewport* Viewport, int32 X, int32 Y, FVector2D& Screen) const
	{
		const FIntPoint Size = Viewport->GetSizeXY();
		if (Size.X <= 0 || Size.Y <= 0 || X >= Size.X || Y >= Size.Y)
		{
			return TEXT("outside_viewport");
		}
		const FGeometry& Geometry = Viewport->GetCachedGeometry();
		const FVector2D LocalSize = FVector2D(Geometry.GetLocalSize());
		const FVector2D Local((X + 0.5) * LocalSize.X / Size.X, (Y + 0.5) * LocalSize.Y / Size.Y);
		Screen = FVector2D(Geometry.LocalToAbsolute(Local));
		return nullptr;
	}

	/**
	 * A mouse moved by an amount, as a captured mouse reports it. A game that
	 * captures and hides the pointer reads the viewport's MouseX and MouseY
	 * axes, which FSceneViewport builds from Slate's cursor deltas only while
	 * it holds the capture, and keeps the system cursor in place by warping
	 * it. The same axes are handed to the viewport client here, with the
	 * vertical sign the viewport uses, so the camera turns as it would for a
	 * player's mouse while the system cursor never moves and no capture is
	 * taken from the person at the computer.
	 */
	const TCHAR* InjectLook(const RavensightPlaytestLocal::FRequest& Request)
	{
		UGameViewportClient* Client = nullptr;
		FSceneViewport* Viewport = nullptr;
		if (const TCHAR* Error = GameViewport(Client, Viewport)) return Error;
		const FInputDeviceId Device = IPlatformInputDeviceMapper::Get().GetDefaultInputDevice();
		const float DeltaTime = FApp::GetDeltaTime();
		if (Request.X != 0)
		{
			Client->InputAxis(FInputKeyEventArgs(Viewport, Device, EKeys::MouseX, static_cast<float>(Request.X), DeltaTime, 1, 0));
		}
		if (Request.Y != 0)
		{
			Client->InputAxis(FInputKeyEventArgs(Viewport, Device, EKeys::MouseY, static_cast<float>(-Request.Y), DeltaTime, 1, 0));
		}
		return nullptr;
	}

	/** The mouse wheel at a pixel of the frame, through Slate like a click. */
	const TCHAR* InjectWheel(const RavensightPlaytestLocal::FRequest& Request)
	{
		UGameViewportClient* Client = nullptr;
		FSceneViewport* Viewport = nullptr;
		if (const TCHAR* Error = GameViewport(Client, Viewport)) return Error;
		FVector2D Screen;
		if (const TCHAR* Error = ScreenOf(Viewport, Request.X, Request.Y, Screen)) return Error;
		FSlateApplication& Slate = FSlateApplication::Get();
		const FPointerEvent Move(Slate.GetUserIndexForMouse(), FSlateApplicationBase::CursorPointerIndex, Screen, LastPointer.IsSet() ? LastPointer.GetValue() : Screen,
			Slate.GetPressedMouseButtons(), EKeys::Invalid, 0.0f, FModifierKeysState());
		LastPointer = Screen;
		Slate.ProcessMouseMoveEvent(Move);
		const FPointerEvent Wheel(Slate.GetUserIndexForMouse(), FSlateApplicationBase::CursorPointerIndex, Screen, Screen,
			Slate.GetPressedMouseButtons(), EKeys::Invalid, static_cast<float>(Request.Wheel) / 1000.0f, FModifierKeysState());
		Slate.ProcessMouseWheelOrGestureEvent(Wheel, nullptr);
		return nullptr;
	}

	/** The standard gamepad's buttons, in RavensightPlaytestPipe's bit order. Home has no Unreal key. */
	static const FKey* PadKey(int32 Bit)
	{
		static const FKey* Keys[RavensightPlaytestPipe::PadButtonCount] = {
			&EKeys::Gamepad_FaceButton_Bottom, &EKeys::Gamepad_FaceButton_Right, &EKeys::Gamepad_FaceButton_Left, &EKeys::Gamepad_FaceButton_Top,
			&EKeys::Gamepad_LeftShoulder, &EKeys::Gamepad_RightShoulder, &EKeys::Gamepad_LeftTrigger, &EKeys::Gamepad_RightTrigger,
			&EKeys::Gamepad_Special_Left, &EKeys::Gamepad_Special_Right, &EKeys::Gamepad_LeftThumbstick, &EKeys::Gamepad_RightThumbstick,
			&EKeys::Gamepad_DPad_Up, &EKeys::Gamepad_DPad_Down, &EKeys::Gamepad_DPad_Left, &EKeys::Gamepad_DPad_Right, nullptr };
		return Bit >= 0 && Bit < RavensightPlaytestPipe::PadButtonCount ? Keys[Bit] : nullptr;
	}

	/**
	 * One gamepad key or axis as the game's own input. Through Slate when the
	 * game viewport holds the first player's focus, as a controller's events
	 * arrive; otherwise (the game's window is not the active one) straight to
	 * the viewport client, which is where Slate would have handed it.
	 */
	void SendPad(UGameViewportClient* Client, FSceneViewport* Viewport, const FKey& Key, bool bAxis, bool bDown, float Value)
	{
		FSlateApplication& Slate = FSlateApplication::Get();
		const FInputDeviceId Device = IPlatformInputDeviceMapper::Get().GetDefaultInputDevice();
		TSharedPtr<SViewport> Widget = Client->GetGameViewportWidget();
		const bool bFocused = Widget.IsValid() && (Widget->HasUserFocus(0).IsSet() || Widget->HasUserFocusedDescendants(0));
		if (bFocused)
		{
			if (bAxis)
			{
				Slate.ProcessAnalogInputEvent(FAnalogInputEvent(Key, FModifierKeysState(), Device, false, 0, 0, Value, 0));
			}
			else if (bDown)
			{
				Slate.ProcessKeyDownEvent(FKeyEvent(Key, FModifierKeysState(), Device, false, 0, 0, 0));
			}
			else
			{
				Slate.ProcessKeyUpEvent(FKeyEvent(Key, FModifierKeysState(), Device, false, 0, 0, 0));
			}
			return;
		}
		if (bAxis)
		{
			Client->InputAxis(FInputKeyEventArgs(Viewport, Device, Key, Value, FApp::GetDeltaTime(), 1, 0));
		}
		else
		{
			Client->InputKey(FInputKeyEventArgs(Viewport, Device, Key, bDown ? IE_Pressed : IE_Released, 0));
		}
	}

	/** The virtual gamepad's new state: what changed is pressed, released or moved. */
	const TCHAR* InjectPad(const RavensightPlaytestLocal::FRequest& Request)
	{
		UGameViewportClient* Client = nullptr;
		FSceneViewport* Viewport = nullptr;
		if (const TCHAR* Error = GameViewport(Client, Viewport)) return Error;
		if (Request.Buttons & (1u << 16))
		{
			return TEXT("no_home_button");
		}
		ApplyPad(Client, Viewport, Request.Buttons, Request.Axes);
		return nullptr;
	}

	void ApplyPad(UGameViewportClient* Client, FSceneViewport* Viewport, uint32 Buttons, const int32 Axes[4])
	{
		for (int32 Bit = 0; Bit < RavensightPlaytestPipe::PadButtonCount; ++Bit)
		{
			const FKey* Key = PadKey(Bit);
			const bool bNow = (Buttons & (1u << Bit)) != 0;
			const bool bWas = (PadButtons & (1u << Bit)) != 0;
			if (!Key || bNow == bWas) continue;
			SendPad(Client, Viewport, *Key, false, bNow, 1.0f);
			// A trigger is a button and an axis on every controller Unreal reads.
			if (Bit == 6) SendPad(Client, Viewport, EKeys::Gamepad_LeftTriggerAxis, true, false, bNow ? 1.0f : 0.0f);
			if (Bit == 7) SendPad(Client, Viewport, EKeys::Gamepad_RightTriggerAxis, true, false, bNow ? 1.0f : 0.0f);
		}
		static const FKey* AxisKeys[4] = { &EKeys::Gamepad_LeftX, &EKeys::Gamepad_LeftY, &EKeys::Gamepad_RightX, &EKeys::Gamepad_RightY };
		for (int32 Index = 0; Index < 4; ++Index)
		{
			if (Axes[Index] == PadAxes[Index]) continue;
			SendPad(Client, Viewport, *AxisKeys[Index], true, false, static_cast<float>(Axes[Index]) / RavensightPlaytestPipe::MaxAxis);
			PadAxes[Index] = Axes[Index];
		}
		PadButtons = Buttons;
	}

	/** Lets go of everything the virtual gamepad holds, so nothing stays pressed after the CLI goes. */
	void ReleasePad()
	{
		if (PadButtons == 0 && !PadAxes[0] && !PadAxes[1] && !PadAxes[2] && !PadAxes[3]) return;
		UGameViewportClient* Client = nullptr;
		FSceneViewport* Viewport = nullptr;
		if (GameViewport(Client, Viewport)) return;
		const int32 Zero[4] = {0, 0, 0, 0};
		ApplyPad(Client, Viewport, 0, Zero);
	}

	/** The game world the first player sees, or null. */
	static UWorld* GameWorld()
	{
		return GEngine && GEngine->GameViewport ? GEngine->GameViewport->GetWorld() : nullptr;
	}

	/** A tag the CLI can send back: 1 to 32 of A-Z a-z 0-9 _ . - */
	static bool UsableName(const FString& Name)
	{
		const FTCHARToUTF8 Utf8(*Name);
		return Utf8.Length() <= RavensightPlaytestPipe::MaxName && RavensightPlaytestPipe::ValidName(Utf8.Get());
	}

	/** The first usable tag of each tagged actor the game placed, at most 24: the names a persona can aim at. */
	FString Names(int32 Seq) const
	{
		UWorld* World = GameWorld();
		if (!World)
		{
			return FString::Printf(TEXT("RSPT1 error %d no_world"), Seq);
		}
		TArray<FString> Found;
		for (TActorIterator<AActor> It(World); It && Found.Num() < 24; ++It)
		{
			if (!IsValid(*It) || It->IsHidden()) continue;
			for (const FName& Tag : It->Tags)
			{
				const FString Name = Tag.ToString();
				if (UsableName(Name) && !Found.Contains(Name))
				{
					Found.Add(Name);
					break;
				}
			}
		}
		return FString::Printf(TEXT("RSPT1 names %d %d%s%s"), Seq, Found.Num(), Found.Num() ? TEXT(" ") : TEXT(""), *FString::Join(Found, TEXT(" ")));
	}

	/** Where the tagged actor is and where the first player's camera is and faces, in metres with Y up. */
	FString Locate(const RavensightPlaytestLocal::FRequest& Request) const
	{
		UWorld* World = GameWorld();
		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		APlayerCameraManager* Camera = Controller ? Controller->PlayerCameraManager.Get() : nullptr;
		if (!Camera)
		{
			return FString::Printf(TEXT("RSPT1 error %d no_camera"), Request.Seq);
		}
		const FName Wanted(UTF8_TO_TCHAR(Request.Name));
		AActor* Target = nullptr;
		for (TActorIterator<AActor> It(World); It && !Target; ++It)
		{
			if (!IsValid(*It) || It->IsHidden()) continue;
			for (const FName& Tag : It->Tags)
			{
				if (Tag.IsEqual(Wanted, ENameCase::IgnoreCase))
				{
					Target = *It;
					break;
				}
			}
		}
		if (!Target)
		{
			return FString::Printf(TEXT("RSPT1 error %d not_found"), Request.Seq);
		}
		// The centre of what the actor draws, and half its smallest size: how far off its centre a view can face and still be on it.
		const FBox Bounds = Target->GetComponentsBoundingBox(true);
		const FVector At = Bounds.IsValid ? Bounds.GetCenter() : Target->GetActorLocation();
		const double Radius = Bounds.IsValid ? Bounds.GetExtent().GetMin() / 100.0 : 0.0;
		const FVector From = Camera->GetCameraLocation();
		const FVector Facing = Camera->GetCameraRotation().Vector();
		double T[3], C[3], F[3];
		RavensightPlaytestPipe::ToRunner(At.X, At.Y, At.Z, false, T);
		RavensightPlaytestPipe::ToRunner(From.X, From.Y, From.Z, false, C);
		RavensightPlaytestPipe::ToRunner(Facing.X, Facing.Y, Facing.Z, true, F);
		return FString::Printf(TEXT("RSPT1 at %d %.3f %.3f %.3f %.3f %.3f %.3f %.4f %.4f %.4f %.3f"), Request.Seq, T[0], T[1], T[2], C[0], C[1], C[2], F[0], F[1], F[2], Radius);
	}

	void Unbind()
	{
		if (CaptureHandle.IsValid())
		{
			UGameViewportClient::OnScreenshotCaptured().Remove(CaptureHandle);
			CaptureHandle.Reset();
		}
	}

	TSharedPtr<RavensightPlaytestLocal::FPipe, ESPMode::ThreadSafe> Pipe;
	TUniquePtr<RavensightPlaytestLocal::FReader> Reader;
	TUniquePtr<FRunnableThread> ReaderThread;
	TQueue<RavensightPlaytestLocal::FRequest, EQueueMode::Mpsc> Requests;
	TOptional<FVector2D> LastPointer;
	uint32 PadButtons = 0;
	int32 PadAxes[4] = {0, 0, 0, 0};
	FTSTicker::FDelegateHandle TickHandle;
	FDelegateHandle CaptureHandle;
	int32 InFlight = -1;
	double RequestedAt = 0.0;
};

#else

class FRavensightPlaytestModule : public FDefaultModuleImpl
{
};

#endif

IMPLEMENT_MODULE(FRavensightPlaytestModule, RavensightPlaytest)
