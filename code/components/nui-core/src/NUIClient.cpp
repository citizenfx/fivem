/*
 * This file is part of the Cfx project - https://cfx.re/
 *
 * See LICENSE in the root of the source tree for information
 * regarding licensing.
 */

#include "StdInc.h"
#include "NUIClient.h"
#include "NUIRenderHandler.h"
#include "NUISchemeHandlerFactory.h"
#include "CefOverlay.h"
#include "memdbgon.h"

#include "SharedLegitimacyAPI.h"

#include <IteratorView.h>

#include <CoreConsole.h>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <rapidjson/document.h>
#include "include/cef_parser.h"

#include <sstream>
#include <regex>
#include <NUIDevtools.h>
#include <unordered_set>

extern nui::GameInterface* g_nuiGi;
bool shouldHaveRootWindow;

static nui::IAudioSink* g_audioSink;

static bool IsTrustedEntitlementFrame(const std::string& frameUrl)
{
	static ConVar<std::string> uiUrlVar("ui_url", ConVar_UserPref, "https://nui-game-internal/ui/app/index.html");
	if (boost::algorithm::starts_with(frameUrl, uiUrlVar.GetValue()))
	{
		return true;
	}

	if (frameUrl.empty())
	{
		return false;
	}

	CefURLParts urlParts;
	if (!CefParseURL(frameUrl, urlParts))
	{
		return false;
	}

	auto scheme = boost::algorithm::to_lower_copy(CefString(&urlParts.scheme).ToString());
	auto host = boost::algorithm::to_lower_copy(CefString(&urlParts.host).ToString());

	if (scheme == "nui")
	{
		return (host == "game" || host == "nui-game-internal");
	}

	if (scheme == "https")
	{
		return (host == "nui-game-internal");
	}

	return false;
}

static bool IsSupportedScheme(const std::string& scheme)
{
	static const std::unordered_set<std::string> kAllowedSchemes = {
		"https",
		"http",
		"wss",
		"ws",
		"blob",
		"data",
		"nui"
	};

	return kAllowedSchemes.count(scheme);
}

namespace nui
{
	void SetAudioSink(IAudioSink* sinkRef)
	{
		g_audioSink = sinkRef;
	}

	void RecreateFrames();
}

NUIClient::NUIClient(NUIWindow* window)
	: m_window(window), m_windowValid(false), m_loadedMainFrame(false)
{
	if (m_window)
	{
		m_windowValid = true;
	}

	m_renderHandler = new NUIRenderHandler(this);
}

void NUIClient::Initialize()
{
	CefRefPtr<NUIClient> thisRef(this);

	nui::RequestNUIBlocklist([thisRef](bool success, const char* data, size_t length)
	{
		if (success)
		{
			rapidjson::Document doc;
			doc.Parse(data, length);

			if (!doc.HasParseError())
			{
				if (doc.IsArray())
				{
					for (auto it = doc.Begin(); it != doc.End(); ++it)
					{
						if (it->IsString())
						{
							std::unique_lock _(thisRef->m_requestBlocklistLock);
							thisRef->m_requestBlocklist.emplace_back(it->GetString(), std::regex_constants::ECMAScript | std::regex_constants::icase);
						}
					}
				}
			}

			Instance<NUISchemeHandlerFactory>::Get()->SetRequestBlocklist(thisRef->m_requestBlocklist);
		}
	});
}

void NUIClient::OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, TransitionType transitionType)
{
	if (frame->IsMain() && m_window && m_window->GetName() == "nui_mpMenu")
	{
		m_loadedMainFrame = false;
	}

	browser->GetHost()->AddDevToolsMessageObserver(g_devToolsObserver);
	if (g_audioSink)
	{
		browser->GetHost()->SetAudioMuted(true);
	}

	auto window = GetWindow();

	if (window)
	{
		window->OnClientContextCreated(browser, frame, nullptr);
	}
}

extern void TriggerLoadEnd(const std::string& name);

