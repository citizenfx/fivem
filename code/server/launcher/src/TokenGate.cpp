/*
 * GhostMP boot gate — see TokenGate.h. Deliberately self-contained: no
 * ComponentLoader, no fx:: event loop, just stdio + WinHTTP. It has to run
 * before any of that exists, since its whole job is to decide whether the
 * rest of the server is allowed to come up at all.
 */
#include "StdInc.h"
#include "TokenGate.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace fx
{
namespace
{
	// ─── ANSI color helpers ──────────────────────────────────────────────
	// Windows 10+ conhost understands VT100 SGR codes once
	// ENABLE_VIRTUAL_TERMINAL_PROCESSING is set; older consoles just show the
	// raw escape bytes, which is why this is best-effort, not load-bearing.
	constexpr const char* kReset = "\x1b[0m";
	constexpr const char* kCyan = "\x1b[36m";
	constexpr const char* kGreen = "\x1b[32m";
	constexpr const char* kYellow = "\x1b[33m";
	constexpr const char* kRed = "\x1b[31m";
	constexpr const char* kGrey = "\x1b[90m";
	constexpr const char* kBoldWhite = "\x1b[1;37m";

	void EnableAnsiConsole()
	{
#ifdef _WIN32
		HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
		if (out == INVALID_HANDLE_VALUE)
		{
			return;
		}

		DWORD mode = 0;
		if (!GetConsoleMode(out, &mode))
		{
			return;
		}

		SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif
	}

	std::string Timestamp()
	{
		auto now = std::chrono::system_clock::now();
		std::time_t t = std::chrono::system_clock::to_time_t(now);
		std::tm tmBuf{};
#ifdef _WIN32
		localtime_s(&tmBuf, &t);
#else
		localtime_r(&t, &tmBuf);
#endif
		char buf[16];
		std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmBuf);
		return buf;
	}

	void LogInfo(const std::string& msg)
	{
		fmt::printf("%s[%s]%s %s[ INFO ]%s %s\n", kGrey, Timestamp(), kReset, kCyan, kReset, msg);
	}

	void LogDone(const std::string& msg)
	{
		fmt::printf("%s[%s]%s %s[ OK   ]%s %s\n", kGrey, Timestamp(), kReset, kGreen, kReset, msg);
	}

	void LogWarn(const std::string& msg)
	{
		fmt::printf("%s[%s]%s %s[ WARN ]%s %s\n", kGrey, Timestamp(), kReset, kYellow, kReset, msg);
	}

	void LogFail(const std::string& msg)
	{
		fmt::printf("%s[%s]%s %s[ FAIL ]%s %s\n", kGrey, Timestamp(), kReset, kRed, kReset, msg);
	}

	// ─── Minimal flat-JSON field reader ──────────────────────────────────
	// conf.json is a flat key:value document (see ghostmp_server/conf.json) —
	// a full JSON parser is overkill for a cosmetic boot banner plus one
	// token lookup. This scans for "key" then reads the value that follows,
	// string or bare token (number/bool), and is intentionally narrow: it
	// has no business parsing arbitrary/nested JSON, only our own shape.
	std::string ReadJsonField(const std::string& json, const std::string& key)
	{
		std::string needle = "\"" + key + "\"";
		size_t pos = json.find(needle);
		if (pos == std::string::npos)
		{
			return {};
		}

		pos += needle.size();
		size_t colon = json.find(':', pos);
		if (colon == std::string::npos)
		{
			return {};
		}

		size_t valueStart = colon + 1;
		while (valueStart < json.size() && std::isspace(static_cast<unsigned char>(json[valueStart])))
		{
			valueStart++;
		}

		if (valueStart >= json.size())
		{
			return {};
		}

		if (json[valueStart] == '"')
		{
			size_t end = json.find('"', valueStart + 1);
			if (end == std::string::npos)
			{
				return {};
			}
			return json.substr(valueStart + 1, end - valueStart - 1);
		}

		size_t end = valueStart;
		while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n' && json[end] != '\r')
		{
			end++;
		}

		std::string raw = json.substr(valueStart, end - valueStart);
		// trim trailing whitespace
		while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back())))
		{
			raw.pop_back();
		}
		return raw;
	}

	std::string ReadFile(const std::string& path)
	{
		std::ifstream f(path, std::ios::binary);
		if (!f)
		{
			return {};
		}
		std::ostringstream ss;
		ss << f.rdbuf();
		return ss.str();
	}

	// Pulls a value out of server.cfg for a convar written as either
	// `set name "value"`, `sets name "value"` or `name "value"` /
	// `name value` — server.cfg has no single canonical quoting style.
	std::string ReadCfgField(const std::string& cfg, const std::string& convar)
	{
		size_t pos = cfg.find(convar);
		while (pos != std::string::npos)
		{
			// make sure this is a whole-token match, not a substring of a longer convar name
			bool boundaryBefore = (pos == 0) || std::isspace(static_cast<unsigned char>(cfg[pos - 1]));
			size_t afterPos = pos + convar.size();
			bool boundaryAfter = (afterPos >= cfg.size()) || std::isspace(static_cast<unsigned char>(cfg[afterPos]));

			if (boundaryBefore && boundaryAfter)
			{
				size_t valueStart = afterPos;
				while (valueStart < cfg.size() && (cfg[valueStart] == ' ' || cfg[valueStart] == '\t'))
				{
					valueStart++;
				}

				if (valueStart < cfg.size() && cfg[valueStart] == '"')
				{
					size_t end = cfg.find('"', valueStart + 1);
					if (end != std::string::npos)
					{
						return cfg.substr(valueStart + 1, end - valueStart - 1);
					}
				}
				else
				{
					size_t end = valueStart;
					while (end < cfg.size() && cfg[end] != '\n' && cfg[end] != '\r')
					{
						end++;
					}
					std::string raw = cfg.substr(valueStart, end - valueStart);
					while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back())))
					{
						raw.pop_back();
					}
					return raw;
				}
			}

			pos = cfg.find(convar, pos + convar.size());
		}

		return {};
	}

	struct BootConfig
	{
		std::string hostname = "GhostMP Server";
		std::string gamemode = "freeroam";
		int maxPlayers = 128;
		int streamDistance = 300;
		std::string address = "0.0.0.0:30120";
		bool monoEnabled = false;

		std::string token;
		std::string apiBase = "http://127.0.0.1:3000";
	};

	BootConfig LoadBootConfig()
	{
		BootConfig cfg;

		std::string confJson = ReadFile("conf.json");
		std::string serverCfg = ReadFile("server.cfg");
		std::string componentsJson = ReadFile("bin/components.json");
		if (componentsJson.empty())
		{
			componentsJson = ReadFile("components.json");
		}

		if (!confJson.empty())
		{
			if (auto v = ReadJsonField(confJson, "name"); !v.empty()) cfg.hostname = v;
			if (auto v = ReadJsonField(confJson, "gamemode"); !v.empty()) cfg.gamemode = v;
			if (auto v = ReadJsonField(confJson, "maxplayers"); !v.empty()) cfg.maxPlayers = std::atoi(v.c_str());
			if (auto v = ReadJsonField(confJson, "stream-distance"); !v.empty()) cfg.streamDistance = std::atoi(v.c_str());
			if (auto v = ReadJsonField(confJson, "bind"); !v.empty())
			{
				std::string port = ReadJsonField(confJson, "port");
				cfg.address = v + ":" + (port.empty() ? "777" : port);
			}
			if (auto v = ReadJsonField(confJson, "token"); !v.empty()) cfg.token = v;
			if (auto v = ReadJsonField(confJson, "token_api"); !v.empty()) cfg.apiBase = v;
		}

		if (!serverCfg.empty())
		{
			if (auto v = ReadCfgField(serverCfg, "sv_hostname"); !v.empty()) cfg.hostname = v;
			if (auto v = ReadCfgField(serverCfg, "sv_maxclients"); !v.empty()) cfg.maxPlayers = std::atoi(v.c_str());
			if (auto v = ReadCfgField(serverCfg, "ghostmp_token"); !v.empty()) cfg.token = v;
			if (auto v = ReadCfgField(serverCfg, "ghostmp_token_api"); !v.empty()) cfg.apiBase = v;
		}

		if (!componentsJson.empty())
		{
			cfg.monoEnabled = componentsJson.find("citizen:scripting:mono") != std::string::npos;
		}

		// CLI/env overrides win over file config — handy for one-off testing
		// without editing conf.json, and for CI.
		if (const char* envToken = std::getenv("GHOSTMP_TOKEN"); envToken && *envToken)
		{
			cfg.token = envToken;
		}
		if (const char* envApi = std::getenv("GHOSTMP_API_BASE"); envApi && *envApi)
		{
			cfg.apiBase = envApi;
		}

		return cfg;
	}

	void ApplyArgvOverrides(BootConfig& cfg, int argc, char* argv[])
	{
		const std::string tokenPrefix = "--token=";
		const std::string apiPrefix = "--token-api=";

		for (int i = 1; i < argc; i++)
		{
			std::string arg = argv[i];
			if (arg.rfind(tokenPrefix, 0) == 0)
			{
				cfg.token = arg.substr(tokenPrefix.size());
			}
			else if (arg.rfind(apiPrefix, 0) == 0)
			{
				cfg.apiBase = arg.substr(apiPrefix.size());
			}
		}
	}

	void PrintBanner(const BootConfig& cfg)
	{
		fmt::printf("\n%s[==================================================================]%s\n", kBoldWhite, kReset);
		fmt::printf("%s||%s\n", kBoldWhite, kReset);

		auto row = [](const char* label, const std::string& value)
		{
			fmt::printf("%s||%s     %s%-22s%s %s%s%s\n", kBoldWhite, kReset, kYellow, label, kReset, kBoldWhite, value, kReset);
		};

		row("Hostname", cfg.hostname);
		row("MaxPlayers", std::to_string(cfg.maxPlayers));
		row("Gamemode", cfg.gamemode);
		row("Streaming distance", std::to_string(cfg.streamDistance));
		row("Address", cfg.address);
		row("Scripting", "PrimJS");
		row("C#", cfg.monoEnabled ? "enabled" : "disabled");
		row("Encryption", "enabled");

		fmt::printf("%s||%s\n", kBoldWhite, kReset);
		fmt::printf("%s[==================================================================]%s\n\n", kBoldWhite, kReset);
	}

