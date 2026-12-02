// Copyright 2026 Reality Software Entertainment. MIT licensed.

// Local playtest frames for the ravensight-playtest CLI.
//
// When the CLI starts a packaged game for a local playtest it passes an open
// pipe as a file descriptor and -RavensightPlaytestFd=<fd>. Two requests:
//
//   "frame <seq>\n" asks for the game's own rendered viewport (Slate UI
//   included) as a PNG, answered with
//   "RSPT1 frame <seq> <width> <height> <bytes>\n" and <bytes> of PNG.
//
//   "pointer <seq> <move|down|up> <left|right|middle> <x> <y>\n" moves or
//   presses the mouse at a pixel of that frame, through Slate, as the game's
//   own mouse input. It never moves the system cursor and never reaches
//   another window or application. Answered with "RSPT1 ok <seq>\n".
//
// Either can be answered with "RSPT1 error <seq> <reason>\n". That is all it
// does: no keyboard, no console commands, nothing over the network, no file
// and no analytics.
// Without the switch, or when the descriptor is not an open pipe or socket,
// it does nothing at all. Only the process that launched the game holds the
// other end of the pipe, so nothing else on the machine can ask for a frame.
// The pipe is inherited, so this also works in a sandboxed Mac Shipping build.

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

namespace RavensightPlaytest
{
	// The longest request: "pointer", a sequence, an action, a button and two coordinates.
	static constexpr int32 MaxLine = 64;

	enum class EKind : uint8 { Frame, Move, Down, Up };

	struct FRequest
	{
		EKind Kind = EKind::Frame;
		int32 Seq = 0;
		int32 Button = 0; // 0 left, 1 right, 2 middle
		int32 X = 0;
		int32 Y = 0;
	};

	// A whole number of at most nine digits, or -1.
	static int32 ParseNumber(const char* Text)
	{
		if (!Text || !*Text) return -1;
		int64 Value = 0;
		int32 Digits = 0;
		for (; *Text; ++Text)
		{
			if (*Text < '0' || *Text > '9' || ++Digits > 9) return -1;
			Value = Value * 10 + (*Text - '0');
		}
		return (int32)Value;
	}

	// "frame <seq>" or "pointer <seq> <move|down|up> <left|right|middle> <x> <y>".
	static bool ParseRequest(char* Line, FRequest& Out)
	{
		char* Parts[7] = {};
		int32 Count = 0;
		for (char* Cursor = Line; *Cursor && Count < 7;)
		{
			Parts[Count++] = Cursor;
			while (*Cursor && *Cursor != ' ') ++Cursor;
			if (*Cursor) *Cursor++ = 0;
		}
		if (Count == 2 && FCStringAnsi::Strcmp(Parts[0], "frame") == 0)
		{
			Out.Kind = EKind::Frame;
			Out.Seq = ParseNumber(Parts[1]);
			return Out.Seq >= 0;
		}
		if (Count != 6 || FCStringAnsi::Strcmp(Parts[0], "pointer") != 0) return false;
		Out.Seq = ParseNumber(Parts[1]);
		if (FCStringAnsi::Strcmp(Parts[2], "move") == 0) Out.Kind = EKind::Move;
		else if (FCStringAnsi::Strcmp(Parts[2], "down") == 0) Out.Kind = EKind::Down;
		else if (FCStringAnsi::Strcmp(Parts[2], "up") == 0) Out.Kind = EKind::Up;
		else return false;
		if (FCStringAnsi::Strcmp(Parts[3], "left") == 0) Out.Button = 0;
		else if (FCStringAnsi::Strcmp(Parts[3], "right") == 0) Out.Button = 1;
		else if (FCStringAnsi::Strcmp(Parts[3], "middle") == 0) Out.Button = 2;
		else return false;
		Out.X = ParseNumber(Parts[4]);
		Out.Y = ParseNumber(Parts[5]);
		return Out.Seq >= 0 && Out.X >= 0 && Out.Y >= 0;
	}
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
		Pipe = MakeShared<RavensightPlaytest::FPipe, ESPMode::ThreadSafe>(Fd);
		Reader = MakeUnique<RavensightPlaytest::FReader>(Fd, Requests);
		ReaderThread.Reset(FRunnableThread::Create(Reader.Get(), TEXT("RavensightPlaytestFrames"), 64 * 1024, TPri_BelowNormal));
		TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FRavensightPlaytestModule::Tick), 0.0f);
		// Version 2 adds pointer requests.
		Pipe->WriteLine(TEXT("RSPT1 hello 2"));
	}

	virtual void ShutdownModule() override
	{
		if (TickHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
			TickHandle.Reset();
		}
		Unbind();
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
			if (FPlatformTime::Seconds() - RequestedAt > RavensightPlaytest::CaptureTimeoutSeconds)
			{
				Unbind();
				FScreenshotRequest::Reset();
				Pipe->WriteLine(FString::Printf(TEXT("RSPT1 error %d not_rendered"), InFlight));
				InFlight = -1;
			}
			return true;
		}
		// One request per tick, so a press and its release land in different frames.
		RavensightPlaytest::FRequest Request;
		if (!Requests.Dequeue(Request))
		{
			return true;
		}
		if (Request.Kind != RavensightPlaytest::EKind::Frame)
		{
			const TCHAR* Error = InjectPointer(Request);
			Pipe->WriteLine(Error ? FString::Printf(TEXT("RSPT1 error %d %s"), Request.Seq, Error) : FString::Printf(TEXT("RSPT1 ok %d"), Request.Seq));
			return true;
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
		TSharedPtr<RavensightPlaytest::FPipe, ESPMode::ThreadSafe> Out = Pipe;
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
	const TCHAR* InjectPointer(const RavensightPlaytest::FRequest& Request)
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
		if (Request.Kind == RavensightPlaytest::EKind::Down)
		{
			Pressed.Add(Button);
		}
		else if (Request.Kind == RavensightPlaytest::EKind::Up)
		{
			Pressed.Remove(Button);
		}
		const FPointerEvent Event(Slate.GetUserIndexForMouse(), FSlateApplicationBase::CursorPointerIndex, Screen, LastPointer.IsSet() ? LastPointer.GetValue() : Screen,
			Pressed, Request.Kind == RavensightPlaytest::EKind::Move ? EKeys::Invalid : Button, 0.0f, FModifierKeysState());
		LastPointer = Screen;
		switch (Request.Kind)
		{
		case RavensightPlaytest::EKind::Move:
			Slate.ProcessMouseMoveEvent(Event);
			break;
		case RavensightPlaytest::EKind::Down:
			Slate.ProcessMouseButtonDownEvent(Window->GetNativeWindow(), Event);
			break;
		default:
			Slate.ProcessMouseButtonUpEvent(Event);
			break;
		}
		return nullptr;
	}

	void Unbind()
	{
		if (CaptureHandle.IsValid())
		{
			UGameViewportClient::OnScreenshotCaptured().Remove(CaptureHandle);
			CaptureHandle.Reset();
		}
	}

	TSharedPtr<RavensightPlaytest::FPipe, ESPMode::ThreadSafe> Pipe;
	TUniquePtr<RavensightPlaytest::FReader> Reader;
	TUniquePtr<FRunnableThread> ReaderThread;
	TQueue<RavensightPlaytest::FRequest, EQueueMode::Mpsc> Requests;
	TOptional<FVector2D> LastPointer;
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