void NUIClient::OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int httpStatusCode)
{
	auto url = frame->GetURL();
	auto name = frame->GetName();
	TriggerLoadEnd((url == "nui://game/ui/root.html") ? "__root" : name);

	if (auto parent = frame->GetParent(); parent && parent->IsMain())
	{
		frame->ExecuteJavaScript(R"(
const doHook = () => {
	const oldConsoleLog = console.log;

	Object.defineProperty(console, 'log', {
		get: () => {
			return (...args) => {
				for (const arg of args) {
					if (arg instanceof HTMLElement) {
						globalThis.dummy = arg.id + '';
					}
				}
				return oldConsoleLog(...args);
			};
		}
	});
};

for (const old of ['profile', 'profileEnd']) {
	const oldProfile = console[old];
	Object.defineProperty(console, old, {
		get: () => {
			return (...args) => {
				for (const arg of args) {
					try {
						arg.toString();
					} catch {
					}
				}

				return oldProfile(...args);
			};
		}
	});
}

const oldDefineGetter = Object.prototype.__defineGetter__;
Object.prototype.__defineGetter__ = function(prop, func) {
	if (prop === 'id') {
		doHook();
	}
	return oldDefineGetter.call(this, prop, func);
};
)",
		"nui://patches", 0);
	}

	if (url == "nui://game/ui/root.html")
	{
		shouldHaveRootWindow = true;
		nui::RecreateFrames();
	}

	// enter push function
	if (frame->IsMain() && m_window && m_window->GetName() == "nui_mpMenu")
	{
		frame->ExecuteJavaScript(R"(
(() => {
	let nuiMessageQueue = [];

	window.nuiInternalCallMessages = () => {
		const mq = nuiMessageQueue;
		nuiMessageQueue = [];

		setTimeout(() => {
			for (const msg of mq) {
				window.postMessage(msg, '*');
			}
		}, 50);
	};

	window.registerPushFunction(function(type, ...args) {
		switch (type) {
			case 'frameCall': {
				const [ dataString ] = args;

				try {
					const data = JSON.parse(dataString);

					window.postMessage(data, '*');

					if (!window.nuiInternalHandledMessages) {
						nuiMessageQueue.push(data);
					}
				} catch (e) {
					console.log('frameCall data that caused the following error', dataString);
					console.error(e);
					return;
				}

				break;
			}
		}
	});
})();
)",
		"nui://handler", 0);

		m_loadedMainFrame = true;

		if (m_window)
		{
			m_window->ProcessLoadQueue();
		}
	}
}

void NUIClient::OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, ErrorCode errorCode, const CefString& errorText, const CefString& failedUrl)
{
	if (errorCode == ERR_ABORTED)
	{
		return;
	}

	// Restore alloy runtime (<M128) behaviour of not displaying anything should an page error occur.
	// currently, with the chrome runtime it will display an error page which can block game view and cause confusion
	// as you are not able to focus on to it to see the error it self.
	// instead, we'll replace any pages (usually iframes) that fail to load with about:blank.
	// with chrome runtime it will, by default, display an generic chromium error page.
	frame->LoadURL("about:blank");
#ifdef _DEBUG
	trace("Failed to load page because of errorcode %i", errorCode);
#endif
}

void NUIClient::OnAfterCreated(CefRefPtr<CefBrowser> browser)
{
	m_browser = browser;

	OnClientCreated(this);
}

bool NUIClient::OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source_process, CefRefPtr<CefProcessMessage> message)
{
	if (source_process != PID_RENDERER)
	{
		trace("NUI recieved a message from an invalid process. process = %i\n", source_process);
		return false;
	}

	const auto& name = message->GetName();
	auto handler = m_processMessageHandlers.find(name);
	bool success = false;

	if (handler == m_processMessageHandlers.end())
	{
		trace("Unknown NUI process message: %s\n", name.ToString().c_str());
		return false;
	}
	return handler->second(browser, frame, message);
}

void NUIClient::OnBeforeContextMenu(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefContextMenuParams> params, CefRefPtr<CefMenuModel> model)
{
	model->Clear();
}

extern HCURSOR g_defaultCursor;

bool NUIClient::OnCursorChange(CefRefPtr<CefBrowser> browser, CefCursorHandle cursor, cef_cursor_type_t type, const CefCursorInfo& custom_cursor_info)
{
	if (!cursor || type == CT_POINTER)
	{
		g_nuiGi->SetHostCursor(g_defaultCursor);
	}
	else
	{
		g_nuiGi->SetHostCursor(cursor);
	}

	return true;
}

