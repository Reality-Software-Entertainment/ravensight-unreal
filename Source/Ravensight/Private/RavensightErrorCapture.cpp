// Copyright 2026 Reality Software Entertainment. MIT licensed.

#include "RavensightErrorCapture.h"

// --- Character classes --------------------------------------------------------
//
// ASCII only, like the server's regular expressions: \w, \d and \s never match
// a character outside ASCII there, so they never do here.

namespace
{
	uint32 Code(TCHAR C) { return static_cast<uint32>(C); }

	bool IsDigit(TCHAR C) { return Code(C) >= '0' && Code(C) <= '9'; }
	bool IsUpper(TCHAR C) { return Code(C) >= 'A' && Code(C) <= 'Z'; }
	bool IsLower(TCHAR C) { return Code(C) >= 'a' && Code(C) <= 'z'; }
	bool IsAlpha(TCHAR C) { return IsUpper(C) || IsLower(C); }
	bool IsAlnum(TCHAR C) { return IsAlpha(C) || IsDigit(C); }
	bool IsWord(TCHAR C) { return IsAlnum(C) || Code(C) == '_'; }
	bool IsHex(TCHAR C) { return IsDigit(C) || (Code(C) >= 'a' && Code(C) <= 'f') || (Code(C) >= 'A' && Code(C) <= 'F'); }
	bool IsSpace(TCHAR C)
	{
		const uint32 V = Code(C);
		return V == ' ' || V == '\t' || V == '\n' || V == '\r' || V == '\v' || V == '\f';
	}
	bool Is(TCHAR C, char Ascii) { return Code(C) == static_cast<uint32>(static_cast<unsigned char>(Ascii)); }
	bool IsQuoteOrAngle(TCHAR C) { return Is(C, '\'') || Is(C, '"') || Is(C, '<') || Is(C, '>'); }

	TCHAR Lower(TCHAR C) { return IsUpper(C) ? static_cast<TCHAR>(Code(C) + 32) : C; }

	/** Characters [From, To) of Text. */
	FString Slice(const FString& Text, int32 From, int32 To)
	{
		FString Out;
		for (int32 Index = FMath::Max(0, From); Index < To && Index < Text.Len(); ++Index)
		{
			Out.AppendChar(Text[Index]);
		}
		return Out;
	}

	/** True when Text at Index starts with Ascii, ignoring case when asked. */
	bool At(const FString& Text, int32 Index, const char* Ascii, bool bIgnoreCase)
	{
		for (int32 Offset = 0; Ascii[Offset] != 0; ++Offset)
		{
			if (Index + Offset >= Text.Len())
			{
				return false;
			}
			const TCHAR C = Text[Index + Offset];
			const TCHAR Want = static_cast<TCHAR>(static_cast<unsigned char>(Ascii[Offset]));
			if (bIgnoreCase ? Lower(C) != Lower(Want) : C != Want)
			{
				return false;
			}
		}
		return true;
	}

	/** A regular expression \b before Index: the word state changes there. */
	bool WordStart(const FString& Text, int32 Index)
	{
		const bool bBefore = Index > 0 && IsWord(Text[Index - 1]);
		const bool bHere = Index < Text.Len() && IsWord(Text[Index]);
		return bBefore != bHere;
	}

	/** Copies Text, letting Match decide at each index: return the end of a match and fill Replacement, or -1. */
	template <typename FMatcher>
	FString ReplaceAll(const FString& Text, FMatcher Match)
	{
		FString Out;
		int32 Index = 0;
		while (Index < Text.Len())
		{
			FString Replacement;
			const int32 End = Match(Index, Replacement);
			if (End > Index)
			{
				Out += Replacement;
				Index = End;
			}
			else
			{
				Out.AppendChar(Text[Index]);
				++Index;
			}
		}
		return Out;
	}

	/** Like ReplaceAll, but a miss may set Resume past Index: no match can start before it, which keeps a pass linear. */
	template <typename FMatcher>
	FString ReplaceAllResume(const FString& Text, FMatcher Match)
	{
		FString Out;
		int32 Index = 0;
		while (Index < Text.Len())
		{
			FString Replacement;
			int32 Resume = -1;
			const int32 End = Match(Index, Replacement, Resume);
			if (End > Index)
			{
				Out += Replacement;
				Index = End;
			}
			else if (Resume > Index + 1)
			{
				for (; Index < Resume; ++Index)
				{
					Out.AppendChar(Text[Index]);
				}
			}
			else
			{
				Out.AppendChar(Text[Index]);
				++Index;
			}
		}
		return Out;
	}

	/** The code unit at Index without sign extension (the host check's TCHAR is a signed char). */
	uint32 Unit(const FString& Text, int32 Index)
	{
		if (sizeof(TCHAR) == 1)
		{
			return static_cast<uint32>(static_cast<unsigned char>(Text[Index]));
		}
		return static_cast<uint32>(Text[Index]) & (sizeof(TCHAR) == 2 ? 0xFFFFu : 0xFFFFFFFFu);
	}

	/** A UTF-8 continuation byte, when TCHAR is one byte (the host check); never in UTF-16 or UTF-32 text. */
	bool IsContinuation(const FString& Text, int32 Index)
	{
		return sizeof(TCHAR) == 1 && (Unit(Text, Index) & 0xC0) == 0x80;
	}

	/**
	 * The length in TCHARs of the whitespace character at Index, 0 when there
	 * is none: JavaScript's \s, which the server uses (contract version 8).
	 * U+0009 to U+000D, U+0020, U+00A0, U+1680, U+2000 to U+200A, U+2028,
	 * U+2029, U+202F, U+205F, U+3000 and U+FEFF. One code unit in UTF-16 or
	 * UTF-32; decoded from UTF-8 when TCHAR is one byte.
	 */
	int32 SpaceLen(const FString& Text, int32 Index)
	{
		const uint32 V = Unit(Text, Index);
		if (V == ' ' || (V >= 0x09 && V <= 0x0D))
		{
			return 1;
		}
		if (V < 0x80)
		{
			return 0;
		}
		if (sizeof(TCHAR) > 1)
		{
			const bool bSpace = V == 0xA0 || V == 0x1680 || (V >= 0x2000 && V <= 0x200A) || V == 0x2028 || V == 0x2029
				|| V == 0x202F || V == 0x205F || V == 0x3000 || V == 0xFEFF;
			return bSpace ? 1 : 0;
		}
		const uint32 B1 = Index + 1 < Text.Len() ? Unit(Text, Index + 1) : 0;
		if (V == 0xC2)
		{
			return B1 == 0xA0 ? 2 : 0;
		}
		const uint32 B2 = Index + 2 < Text.Len() ? Unit(Text, Index + 2) : 0;
		const bool bSpace = (V == 0xE1 && B1 == 0x9A && B2 == 0x80)
			|| (V == 0xE2 && B1 == 0x80 && ((B2 >= 0x80 && B2 <= 0x8A) || B2 == 0xA8 || B2 == 0xA9 || B2 == 0xAF))
			|| (V == 0xE2 && B1 == 0x81 && B2 == 0x9F) || (V == 0xE3 && B1 == 0x80 && B2 == 0x80)
			|| (V == 0xEF && B1 == 0xBB && B2 == 0xBF);
		return bSpace ? 3 : 0;
	}

