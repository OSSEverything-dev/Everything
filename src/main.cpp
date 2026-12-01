#include "ev/app.h"
#include "ev/cmdline.h"
#include "ev/common.h"
#include "ev/util.h"

namespace {

void OpenDebugLogIfRequested(const wchar_t* cmd_line)
{
	if (!cmd_line) {
		return;
	}
	const ev::core::CommandLine parsed = ev::core::CommandLine::Parse(cmd_line);

	if (!parsed.Has(ev::core::SwitchId::DebugLog)) {
		return;
	}

	wchar_t wszTempPath[MAX_PATH + 1] = {};
	const DWORD dwNTemp = ::GetTempPathW(static_cast<DWORD>(std::size(wszTempPath)), wszTempPath);
	ev::core::EvLogOpenFile(dwNTemp != 0
								? ev::core::PathJoin(wszTempPath, L"Everything Debug Log.txt")
								: L"Everything Debug Log.txt");
}

}

#ifdef EV_CONSOLE

int main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	wchar_t* cmd = ::GetCommandLineW();
	if (cmd) {
		wchar_t* p = cmd;
		if (*p == L'"') {
			++p;
			while (*p && *p != L'"') {
				++p;
			}
			if (*p) {
				++p;
			}
		} else {
			while (*p && *p != L' ') {
				++p;
			}
		}
		cmd = p;
	}
	OpenDebugLogIfRequested(cmd);
	return ev::app::Run(::GetModuleHandleW(nullptr), cmd, SW_SHOWNORMAL);
}

#else

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t* cmd_line, int show_cmd)
{
	OpenDebugLogIfRequested(cmd_line);
	return ev::app::Run(instance, cmd_line, show_cmd);
}
#endif