bool NUIClient::OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level, const CefString& message, const CefString& source, int line)
{
	std::wstring sourceStr = source.ToWString();
	std::wstring messageStr = message.ToWString();

	// skip websocket error messages and mpMenu messages
	// some of these can't be blocked from script and users get very confused by them appearing in console
	if (messageStr.find(L"WebSocket connection to") != std::string::npos || sourceStr.find(L"nui-game-internal") != std::string::npos || sourceStr.find(L"chrome-devtools") != std::string::npos ||
		// some weird loading screen embeds use this, but newer Chrome writes to log in that case
		// users get confused, again, as well: 'I'm stuck in loading due to this error, what is this?'
		messageStr.find(L"target-densitydpi") != std::string::npos)
	{
		return false;
	}

	// Suppress "An iframe which has both allow-scripts and allow-same-origin for its sandbox attribute can escape its sandboxing." errors from being shown.
	// allow-scripts and allow-same-origin is required for compatability and we are aware of the risks that it may pose.
	// The console warning has no value being shown to the end user and only serves to cause confusion/fear.
	if (messageStr.find(L"both allow-scripts and allow-same-origin") != std::string::npos)
	{
		return true;
	}

	std::string channel = "nui:console";

	if (sourceStr.find(L"nui://") == 0)
	{
		static std::wregex re{ L"nui://(.*?)/(.*)" };
		std::wsmatch match;

		if (std::regex_search(sourceStr, match, re))
		{
			channel = fmt::sprintf("script:%s:nui", ToNarrow(match[1].str()));
			sourceStr = fmt::sprintf(L"@%s/%s", match[1].str(), match[2].str());
		}
	}
	else if (sourceStr.find(L"https://cfx-nui-") == 0)
	{
		static std::wregex re{ L"https://cfx-nui-(.*?)/(.*)" };
		std::wsmatch match;

		if (std::regex_search(sourceStr, match, re))
		{
			channel = fmt::sprintf("script:%s:nui", ToNarrow(match[1].str()));
			sourceStr = fmt::sprintf(L"@%s/%s", match[1].str(), match[2].str());
		}
	}

	console::Printf(channel, "%s\n", ToNarrow(fmt::sprintf(L"%s (%s:%d)", messageStr, sourceStr, line)));

	return false;
}

auto NUIClient::OnBeforePopup(CefRefPtr<CefBrowser> browser,
	CefRefPtr<CefFrame> frame,
	int popup_id,
	const CefString& target_url,
	const CefString& target_frame_name,
	CefLifeSpanHandler::WindowOpenDisposition target_disposition,
	bool user_gesture,
	const CefPopupFeatures& popupFeatures,
	CefWindowInfo& windowInfo,
	CefRefPtr<CefClient>& client,
	CefBrowserSettings& settings,
	CefRefPtr<CefDictionaryValue>& extra_info,
	bool* no_javascript_access) -> bool
{
	if (target_disposition == CEF_WOD_CURRENT_TAB)
	{
		return false;
	}

	return true;
}