	/** A URL stop: whitespace, a quote, < or >. */
	bool IsUrlStop(const FString& Text, int32 Index)
	{
		return IsQuoteOrAngle(Text[Index]) || SpaceLen(Text, Index) > 0;
	}

	/** From Index, the end of [^\s/?#'"<>]* and the last '@' in it (-1 if none). */
	int32 ScanUserinfo(const FString& Text, int32 Index, int32& LastAt)
	{
		LastAt = -1;
		while (Index < Text.Len() && !Is(Text[Index], '/') && !Is(Text[Index], '?') && !Is(Text[Index], '#') && !IsUrlStop(Text, Index))
		{
			if (Is(Text[Index], '@')) LastAt = Index;
			++Index;
		}
		return Index;
	}

	/** From Index, the host and path [^\s?#'"<>]* (its end in PathEnd), then the end of an optional [?#][^\s'"<>]* (a '(' does not end it). */
	int32 ScanHostAndQuery(const FString& Text, int32 Index, int32& PathEnd)
	{
		while (Index < Text.Len() && !Is(Text[Index], '?') && !Is(Text[Index], '#') && !IsUrlStop(Text, Index)) ++Index;
		PathEnd = Index;
		if (Index < Text.Len() && (Is(Text[Index], '?') || Is(Text[Index], '#')))
		{
			while (Index < Text.Len() && !IsUrlStop(Text, Index)) ++Index;
		}
		return Index;
	}

	bool HasDigit(const FString& Text, int32 From, int32 To)
	{
		for (int32 Index = From; Index < To; ++Index)
		{
			if (IsDigit(Text[Index]))
			{
				return true;
			}
		}
		return false;
	}

	// --- Scrub steps ------------------------------------------------------------

	bool IsV7SchemeChar(TCHAR C) { return IsAlnum(C) || Is(C, '+') || Is(C, '.') || Is(C, '-'); }

	/**
	 * 1. scheme://[user@]host/path[?query][#fragment] keeps scheme, host and
	 * path. Version 7's rule, unchanged: the scheme starts with a letter where
	 * the character before is not one of [a-z0-9+.-]. One start per run of
	 * that alphabet, so linear.
	 */
	FString ScrubUrls(const FString& Text)
	{
		return ReplaceAllResume(Text, [&Text](int32 Start, FString& Out, int32& Resume) -> int32
		{
			if (!IsV7SchemeChar(Text[Start]) || (Start > 0 && IsV7SchemeChar(Text[Start - 1])))
			{
				return -1;
			}
			int32 Index = Start;
			while (Index < Text.Len() && IsV7SchemeChar(Text[Index])) ++Index;
			if (!IsAlpha(Text[Start]) || !At(Text, Index, "://", false))
			{
				Resume = Index; // every start inside this run stops at the same place
				return -1;
			}
			Index += 3;
			const int32 SchemeEnd = Index;
			// user:password@ before the host, up to the LAST '@' before the path.
			int32 LastAt = -1;
			ScanUserinfo(Text, Index, LastAt);
			if (LastAt >= 0)
			{
				Index = LastAt + 1;
			}
			const int32 PathStart = Index;
			int32 PathEnd = Index;
			const int32 End = ScanHostAndQuery(Text, Index, PathEnd);
			Out = Slice(Text, Start, SchemeEnd) + Slice(Text, PathStart, PathEnd);
			return End;
		});
	}

	/**
	 * Whether the character at Index is a word character of the last URL
	 * passes (contract version 8): an ASCII letter or digit, _ + . -, or a
	 * character outside ASCII that is not whitespace.
	 */
	bool IsSchemeWordAt(const FString& Text, int32 Index)
	{
		const uint32 V = Unit(Text, Index);
		if (V < 0x80)
		{
			return IsAlnum(Text[Index]) || Is(Text[Index], '_') || Is(Text[Index], '+') || Is(Text[Index], '.') || Is(Text[Index], '-');
		}
		return IsContinuation(Text, Index) || SpaceLen(Text, Index) == 0;
	}

	/** The end of the (possibly empty) scheme word at Start when :// follows it, or -1. A word starts only on a character boundary after a non-word character. */
	int32 SchemeWordEnd(const FString& Text, int32 Start)
	{
		if (IsContinuation(Text, Start))
		{
			return -1;
		}
		if (Start > 0)
		{
			int32 Lead = Start - 1;
			while (Lead > 0 && Start - Lead < 4 && IsContinuation(Text, Lead)) --Lead;
			if (IsSchemeWordAt(Text, Lead))
			{
				return -1;
			}
		}
		int32 Index = Start;
		while (Index < Text.Len() && IsSchemeWordAt(Text, Index)) ++Index;
		return At(Text, Index, "://", false) ? Index + 3 : -1;
	}

