// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// HOST CHECK ONLY. Runs RavensightPlaytestCore.h (the pause hook's engine free
// core) against the shared vectors in
// Source/Ravensight/Private/Tests/Fixtures/pause-hook-vectors.json, a byte for
// byte copy of the platform's docs/playtest/pause-hook-vectors.json, plus the
// handshake and its refusals through the line protocol. Not an Unreal build.
#include "../../Source/Ravensight/Private/RavensightPlaytestCore.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace RavensightPlaytest;

static int Checks = 0, Failures = 0;
static void Check(bool Ok, const std::string& What)
{
	++Checks;
	if (!Ok) { ++Failures; std::cout << "FAIL: " << What << "\n"; }
}

static bool Same(const Json& A, const Json& B)
{
	if (A.K == Json::Kind::Number && B.K == Json::Kind::Number) return std::fabs(A.N - B.N) < 0.001;
	return WriteJson(A) == WriteJson(B);
}

static void Subset(const Json& Actual, const Json& Expected, const std::string& Label)
{
	for (const auto& Kv : Expected.O)
	{
		const Json* V = Actual.Get(Kv.first);
		Check(V && Same(*V, Kv.second), Label + ": " + Kv.first);
	}
}

// --- The 3D view (contract section 9, vectors view3d) ---------------------------

// Numbers within 0.001, objects with exactly the same keys, everything else equal.
static bool Near(const Json& A, const Json& E)
{
	if (E.K == Json::Kind::Number) return A.K == Json::Kind::Number && std::fabs(A.N - E.N) < 0.001;
	if (E.K == Json::Kind::Array)
	{
		if (A.K != Json::Kind::Array || A.A.size() != E.A.size()) return false;
		for (std::size_t I = 0; I < E.A.size(); ++I) if (!Near(A.A[I], E.A[I])) return false;
		return true;
	}
	if (E.K == Json::Kind::Object)
	{
		if (A.K != Json::Kind::Object || A.O.size() != E.O.size()) return false;
		for (const auto& Kv : E.O) { const Json* V = A.Get(Kv.first); if (!V || !Near(*V, Kv.second)) return false; }
		return true;
	}
	return WriteJson(A) == WriteJson(E);
}

static std::vector<double> VecOf(const Json* J)
{
	std::vector<double> Out;
	if (!J || J->K != Json::Kind::Array) return Out;
	for (const Json& N : J->A)
	{
		if (N.K == Json::Kind::String) Out.push_back(N.S == "NaN" ? std::nan("") : N.S == "Infinity" ? HUGE_VAL : -HUGE_VAL);
		else Out.push_back(N.N);
	}
	return Out;
}

static bool FlagOf(const Json& O, const char* Key) { const Json* J = O.Get(Key); return J && J->K == Json::Kind::Bool && J->B; }

// A vectors view (the wire's keys) as the core's view; nullopt without a camera.
static std::optional<View3d> ViewOf(const Json& O)
{
	const Json* C = O.Get("camera");
	if (!C || !C->IsObj()) return std::nullopt;
	View3d V;
	V.CameraPosition = VecOf(C->Get("position"));
	V.CameraForward = VecOf(C->Get("forward"));
	V.CameraUp = VecOf(C->Get("up"));
	V.Obstructed = FlagOf(*C, "obstructed");
	if (const Json* By = C->Get("obstructed_by")) V.ObstructedBy = By->S;
	if (const Json* P = O.Get("player"); P && P->IsObj())
	{
		V.HasPlayer = true;
		if (const Json* N = P->Get("name")) V.PlayerName = N->S;
		V.PlayerPosition = VecOf(P->Get("position"));
		V.PlayerVelocity = VecOf(P->Get("velocity"));
		V.Grounded = FlagOf(*P, "grounded");
		V.AgainstWall = FlagOf(*P, "against_wall");
	}
	if (const Json* W = O.Get("world"); W && W->IsObj())
	{
		V.HasWorld = true;
		V.WorldMin = VecOf(W->Get("min"));
		V.WorldMax = VecOf(W->Get("max"));
	}
	V.GamePaused = FlagOf(O, "game_paused");
	return V;
}