auto NUIClient::OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request, CefRefPtr<CefCallback> callback) -> ReturnValue
{
	auto url = request->GetURL().ToString();

	CefURLParts urlParts;
	if (url.empty() || !CefParseURL(request->GetURL(), urlParts))
	{
		return RV_CANCEL;
	}

	std::string scheme = CefString(&urlParts.scheme).ToString();
	if (!IsSupportedScheme(scheme))
	{
		return RV_CANCEL;
	}

	// Requests made in services workers should still contain a frame reference
	// All checks below this always made the assumption that frame shall not be null
	// So there shouldn't be too much risk in cancelling requests from null frames.
	if (!frame)
	{
		trace("Blocking request for '%s as its missing an frame origin\n", url);
		return RV_CANCEL;
	}

	// With versions of Chromium after >m103 stricter requirements for Origin have been added
	// as a result requests made through 'insecure' protocols such as http or ws will no longer have an Origin
	// This results in requests from an unknown location being sent to NUI, breaking NUI strict mode.
	// Introduce a compatability shim for resources using manifest version 'bodacious' and http:// callbacks
	// to work the same as before. https:// for nui callbacks is uneffected.
	if (scheme == "http" && request->GetMethod() == "POST")
	{
		CefString origin = request->GetHeaderByName("Origin");
		if (origin.empty() || origin == "null")
		{
			CefURLParts frameParts;
			if (frame->GetURL().empty() || !CefParseURL(frame->GetURL(), frameParts))
			{
				// Somehow frame isn't a valid URL?
				return RV_CANCEL;
			}

			CefString scheme = CefString(&frameParts.scheme);
			if (scheme == "nui")
			{
				std::string hostString = CefString(&frameParts.host).ToString();
				request->SetHeaderByName("Origin", "nui://" + hostString, true);
			}
		}
	}

	std::string hostString = CefString(&urlParts.host).ToString();

	// 'code.jquery.com' has reliability concerns for some end users, redirect these to googleapis instead
	if (hostString == "code.jquery.com")
	{
		std::smatch match;
		static std::regex re{
			R"(code.jquery.com/jquery-([0-9]+\.[0-9]+\.[0-9]+)(\..*?)?\.js)"
		};
		static std::regex reUI{
			R"(code.jquery.com/ui/(.*?)/(.*?)$)"
		};

		auto url = request->GetURL().ToString();

		if (std::regex_search(url, match, re))
		{
			auto version = match[1].str();

			// "3.3.0, 2.1.2, 1.2.5 and 1.2.4 are not hosted due to their short and unstable lives in the wild."
			if (version != "3.3.0" && version != "2.1.2" && version != "1.2.5" && version != "1.2.4")
			{
				request->SetURL(fmt::sprintf("https://ajax.googleapis.com/ajax/libs/jquery/%s/jquery%s.js",
					version,
					match.size() >= 3 ? match[2].str() : ""));
				return RV_CONTINUE;
			}
		}
		else if (std::regex_search(url, match, reUI))
		{
			request->SetURL(fmt::sprintf("https://ajax.googleapis.com/ajax/libs/jqueryui/%s/%s",
				match[1].str(),
				match[2].str()));
			return RV_CONTINUE;
		}
	}

	// DiscordApp breaks as of late and affects end users, tuning the headers seems to fix it
	if (boost::algorithm::ends_with(hostString, "discordapp.com") ||
		boost::algorithm::ends_with(hostString, "discordapp.net"))
	{
		CefRequest::HeaderMap headers;
		request->GetHeaderMap(headers);

		headers.erase("User-Agent");
		headers.emplace("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/112.0.0.0 Safari/537.36");

		headers.erase("sec-ch-ua");
		headers.emplace("sec-ch-ua", R"("Chromium";v="112", "Google Chrome";v="112", "Not:A-Brand";v="99")");

		headers.erase("sec-ch-ua-mobile");
		headers.emplace("sec-ch-ua-mobile", R"(?0)");

		headers.erase("sec-ch-ua-platform");
		headers.emplace("sec-ch-ua-platform", R"("Windows")");

		request->SetHeaderMap(headers);
		request->SetReferrer("https://discord.com/channels/@me", CefRequest::ReferrerPolicy::REFERRER_POLICY_DEFAULT);
		return RV_CONTINUE;
	}

#if !defined(_DEBUG)
	if (frame->IsMain())
	{
		if (frame->GetURL().ToString().find("nui://game/ui/") == 0 && url.find("nui://game/ui/") != 0)
		{
			trace("Blocked a request for root breaking URI %s\n", url);
			return RV_CANCEL;
		}
	}
#endif

	if (url.find("servers-frontend.fivem.net") != std::string::npos ||
		url.find("frontend.cfx.re") != std::string::npos ||
		url.find("policy-live.fivem.net") != std::string::npos ||
		url.find("changelogs-live.fivem.net") != std::string::npos ||
		url.find("runtime.fivem.net") != std::string::npos ||
		url.find("lambda.fivem.net") != std::string::npos ||
		url.find("metrics.fivem.net") != std::string::npos ||
		url.find("sentry.fivem.net") != std::string::npos ||
		url.find("status.cfx.re") != std::string::npos)
	{
		trace("GhostMP: blocked FiveM/cfx.re URI %s\n", url);
		return RV_CANCEL;
	}

	{
		std::shared_lock _(m_requestBlocklistLock);

		for (auto& reg : m_requestBlocklist)
		{
			try
			{
				if (std::regex_search(url, reg))
				{
					trace("Blocked a request for blocklisted URI %s\n", url);
					return RV_CANCEL;
				}
			}
			catch (std::exception&)
			{
			}
		}
	}

	// to whoever may read this in charge of blocking `https://nui-game-internal*` as referrer on the `mastodon.social` instance:
	// -> instead of outright blocking, it would've been possible to contact us as well (hydrogen@fivem.net et al.) before resorting to
	//    outright oddity affecting actual users. even if server load is the issue.
	// -> maybe don't pretend to support some open protocol if you block anyone using the API on your federated instance?
	if (url.find("mastodon.social/") != std::string::npos)
	{
		request->SetReferrer("", CefRequest::ReferrerPolicy::REFERRER_POLICY_NO_REFERRER);
		request->SetHeaderByName("origin", "http://localhost", true);
		request->SetHeaderByName("user-agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/91.0.4472.48 Safari/537.36", true);
		return RV_CONTINUE;
	}

	if (cfx::legitimacy::ShouldProcessHeaders(hostString.c_str()))
	{
		auto& frameUrl = (frame) ? frame->GetURL().ToString() : std::string{};

		if (!IsTrustedEntitlementFrame(frameUrl))
		{
			return RV_CONTINUE;
		}

		char key[256] = { 0 };
		char value[2048] = { 0 };
		cfx::legitimacy::ProcessHeaders(key, value);
		request->SetHeaderByName(key, value, true);
	}

	return RV_CONTINUE;
}