	/**
	 * 13 and 14. The last URL passes (contract version 8), after the long
	 * runs, so they only ever remove more than version 7 did. Pass A: every
	 * word:// loses a userinfo ...@ right after it, without consuming the path
	 * (a URL nested in another URL's path loses its password too). Pass B:
	 * word://host/path loses its query and fragment wherever the word starts
	 * (1.https://, a letter outside ASCII, [token]://, (://).
	 */
	FString ScrubUrlsLast(const FString& Text)
	{
		const FString AfterUserinfo = ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			const int32 SchemeEnd = SchemeWordEnd(Text, Start);
			if (SchemeEnd < 0)
			{
				return -1;
			}
			int32 LastAt = -1;
			ScanUserinfo(Text, SchemeEnd, LastAt);
			if (LastAt < 0)
			{
				return -1;
			}
			Out = Slice(Text, Start, SchemeEnd);
			return LastAt + 1;
		});
		const FString& T = AfterUserinfo;
		return ReplaceAll(T, [&T](int32 Start, FString& Out) -> int32
		{
			const int32 SchemeEnd = SchemeWordEnd(T, Start);
			if (SchemeEnd < 0)
			{
				return -1;
			}
			int32 PathEnd = SchemeEnd;
			const int32 End = ScanHostAndQuery(T, SchemeEnd, PathEnd);
			Out = Slice(T, Start, PathEnd);
			return End;
		});
	}

	bool IsBearerChar(TCHAR C)
	{
		return IsAlnum(C) || Is(C, '-') || Is(C, '.') || Is(C, '_') || Is(C, '~') || Is(C, '+') || Is(C, '/');
	}

	bool IsUrlSafeB64(TCHAR C) { return IsAlnum(C) || Is(C, '_') || Is(C, '-'); }

	/** Bearer tokens, JWT shaped strings and gt_ keys. */
	FString ScrubTokens(const FString& Text)
	{
		FString Step = ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			if (!WordStart(Text, Start) || !At(Text, Start, "bearer", true))
			{
				return -1;
			}
			int32 Index = Start + 6;
			const int32 SpaceStart = Index;
			while (Index < Text.Len() && SpaceLen(Text, Index) > 0) Index += SpaceLen(Text, Index);
			if (Index == SpaceStart) return -1;
			const int32 TokenStart = Index;
			while (Index < Text.Len() && IsBearerChar(Text[Index])) ++Index;
			if (Index == TokenStart) return -1;
			while (Index < Text.Len() && Is(Text[Index], '=')) ++Index;
			Out = TEXT("[token]");
			return Index;
		});

		const FString AfterBearer = Step;
		// Version 7's exact output in linear time (contract version 8): a
		// failed start skips to the end of its first segment, because every
		// later start in that segment fails the same way.
		Step = ReplaceAllResume(AfterBearer, [&AfterBearer](int32 Start, FString& Out, int32& Resume) -> int32
		{
			const FString& T = AfterBearer;
			if (!WordStart(T, Start) || !At(T, Start, "eyJ", false))
			{
				return -1;
			}
			int32 Index = Start + 3;
			while (Index < T.Len() && IsUrlSafeB64(T[Index])) ++Index;
			const int32 FirstEnd = Index;
			Resume = FirstEnd;
			if (Index == Start + 3 || Index >= T.Len() || !Is(T[Index], '.')) return -1;
			++Index;
			const int32 Second = Index;
			while (Index < T.Len() && IsUrlSafeB64(T[Index])) ++Index;
			if (Index == Second || Index >= T.Len() || !Is(T[Index], '.')) return -1;
			++Index;
			while (Index < T.Len() && IsUrlSafeB64(T[Index])) ++Index;
			Out = TEXT("[token]");
			return Index;
		});

		const FString AfterJwt = Step;
		return ReplaceAll(AfterJwt, [&AfterJwt](int32 Start, FString& Out) -> int32
		{
			const FString& T = AfterJwt;
			if (!WordStart(T, Start) || !At(T, Start, "gt_", false))
			{
				return -1;
			}
			int32 Index = Start + 3;
			while (Index < T.Len() && IsWord(T[Index])) ++Index;
			if (Index == Start + 3) return -1;
			Out = TEXT("[token]");
			return Index;
		});
	}

	bool IsEmailLocal(TCHAR C) { return IsAlnum(C) || Is(C, '.') || Is(C, '_') || Is(C, '%') || Is(C, '+') || Is(C, '-'); }
	bool IsEmailDomain(TCHAR C) { return IsAlnum(C) || Is(C, '.') || Is(C, '-'); }

	/**
	 * local@domain.tld. The domain is the longest run of domain characters
	 * cut back to its last dot followed by two letters or more, as the
	 * server's greedy expression backtracks.
	 */
	int32 EmailDomainEnd(const FString& Text, int32 DomainStart)
	{
		int32 RunEnd = DomainStart;
		while (RunEnd < Text.Len() && IsEmailDomain(Text[RunEnd])) ++RunEnd;
		for (int32 Dot = RunEnd - 1; Dot > DomainStart; --Dot)
		{
			if (!Is(Text[Dot], '.'))
			{
				continue;
			}
			int32 Letters = Dot + 1;
			while (Letters < RunEnd && IsAlpha(Text[Letters])) ++Letters;
			if (Letters - (Dot + 1) >= 2)
			{
				return Letters;
			}
		}
		return -1;
	}

	FString ScrubEmails(const FString& Text)
	{
		FString Out;
		int32 Copied = 0;
		for (int32 At_ = 0; At_ < Text.Len(); ++At_)
		{
			if (!Is(Text[At_], '@'))
			{
				continue;
			}
			int32 LocalStart = At_;
			while (LocalStart > Copied && IsEmailLocal(Text[LocalStart - 1])) --LocalStart;
			// Version 7's rule exactly: an address starts only where the
			// character before, in the original text, is not a local part
			// character, so never right after a match (the glued pass after
			// the long runs takes those).
			if (LocalStart == At_ || (LocalStart > 0 && IsEmailLocal(Text[LocalStart - 1])))
			{
				continue;
			}
			const int32 End = EmailDomainEnd(Text, At_ + 1);
			if (End < 0)
			{
				continue;
			}
			Out += Slice(Text, Copied, LocalStart);
			Out += TEXT("[email]");
			Copied = End;
			At_ = End - 1;
		}
		Out += Slice(Text, Copied, Text.Len());
		return Out;
	}

	/**
	 * Glued emails (contract version 8), after the long runs: at the end of
	 * every [email], an address that starts right there becomes [email] too,
	 * as many times in a row as one is found. It starts only at an [email],
	 * so it is linear.
	 */
	FString ScrubGluedEmails(const FString& Text)
	{
		return ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			if (!At(Text, Start, "[email]", false))
			{
				return -1;
			}
			int32 End = Start + 7;
			int32 Count = 0;
			for (;;)
			{
				int32 Local = End;
				while (Local < Text.Len() && IsEmailLocal(Text[Local])) ++Local;
				if (Local == End || Local >= Text.Len() || !Is(Text[Local], '@')) break;
				const int32 Next = EmailDomainEnd(Text, Local + 1);
				if (Next < 0) break;
				End = Next;
				++Count;
			}
			if (Count == 0)
			{
				return -1;
			}
			Out = FString();
			for (int32 Index = 0; Index <= Count; ++Index) Out += TEXT("[email]");
			return End;
		});
	}

	/** A home folder is the whole segment up to the next slash, quote, <, >,
	 *  ':' or end of line, spaces included (contract 5): a name can be Jo Ann. */
	bool IsHomeNameChar(TCHAR C)
	{
		return !(Is(C, '/') || Is(C, '\\') || Is(C, '\'') || Is(C, '"') || Is(C, '<') || Is(C, '>')
			|| Is(C, ':') || Is(C, '\r') || Is(C, '\n'));
	}

	FString ScrubHomes(const FString& Text)
	{
		const FString Windows = ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			// No word boundary before the drive letter: 1C:\Users\ann loses ann too.
			if (!IsAlpha(Text[Start]) || Start + 2 >= Text.Len() || !Is(Text[Start + 1], ':'))
			{
				return -1;
			}
			const TCHAR Slash = Text[Start + 2];
			if (!(Is(Slash, '\\') || Is(Slash, '/')))
			{
				return -1;
			}
			int32 Index = -1;
			if (At(Text, Start + 3, "users", true)) Index = Start + 3 + 5;
			else if (At(Text, Start + 3, "documents and settings", true)) Index = Start + 3 + 22;
			if (Index < 0) return -1;
			if (Index >= Text.Len() || !(Is(Text[Index], '\\') || Is(Text[Index], '/')))
			{
				return -1;
			}
			++Index;
			// The name may be empty (C:\Users\/...), as the server's [^...]* allows.
			while (Index < Text.Len() && IsHomeNameChar(Text[Index])) ++Index;
			Out = TEXT("~");
			return Index;
		});

		return ReplaceAll(Windows, [&Windows](int32 Start, FString& Out) -> int32
		{
			int32 Index = -1;
			if (At(Windows, Start, "/Users/", false)) Index = Start + 7;
			else if (At(Windows, Start, "/home/", false)) Index = Start + 6;
			if (Index < 0) return -1;
			// The name may be empty (C:\Users\/...), as the server's [^...]* allows.
			while (Index < Windows.Len() && IsHomeNameChar(Windows[Index])) ++Index;
			Out = TEXT("~");
			return Index;
		});
	}

	FString ScrubIpv4(const FString& Text)
	{
		return ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			if (!IsDigit(Text[Start]) || !WordStart(Text, Start))
			{
				return -1;
			}
			int32 Index = Start;
			for (int32 Group = 0; Group < 4; ++Group)
			{
				const int32 GroupStart = Index;
				while (Index < Text.Len() && IsDigit(Text[Index])) ++Index;
				const int32 Digits = Index - GroupStart;
				if (Digits < 1 || Digits > 3) return -1;
				if (Group < 3)
				{
					if (Index >= Text.Len() || !Is(Text[Index], '.')) return -1;
					++Index;
				}
			}
			if (Index < Text.Len() && IsWord(Text[Index])) return -1;
			Out = TEXT("[ip]");
			return Index;
		});
	}

	bool IsIpv6Char(TCHAR C) { return IsHex(C) || Is(C, ':'); }

	/** Hex digits at Index, at most Limit counted. */
	int32 HexRun(const FString& Text, int32 Index, int32 Limit)
	{
		int32 Count = 0;
		while (Index + Count < Text.Len() && Count < Limit && IsHex(Text[Index + Count])) ++Count;
		return Count;
	}

	bool WordEnd(const FString& Text, int32 Index) { return Index >= Text.Len() || !IsWord(Text[Index]); }

	/** \b([0-9a-f]{1,4}:){7}[0-9a-f]{1,4}\b, digit or not, as the server's expression. */
	FString ScrubIpv6Full(const FString& Text)
	{
		return ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			if (!IsHex(Text[Start]) || !WordStart(Text, Start))
			{
				return -1;
			}
			int32 Index = Start;
			for (int32 Group = 0; Group < 8; ++Group)
			{
				const int32 N = HexRun(Text, Index, 5);
				if (N < 1 || N > 4) return -1;
				Index += N;
				if (Group < 7)
				{
					if (Index >= Text.Len() || !Is(Text[Index], ':')) return -1;
					++Index;
				}
			}
			if (!WordEnd(Text, Index)) return -1;
			Out = TEXT("[ip]"); // eight groups are an address, digit or not (contract version 8)
			return Index;
		});
	}

	/**
	 * (\b h(:h){0,6})? :: (h(:h){0,6}\b)? replaced by [ip] only when the match
	 * has a digit; a match without one is kept as it is (Face::Add).
	 */
	FString ScrubIpv6Short(const FString& Text)
	{
		return ReplaceAll(Text, [&Text](int32 Start, FString& Out) -> int32
		{
			int32 Index = Start;
			if (IsHex(Text[Start]) && WordStart(Text, Start))
			{
				int32 Probe = Start;
				for (int32 Groups = 0; Groups < 7;)
				{
					const int32 N = HexRun(Text, Probe, 5);
					if (N < 1 || N > 4) break;
					Probe += N;
					++Groups;
					if (At(Text, Probe, "::", false))
					{
						Index = Probe;
						break;
					}
					if (Probe < Text.Len() && Is(Text[Probe], ':') && Groups < 7)
					{
						++Probe;
						continue;
					}
					break;
				}
			}
			if (!At(Text, Index, "::", false))
			{
				return -1;
			}
			Index += 2;
			// The right part: the longest prefix of whole groups that ends on a word boundary.
			int32 End = Index;
			int32 Probe = Index;
			for (int32 Group = 0; Group < 7; ++Group)
			{
				const int32 N = HexRun(Text, Probe, 5);
				if (N < 1 || N > 4) break;
				Probe += N;
				if (WordEnd(Text, Probe)) End = Probe;
				if (Group < 6 && Probe + 1 < Text.Len() && Is(Text[Probe], ':') && IsHex(Text[Probe + 1]))
				{
					++Probe;
					continue;
				}
				break;
			}
			Out = HasDigit(Text, Start, End) ? FString(TEXT("[ip]")) : Slice(Text, Start, End);
			return End;
		});
	}

	FString ScrubIpv6(const FString& Text)
	{
		return ScrubIpv6Short(ScrubIpv6Full(Text));
	}

	/**
	 * (?<![0-9A-Fa-f:])[0-9A-Fa-f:]*:\[ip\] becomes [ip] when it holds ::
	 * (contract version 8): a short form that ended in an IPv4 address, which
	 * the IPv4 rule already replaced (::ffff:[ip], ::[ip]). Runs after the
	 * long runs, so it never starts inside a run. One start per run.
	 */
	FString ScrubIpv6Mapped(const FString& Text)
	{
		return ReplaceAllResume(Text, [&Text](int32 Start, FString& Out, int32& Resume) -> int32
		{
			if (!IsIpv6Char(Text[Start]) || (Start > 0 && IsIpv6Char(Text[Start - 1])))
			{
				return -1;
			}
			int32 Index = Start;
			bool bDouble = false;
			while (Index < Text.Len() && IsIpv6Char(Text[Index]))
			{
				bDouble = bDouble || (Index > Start && Is(Text[Index], ':') && Is(Text[Index - 1], ':'));
				++Index;
			}
			if (!Is(Text[Index - 1], ':') || !At(Text, Index, "[ip]", false))
			{
				Resume = Index;
				return -1;
			}
			Out = bDouble ? FString(TEXT("[ip]")) : Slice(Text, Start, Index + 4);
			return Index + 4;
		});
	}

	/** [A-Za-z0-9+/=_-]. */
	bool IsLongRunChar(TCHAR C) { return IsAlnum(C) || Is(C, '+') || Is(C, '/') || Is(C, '=') || Is(C, '_') || Is(C, '-'); }

	/** ^[a-z0-9]+$ */
	bool IsLowerWord(const FString& T, int32 From, int32 To)
	{
		if (From >= To) return false;
		for (int32 Index = From; Index < To; ++Index)
		{
			if (!IsLower(T[Index]) && !IsDigit(T[Index])) return false;
		}
		return true;
	}

	/** ^[A-Z][a-z0-9]*(?:[A-Z][a-z0-9]+)*$ */
	bool IsPascalWord(const FString& T, int32 From, int32 To)
	{
		if (From >= To || !IsUpper(T[From])) return false;
		int32 Index = From + 1;
		while (Index < To && (IsLower(T[Index]) || IsDigit(T[Index]))) ++Index;
		while (Index < To)
		{
			if (!IsUpper(T[Index])) return false;
			const int32 Hump = ++Index;
			while (Index < To && (IsLower(T[Index]) || IsDigit(T[Index]))) ++Index;
			if (Index == Hump) return false;
		}
		return true;
	}

	/** ^[A-Z0-9]{1,6}$ */
	bool IsShortCaps(const FString& T, int32 From, int32 To)
	{
		if (To - From < 1 || To - From > 6) return false;
		for (int32 Index = From; Index < To; ++Index)
		{
			if (!IsUpper(T[Index]) && !IsDigit(T[Index])) return false;
		}
		return true;
	}

	// Contract version 7, ported from the server's errorScrub.js rule 6. A
	// run of 32 or more of [A-Za-z0-9+/=_-] becomes [token] unless it is a
	// name or a path; scrubbing wins on doubt.

	/**
	 * A word part: lowercase, CamelCase or an acronym (1 to 6 capitals or
	 * digits), always under 32 characters; its digits are one run of at most
	 * 4 at its end (^[^0-9]*[0-9]{0,4}$), and an acronym with both a capital
	 * and a digit is at most 3 characters (slot2, 2026, UE5; not
	 * abc123def456 or AB12).
	 */
	bool IsWordPart(const FString& T, int32 From, int32 To)
	{
		const int32 Length = To - From;
		if (Length < 1 || Length >= 32) return false;
		const bool bAcronym = IsShortCaps(T, From, To);
		if (!bAcronym && !IsLowerWord(T, From, To) && !IsPascalWord(T, From, To)) return false;
		int32 First = From;
		while (First < To && !IsDigit(T[First])) ++First;
		if (To - First > 4) return false;
		for (int32 Index = First; Index < To; ++Index)
		{
			if (!IsDigit(T[Index])) return false;
		}
		if (bAcronym && Length > 3)
		{
			bool bCapital = false;
			bool bDigit = false;
			for (int32 Index = From; Index < To; ++Index)
			{
				bCapital = bCapital || IsUpper(T[Index]);
				bDigit = bDigit || IsDigit(T[Index]);
			}
			if (bCapital && bDigit) return false;
		}
		return true;
	}

	/** Made of words: split on '_' or '-', every part is empty or a word part. */
	bool IsWords(const FString& T, int32 From, int32 To)
	{
		int32 PartStart = From;
		for (int32 Index = From; Index <= To; ++Index)
		{
			if (Index < To && !Is(T[Index], '_') && !Is(T[Index], '-'))
			{
				continue;
			}
			if (Index > PartStart && !IsWordPart(T, PartStart, Index))
			{
				return false;
			}
			PartStart = Index + 1;
		}
		return true;
	}

	/**
	 * A path piece's words: as IsWords, but no part may be empty (no doubled,
	 * leading or trailing '_' or '-'), as in contract version 6.
	 */
	bool IsPathWords(const FString& T, int32 From, int32 To)
	{
		int32 PartStart = From;
		for (int32 Index = From; Index <= To; ++Index)
		{
			if (Index < To && !Is(T[Index], '_') && !Is(T[Index], '-'))
			{
				continue;
			}
			if (!IsWordPart(T, PartStart, Index))
			{
				return false;
			}
			PartStart = Index + 1;
		}
		return true;
	}

	/** U+0300-036F, U+1AB0-1AFF, U+1DC0-1DFF, U+20D0-20FF, U+FE20-FE2F. */
	bool IsCombiningMark(uint32 Point)
	{
		return (Point >= 0x0300 && Point <= 0x036F) || (Point >= 0x1AB0 && Point <= 0x1AFF) || (Point >= 0x1DC0 && Point <= 0x1DFF)
			|| (Point >= 0x20D0 && Point <= 0x20FF) || (Point >= 0xFE20 && Point <= 0xFE2F);
	}

	/**
	 * True when the code point at Index is a combining mark. TCHAR is one
	 * UTF-16 or UTF-32 unit in the engine, where every listed mark is one
	 * unit; a one byte TCHAR (the host check) holds UTF-8, decoded here.
	 */
	bool IsCombiningMarkAt(const FString& T, int32 Index)
	{
		if (Index >= T.Len()) return false;
		if constexpr (sizeof(TCHAR) == 1)
		{
			const uint32 B0 = Code(T[Index]) & 0xFF;
			if (B0 >= 0xC0 && B0 < 0xE0 && Index + 1 < T.Len())
			{
				return IsCombiningMark(((B0 & 0x1F) << 6) | (Code(T[Index + 1]) & 0x3F));
			}
			if (B0 >= 0xE0 && B0 < 0xF0 && Index + 2 < T.Len())
			{
				return IsCombiningMark(((B0 & 0x0F) << 12) | ((Code(T[Index + 1]) & 0x3F) << 6) | (Code(T[Index + 2]) & 0x3F));
			}
			return false;
		}
		else
		{
			return IsCombiningMark(Code(T[Index]));
		}
	}

	/** '(' at Index, not followed by a combining mark (which fails closed). */
	bool IsCallAt(const FString& T, int32 Index)
	{
		return Index < T.Len() && Is(T[Index], '(') && !IsCombiningMarkAt(T, Index + 1);
	}

	/**
	 * A name: no digit and no '/', made of words, and reads as code: the text
	 * after starts with '(' or " (", or the text before ends with '.' or is
	 * "::". Quotes are not context.
	 */
	bool IsNameRun(const FString& T, int32 From, int32 To)
	{
		for (int32 Index = From; Index < To; ++Index)
		{
			if (IsDigit(T[Index]) || Is(T[Index], '/')) return false;
		}
		if (!IsWords(T, From, To)) return false;
		const bool bCall = IsCallAt(T, To) || (To < T.Len() && Is(T[To], ' ') && IsCallAt(T, To + 1));
		const bool bMember = (From >= 1 && Is(T[From - 1], '.')) || (From >= 2 && Is(T[From - 2], ':') && Is(T[From - 1], ':'));
		return bCall || bMember;
	}

	/**
	 * ^\.[A-Za-z0-9]{1,6}(?![A-Za-z0-9+/=_-]) at At: a dot, 1 to 6 letters or
	 * digits, then the end or a character outside the run alphabet. Reads at
	 * most 8 characters.
	 */
	bool IsExtensionAt(const FString& T, int32 At)
	{
		if (At >= T.Len() || !Is(T[At], '.')) return false;
		int32 Count = 0;
		while (At + 1 + Count < T.Len() && IsAlnum(T[At + 1 + Count]))
		{
			if (++Count > 6) return false;
		}
		if (Count == 0) return false;
		const int32 Next = At + 1 + Count;
		return Next >= T.Len() || !IsLongRunChar(T[Next]);
	}

	/**
	 * A path: a '/', every '/' piece empty or under 32 characters and made
	 * of words with no empty part, and either a leading '/' (absolute, res://, user://, C:/) or
	 * an extension right after the run. Nothing else is evidence.
	 */
	bool IsPathRun(const FString& T, int32 From, int32 To)
	{
		if (!Is(T[From], '/') && !IsExtensionAt(T, To)) return false;
		bool bSlash = false;
		int32 PieceStart = From;
		for (int32 Index = From; Index <= To; ++Index)
		{
			if (Index < To && !Is(T[Index], '/'))
			{
				continue;
			}
			bSlash = bSlash || Index < To;
			const int32 Length = Index - PieceStart;
			if (Length >= 32) return false;
			if (Length > 0 && !IsPathWords(T, PieceStart, Index))
			{
				return false;
			}
			PieceStart = Index + 1;
		}
		return bSlash;
	}

	/** Each run of 32 or more run characters is kept as a name or a path, otherwise [token]. */
	FString ScrubLongRuns(const FString& Text)
	{
		FString Out;
		int32 Index = 0;
		while (Index < Text.Len())
		{
			if (!IsLongRunChar(Text[Index]))
			{
				Out.AppendChar(Text[Index]);
				++Index;
				continue;
			}
			const int32 Start = Index;
			while (Index < Text.Len() && IsLongRunChar(Text[Index])) ++Index;
			if (Index - Start >= 32 && !IsNameRun(Text, Start, Index) && !IsPathRun(Text, Start, Index))
			{
				Out += TEXT("[token]");
				continue;
			}
			Out += Slice(Text, Start, Index);
		}
		return Out;
	}
}