#ifdef _WIN32
	struct ParsedUrl
	{
		bool secure = false;
		std::wstring host;
		int port = 80;
		std::wstring path = L"/";
	};

	std::wstring ToWide(const std::string& s)
	{
		if (s.empty())
		{
			return {};
		}
		int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
		std::wstring out(len, 0);
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
		if (!out.empty() && out.back() == L'\0')
		{
			out.pop_back();
		}
		return out;
	}

	bool ParseUrl(const std::string& url, ParsedUrl& out)
	{
		std::string rest = url;
		if (rest.rfind("https://", 0) == 0)
		{
			out.secure = true;
			out.port = 443;
			rest = rest.substr(8);
		}
		else if (rest.rfind("http://", 0) == 0)
		{
			out.secure = false;
			out.port = 80;
			rest = rest.substr(7);
		}
		else
		{
			return false;
		}

		size_t slash = rest.find('/');
		std::string hostPort = (slash == std::string::npos) ? rest : rest.substr(0, slash);
		std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);

		size_t colon = hostPort.find(':');
		std::string host = (colon == std::string::npos) ? hostPort : hostPort.substr(0, colon);
		if (colon != std::string::npos)
		{
			out.port = std::atoi(hostPort.substr(colon + 1).c_str());
		}

		out.host = ToWide(host);
		out.path = ToWide(path);
		return !host.empty();
	}

	// Synchronous POST — this runs once, before any event loop exists, so
	// blocking here is correct, not a bug. Timeouts keep an unreachable API
	// from hanging boot forever; any failure mode (timeout, DNS, TLS, bad
	// response) is treated as "not valid" — fail closed, per the floor rule
	// that a server never starts without a confirmed-good token.
	bool PostValidateToken(const std::string& apiBase, const std::string& token, std::string& ownerOut)
	{
		ParsedUrl url;
		if (!ParseUrl(apiBase, url))
		{
			LogFail("GHOSTMP_API_BASE is not a valid http(s):// URL: " + apiBase);
			return false;
		}

		std::wstring fullPath = url.path;
		if (fullPath.back() != L'/')
		{
			fullPath += L'/';
		}
		fullPath += L"api/auth/validate";

		HINTERNET hSession = WinHttpOpen(L"GhostMP-Server/1.0",
			WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
			WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
		if (!hSession)
		{
			LogFail("WinHttpOpen failed — cannot reach the token API.");
			return false;
		}

		WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 5000);

		HINTERNET hConnect = WinHttpConnect(hSession, url.host.c_str(), static_cast<INTERNET_PORT>(url.port), 0);
		if (!hConnect)
		{
			WinHttpCloseHandle(hSession);
			LogFail("Could not connect to the token API host.");
			return false;
		}

		DWORD flags = url.secure ? WINHTTP_FLAG_SECURE : 0;
		HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", fullPath.c_str(),
			nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
		if (!hRequest)
		{
			WinHttpCloseHandle(hConnect);
			WinHttpCloseHandle(hSession);
			LogFail("Could not build the token validation request.");
			return false;
		}

		std::string body = "{\"token\":\"" + token + "\"}";
		std::wstring headers = L"Content-Type: application/json\r\n";

		BOOL sent = WinHttpSendRequest(hRequest,
			headers.c_str(), static_cast<DWORD>(headers.size()),
			const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
			static_cast<DWORD>(body.size()), 0);

		bool ok = false;
		if (sent && WinHttpReceiveResponse(hRequest, nullptr))
		{
			std::string response;
			DWORD avail = 0;
			while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
			{
				std::string chunk(avail, 0);
				DWORD read = 0;
				if (!WinHttpReadData(hRequest, chunk.data(), avail, &read))
				{
					break;
				}
				chunk.resize(read);
				response += chunk;
			}

			// Our cabinet's /api/auth/validate contract is fixed and narrow
			// (see website/cabinet.go validateToken): {"valid":true,"owner":"..."}
			// or {"valid":false}. A substring check against that exact shape
			// is deliberate, not a shortcut — this endpoint is ours end to end.
			if (response.find("\"valid\":true") != std::string::npos)
			{
				ok = true;
				ownerOut = ReadJsonField(response, "owner");
			}
		}

		WinHttpCloseHandle(hRequest);
		WinHttpCloseHandle(hConnect);
		WinHttpCloseHandle(hSession);

		return ok;
	}
