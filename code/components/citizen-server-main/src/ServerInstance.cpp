/*
 * This file is part of the Cfx project - https://cfx.re/
 *
 * See LICENSE in the root of the source tree for information
 * regarding licensing.
 */

#include "StdInc.h"
#include <ServerInstance.h>

#include <OptionParser.h>

#include <filesystem>

#include <ComponentLoader.h>

#include <CoreConsole.h>

#include <UvLoopManager.h>
#include <VFSManager.h>

#include <se/Security.h>

#ifdef _WIN32
#include <mmsystem.h>
#endif

#include <rapidjson/document.h>
#include <sstream>
#include <boost/algorithm/string/predicate.hpp>

static std::string TranslateConfJsonToCfg(const std::string& path, const std::vector<uint8_t>& data)
{
	std::string raw(reinterpret_cast<const char*>(data.data()), data.size());
	if (!boost::algorithm::iends_with(path, ".json"))
	{
		return raw + "\n";
	}

	rapidjson::Document doc;
	doc.Parse(raw.c_str(), raw.size());
	if (doc.HasParseError() || !doc.IsObject())
	{
		console::PrintWarning("cmd", "Failed to parse JSON config: %s\n", path.c_str());
		return "\n";
	}

	std::string bind = (doc.HasMember("bind") && doc["bind"].IsString()) ? doc["bind"].GetString() : "0.0.0.0";
	int port = (doc.HasMember("port") && doc["port"].IsInt()) ? doc["port"].GetInt() : 777;
	int maxplayers = (doc.HasMember("maxplayers") && doc["maxplayers"].IsInt()) ? doc["maxplayers"].GetInt() : 128;
	std::string name = (doc.HasMember("name") && doc["name"].IsString()) ? doc["name"].GetString() : "GhostMP";
	std::string gamemode = (doc.HasMember("gamemode") && doc["gamemode"].IsString()) ? doc["gamemode"].GetString() : "freeroam";
	std::string lang = (doc.HasMember("language") && doc["language"].IsString()) ? doc["language"].GetString() : "ru";
	int build = (doc.HasMember("enforceGameBuild") && doc["enforceGameBuild"].IsInt()) ? doc["enforceGameBuild"].GetInt() : 3258;
	bool announce = (doc.HasMember("announce") && doc["announce"].IsBool()) ? doc["announce"].GetBool() : true;

	std::ostringstream out;
	out << "endpoint_add_tcp \"" << bind << ":" << port << "\"\n";
	out << "endpoint_add_udp \"" << bind << ":" << port << "\"\n";
	out << "sv_maxclients " << maxplayers << "\n";
	out << "sv_hostname \"" << name << "\"\n";
	out << "sets sv_projectName \"" << name << "\"\n";
	out << "sets sv_projectDesc \"" << gamemode << "\"\n";
	out << "sets locale \"" << lang << "\"\n";
	out << "sv_enforceGameBuild " << build << "\n";
	out << "sv_lan true\n";
	if (!announce)
	{
		out << "sv_master1 \"\"\n";
	}
	if (doc.HasMember("stream-distance") && doc["stream-distance"].IsNumber())
	{
		out << "set ghostmp_streamDistance " << doc["stream-distance"].GetDouble() << "\n";
	}
	out << "ensure ghostmp-chat\n";
	out << "ensure ghostmp-base\n";

	std::error_code ec;
	if (std::filesystem::exists("packages", ec))
	{
		for (const auto& entry : std::filesystem::directory_iterator("packages", ec))
		{
			if (entry.is_directory(ec))
			{
				std::string pkgName = entry.path().filename().string();
				if (!pkgName.empty() && pkgName[0] != '[' && pkgName[0] != '.')
				{
					out << "ensure " << pkgName << "\n";
				}
			}
		}
	}
	if (std::filesystem::exists("resources/[dlcpacks]", ec))
	{
		for (const auto& entry : std::filesystem::directory_iterator("resources/[dlcpacks]", ec))
		{
			if (entry.is_directory(ec))
			{
				std::string dlcName = entry.path().filename().string();
				if (!dlcName.empty() && dlcName[0] != '.')
				{
					out << "ensure " << dlcName << "\n";
				}
			}
		}
	}
	if (doc.HasMember("packages") && doc["packages"].IsArray())
	{
		for (const auto& item : doc["packages"].GetArray())
		{
			if (item.IsString())
			{
				out << "ensure " << item.GetString() << "\n";
			}
		}
	}
	return out.str();
}