// --- Public helpers ------------------------------------------------------------

namespace RavensightErrors
{
	FString Scrub(const FString& Text)
	{
		if (Text.IsEmpty())
		{
			return Text;
		}
		FString Out = ScrubUrls(Text);
		Out = ScrubTokens(Out);
		Out = ScrubEmails(Out);
		Out = ScrubHomes(Out);
		Out = ScrubIpv4(Out);
		Out = ScrubIpv6(Out);
		Out = ScrubLongRuns(Out);
		Out = ScrubGluedEmails(Out);
		Out = ScrubIpv6Mapped(Out);
		return ScrubUrlsLast(Out);
	}

	FString Template(const FString& Message)
	{
		// Quoted text first, so a number inside quotes does not survive as 0.
		FString Quoted;
		for (int32 Index = 0; Index < Message.Len(); ++Index)
		{
			const TCHAR C = Message[Index];
			if (Is(C, '"') || Is(C, '\''))
			{
				int32 Close = Index + 1;
				while (Close < Message.Len() && Message[Close] != C) ++Close;
				if (Close < Message.Len())
				{
					Quoted.AppendChar(C);
					Quoted.AppendChar(TEXT('*'));
					Quoted.AppendChar(C);
					Index = Close;
					continue;
				}
			}
			Quoted.AppendChar(C);
		}

		const FString NoUrls = ReplaceAll(Quoted, [&Quoted](int32 Start, FString& Out) -> int32
		{
			if (!IsAlpha(Quoted[Start]) || !WordStart(Quoted, Start)) return -1;
			int32 Index = Start + 1;
			while (Index < Quoted.Len() && (IsAlnum(Quoted[Index]) || Is(Quoted[Index], '+') || Is(Quoted[Index], '.') || Is(Quoted[Index], '-'))) ++Index;
			if (!At(Quoted, Index, "://", false)) return -1;
			Index += 3;
			while (Index < Quoted.Len() && !IsSpace(Quoted[Index])) ++Index;
			Out = TEXT("<url>");
			return Index;
		});

		// Runs of hex, dashes and digits: a UUID, a long hex run, or a number.
		FString Out;
		int32 Index = 0;
		while (Index < NoUrls.Len())
		{
			if (!IsHex(NoUrls[Index]))
			{
				if (IsDigit(NoUrls[Index]))
				{
					while (Index < NoUrls.Len() && IsDigit(NoUrls[Index])) ++Index;
					Out.AppendChar(TEXT('0'));
					continue;
				}
				Out.AppendChar(NoUrls[Index]);
				++Index;
				continue;
			}
			int32 End = Index;
			int32 Dashes = 0;
			while (End < NoUrls.Len() && (IsHex(NoUrls[End]) || Is(NoUrls[End], '-')))
			{
				Dashes += Is(NoUrls[End], '-') ? 1 : 0;
				++End;
			}
			const bool bBounded = End >= NoUrls.Len() || !IsAlnum(NoUrls[End]);
			const bool bDigit = HasDigit(NoUrls, Index, End);
			if (bBounded && bDigit && Dashes == 4 && End - Index >= 36)
			{
				Out += TEXT("<id>");
				Index = End;
				continue;
			}
			int32 HexEnd = Index;
			while (HexEnd < NoUrls.Len() && IsHex(NoUrls[HexEnd])) ++HexEnd;
			if (HexEnd - Index >= 8 && HasDigit(NoUrls, Index, HexEnd))
			{
				Out += TEXT("<hex>");
				Index = HexEnd;
				continue;
			}
			if (IsDigit(NoUrls[Index]))
			{
				while (Index < NoUrls.Len() && IsDigit(NoUrls[Index])) ++Index;
				Out.AppendChar(TEXT('0'));
				continue;
			}
			Out.AppendChar(NoUrls[Index]);
			++Index;
		}
		return Out;
	}