CefRefPtr<CefResourceHandler> NUIClient::GetResourceHandler(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request)
{
	CefRefPtr<CefResourceHandler> handler;

	OnGetResourceHandler(browser, frame, request, handler);

	return handler;
}

void NUIClient::AddProcessMessageHandler(std::string key, TProcessMessageHandler handler)
{
	m_processMessageHandlers.emplace(std::move(key), std::move(handler));
}

#ifdef NUI_WITH_AUDIO_SINKS
void NUIClient::OnAudioCategoryConfigure(const std::string& frame, const std::string& category)
{
	m_audioFrameCategories[frame] = category;

	if (!g_audioSink)
	{
		return;
	}

	// recreate any streams
	for (auto& streamEntry : fx::GetIteratorView(m_audioStreamsByFrame.equal_range(frame)))
	{
		auto streamIt = m_audioStreams.find(streamEntry.second);

		if (streamIt != m_audioStreams.end())
		{
			auto params = std::get<1>(streamIt->second);
			params.categoryName = category;

			m_audioStreams.erase(streamIt);

			auto stream = g_audioSink->CreateAudioStream(params);
			m_audioStreams.insert({ streamEntry.second, { stream, params } });
		}
	}
}

void NUIClient::OnAudioStreamStarted(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int audio_stream_id, int channels, ChannelLayout channel_layout, int sample_rate, int frames_per_buffer)
{
	if (g_audioSink)
	{
		nui::AudioStreamParams params;
		params.channelLayout = (nui::CefChannelLayout)channel_layout;
		params.channels = channels;
		params.sampleRate = sample_rate;
		params.framesPerBuffer = frames_per_buffer;

		// try finding the second-topmost frame
		auto refFrame = frame;

		for (auto f = refFrame; f->GetParent(); f = f->GetParent())
		{
			if (!f->GetParent()->GetParent())
			{
				refFrame = f;
				break;
			}
		}

		// get frame name
		auto frameName = ToNarrow(refFrame->GetName().ToWString());
		params.frameName = std::move(frameName);

		auto categoryIt = m_audioFrameCategories.find(params.frameName);

		if (categoryIt != m_audioFrameCategories.end())
		{
			params.categoryName = categoryIt->second;
		}

		// and create audio stream
		auto stream = g_audioSink->CreateAudioStream(params);

		m_audioStreams.insert({ { browser->GetIdentifier(), audio_stream_id }, { stream, params } });
		m_audioStreamsByFrame.insert({ params.frameName, { browser->GetIdentifier(), audio_stream_id } });
	}
}

void NUIClient::OnAudioStreamPacket(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int audio_stream_id, const float** data, int frames, int64 pts)
{
	auto it = m_audioStreams.find({ browser->GetIdentifier(), audio_stream_id });

	if (it != m_audioStreams.end())
	{
		std::get<0>(it->second)->ProcessPacket(data, frames, pts);
	}
}