static void View3dVectors(const Json& S)
{
	const Json* L = S.Get("limits");
	Check(std::size_t(L->Get("max_bytes")->N) == View3dMaxBytes && std::size_t(L->Get("max_name_chars")->N) == View3dMaxNameChars
		&& L->Get("max_abs")->N == View3dMaxAbs && L->Get("min_direction_length")->N == View3dMinDirection, "view3d limits");
	int Encoded = 0;
	for (const Json& C : S.Get("encode")->A)
	{
		auto Got = EncodeView3d(ViewOf(*C.Get("view")));
		const Json& Want = *C.Get("expect");
		Check(Want.K == Json::Kind::Null ? !Got : (Got && Near(*Got, Want)), "view3d encode " + C.Get("name")->S + (Got ? " got " + WriteJson(*Got) : " got null"));
		++Encoded;
	}
	Check(Encoded >= 20, "view3d encode rows");
	int Rows = 0;
	for (const Json& C : S.Get("hello")->A)
	{
		if (!C.Get("engine_clock")->B) continue; // Unreal always has an engine clock
		++Rows;
		HelloModeInfo M = WithView3d(HelloMode(true, C.Get("handler")->B, false), C.Get("view3d")->B);
		Json Caps = Json::Arr();
		for (const std::string& Cap : M.Capabilities) Caps.A.push_back(Json::Str(Cap));
		Check(WriteJson(Caps) == WriteJson(*C.Get("expect")->Get("capabilities")), "view3d hello " + C.Get("name")->S);
	}
	Check(Rows == 3, "three engine clock view3d hello rows");
	Check(WithView3d(HelloMode(false, false, false), true).Capabilities.empty(), "a none hello never offers the view");
	for (const Json& C : S.Get("requests")->A)
	{
		const std::string Name = "view3d request " + C.Get("name")->S;
		const std::string Provider = C.Get("provider")->S;
		TimeCore Core;
		const Json Raw = C.Has("view") ? *C.Get("view") : Json();
		// "throws": exceptions are off in the engine, so a failing provider returns nullopt.
		if (Provider == "view") Core.ViewProvider = [Raw]() { return ViewOf(Raw); };
		else if (Provider == "no_view" || Provider == "throws") Core.ViewProvider = []() { return std::optional<View3d>(); };
		if (C.Get("start")->S == "paused") Core.Handle(*ParseJson("{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":\"pause\"}"));
		auto A = Core.Handle(*C.Get("request"));
		const Json* E = C.Get("expect");
		if (E->Has("error"))
		{
			Check(A && A->Has("error") && Same(*A->Get("error")->Get("code"), *E->Get("error")), Name + " error");
			Check(Core.Paused == E->Get("after")->Get("paused")->B, Name + " after");
			continue;
		}
		const Json* R = A ? A->Get("result") : nullptr;
		Check(R != nullptr, Name + " result");
		if (!R) continue;
		Subset(*R, *E->Get("result"), Name);
		if (E->Has("no_view3d")) Check(!R->Has("view3d"), Name + " has no view3d");
		else Check(R->Has("view3d") && Near(*R->Get("view3d"), *E->Get("view3d")), Name + " view3d");
	}
	for (const Json& C : S.Get("unreal_axes")->A)
	{
		const Json* U = C.Get("ue");
		std::vector<double> Got = UnrealToContract(U->A[0].N, U->A[1].N, U->A[2].N, C.Get("direction")->B);
		Json G = Json::Arr();
		for (double N : Got) G.A.push_back(Json::Num(N));
		Check(Near(G, *C.Get("expect")), "view3d unreal axes " + C.Get("name")->S);
	}
	Check(CleanName("\xF0\x9F\x98\x80\x01x") == "\xF0\x9F\x98\x80x", "a name keeps a four byte character and loses a control character");
	Check(CleanName(std::string(200, 'W')).size() == 64, "a name is cut to 64 characters");
}