	FString FirstFrame(const FString& Stack)
	{
		int32 Start = 0;
		for (int32 Index = 0; Index <= Stack.Len(); ++Index)
		{
			if (Index < Stack.Len() && !Is(Stack[Index], '\n'))
			{
				continue;
			}
			const FString Line = Slice(Stack, Start, Index).TrimStartAndEnd();
			Start = Index + 1;
			if (Line.IsEmpty())
			{
				continue;
			}

			bool bSkip = false;
			static const char* const Skipped[] = { "FDebug::", "AssertionMacros", "StackWalk", "FOutputDevice", "Ravensight", "ravensight" };
			for (const char* Word : Skipped)
			{
				for (int32 Probe = 0; Probe < Line.Len() && !bSkip; ++Probe)
				{
					bSkip = At(Line, Probe, Word, false);
				}
			}
			if (!bSkip)
			{
				return Line;
			}
		}
		return FString();
	}

	FString Cut(const FString& Text, int32 Count)
	{
		return Text.Len() <= Count ? Text : Text.Left(Count);
	}

	FString ScrubField(const FString& Text, int32 Limit)
	{
		// Some scrub rules are quadratic on hostile input, so the text is cut
		// to four times the field's limit first, then to the limit.
		return Cut(Scrub(Cut(Text, Limit * 4)), Limit);
	}