void NUIClient::OnAudioStreamStopped(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, int audio_stream_id)
{
	auto refFrame = frame;

	for (auto f = refFrame; f->GetParent(); f = f->GetParent())
	{
		if (!f->GetParent()->GetParent())
		{
			refFrame = f;
			break;
		}
	}

	// get frame name
	auto frameName = ToNarrow(refFrame->GetName().ToWString());
	m_audioStreamsByFrame.erase(frameName);

	m_audioStreams.erase({ browser->GetIdentifier(), audio_stream_id });
}
#endif

extern bool g_shouldCreateRootWindow;

void NUIClient::OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status, int error_code, const CefString& error_string)
{
	switch (status)
	{
		case TS_PROCESS_CRASHED:
			trace("CEF renderer process was killed, error_code = %i,%s\n", error_code, error_string.ToString());
			break;
		case TS_PROCESS_WAS_KILLED:
			trace("CEF renderer was killed, error_code = %i,%s\n", error_code, error_string.ToString());
			break;
		case TS_PROCESS_OOM:
			trace("CEF renderer ran out of memory, error_code %i, %s\n", error_code, error_string.ToString());
			break;
		case TS_ABNORMAL_TERMINATION:
			trace("CEF renderer was abnormally terminated, error_code %i, %s\n", error_code, error_string.ToString());
			break;
	}

	if (browser->GetMainFrame()->GetURL() == "nui://game/ui/root.html" || (m_windowValid && m_window && m_window->GetName() == "nui_mpMenu"))
	{
		browser->GetHost()->CloseBrowser(true);

		g_shouldCreateRootWindow = true;
	}
}

bool NUIClient::OnOpenURLFromTab(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, const CefString& target_url, CefRequestHandler::WindowOpenDisposition target_disposition, bool user_gesture)
{
	// Discards middle mouse clicks / shift-click / ctrl-clicks of links. Also discard opening links from devtools
	// Default behavior is to open them in a new tab and switch to it, with no back button the player had no way to go back to CfxUI
	if ((target_disposition == CefRequestHandler::WindowOpenDisposition::CEF_WOD_NEW_BACKGROUND_TAB 
		|| target_disposition == CefRequestHandler::WindowOpenDisposition::CEF_WOD_NEW_FOREGROUND_TAB
		|| target_disposition == CefRequestHandler::WindowOpenDisposition::CEF_WOD_NEW_WINDOW
	) && user_gesture)
	{
		return true;
	}
	return false;
}

bool NUIClient::OnChromeCommand(CefRefPtr<CefBrowser> browser, int command_id, cef_window_open_disposition_t disposition)
{
	return true;
}

void NUIClient::OnBeforeClose(CefRefPtr<CefBrowser> browser)
{
	m_browser = nullptr;
}

extern nui::GameInterface* g_nuiGi;

#ifdef NUI_WITH_MEDIA_ACCESS
#include "include/wrapper/cef_closure_task.h"
#include "include/wrapper/cef_helpers.h"
#include "include/base/cef_callback_helpers.h"

static void AcceptCallback(CefRefPtr<CefMediaAccessCallback> callback, bool noCancel, int mask)
{
	if (noCancel)
	{
		callback->Continue(mask);
	}
	else
	{
		callback->Cancel();
	}
}

bool NUIClient::OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, const CefString& requesting_url, uint32_t requested_permissions, CefRefPtr<CefMediaAccessCallback> callback)
{
	return g_nuiGi->RequestMediaAccess(frame->GetName(), requesting_url, requested_permissions, [callback](bool noCancel, int mask)
	{
		CefPostTask(TID_UI, base::BindOnce(&AcceptCallback, callback, noCancel, mask));
	});
}

bool NUIClient::OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t prompt_id, const CefString& requesting_origin, uint32_t requested_permissions, CefRefPtr<CefPermissionPromptCallback> callback)
{
	// With the default of Chrome runtime in M128+
	// Permission Prompts for tasks such as allowing sharing geolocation or multiple downloads
	// would attempt to show an chrome style permission popup, which in OSR will not behave properly
	// As such, restore alloy behaviour by denying all permission prompts.
	callback->Continue(CEF_PERMISSION_RESULT_DENY);
	return true;
}

void NUIClient::OnDismissPermissionPrompt(CefRefPtr<CefBrowser> browser, uint64_t prompt_id, cef_permission_request_result_t result)
{
}
#endif

fwEvent<NUIClient*> NUIClient::OnClientCreated;
fwEvent<std::function<void(bool, const char*, size_t)>> nui::RequestNUIBlocklist;

