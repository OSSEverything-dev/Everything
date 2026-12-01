#include "ev/ui.h"

#include <algorithm>

namespace ev::ui {
namespace {

using SetProcessDpiAwarenessFn = HRESULT(WINAPI*)(int);
using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
using SetPreferredAppModeFn = int(WINAPI*)(int);
using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);
using FlushMenuThemesFn = void(WINAPI*)();

constexpr int kProcessDpiUnaware = 0;
constexpr int kProcessSystemDpiAware = 1;
constexpr int kProcessPerMonitorDpiAware = 2;

struct DarkModeApi {
	SetPreferredAppModeFn m_pSetPreferred = nullptr;
	AllowDarkModeForWindowFn m_pAllowWindow = nullptr;
	FlushMenuThemesFn m_pFlushMenuThemes = nullptr;
	bool m_bProbed = false;
};

HFONT g_hFallbackFont = nullptr;

}

bool InitializeCommonControls()
{

	InstallDialogChrome();
	INITCOMMONCONTROLSEX icc{};
	icc.dwSize = sizeof(icc);

	icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_TAB_CLASSES | ICC_TREEVIEW_CLASSES |
				ICC_USEREX_CLASSES | ICC_STANDARD_CLASSES;
	if (::InitCommonControlsEx(&icc)) {
		return true;
	}

	icc.dwICC &= ~ICC_STANDARD_CLASSES;
	if (::InitCommonControlsEx(&icc)) {
		return true;
	}

	icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
	return ::InitCommonControlsEx(&icc) != FALSE;
}

int ThemeGetDpi(HWND hWnd)
{
	if (HMODULE hUser32 = ::GetModuleHandleW(L"user32.dll")) {
		auto pGetDpi =
			reinterpret_cast<GetDpiForWindowFn>(::GetProcAddress(hUser32, "GetDpiForWindow"));
		if (pGetDpi && hWnd) {
			const UINT ulDpi = pGetDpi(hWnd);
			if (ulDpi >= 48 && ulDpi <= 480) {
				return static_cast<int>(ulDpi);
			}
		}
	}
	HDC hScreen = ::GetDC(nullptr);
	if (!hScreen) {
		return 96;
	}
	const int nDpi = ::GetDeviceCaps(hScreen, LOGPIXELSX);
	::ReleaseDC(nullptr, hScreen);
	return nDpi >= 48 && nDpi <= 480 ? nDpi : 96;
}

HFONT ThemeCreateFont(const std::wstring& refFace, int nPointSize, int nDpi)
{
	if (nDpi <= 0) {
		nDpi = 96;
	}
	LOGFONTW lf{};
	if (refFace.empty()) {

		HFONT hStock = static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
		if (hStock) {
			::GetObjectW(hStock, static_cast<int>(sizeof(lf)), &lf);
		}
		if (lf.lfHeight == 0) {
			lf.lfHeight = -::MulDiv(9, nDpi, 72);
		}
		if (nPointSize > 0) {
			lf.lfHeight = -::MulDiv(nPointSize, nDpi, 72);
		}
		lf.lfWeight = FW_NORMAL;
	} else {
		lf.lfHeight = -::MulDiv(nPointSize, nDpi, 72);
		lf.lfWeight = FW_NORMAL;
		lf.lfCharSet = DEFAULT_CHARSET;
		lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
		lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
		lf.lfQuality = CLEARTYPE_QUALITY;
		lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
		if (!::lstrcpynW(lf.lfFaceName, refFace.c_str(),
						 static_cast<int>(std::size(lf.lfFaceName))))
		{
			lf.lfFaceName[0] = L'\0';
		}
	}
	return ::CreateFontIndirectW(&lf);
}

void ThemeApplyFont(HWND hParent, HFONT hFont)
{
	if (!hParent || !hFont) {
		return;
	}
	::SendMessageW(hParent, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	struct Context {
		HFONT m_hFont;
	} context{hFont};
	::EnumChildWindows(
		hParent,
		[](HWND hChild, LPARAM lpParam) -> BOOL {
			wchar_t wszAryCls[32]{};
			::GetClassNameW(hChild, wszAryCls, 32);

			if (::_wcsicmp(wszAryCls, L"SysListView32") == 0
				|| ::_wcsicmp(wszAryCls, L"EVERYTHING_TOOLBAR") == 0)
			{
				return TRUE;
			}
			const auto* pCtx = reinterpret_cast<const Context*>(lpParam);
			::SendMessageW(hChild, WM_SETFONT, reinterpret_cast<WPARAM>(pCtx->m_hFont), TRUE);
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&context));
}

bool ThemeIsStockFont(HFONT hFont)
{
	if (!hFont) {
		return true;
	}
	return hFont == static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(SYSTEM_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(SYSTEM_FIXED_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(ANSI_FIXED_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(ANSI_VAR_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(OEM_FIXED_FONT))
		|| hFont == static_cast<HFONT>(::GetStockObject(DEVICE_DEFAULT_FONT));
}

void ThemeInit(ThemeState& refState, HWND hReference)
{
	refState.dpi = ThemeGetDpi(hReference);
	if (refState.font && !ThemeIsStockFont(refState.font)) {
		::DeleteObject(refState.font);
	}

	refState.font = ThemeCreateFont(std::wstring(), 8, refState.dpi);
}

}