	FString OneLine(const FString& Text)
	{
		FString Out;
		bool bSpace = false;
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			const TCHAR C = Text[Index];
			if (Is(C, '\r') || Is(C, '\n') || Is(C, '\t'))
			{
				if (!bSpace)
				{
					Out.AppendChar(TEXT(' '));
					bSpace = true;
				}
				continue;
			}
			bSpace = false;
			Out.AppendChar(C);
		}
		return Out.TrimStartAndEnd();
	}

	FString LevelWord(ERavensightLogLevel Level)
	{
		switch (Level)
		{
		case ERavensightLogLevel::Fatal: return TEXT("critical");
		case ERavensightLogLevel::Error: return TEXT("error");
		case ERavensightLogLevel::Warning: return TEXT("warning");
		case ERavensightLogLevel::Display:
		case ERavensightLogLevel::Log: return TEXT("info");
		default: return TEXT("debug");
		}
	}

	ERavensightLineAction ClassifyLine(ERavensightLogLevel Level, bool bTrailOn)
	{
		switch (Level)
		{
		case ERavensightLogLevel::Fatal:
		case ERavensightLogLevel::Error:
			return ERavensightLineAction::Capture;
		case ERavensightLogLevel::Warning:
		case ERavensightLogLevel::Display:
		case ERavensightLogLevel::Log:
			// With the trail off nothing below Error is kept, so a game that
			// logs every frame pays one comparison per line.
			return bTrailOn ? ERavensightLineAction::Trail : ERavensightLineAction::Ignore;
		default:
			return ERavensightLineAction::Ignore;
		}
	}

	FRavensightTypedEvent BuildEvent(const FRavensightCapturedError& Error, const FString& Trail)
	{
		FRavensightTypedEvent Event;
		Event.Name = EventName;
		Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_kind"), TEXT("error")));
		Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_severity"), Error.Severity.IsEmpty() ? FString(TEXT("error")) : Error.Severity));
		Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_message"), ScrubField(Error.Message, MessageChars)));
		Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_source"), Error.Source));

		const FString Stack = ScrubField(Error.Stack, StackChars);
		if (!Stack.IsEmpty())
		{
			Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_stack"), Stack));
		}
		const FString Type = ScrubField(Error.ErrorType, TypeChars);
		if (!Type.IsEmpty())
		{
			Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_error_type"), Type));
		}
		if (!Trail.IsEmpty())
		{
			Event.Props.Add(FRavensightProp::MakeString(TEXT("rs_trail"), Cut(Trail, TrailChars)));
		}
		return Event;
	}
}