int main(int Argc, char** Argv)
{
	std::string Path = Argc > 1 ? Argv[1] : "Source/Ravensight/Private/Tests/Fixtures/pause-hook-vectors.json";
	std::ifstream In(Path, std::ios::binary);
	std::stringstream Ss;
	Ss << In.rdbuf();
	auto Doc = ParseJson(Ss.str());
	if (!Doc) { std::cout << "FAIL: cannot read " << Path << "\n"; return 1; }
	const Json& V = *Doc;

	for (const Json& C : V.Get("control_strings")->A)
	{
		int Port = 0;
		std::string Nonce;
		bool Ok = ParseControl(C.Get("value")->S, Port, Nonce);
		Check(Ok == C.Get("valid")->B, "control " + C.Get("value")->S);
		if (Ok) Check(Port == int(C.Get("port")->N) && Nonce == C.Get("nonce")->S, "control parts " + C.Get("value")->S);
	}
	for (const Json& C : V.Get("activation")->A)
	{
		const Json* Env = C.Get("env");
		auto Read = [Env](const char* Name) { const Json* E = Env->Get(Name); return E ? E->S : std::string(); };
		Check(ShouldActivate(Read, C.Get("platform")->S, C.Get("switched_off")->B) == C.Get("active")->B, "activation " + C.Get("name")->S);
	}
	for (const Json& C : V.Get("requests")->A)
	{
		const std::string Name = C.Get("name")->S;
		TimeCore Core;
		if (C.Get("start")->S == "paused") Core.Handle(*ParseJson("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"pause\"}"));
		auto A = Core.Handle(*C.Get("request"));
		const Json* E = C.Get("expect");
		if (E->Has("error"))
		{
			Check(A && A->Has("error") && Same(*A->Get("error")->Get("code"), *E->Get("error")), Name + " error");
			Subset(Core.State(), *E->Get("after"), Name);
		}
		else
		{
			Check(A && A->Has("result"), Name + " result");
			if (A && A->Has("result")) Subset(*A->Get("result"), *E->Get("result"), Name);
		}
	}
	for (const Json& S : V.Get("sessions")->A)
	{
		// "handler": true runs with a recording game handler that accepts
		// until a handler_refuses step says otherwise.
		bool Refuses = false;
		std::optional<double> LastAsked;
		const Json* Hooked = S.Get("handler");
		TimeCore Core = (Hooked && Hooked->B) ? TimeCore(1.0, [&Refuses, &LastAsked](double Scale) { LastAsked = Scale; return !Refuses; }) : TimeCore();
		std::vector<Json> Held;
		for (const Json& Step : S.Get("steps")->A)
		{
			const std::string Label = S.Get("name")->S + ": " + WriteJson(Step);
			if (Step.Has("handler_refuses")) Refuses = Step.Get("handler_refuses")->B;
			else if (Step.Has("expect_handler_scale")) Check(LastAsked && std::fabs(*LastAsked - Step.Get("expect_handler_scale")->N) < 1e-9, Label);
			else if (Step.Has("frame"))
			{
				const Json* F = Step.Get("frame");
				Core.Frame(F->Get("real_ms")->N, F->Has("scaled_ms") ? F->Get("scaled_ms")->N : -1.0);
				for (Json& M : Core.Take()) Held.push_back(M);
			}
			else if (Step.Has("request"))
			{
				auto A = Core.Handle(*Step.Get("request"));
				if (Step.Get("expect")->K == Json::Kind::String) Check(!A, Label);
				else if (Step.Get("expect")->Has("error")) Check(A && A->Has("error") && Same(*A->Get("error")->Get("code"), *Step.Get("expect")->Get("error")), Label);
				else { Check(A && A->Has("result"), Label); if (A && A->Has("result")) Subset(*A->Get("result"), *Step.Get("expect")->Get("result"), Label); }
			}
			else if (Step.Has("expect_state")) Subset(Core.State(), *Step.Get("expect_state"), Label);
			else if (Step.Has("expect_no_answer")) Check(Held.empty(), Label);
			else if (Step.Has("expect_answer") || Step.Has("expect_notification"))
			{
				bool Answer = Step.Has("expect_answer");
				const Json* W = Step.Get(Answer ? "expect_answer" : "expect_notification");
				bool Found = false;
				for (std::size_t I = 0; I < Held.size() && !Found; ++I)
				{
					bool Match = Answer ? (Held[I].Has("id") && Same(*Held[I].Get("id"), *W->Get("id"))) : (Held[I].Has("method") && Held[I].Get("method")->S == W->Get("method")->S);
					if (!Match) continue;
					Subset(*Held[I].Get(Answer ? "result" : "params"), *W->Get(Answer ? "result" : "params"), Label);
					Held.erase(Held.begin() + long(I));
					Found = true;
				}
				Check(Found, Label);
			}
			else if (Step.Has("disconnect")) Core.DisconnectRunner();
			else if (Step.Has("expect_engine_scale")) Check(std::fabs(Core.EngineScale() - Step.Get("expect_engine_scale")->N) < 1e-9, Label);
			else Check(false, "unknown step " + Label);
		}
	}

	// The hello's mode: the engine clock rows (Unreal always has one).
	{
		int Rows = 0;
		for (const Json& C : V.Get("hello_modes")->Get("cases")->A)
		{
			if (!C.Get("engine_clock")->B) continue;
			++Rows;
			HelloModeInfo M = HelloMode(true, C.Get("handler")->B, C.Get("unscaled_time_stops")->B);
			const Json* E = C.Get("expect");
			Json Caps = Json::Arr();
			for (const std::string& Cap : M.Capabilities) Caps.A.push_back(Json::Str(Cap));
			Check(M.PauseMode == E->Get("pause_mode")->S && M.UnscaledTime == E->Get("unscaled_time")->S && WriteJson(Caps) == WriteJson(*E->Get("capabilities")), "hello mode " + C.Get("name")->S);
		}
		Check(Rows == 3, "three engine clock hello rows");
		// Every row through the pure function, so the "none" rule is held too.
		for (const Json& C : V.Get("hello_modes")->Get("cases")->A)
		{
			HelloModeInfo M = HelloMode(C.Get("engine_clock")->B, C.Get("handler")->B, C.Get("unscaled_time_stops")->B);
			Check(M.PauseMode == C.Get("expect")->Get("pause_mode")->S && M.UnscaledTime == C.Get("expect")->Get("unscaled_time")->S && M.Capabilities.size() == C.Get("expect")->Get("capabilities")->A.size(), "hello mode (any clock) " + C.Get("name")->S);
		}
	}

	// Handshake vectors.
	const Json* Hs = V.Get("handshake");
	for (const Json& P : Hs->Get("proofs")->A)
		Check(Proof(P.Get("nonce")->S, P.Get("label")->S, P.Get("challenge")->S) == P.Get("proof")->S, "proof " + P.Get("label")->S);
	const Json* G = Hs->Get("game");
	const std::string Nonce = G->Get("nonce")->S, Gc = G->Get("game_challenge")->S;
	Check(VerifyRunnerAnswer(*G->Get("accept")->Get("answer"), Nonce, Gc) == G->Get("accept")->Get("game_proof")->S, "the valid answer is accepted");
	std::vector<std::string> Refused;
	for (const Json& R : G->Get("rejects")->A)
	{
		Refused.push_back(R.Get("line")->S);
		auto M = ParseJson(R.Get("line")->S);
		Check(!M || VerifyRunnerAnswer(*M, Nonce, Gc).empty(), "refused " + R.Get("name")->S);
	}

	// The line protocol: a full session, then every refused answer, each
	// followed by a pause that must not be obeyed.
	{
		std::vector<std::string> Sent;
		double Engine = 1.0;
		auto Core = std::make_shared<TimeCore>(1.0, [&Engine](double S) { Engine = S; return true; });
		Channel Ch(Nonce, "run_1", Gc, Core, [&Sent](const std::string& L) { Sent.push_back(L); });
		Ch.SayHello("unreal", "test", "host", HelloMode(true, false, false));
		auto Hello = ParseJson(Sent.back().substr(0, Sent.back().size() - 1));
		Check(Hello && !Hello->Get("params")->Has("nonce") && Sent.back().find(Nonce) == std::string::npos, "the hello never carries the nonce");
		Ch.Receive(WriteJson(*G->Get("accept")->Get("answer")) + "\n");
		Check(Ch.Authenticated && Sent.back().find(G->Get("accept")->Get("game_proof")->S) != std::string::npos, "the game sends its proof and trusts the runner");
		Ch.Receive("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"pause\"}\n");
		Ch.Tick(16, 16);
		Check(Engine == 0.0 && Core->Paused, "an authenticated pause is obeyed");
		Ch.Receive("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"advance\",\"params\":{\"ms\":50}}\n");
		for (int I = 0; I < 5; ++I) Ch.Tick(20, 20 * Engine);
		Check(Engine == 0.0 && Core->ClockMs >= 50.0, "advance runs game time and pauses");
		Ch.Receive("\xff\xfe\n");
		Check(Ch.Closed && Engine == 1.0, "garbage after the handshake closes and resumes");
	}
	{
		// A game handler that refuses the watchdog's resume, through the line
		// protocol: the pause still ends and the runner hears handler_refused.
		std::vector<std::string> Sent;
		std::vector<double> Asked;
		bool Refuse = false;
		auto Core = std::make_shared<TimeCore>(1.0, [&](double S) { Asked.push_back(S); return !Refuse; });
		Channel Ch(Nonce, "run_1", Gc, Core, [&Sent](const std::string& L) { Sent.push_back(L); });
		Ch.SayHello("unreal", "test", "host", HelloMode(true, true, false));
		Check(Sent.back().find("\"pause_mode\":\"callback\"") != std::string::npos, "a handler says callback");
		Ch.Receive(WriteJson(*G->Get("accept")->Get("answer")) + "\n");
		Ch.Receive("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"pause\",\"params\":{\"timeout_ms\":1000}}\n");
		Ch.Tick(16);
		Refuse = true;
		for (int I = 0; I < 70; ++I) Ch.Tick(16);
		auto Note = ParseJson(Sent.back().substr(0, Sent.back().size() - 1));
		Check(Note && Note->Has("method") && Note->Get("method")->S == "auto_resumed" && Note->Get("params")->Get("handler_refused")->B, "the watchdog resumes and says the handler refused");
		Check(Asked.size() == 2 && Asked[0] == 0.0 && Asked[1] == 1.0 && !Core->Paused && Core->EngineScale() == 1.0, "asked once, and the state runs again");
		Refuse = false;
		Ch.Receive("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"pause\"}\n");
		Ch.Tick(16);
		Check(Asked.size() == 3 && Asked[2] == 0.0 && Core->Paused, "the next pause asks the handler again");
		Refuse = true;
		Ch.Close();
		Check(Asked.back() == 1.0 && !Core->Paused, "a lost runner resumes whatever the handler says");
	}
	Refused.push_back("{\"jsonrpc\":\"2.0\",\"id\":0,\"result\":{\"ok\":true,\"protocol\":1}}");
	for (const std::string& Line : Refused)
	{
		double Engine = 1.0;
		auto Core = std::make_shared<TimeCore>(1.0, [&Engine](double S) { Engine = S; return true; });
		Channel Ch(Nonce, "run_1", Gc, Core, [](const std::string&) {});
		Ch.SayHello("unreal", "test", "host", HelloMode(true, false, false));
		Ch.Receive(Line + "\n{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"pause\"}\n");
		Ch.Tick(16, 16);
		Check(Ch.Closed && !Ch.Authenticated && Engine == 1.0 && !Core->Paused, "refused live and nothing obeyed: " + Line.substr(0, 60));
	}
	{
		// A replay of the game's own challenge as the runner's, with a valid proof.
		Json A = *G->Get("accept")->Get("answer");
		A["result"]["runner_challenge"] = Json::Str(Gc);
		Check(VerifyRunnerAnswer(A, Nonce, Gc).empty(), "a replayed challenge is refused");
		Check(NewChallenge() != NewChallenge() && IsHex64(NewChallenge()), "challenges are fresh 64 hex");
		std::array<std::uint8_t, 32> Bytes{};
		for (std::size_t I = 0; I < Bytes.size(); ++I) Bytes[I] = static_cast<std::uint8_t>(I * 8 + 7);
		Check(ChallengeFromBytes(Bytes) == "070f171f272f373f474f575f676f777f878f979fa7afb7bfc7cfd7dfe7eff7ff", "the engine's bytes become lower case hex");
		Json Bad = Json::Str(std::string(64, 'A'));
		Check(!SameHex(&Bad, std::string(64, 'A')), "same_hex checks the shape first");
	}

	View3dVectors(*V.Get("view3d"));

	std::cout << "pause hook: " << Checks << " checks, " << Failures << " failed (host check, not an Unreal build)\n";
	return Failures == 0 ? 0 : 1;
}
