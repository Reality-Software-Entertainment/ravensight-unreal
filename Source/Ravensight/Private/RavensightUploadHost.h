// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// The upload host check, version 1, for screenshot report uploads. The API
// answers POST /reports/:id/upload with a signed address; the subsystem sends
// the image there only when the address passes this check, and checks it
// before the request is created. Engine-free and header-only, like
// RavensightReportHash.h (whose SHA-256 it uses), so the spec runs every
// shared case in the editor and under Tools/host-check alike.
//
// The functions take a pointer and a length of any character type: TCHAR
// text from an FString in the engine, UTF-8 bytes in the host check. Every
// code unit is compared as an unsigned number, so anything outside printable
// ASCII is refused whatever the encoding.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "RavensightReportHash.h"

namespace RavensightUploadHost
{
	/** The longest address accepted, in characters. */
	inline constexpr std::size_t MaxLength = 8192;

	/** Ravensight's own files host. */
	inline const std::vector<std::string>& AllowedHosts()
	{
		static const std::vector<std::string> Hosts{"files.ravensight.io"};
		return Hosts;
	}

	/**
	 * The storage hosts the API signs for today, kept until our own files host
	 * is switched on; see the platform's files domain plan. Lower case hex
	 * SHA-256 of each host name, listed by digest only.
	 */
	inline const std::vector<std::string>& LegacyHostSha256()
	{
		static const std::vector<std::string> Digests{
			"122a74a5f5c4b2117d5164b9ee95b65acdcf84a07cd7f61f9c7866e77dce5d3b",
			"06c38eaa529f42579c9f1c736ab9dedcb576ed537a927fc107ba49db7ba6e5b6",
			"d6659f726f4a58691c4004f477056bc8ea49bbc3a2e5215b7fea69cb0224a649",
		};
		return Digests;
	}

	template <typename CharT>
	inline std::uint32_t CodeOf(CharT C)
	{
		return static_cast<std::uint32_t>(static_cast<std::make_unsigned_t<CharT>>(C));
	}

	/**
	 * The host of an address that passed steps 1 to 4, in ASCII lower case, or
	 * empty when step 6 refuses it. Host = the text after "https://" up to the
	 * first "/" or the end; only A-Z a-z 0-9 . - are allowed.
	 */
	template <typename CharT>
	inline std::string LowerHost(const CharT* Url, std::size_t Length)
	{
		std::string Host;
		for (std::size_t Index = 8; Index < Length; ++Index)
		{
			const std::uint32_t C = CodeOf(Url[Index]);
			if (C == '/') break;
			const bool bLower = C >= 'a' && C <= 'z';
			const bool bUpper = C >= 'A' && C <= 'Z';
			if (!bLower && !bUpper && !(C >= '0' && C <= '9') && C != '.' && C != '-') return std::string();
			Host.push_back(static_cast<char>(bUpper ? C - 'A' + 'a' : C));
		}
		return Host;
	}

	/**
	 * True when the address may receive an upload:
	 *   1. 1 to 8192 characters.
	 *   2. every character printable ASCII, 0x21 to 0x7E.
	 *   3. none of  @  \  #  anywhere.
	 *   4. starts with exactly "https://" (lower case).
	 *   5. host = the text after "https://" up to the first "/" or the end.
	 *   6. host not empty, only A-Z a-z 0-9 . -
	 *   7. h = host in ASCII lower case.
	 *   8. h is exactly one of Allowed, or the lower case hex SHA-256 of h's
	 *      bytes is one of Legacy.
	 */
	template <typename CharT>
	inline bool IsAllowed(const CharT* Url, std::size_t Length,
		const std::vector<std::string>& Allowed, const std::vector<std::string>& Legacy)
	{
		if (Url == nullptr || Length < 1 || Length > MaxLength) return false;
		for (std::size_t Index = 0; Index < Length; ++Index)
		{
			const std::uint32_t C = CodeOf(Url[Index]);
			if (C < 0x21 || C > 0x7E || C == '@' || C == '\\' || C == '#') return false;
		}
		static const char Scheme[] = "https://";
		if (Length < 8) return false;
		for (std::size_t Index = 0; Index < 8; ++Index)
		{
			if (CodeOf(Url[Index]) != static_cast<std::uint32_t>(Scheme[Index])) return false;
		}
		const std::string Host = LowerHost(Url, Length);
		if (Host.empty()) return false;
		for (const std::string& Name : Allowed)
		{
			if (Name == Host) return true;
		}
		if (Legacy.empty()) return false;
		const std::string Digest = RavensightReportHash::sha256_hex(Host);
		for (const std::string& Known : Legacy)
		{
			if (Known == Digest) return true;
		}
		return false;
	}

	/** The same check against the built-in lists. */
	template <typename CharT>
	inline bool IsAllowed(const CharT* Url, std::size_t Length)
	{
		return IsAllowed(Url, Length, AllowedHosts(), LegacyHostSha256());
	}

	/**
	 * True when the engine reports that a finished upload ended somewhere other
	 * than the address it was sent to, which means the HTTP module followed a
	 * redirect. Compares the host (ignoring case) and the path (an empty path
	 * is "/"); the query is ignored, since a module may re-encode it. An empty
	 * effective address is unknown and counts as not redirected.
	 */
	template <typename CharT>
	inline bool WasRedirected(const CharT* Sent, std::size_t SentLength, const CharT* Effective, std::size_t EffectiveLength)
	{
		if (Effective == nullptr || EffectiveLength == 0) return false;
		auto Target = [](const CharT* Url, std::size_t Length)
		{
			std::size_t End = 0;
			while (End < Length && CodeOf(Url[End]) != '?') ++End;
			std::size_t Start = 0;
			for (std::size_t Index = 0; Index + 2 < End; ++Index)
			{
				if (CodeOf(Url[Index]) == ':' && CodeOf(Url[Index + 1]) == '/' && CodeOf(Url[Index + 2]) == '/') { Start = Index + 3; break; }
			}
			std::u32string Out;
			bool bInHost = true;
			for (std::size_t Index = 0; Index < End; ++Index)
			{
				std::uint32_t C = CodeOf(Url[Index]);
				if (Index >= Start && C == '/') bInHost = false;
				if ((Index < Start || bInHost) && C >= 'A' && C <= 'Z') C = C - 'A' + 'a';
				Out.push_back(static_cast<char32_t>(C));
			}
			if (bInHost) Out.push_back(U'/');
			return Out;
		};
		return Target(Sent, SentLength) != Target(Effective, EffectiveLength);
	}
}