#else
	bool PostValidateToken(const std::string&, const std::string&, std::string&)
	{
		// No WinHTTP off Windows; this launcher project currently only ships
		// a Windows build (see ghostmp_server/bin/*.dll), so a non-Windows
		// boot gate has no transport to validate against yet. Fail closed
		// rather than silently skip the check.
		return false;
	}
#endif
} // namespace

bool RunGhostBootSequence(int argc, char* argv[])
{
	EnableAnsiConsole();

	LogInfo("Starting GhostMP server...");

	BootConfig cfg = LoadBootConfig();
	ApplyArgvOverrides(cfg, argc, argv);

	PrintBanner(cfg);

	LogInfo("Validating server token...");

	if (cfg.token.empty())
	{
		LogFail("No server token configured.");
		fmt::printf("\n%sA GhostMP server will not start without a valid personal token.%s\n", kRed, kReset);
		fmt::printf("Get yours from the cabinet, then set it in %sconf.json%s (\"token\": \"...\")\n", kBoldWhite, kReset);
		fmt::printf("or %sserver.cfg%s (ghostmp_token \"...\"), or pass %s--token=...%s on the command line.\n\n", kBoldWhite, kReset, kBoldWhite, kReset);
		return false;
	}

	std::string owner;
	if (!PostValidateToken(cfg.apiBase, cfg.token, owner))
	{
		LogFail("Server token rejected by " + cfg.apiBase);
		fmt::printf("\n%sThe token is invalid, revoked, or the cabinet could not be reached.%s\n", kRed, kReset);
		fmt::printf("Re-check it in the cabinet (API section) and in your config, then restart.\n\n");
		return false;
	}

	LogDone("Token accepted" + (owner.empty() ? std::string(".") : (" — owner: " + owner)));
	return true;
}

} // namespace fx
