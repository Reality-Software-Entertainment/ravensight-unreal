// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// HOST CHECK ONLY. Runs the local playtest pipe's request parser
// (Source/RavensightPlaytest/Private/RavensightPlaytestPipe.h) with a plain
// C++17 compiler: every request the CLI sends, and the lines it must drop.
// Not an Unreal build; the input the module then delivers is checked in the
// packaged fixture game (see Tools/README.md).
#include "../../Source/RavensightPlaytest/Private/RavensightPlaytestPipe.h"

#include <iostream>
#include <string>

using namespace RavensightPlaytestPipe;

static int Checks = 0, Failures = 0;
static void Check(bool Ok, const std::string& What)
{
	++Checks;
	if (!Ok) { ++Failures; std::cout << "FAIL: " << What << "\n"; }
}

static bool Parse(const std::string& Text, FRequest& Out)
{
	char Line[MaxLine + 1] = {0};
	if (Text.size() > static_cast<size_t>(MaxLine)) return false;
	Text.copy(Line, Text.size());
	Out = FRequest();
	return ParseRequest(Line, Out);
}

int main()
{
	FRequest R;
	Check(Parse("frame 7", R) && R.Kind == EKind::Frame && R.Seq == 7, "frame");
	Check(Parse("pointer 3 down right 10 20", R) && R.Kind == EKind::Down && R.Button == 1 && R.X == 10 && R.Y == 20, "pointer down");
	Check(Parse("pointer 4 move middle 0 0", R) && R.Kind == EKind::Move && R.Button == 2, "pointer move");
	Check(Parse("look 5 -120 45", R) && R.Kind == EKind::Look && R.X == -120 && R.Y == 45, "look by an amount, signed");
	Check(Parse("look 5 4000 -4000", R), "look at its limits");
	Check(!Parse("look 5 4001 0", R), "look past its limit");
	Check(!Parse("look 5 1.5 0", R), "look with a fraction");
	Check(!Parse("look 5 - 0", R), "look with a bare minus");
	Check(Parse("wheel 6 640 360 -2500", R) && R.Kind == EKind::Wheel && R.X == 640 && R.Y == 360 && R.Wheel == -2500, "wheel");
	Check(!Parse("wheel 6 640 360 0", R), "a wheel that does not turn");
	Check(!Parse("wheel 6 -1 360 1000", R), "a wheel off the frame");
	Check(Parse("pad 8 65535 1000 -1000 0 500", R) && R.Kind == EKind::Pad && R.Buttons == 65535 && R.Axes[0] == 1000 && R.Axes[1] == -1000 && R.Axes[3] == 500, "pad");
	Check(Parse("pad 8 0 0 0 0 0", R) && R.Buttons == 0, "pad released");
	Check(!Parse("pad 8 131072 0 0 0 0", R), "pad with a button past the 17");
	Check(!Parse("pad 8 1 1001 0 0 0", R), "pad axis past full travel");
	Check(!Parse("pad 8 1 0 0 0", R), "pad with three axes");
	Check(Parse("names 9", R) && R.Kind == EKind::Names, "names");
	Check(Parse("locate 10 Drone_2.a-b", R) && R.Kind == EKind::Locate && std::string(R.Name) == "Drone_2.a-b", "locate");
	Check(!Parse("locate 10 Dro ne", R), "locate with a space");
	Check(!Parse("locate 10 Drone!", R), "locate with punctuation");
	Check(!Parse("locate 10 abcdefghijabcdefghijabcdefghijabc", R), "locate past 32 characters");
	Check(!Parse("locate 10", R), "locate without a name");
	Check(!Parse("frame", R), "frame without a sequence");
	Check(!Parse("frame -1", R), "a negative sequence");
	Check(!Parse("frame 1234567890", R), "a sequence past nine digits");
	Check(!Parse("key 1 a", R), "no keyboard over the pipe");
	Check(!Parse("pointer 1 click left 1 1", R), "an unknown pointer action");
	Check(!Parse("a b c d e f g h i", R), "too many parts");
	double Out[3];
	ToRunner(100, 200, 300, false, Out);
	Check(Out[0] == 1 && Out[1] == 3 && Out[2] == 2, "centimetres and Z up as metres and Y up, as the pause hook's view3d");
	ToRunner(0, 0, 1, true, Out);
	Check(Out[1] == 1, "a direction is not divided");
	std::cout << "playtest pipe: " << (Checks - Failures) << " of " << Checks << " passed\n";
	return Failures == 0 ? 0 : 1;
}
