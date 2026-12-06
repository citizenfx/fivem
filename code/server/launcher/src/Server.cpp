/*
 * This file is part of the Cfx project - https://cfx.re/
 *
 * See LICENSE in the root of the source tree for information
 * regarding licensing.
 */

#include "StdInc.h"

#include <ComponentLoader.h>
#include <Server.h>
#include <TokenGate.h>

#include <cfx_version.h>

#ifdef _WIN32
void InitializeMiniDumpOverride();
#endif

class ServerMain
{
public:
	virtual void Run(fwRefContainer<Component> component) = 0;
};

DECLARE_INSTANCE_TYPE(ServerMain);

#include <sstream>
#include <filesystem>

#include <boost/algorithm/string/replace.hpp>

namespace fx
{
	void Server::Start(int argc, char* argv[])
	{
		ComponentLoader* loader = ComponentLoader::GetInstance();

#ifdef _WIN32
		InitializeMiniDumpOverride();
#endif

		loader->Initialize();

		// combine argv to a separate command list
		std::stringstream args;
	
		for (int i = 1; i < argc; i++)
		{
			std::string arg = argv[i];
			boost::algorithm::replace_all(arg, "\\", "\\\\");

			args << "\"" << arg << "\" ";
		}

		std::string argStr = args.str();
		bool isFxdkMode = false;

		// get the right component
		auto compName = "citizen:server:main";

		if (argStr.find("\"+exec\" ") == std::string::npos)
		{
			std::error_code ec;
			if (std::filesystem::exists("conf.json", ec) || std::filesystem::exists("config.json", ec) || std::filesystem::exists("server.cfg", ec))
			{
				compName = "citizen:server:main";
			}
			else
			{
				compName = "citizen:server:monitor";
			}
		}

		if ((argStr.find("\"--version\"") != std::string::npos &&
			argStr.find("\"--start-node\"") == std::string::npos) ||
			argStr.find("\"-V\"") != std::string::npos)
		{
			fmt::printf("GhostMP Server %s\n", GIT_DESCRIPTION);
			fmt::printf("Build date: %s\n", __DATE__);
			return;
		}

		if ((argStr.find("\"--help\"") != std::string::npos &&
			argStr.find("\"--start-node\"") == std::string::npos) ||
			argStr.find("\"-?\"") != std::string::npos)
		{
			fmt::printf("Usage:\n\n\t%s [conf.json | +exec server.cfg]\n", argv[0]);
			return;
		}

#ifdef _WIN32
		if (argStr.find("-fxdk") != std::string::npos)
		{
			isFxdkMode = true;
			compName = "citizen:server:fxdk";
		}
#endif

		// Boot gate: banner + personal-token validation against the GhostMP
		// cabinet. Runs before any component loads — an invalid/missing token
		// means the process exits here, nothing else ever spins up. fxdk
		// (the in-editor dev server) is exempt: it's a local dev tool, not a
		// server someone could point players at.
		if (!isFxdkMode && !fx::RunGhostBootSequence(argc, argv))
		{
			return;
		}

		fwRefContainer<ComponentData> serverComponent = loader->LoadComponent(compName);

		ComponentLoader::GetInstance()->ForAllComponents([&](fwRefContainer<ComponentData> componentData)
		{
			if (isFxdkMode && componentData->GetName() == "svadhesive")
			{
				return;
			}

			for (auto& instance : componentData->GetInstances())
			{
				instance->SetCommandLine(argc, argv);
				instance->Initialize();
			}
		});

		if (!serverComponent.GetRef())
		{
			trace("Could not obtain citizen:server:main component, which is required for the server to start.\n");
			return;
		}

		// create a component instance
		fwRefContainer<Component> componentInstance = serverComponent->CreateInstance(argStr);

		// check if the server initialized properly
		if (componentInstance.GetRef() == nullptr)
		{
			return;
		}

		Instance<ServerMain>::Get()->Run(componentInstance);
	}
}