// --- Trail ring ------------------------------------------------------------------

void FRavensightTrailRing::Add(double MsSinceStart, ERavensightLogLevel Level, const FString& Text)
{
	const int64 Ms = MsSinceStart > 0.0 ? static_cast<int64>(MsSinceStart) : 0;
	const FString Line = FString::Printf(TEXT("+%lld "), static_cast<long long>(Ms))
		+ RavensightErrors::LevelWord(Level) + TEXT(" ") + RavensightErrors::ScrubField(RavensightErrors::OneLine(RavensightErrors::Cut(Text, RavensightErrors::TrailLineChars * 4)), RavensightErrors::TrailLineChars);
	Lines.Add(RavensightErrors::Cut(Line, RavensightErrors::TrailLineChars));
	while (Lines.Num() > RavensightErrors::TrailLines)
	{
		Lines.RemoveAt(0);
	}
}

FString FRavensightTrailRing::Join() const
{
	int32 From = 0;
	for (;;)
	{
		int32 Size = 0;
		for (int32 Index = From; Index < Lines.Num(); ++Index)
		{
			Size += Lines[Index].Len() + (Index > From ? 1 : 0);
		}
		if (Size <= RavensightErrors::TrailChars || From >= Lines.Num())
		{
			break;
		}
		++From;
	}

	FString Out;
	for (int32 Index = From; Index < Lines.Num(); ++Index)
	{
		if (Index > From)
		{
			Out.AppendChar(TEXT('\n'));
		}
		Out += Lines[Index];
	}
	return Out;
}

