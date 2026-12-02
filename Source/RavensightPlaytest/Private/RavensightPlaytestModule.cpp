// Copyright 2026 Reality Software Entertainment. MIT licensed.

// Local playtest frames for the ravensight-playtest CLI.
//
// When the CLI starts a packaged game for a local playtest it passes an open
// pipe as a file descriptor and -RavensightPlaytestFd=<fd>. The CLI asks for a
// frame with one line, "frame <seq>\n", and this module answers with the
// game's own rendered viewport (Slate UI included) as a PNG:
//
//   "RSPT1 frame <seq> <width> <height> <bytes>\n" followed by <bytes> of PNG
//   "RSPT1 error <seq> <reason>\n" when no frame could be taken
//
// That is all it does. It reads no input from the pipe beyond frame requests,
// sends nothing over the network, writes no file and records no analytics.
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
	// One request line is "frame " and at most nine digits.
	static constexpr int32 MaxLine = 32;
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

	// Reads request lines on its own thread and queues their sequence numbers.
	class FReader : public FRunnable
	{
	public:
		FReader(int32 InFd, TQueue<int32, EQueueMode::Mpsc>& InRequests) : Fd(InFd), Requests(InRequests) {}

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
				int32 Seq = -1;
				if (!bDiscarding && Length > 6 && FCStringAnsi::Strncmp(Line, "frame ", 6) == 0)
				{
					Seq = 0;
					for (int32 Index = 6; Index < Length && Seq >= 0; ++Index)
					{
						const char C = Line[Index];
						Seq = (C >= '0' && C <= '9' && Index < 15) ? Seq * 10 + (C - '0') : -1;
					}
				}
				if (Seq >= 0)
				{
					Requests.Enqueue(Seq);
				}
				Length = 0;
				bDiscarding = false;
			}
			return 0;
		}

		virtual void Stop() override { bStop = true; }

		int32 Fd;
		TQueue<int32, EQueueMode::Mpsc>& Requests;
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
		Pipe->WriteLine(TEXT("RSPT1 hello 1"));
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
		int32 Seq = -1;
		if (!Requests.Dequeue(Seq))
		{
			return true;
		}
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
	TQueue<int32, EQueueMode::Mpsc> Requests;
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