// a list of variables that *need* to be used with +set (to automatically pre-parse from a config script)
static std::set<std::string, console::IgnoreCaseLess> setList =
{
	"onesync",
	"onesync_enabled",
	"onesync_population",
	"netlib",
	"onesync_enableInfinity",
	"onesync_enableBeyond",
	"gamename",
	"sv_enforceGameBuild",
	"sv_licenseKey",
	"resources_useSystemChat",
};

namespace fx
{
	ServerInstance::ServerInstance()
		: m_shouldTerminate(false)
	{
		// increase timer resolution on Windows
#ifdef _WIN32
		timeBeginPeriod(1);
#endif

		// create a console context
		fwRefContainer<console::Context> consoleContext;
		console::CreateContext(console::GetDefaultContext(), &consoleContext);

		SetComponent(consoleContext);

		m_execCommand = AddCommand("exec", [=](const std::string& path) {
			fwRefContainer<vfs::Stream> stream = vfs::OpenRead(path);

			if (!stream.GetRef())
			{
				console::Printf("cmd", "No such config file: %s\n", path.c_str());
				return;
			}

			std::vector<uint8_t> data = stream->ReadToEnd();
			std::string cfgText = TranslateConfJsonToCfg(path, data);

			auto consoleCtx = GetComponent<console::Context>();

			consoleCtx->AddToBuffer(cfgText);
			consoleCtx->ExecuteBuffer();
		});

		auto quit = [this](const std::string& reason)
		{
			if (!reason.empty())
			{
				trace("-> Quitting: %s\n", reason);
				OnRequestQuit(reason);
			}
			else
			{
				OnRequestQuit("Quit command executed.");
			}

			m_shouldTerminate = true;
		};

		m_quitCommand_0 = AddCommand("quit", [quit]()
		{
			quit("Quit command executed.");
		});

		m_quitCommand_1 = AddCommand("quit", [quit](const std::string& reason)
		{
			quit(reason);
		});

		SetComponent(new fx::OptionParser());
	}

	bool ServerInstance::SetArguments(const std::string& arguments)
	{
		auto optionParser = GetComponent<OptionParser>();
		
		return optionParser->ParseArgumentString(arguments);
	}