// --- Limiter ---------------------------------------------------------------------

bool FRavensightErrorLimiter::HasRoom(double NowSeconds) const
{
	if (Captures >= RavensightErrors::MaxCaptures)
	{
		return false;
	}
	const double Start = bBucketStarted ? RefilledAt : NowSeconds;
	const double Rate = RavensightErrors::BucketSize / RavensightErrors::BucketSeconds;
	const double Refilled = FMath::Min(static_cast<double>(RavensightErrors::BucketSize), Tokens + FMath::Max(0.0, NowSeconds - Start) * Rate);
	return Refilled >= 1.0;
}

bool FRavensightErrorLimiter::TryAdmit(const FString& DedupeKey, double NowSeconds)
{
	if (!bBucketStarted)
	{
		bBucketStarted = true;
		RefilledAt = NowSeconds;
	}

	if (Captures >= RavensightErrors::MaxCaptures)
	{
		return false;
	}
	const int32 Seen = PerKey.FindRef(DedupeKey);
	if (Seen >= RavensightErrors::MaxPerKey)
	{
		return false;
	}

	const double Rate = RavensightErrors::BucketSize / RavensightErrors::BucketSeconds;
	const double Elapsed = FMath::Max(0.0, NowSeconds - RefilledAt);
	Tokens = FMath::Min(static_cast<double>(RavensightErrors::BucketSize), Tokens + Elapsed * Rate);
	RefilledAt = NowSeconds;
	if (Tokens < 1.0)
	{
		return false;
	}

	Tokens -= 1.0;
	++Captures;
	PerKey.Add(DedupeKey, Seen + 1);
	return true;
}

bool FRavensightErrorLimiter::TryClaimTrail()
{
	if (Trails >= RavensightErrors::MaxTrails)
	{
		return false;
	}
	++Trails;
	return true;
}

void FRavensightErrorLimiter::Reset(double NowSeconds)
{
	Captures = 0;
	Trails = 0;
	PerKey.Reset();
	Tokens = RavensightErrors::BucketSize;
	RefilledAt = NowSeconds;
	bBucketStarted = true;
}

// --- Pipeline --------------------------------------------------------------------

void FRavensightErrorPipeline::Start(double NowSeconds)
{
	StartedAt = NowSeconds;
	Limiter.Reset(NowSeconds);
}

FString FRavensightErrorPipeline::DedupeKey(const FRavensightCapturedError& Error)
{
	const FString Message = RavensightErrors::ScrubField(Error.Message, RavensightErrors::MessageChars);
	const FString Stack = RavensightErrors::ScrubField(Error.Stack, RavensightErrors::StackChars);
	return RavensightErrors::ScrubField(Error.ErrorType, RavensightErrors::TypeChars) + TEXT("|") + RavensightErrors::Template(Message) + TEXT("|") + RavensightErrors::FirstFrame(Stack);
}

TArray<FRavensightTypedEvent> FRavensightErrorPipeline::Answer(bool bEnabled, bool bTrail)
{
	TArray<FRavensightTypedEvent> Ready;
	CaptureAnswer = bEnabled ? ERavensightCaptureAnswer::On : ERavensightCaptureAnswer::Off;
	bTrailOn = bTrail;

	if (bEnabled)
	{
		for (const FHeld& Hold : Held)
		{
			const bool bAttach = bTrailOn && !Hold.Trail.IsEmpty() && Limiter.TryClaimTrail();
			Ready.Add(RavensightErrors::BuildEvent(Hold.Error, bAttach ? Hold.Trail : FString()));
		}
	}
	else
	{
		Ring.Reset();
	}
	Held.Reset();
	return Ready;
}

bool FRavensightErrorPipeline::OnLine(ERavensightLogLevel Level, const FString& Category, const FString& Text, double NowSeconds, FRavensightTypedEvent& Out)
{
	if (CaptureAnswer == ERavensightCaptureAnswer::Off)
	{
		return false;
	}

	const FString Body = Category.IsEmpty() ? Text : Category + TEXT(": ") + Text;
	const ERavensightLineAction Action = RavensightErrors::ClassifyLine(Level, IsTrailOn());
	if (Action == ERavensightLineAction::Ignore)
	{
		return false;
	}
	if (Action == ERavensightLineAction::Trail)
	{
		Ring.Add((NowSeconds - StartedAt) * 1000.0, Level, Body);
		return false;
	}

	FRavensightCapturedError Error;
	// A log line at Error is an error (contract version 7, Godot's mapping); Fatal is critical.
	Error.Severity = Level == ERavensightLogLevel::Fatal ? TEXT("critical") : TEXT("error");
	Error.Message = RavensightErrors::OneLine(Text);
	Error.Source = RavensightErrors::SourceLog;
	Error.ErrorType = Category;
	const bool bReady = OnCapture(Error, NowSeconds, Out);

	// After the capture, so the error's own line is not part of its trail.
	Ring.Add((NowSeconds - StartedAt) * 1000.0, Level, Body);
	return bReady;
}

bool FRavensightErrorPipeline::OnCapture(const FRavensightCapturedError& Error, double NowSeconds, FRavensightTypedEvent& Out)
{
	if (CaptureAnswer == ERavensightCaptureAnswer::Off)
	{
		return false;
	}
	if (CaptureAnswer == ERavensightCaptureAnswer::Unknown && Held.Num() >= RavensightErrors::MaxHeld)
	{
		return false;
	}
	// The cheap checks first: once the session cap or the bucket is spent,
	// nothing is scrubbed, templated or keyed.
	if (!Limiter.HasRoom(NowSeconds) || !Limiter.TryAdmit(DedupeKey(Error), NowSeconds))
	{
		return false;
	}

	if (CaptureAnswer == ERavensightCaptureAnswer::Unknown)
	{
		FHeld Hold;
		Hold.Error = Error;
		Hold.Trail = Ring.Join();
		Held.Add(Hold);
		return false;
	}

	const bool bAttach = bTrailOn && Ring.Num() > 0 && Limiter.TryClaimTrail();
	Out = RavensightErrors::BuildEvent(Error, bAttach ? Ring.Join() : FString());
	return true;
}

void FRavensightErrorPipeline::ResetForNewSession(double NowSeconds)
{
	Ring.Reset();
	Held.Reset();
	Start(NowSeconds);
}
