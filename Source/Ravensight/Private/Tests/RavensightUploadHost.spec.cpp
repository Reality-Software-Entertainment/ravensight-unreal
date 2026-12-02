// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// The upload host check, version 1 (RavensightUploadHost.h), against the
// platform's shared cases (docs/files-domain/upload-host-vectors.json,
// generated into RavensightUploadHostVectors.inl), the length limit, the
// built-in lists and the redirect test the subsystem runs on a finished
// upload. Engine-free: runs in the host check too. The subsystem's own
// refusal (nothing sent, invalid_upload) and its handling of a redirect are
// covered in RavensightSubsystem.spec.cpp.

#include "Misc/AutomationTest.h"
#include "../RavensightUploadHost.h"

#include <string>
#include <vector>

#if WITH_DEV_AUTOMATION_TESTS

#include "RavensightUploadHostVectors.inl"

namespace RavensightUploadHostSpecHelpers
{
	bool Allowed(const std::string& Url, const std::vector<std::string>& Hosts, const std::vector<std::string>& Legacy)
	{
		return RavensightUploadHost::IsAllowed(Url.data(), Url.size(), Hosts, Legacy);
	}

	bool Allowed(const std::string& Url)
	{
		return RavensightUploadHost::IsAllowed(Url.data(), Url.size());
	}

	bool Redirected(const std::string& Sent, const std::string& Effective)
	{
		return RavensightUploadHost::WasRedirected(Sent.data(), Sent.size(), Effective.data(), Effective.size());
	}
}

BEGIN_DEFINE_SPEC(FRavensightUploadHostSpec, "Ravensight.UploadHost", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FRavensightUploadHostSpec)

void FRavensightUploadHostSpec::Define()
{
	using namespace RavensightUploadHostVectors;
	using namespace RavensightUploadHostSpecHelpers;

	Describe("the shared upload host vectors", [this]()
	{
		It("are version 1 with an 8192 character limit", [this]()
		{
			TestEqual(TEXT("version"), Version, 1);
			TestEqual(TEXT("max length"), static_cast<int32>(MaxLength), static_cast<int32>(RavensightUploadHost::MaxLength));
			TestTrue(TEXT("at least 40 cases"), UploadCases.size() >= 40);
		});

		It("gives every case its expected answer with the file's lists", [this]()
		{
			const std::vector<std::string> Legacy{TestLegacyHostSha256};
			for (const FUploadCase& Case : UploadCases)
			{
				TestTrue(Case.Name, Allowed(Case.Url, AllowedHosts, Legacy) == Case.bOk);
			}
		});

		It("refuses one character past the limit and accepts exactly the limit", [this]()
		{
			const std::string Prefix = "https://files.ravensight.io/";
			const std::string Exact = Prefix + std::string(MaxLength - Prefix.size(), 'a');
			TestEqual(TEXT("exact length"), static_cast<int32>(Exact.size()), static_cast<int32>(MaxLength));
			TestTrue(TEXT("exactly the limit"), Allowed(Exact));
			TestFalse(TEXT("one past the limit"), Allowed(Exact + "a"));
		});

		It("has built-in lists equal to the file's", [this]()
		{
			TestTrue(TEXT("allowed hosts"), RavensightUploadHost::AllowedHosts() == AllowedHosts);
			TestTrue(TEXT("legacy digests"), RavensightUploadHost::LegacyHostSha256() == LegacyHostSha256);
			TestTrue(TEXT("our host by default"), Allowed("https://files.ravensight.io/reports/"));
			TestFalse(TEXT("the test legacy host is not built in"), Allowed("https://" + TestLegacyHost + "/"));
		});

		It("hashes the lower case host with the report SHA-256", [this]()
		{
			TestTrue(TEXT("test digest"), RavensightReportHash::sha256_hex(TestLegacyHost) == TestLegacyHostSha256);
		});

		It("checks wide text code unit by code unit", [this]()
		{
			const std::u16string Ours = u"https://files.ravensight.io/reports/";
			const std::u16string LookAlike = u"https://fіles.ravensight.io/reports/";
			const std::u16string HighByte = u"https://files.ravensight.io/Ā";
			TestTrue(TEXT("ours"), RavensightUploadHost::IsAllowed(Ours.data(), Ours.size()));
			TestFalse(TEXT("look-alike"), RavensightUploadHost::IsAllowed(LookAlike.data(), LookAlike.size()));
			TestFalse(TEXT("a code unit whose low byte is printable"), RavensightUploadHost::IsAllowed(HighByte.data(), HighByte.size()));
		});
	});

	Describe("the redirect test on a finished upload", [this]()
	{
		It("is not a redirect when the address is unknown or the same", [this]()
		{
			const std::string Sent = "https://files.ravensight.io/reports/?X-Sig=a%2Fb";
			TestFalse(TEXT("unknown"), Redirected(Sent, ""));
			TestFalse(TEXT("same"), Redirected(Sent, Sent));
			TestFalse(TEXT("query re-encoded"), Redirected(Sent, "https://files.ravensight.io/reports/?X-Sig=a/b"));
			TestFalse(TEXT("host case"), Redirected(Sent, "https://FILES.ravensight.io/reports/"));
			TestFalse(TEXT("empty path"), Redirected("https://files.ravensight.io", "https://files.ravensight.io/"));
		});

		It("is a redirect when the host or the path changed", [this]()
		{
			const std::string Sent = "https://files.ravensight.io/reports/";
			TestTrue(TEXT("other host"), Redirected(Sent, "https://example.com/reports/"));
			TestTrue(TEXT("other path"), Redirected(Sent, "https://files.ravensight.io/elsewhere/"));
			TestTrue(TEXT("path case"), Redirected(Sent, "https://files.ravensight.io/Reports/"));
			TestTrue(TEXT("plain http"), Redirected(Sent, "http://files.ravensight.io/reports/"));
		});
	});
}

#endif