	void ServerInstance::Run()
	{
		// initialize the server configuration
		{
			se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

			auto optionParser = GetComponent<OptionParser>();
			auto consoleCtx = GetComponent<console::Context>();

			for (const auto& set : optionParser->GetSetList())
			{
				// save this in the default context so V8ScriptRuntime can read this
				if (set.first == "txAdminServerMode" || set.first == "gamename")
				{
					console::GetDefaultContext()->ExecuteSingleCommandDirect(ProgramArguments{ "set", set.first, set.second });
				}

				consoleCtx->ExecuteSingleCommandDirect(ProgramArguments{ "set", set.first, set.second });
			}

			// run early exec so we can set convars
			{
				fwRefContainer<console::Context> execContext;
				console::CreateContext(nullptr, &execContext);

				auto consoleCtxRef = consoleCtx.GetRef();

				auto forwardArgs = [consoleCtxRef](const std::string& cmd, const ProgramArguments& args)
				{
					std::vector<std::string> argList(args.Count() + 1);
					argList[0] = cmd;

					int i = 1;
					for (const auto& arg : args.GetArguments())
					{
						argList[i] = arg;
						i++;
					}

					consoleCtxRef->ExecuteSingleCommandDirect(ProgramArguments{ argList });
					console::GetDefaultContext()->ExecuteSingleCommandDirect(ProgramArguments{ argList });
				};

				execContext->GetCommandManager()->FallbackEvent.Connect([consoleCtxRef, forwardArgs](const std::string& cmd, const ProgramArguments& args, const std::any& context)
				{
					if (consoleCtxRef->GetVariableManager()->FindEntryRaw(cmd))
					{
						forwardArgs(cmd, args);
					}
					else if (setList.find(cmd) != setList.end() && args.Count() >= 1)
					{
						forwardArgs("set", ProgramArguments{ cmd, args.Get(0) });
					}

					return false;
				});

				std::queue<std::string> execList;

				ConsoleCommand fakeExecCommand(execContext.GetRef(), "exec", [&execList](const std::string& path)
				{
					execList.push(path);
				});

				for (const auto& bit : optionParser->GetArguments())
				{
					if (bit.Count() > 0)
					{
						execContext->ExecuteSingleCommandDirect(bit);
					}
				}

				std::string autoJsonConf;
				if (execList.empty())
				{
					std::error_code ec;
					if (std::filesystem::exists("conf.json", ec))
					{
						autoJsonConf = "conf.json";
						execList.push(autoJsonConf);
					}
					else if (std::filesystem::exists("config.json", ec))
					{
						autoJsonConf = "config.json";
						execList.push(autoJsonConf);
					}
				}

				while (!execList.empty())
				{
					auto e = execList.front();
					execList.pop();

					fwRefContainer<vfs::Stream> stream = vfs::OpenRead(e);

					if (!stream.GetRef())
					{
						if (e[0] != '@')
						{
							console::Printf("cmd", "No such config file: %s\n", e);
						}

						continue;
					}

					std::vector<uint8_t> data = stream->ReadToEnd();
					std::string cfgText = TranslateConfJsonToCfg(e, data);

					execContext->AddToBuffer(cfgText);
					execContext->ExecuteBuffer();
				}

				execContext->GetVariableManager()->ForAllVariables([forwardArgs](const std::string& name, int flags, const std::shared_ptr<internal::ConsoleVariableEntryBase>& var)
				{
					if (!(flags & ConVar_ServerInfo))
					{
						forwardArgs("set", ProgramArguments{ name, var->GetValue() });
					}
				});
			}

			std::filesystem::path rootPath;
			try
			{
				rootPath = std::filesystem::canonical(".");

				m_rootPath = rootPath.u8string();
			}
			catch (std::exception&)
			{
			}

			// invoke target events
			OnServerCreate(this);

			Instance<net::UvLoopManager>::Get()->GetOrCreate("svMain")->EnqueueCallback([this, consoleCtx, optionParser]()
			{
				se::ScopedPrincipal principalScope(se::Principal{ "system.console" });

				// start standard resources
				if (console::GetDefaultContext()->GetVariableManager()->FindEntryRaw("txAdminServerMode"))
				{
					consoleCtx->ExecuteSingleCommandDirect(ProgramArguments{ "start", "monitor" });
				}

				// default forwarded commands to no-print
				consoleCtx->ExecuteSingleCommandDirect(ProgramArguments{ "con_addChannelFilter", "forward:*/*", "noprint" });

				// add system console access
				seGetCurrentContext()->AddAccessControlEntry(se::Principal{ "system.console" }, se::Object{ "webadmin" }, se::AccessType::Allow);
				seGetCurrentContext()->AddAccessControlEntry(se::Principal{ "resource.monitor" }, se::Object{ "command.quit" }, se::AccessType::Allow);

				consoleCtx->GetVariableManager()->ShouldSuppressReadOnlyWarning(true);

				bool hasExec = false;
				for (const auto& bit : optionParser->GetArguments())
				{
					if (bit.Count() > 0 && boost::iequals(bit.Get(0), "exec"))
					{
						hasExec = true;
					}
					consoleCtx->ExecuteSingleCommandDirect(bit);
				}

				if (!hasExec)
				{
					std::error_code ec;
					if (std::filesystem::exists("conf.json", ec))
					{
						consoleCtx->ExecuteSingleCommandDirect(ProgramArguments{ "exec", "conf.json" });
					}
					else if (std::filesystem::exists("config.json", ec))
					{
						consoleCtx->ExecuteSingleCommandDirect(ProgramArguments{ "exec", "config.json" });
					}
				}

				consoleCtx->GetVariableManager()->ShouldSuppressReadOnlyWarning(false);

				OnInitialConfiguration();
			});
		}

		// tasks should be running in background threads; we'll just wait until someone wants to get rid of us
		while (!m_shouldTerminate)
		{
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}
	}
}

class ServerMain
{
	virtual void Run(fwRefContainer<Component> component)
	{
		// run the server's main routine
		fwRefContainer<RunnableComponent> runnableServer = dynamic_cast<RunnableComponent*>(component.GetRef());

		if (runnableServer.GetRef() != nullptr)
		{
			runnableServer->Run();
		}
		else
		{
			trace("citizen:server:main component does not implement RunnableComponent. Exiting.\n");
		}
	}
};

static ServerMain g_main;

DECLARE_INSTANCE_TYPE(ServerMain);

static InitFunction initFunction([]()
{
	Instance<ServerMain>::Set(&g_main);
});
