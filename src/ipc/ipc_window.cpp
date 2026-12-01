#include "ev/ipc.h"

#include "ev/util.h"

#include <cstring>

namespace ev::ipc {

namespace {

constexpr wchar_t kWindowClassNameBase[] = L"EVERYTHING_TASKBAR_NOTIFICATION";
constexpr UINT kMsgCopyData = 0x004A;

constexpr UINT kSendFlags = 3;
constexpr DWORD kSendTimeoutMs = 30000;

constexpr WPARAM kSendWParam = 0;

}

wstring BuildWindowClassName(wstring_view wstrInstanceName)
{
	wstring name(kWindowClassNameBase);
	if (!wstrInstanceName.empty()) {

		name += L"_(";
		name.append(wstrInstanceName);
		name += L")";
	}
	return name;
}

HWND FindEverythingWindow()
{
	return ::FindWindowW(kWindowClassNameBase, nullptr);
}

HWND FindEverythingWindow(wstring_view wstrInstanceName)
{
	const wstring name = BuildWindowClassName(wstrInstanceName);
	return ::FindWindowW(name.c_str(), nullptr);
}

bool SendCommandLine(HWND hTarget, const CommandLinePayload& payload, DWORD dwTimeoutMs)
{
	if (!hTarget || !::IsWindow(hTarget)) {
		return false;
	}
	vector<uint8_t> data;
	if (!EncodeCommandLineUtf8(payload, &data)) {
		return false;
	}
	COPYDATASTRUCT cds{};
	cds.dwData = kCopyDataCommandLineUtf8;
	cds.cbData = static_cast<DWORD>(data.size());
	cds.lpData = data.data();
	DWORD_PTR ullResult = 0;
	const LRESULT ok =
		::SendMessageTimeoutW(hTarget, kMsgCopyData, kSendWParam, reinterpret_cast<LPARAM>(&cds),
							  kSendFlags, dwTimeoutMs ? dwTimeoutMs : kSendTimeoutMs, &ullResult);
	return ok != 0;
}

}
