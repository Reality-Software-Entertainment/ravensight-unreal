// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// Automation spec for sampled positions, engine free (RavensightPositions.h
// and RavensightTyped::BuildPosition): the intervals an answer may give, what
// a usable position is, the sampler's timer (off by default, a new interval
// restarts it, 0 stops it, Dispose stops it for good, no catching up), the
// 3,600 a session cap and its reset in a new session, the warn once flags,
// and the exact event. The subsystem's gates (consent, key, background) are
// covered in RavensightSubsystem.spec.cpp.
//
//   UnrealEditor-Cmd <YourProject>.uproject -ExecCmds="Automation RunTests Ravensight.Positions; Quit" -unattended -nopause -nullrhi
//
// Also compiled and run by Tools/host-check/run.sh.

#include "Misc/AutomationTest.h"
#include "RavensightPositions.h"
#include "RavensightTypedEvents.h"

#include <cmath>
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace RavensightPositionsSpecHelpers
{
	bool SameText(const FString& A, const FString& B)
	{
		return A.Equals(B, ESearchCase::CaseSensitive);
	}

	/** A sampler with a getter and the given interval, started at Now. */
	FRavensightPositionSampler Running(int32 Seconds, double Now)
	{
		FRavensightPositionSampler Sampler;
		Sampler.SetInterval(Seconds, Now);
		Sampler.SetHasGetter(true, Now);
		return Sampler;
	}
}

