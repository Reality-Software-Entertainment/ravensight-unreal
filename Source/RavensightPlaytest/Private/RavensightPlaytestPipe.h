// Copyright 2026 Reality Software Entertainment. MIT licensed.

// The request lines of the local playtest pipe (RavensightPlaytestModule.cpp),
// in standard C++ only, so Tools/host-check/playtest-pipe.cpp checks the
// parser with a plain compiler. One request per line, at most MaxLine bytes:
//
//   frame <seq>
//   pointer <seq> <move|down|up> <left|right|middle> <x> <y>
//   look <seq> <dx> <dy>                       (version 3: a mouse move by an amount)
//   wheel <seq> <x> <y> <notches x 1000>      (version 3: the mouse wheel at a pixel)
//   pad <seq> <buttons> <lx> <ly> <rx> <ry>   (version 3: the whole virtual gamepad)
//   names <seq>                                (version 3: the game's tagged actors)
//   locate <seq> <name>                        (version 3: where one is, and the camera)
//
// Numbers are whole and in range or the line is dropped; a dropped line is
// never answered, so the CLI times it out. Names are 1 to 32 of A-Z a-z 0-9 _ . -
#pragma once

#include <cstdint>
#include <cstring>

namespace RavensightPlaytestPipe
{
	/** The longest request line: "locate", a sequence and a 32 character name, with room. */
	constexpr int MaxLine = 96;
	/** The most a look moves each way, in pixels, and the most a wheel turns, in thousandths of a notch. */
	constexpr int MaxLook = 4000;
	constexpr int MaxWheel = 100000;
	/** A stick axis is -1000..1000, thousandths of full travel, Y up as Unreal reads it. */
	constexpr int MaxAxis = 1000;
	/** The standard gamepad's 17 buttons, in the standard mapping's order (see PadButtons). */
	constexpr int PadButtonCount = 17;
	constexpr int MaxName = 32;

	enum class EKind : uint8_t { Frame, Move, Down, Up, Look, Wheel, Pad, Names, Locate };

	struct FRequest
	{
		EKind Kind = EKind::Frame;
		int32_t Seq = 0;
		int32_t Button = 0; // pointer: 0 left, 1 right, 2 middle
		int32_t X = 0;      // pointer and wheel: a pixel; look: dx
		int32_t Y = 0;      // pointer and wheel: a pixel; look: dy (down is positive)
		int32_t Wheel = 0;  // wheel: thousandths of a notch, up (away from the player) is positive
		uint32_t Buttons = 0;          // pad: bit i is PadButtons[i]
		int32_t Axes[4] = {0, 0, 0, 0}; // pad: left x, left y, right x, right y
		char Name[MaxName + 1] = {0};  // locate
	};

	/** A whole number of at most nine digits, or -1. */
	inline int32_t ParseCount(const char* Text)
	{
		if (!Text || !*Text) return -1;
		int64_t Value = 0;
		int Digits = 0;
		for (; *Text; ++Text)
		{
			if (*Text < '0' || *Text > '9' || ++Digits > 9) return -1;
			Value = Value * 10 + (*Text - '0');
		}
		return static_cast<int32_t>(Value);
	}

	/** A signed whole number within -Limit..Limit, into Out. */
	inline bool ParseSigned(const char* Text, int32_t Limit, int32_t& Out)
	{
		if (!Text || !*Text) return false;
		const bool bNegative = *Text == '-';
		const int32_t Magnitude = ParseCount(bNegative ? Text + 1 : Text);
		if (Magnitude < 0 || Magnitude > Limit) return false;
		Out = bNegative ? -Magnitude : Magnitude;
		return true;
	}

	inline bool ValidName(const char* Text)
	{
		const size_t Length = Text ? std::strlen(Text) : 0;
		if (Length < 1 || Length > static_cast<size_t>(MaxName)) return false;
		for (size_t I = 0; I < Length; ++I)
		{
			const char C = Text[I];
			const bool bOk = (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_' || C == '.' || C == '-';
			if (!bOk) return false;
		}
		return true;
	}

	/** Parses one request line, which it splits in place. False drops the line. */
	inline bool ParseRequest(char* Line, FRequest& Out)
	{
		char* Parts[8] = {};
		int Count = 0;
		for (char* Cursor = Line; *Cursor;)
		{
			if (Count == 8) return false;
			Parts[Count++] = Cursor;
			while (*Cursor && *Cursor != ' ') ++Cursor;
			if (*Cursor) *Cursor++ = 0;
		}
		if (Count < 2) return false;
		const char* Verb = Parts[0];
		Out.Seq = ParseCount(Parts[1]);
		if (Out.Seq < 0) return false;
		if (std::strcmp(Verb, "frame") == 0) { Out.Kind = EKind::Frame; return Count == 2; }
		if (std::strcmp(Verb, "names") == 0) { Out.Kind = EKind::Names; return Count == 2; }
		if (std::strcmp(Verb, "locate") == 0)
		{
			if (Count != 3 || !ValidName(Parts[2])) return false;
			Out.Kind = EKind::Locate;
			std::strncpy(Out.Name, Parts[2], MaxName);
			Out.Name[MaxName] = 0;
			return true;
		}
		if (std::strcmp(Verb, "look") == 0)
		{
			Out.Kind = EKind::Look;
			return Count == 4 && ParseSigned(Parts[2], MaxLook, Out.X) && ParseSigned(Parts[3], MaxLook, Out.Y);
		}
		if (std::strcmp(Verb, "wheel") == 0)
		{
			Out.Kind = EKind::Wheel;
			Out.X = Count == 5 ? ParseCount(Parts[2]) : -1;
			Out.Y = Count == 5 ? ParseCount(Parts[3]) : -1;
			return Count == 5 && Out.X >= 0 && Out.Y >= 0 && ParseSigned(Parts[4], MaxWheel, Out.Wheel) && Out.Wheel != 0;
		}
		if (std::strcmp(Verb, "pad") == 0)
		{
			if (Count != 7) return false;
			const int32_t Mask = ParseCount(Parts[2]);
			if (Mask < 0 || Mask >= (1 << PadButtonCount)) return false;
			Out.Kind = EKind::Pad;
			Out.Buttons = static_cast<uint32_t>(Mask);
			for (int I = 0; I < 4; ++I)
			{
				if (!ParseSigned(Parts[3 + I], MaxAxis, Out.Axes[I])) return false;
			}
			return true;
		}
		if (std::strcmp(Verb, "pointer") != 0 || Count != 6) return false;
		if (std::strcmp(Parts[2], "move") == 0) Out.Kind = EKind::Move;
		else if (std::strcmp(Parts[2], "down") == 0) Out.Kind = EKind::Down;
		else if (std::strcmp(Parts[2], "up") == 0) Out.Kind = EKind::Up;
		else return false;
		if (std::strcmp(Parts[3], "left") == 0) Out.Button = 0;
		else if (std::strcmp(Parts[3], "right") == 0) Out.Button = 1;
		else if (std::strcmp(Parts[3], "middle") == 0) Out.Button = 2;
		else return false;
		Out.X = ParseCount(Parts[4]);
		Out.Y = ParseCount(Parts[5]);
		return Out.X >= 0 && Out.Y >= 0;
	}

	/** Unreal's centimetres and Z up as metres and Y up, the pause hook's view3d units; a direction is not divided. */
	inline void ToRunner(double X, double Y, double Z, bool bDirection, double Out[3])
	{
		const double K = bDirection ? 1.0 : 100.0;
		Out[0] = X / K;
		Out[1] = Z / K;
		Out[2] = Y / K;
	}
}