BEGIN_DEFINE_SPEC(
	FRavensightPositionsSpec,
	"Ravensight.Positions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

END_DEFINE_SPEC(FRavensightPositionsSpec)

void FRavensightPositionsSpec::Define()
{
	using namespace RavensightPositionsSpecHelpers;

	Describe("the interval from an answer", [this]()
	{
		It("is 2, 5, 10, 30 or 60", [this]()
		{
			TestEqual("2", RavensightPositions::IntervalFromAnswer(true, 2), 2);
			TestEqual("5", RavensightPositions::IntervalFromAnswer(true, 5), 5);
			TestEqual("10", RavensightPositions::IntervalFromAnswer(true, 10), 10);
			TestEqual("30", RavensightPositions::IntervalFromAnswer(true, 30), 30);
			TestEqual("60", RavensightPositions::IntervalFromAnswer(true, 60), 60);
		});

		It("is off for absent, 0, 1 and anything else", [this]()
		{
			TestEqual("absent", RavensightPositions::IntervalFromAnswer(false, 5), 0);
			TestEqual("0", RavensightPositions::IntervalFromAnswer(true, 0), 0);
			TestEqual("1", RavensightPositions::IntervalFromAnswer(true, 1), 0);
			TestEqual("3", RavensightPositions::IntervalFromAnswer(true, 3), 0);
			TestEqual("0.5", RavensightPositions::IntervalFromAnswer(true, 0.5), 0);
			TestEqual("5.5", RavensightPositions::IntervalFromAnswer(true, 5.5), 0);
			TestEqual("-5", RavensightPositions::IntervalFromAnswer(true, -5), 0);
			TestEqual("120", RavensightPositions::IntervalFromAnswer(true, 120), 0);
			TestEqual("NaN", RavensightPositions::IntervalFromAnswer(true, std::numeric_limits<double>::quiet_NaN()), 0);
			TestEqual("infinity", RavensightPositions::IntervalFromAnswer(true, std::numeric_limits<double>::infinity()), 0);
		});
	});

	Describe("a usable position", [this]()
	{
		It("has finite X and Y and a level name", [this]()
		{
			const double NaN = std::numeric_limits<double>::quiet_NaN();
			const double Inf = std::numeric_limits<double>::infinity();
			TestTrue("good", RavensightPositions::IsUsable(FRavensightPosition(10.5, -2, TEXT("cave_2"))));
			TestTrue("zero is a place", RavensightPositions::IsUsable(FRavensightPosition(0, 0, TEXT("a"))));
			TestFalse("NaN x", RavensightPositions::IsUsable(FRavensightPosition(NaN, 2, TEXT("a"))));
			TestFalse("infinite y", RavensightPositions::IsUsable(FRavensightPosition(1, -Inf, TEXT("a"))));
			TestFalse("no level", RavensightPositions::IsUsable(FRavensightPosition(1, 2, FString())));
			TestFalse("default", RavensightPositions::IsUsable(FRavensightPosition()));
		});
	});

	Describe("the sampler's timer", [this]()
	{
		It("is off by default, with a getter and no interval, and with an interval and no getter", [this]()
		{
			FRavensightPositionSampler Sampler;
			TestFalse("new", Sampler.IsRunning());
			Sampler.SetHasGetter(true, 0);
			TestFalse("getter only", Sampler.IsRunning());
			TestFalse("never due", Sampler.ConsumeDue(1000));

			FRavensightPositionSampler NoGetter;
			NoGetter.SetInterval(5, 0);
			TestFalse("interval only", NoGetter.IsRunning());
			TestFalse("never due either", NoGetter.ConsumeDue(1000));
		});

		It("is due once per interval and never catches up", [this]()
		{
			FRavensightPositionSampler Sampler = Running(5, 100);
			TestTrue("running", Sampler.IsRunning());
			TestFalse("not before", Sampler.ConsumeDue(104.9));
			TestTrue("at the interval", Sampler.ConsumeDue(105));
			TestFalse("not twice", Sampler.ConsumeDue(105.1));
			TestTrue("next interval", Sampler.ConsumeDue(110));
			TestTrue("long gap: one", Sampler.ConsumeDue(200));
			TestFalse("and no burst", Sampler.ConsumeDue(200.1));
		});

		It("restarts when an answer changes the interval, keeps going when it repeats it, and stops on 0", [this]()
		{
			FRavensightPositionSampler Sampler = Running(10, 0);
			Sampler.SetInterval(10, 6);
			TestTrue("same interval keeps the timer", Sampler.ConsumeDue(10));
			Sampler.SetInterval(30, 12);
			TestEqual("interval", Sampler.GetInterval(), 30);
			TestFalse("restarted from the answer", Sampler.ConsumeDue(41.9));
			TestTrue("30 seconds after the answer", Sampler.ConsumeDue(42));
			Sampler.SetInterval(0, 50);
			TestFalse("0 stops", Sampler.IsRunning());
			TestFalse("nothing due", Sampler.ConsumeDue(1000));
			Sampler.SetInterval(2, 60);
			TestTrue("on again", Sampler.IsRunning());
		});

		It("stops on stop and for good on Dispose", [this]()
		{
			FRavensightPositionSampler Sampler = Running(5, 0);
			Sampler.SetHasGetter(false, 1);
			TestFalse("stopped", Sampler.IsRunning());
			Sampler.SetHasGetter(true, 2);
			TestTrue("again", Sampler.IsRunning());
			Sampler.Dispose();
			TestFalse("disposed", Sampler.IsRunning());
			Sampler.SetHasGetter(true, 3);
			Sampler.SetInterval(10, 3);
			TestFalse("never again", Sampler.IsRunning());
			TestTrue("says so", Sampler.IsDisposed());
		});
	});

	Describe("the session cap", [this]()
	{
		It("allows 3,600 a session and counts again in a new session", [this]()
		{
			TestEqual("the cap", RavensightPositions::MaxSamplesPerSession, 3600);
			FRavensightPositionSampler Sampler = Running(2, 0);
			int32 Sent = 0;
			for (int32 Index = 0; Index < 4000; ++Index)
			{
				if (Sampler.HasRoom(1))
				{
					Sampler.CountSample(1);
					++Sent;
				}
			}
			TestEqual("3,600 in session 1", Sent, 3600);
			TestFalse("full", Sampler.HasRoom(1));
			TestTrue("session 2 starts again", Sampler.HasRoom(2));
			TestEqual("count reset", Sampler.GetSamplesThisSession(), 0);
			Sampler.CountSample(2);
			TestEqual("one in session 2", Sampler.GetSamplesThisSession(), 1);
		});
	});

	Describe("warnings", [this]()
	{
		It("are claimed once each", [this]()
		{
			FRavensightPositionSampler Sampler;
			TestTrue("shape first", Sampler.ClaimShapeWarning());
			TestFalse("shape again", Sampler.ClaimShapeWarning());
			TestTrue("getter first", Sampler.ClaimGetterWarning());
			TestFalse("getter again", Sampler.ClaimGetterWarning());
		});
	});

	Describe("the event", [this]()
	{
		It("is rs_position with exactly rs_kind, rs_x, rs_y and level", [this]()
		{
			TestTrue("event name", SameText(RavensightPositions::EventName(), TEXT("rs_position")));
			const FRavensightTypedEvent Event = RavensightTyped::BuildPosition(10.5, -2, TEXT("cave_2"));
			TestTrue("name", SameText(Event.Name, TEXT("rs_position")));
			TestEqual("count", Event.Props.Num(), 4);
			const FRavensightProp* Kind = Event.Find(TEXT("rs_kind"));
			const FRavensightProp* X = Event.Find(TEXT("rs_x"));
			const FRavensightProp* Y = Event.Find(TEXT("rs_y"));
			const FRavensightProp* Level = Event.Find(TEXT("level"));
			TestTrue("kind", Kind && Kind->Kind == ERavensightPropKind::String && SameText(Kind->Text, TEXT("position")));
			TestTrue("x is a number", X && X->Kind == ERavensightPropKind::Number && std::fabs(X->Number - 10.5) < 1e-9);
			TestTrue("y is a number", Y && Y->Kind == ERavensightPropKind::Number && std::fabs(Y->Number + 2) < 1e-9);
			TestTrue("level", Level && Level->Kind == ERavensightPropKind::String && SameText(Level->Text, TEXT("cave_2")));
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
