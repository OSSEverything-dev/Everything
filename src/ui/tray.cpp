#include "ev/ui.h"
#include "ev/ipc.h"

#include <iterator>

namespace ev::ui {
namespace {

constexpr UINT kTrayCallbackMessage = WM_APP + 11;
constexpr UINT kTrayIconId = 1;

}

namespace {

TrayIcon* s_pTrayInstance = nullptr;
}

TrayIcon::TrayIcon() = default;

ATOM TrayIcon::RegisterWindowClass(HINSTANCE hInstance, const std::wstring& class_name)
{
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = &TrayIcon::WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = class_name.empty() ? kWindowClassName : class_name.c_str();
	ATOM atom = ::RegisterClassExW(&wc);
	if (atom == 0) {

		if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			return 0;
		}
		atom = 1;
	}
	return atom;
}

bool TrayIcon::Create(HINSTANCE hInstance, MainWindow* pOwner, const std::wstring& instance_name)
{
	m_hInstance = hInstance;
	m_pOwner = pOwner;

	m_wstrClassName = ev::ipc::BuildWindowClassName(instance_name);
	if (!RegisterWindowClass(hInstance, m_wstrClassName)) {
		return false;
	}

	m_ulTaskbarCreated = ::RegisterWindowMessageW(L"TaskbarCreated");
	m_ulWmEverythingIpc = ::RegisterWindowMessageW(L"EVERYTHING_IPC_COPYDATA_COMMAND_LINE_UTF8");

	m_hWnd = ::CreateWindowExW(WS_EX_TOOLWINDOW, m_wstrClassName.c_str(), L"Everything", WS_POPUP,
							   0, 0, 0, 0, nullptr, nullptr, hInstance, this);
	if (!m_hWnd) {
		return false;
	}

	// The Everything SDK talks to this window from other processes, which can run
	// at a lower integrity level than an elevated Everything. UIPI blocks custom
	// messages (WM_USER) and WM_COPYDATA by default, so allow both explicitly.
	::ChangeWindowMessageFilterEx(m_hWnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
	::ChangeWindowMessageFilterEx(m_hWnd, WM_USER, MSGFLT_ALLOW, nullptr);

	s_pTrayInstance = this;

	m_hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCEW(101));
	if (!m_hIcon) {
		m_hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
	}
	if (!m_hIcon) {
		m_hIcon = ::LoadIconW(nullptr, IDI_INFORMATION);
	}

	m_Nid = {};
	m_Nid.cbSize = sizeof(m_Nid);
	m_Nid.hWnd = m_hWnd;
	m_Nid.uID = kTrayIconId;
	m_Nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
	m_Nid.uCallbackMessage = kTrayCallbackMessage;
	m_Nid.hIcon = m_hIcon;
	::lstrcpynW(m_Nid.szTip, L"Everything", static_cast<int>(std::size(m_Nid.szTip)));

	const bool bShow = m_pOwner ? m_pOwner->GetSettings().show_tray_icon : true;
	if (bShow) {
		Show(true);
	}
	return true;
}

void TrayIcon::Destroy()
{
	if (s_pTrayInstance == this) {
		s_pTrayInstance = nullptr;
	}
	if (m_hWnd) {
		RemoveIcon();
		::DestroyWindow(m_hWnd);
		m_hWnd = nullptr;
	}
	if (m_hIcon) {
		::DestroyIcon(m_hIcon);
		m_hIcon = nullptr;
	}
}

bool TrayIcon::AddIcon()
{
	if (!m_hWnd) {
		return false;
	}

	m_Nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
	if (!::Shell_NotifyIconW(NIM_ADD, &m_Nid)) {
		return false;
	}
	m_Nid.uVersion = 0;
	m_bVisible = true;
	return true;
}

bool TrayIcon::ModifyIcon()
{
	if (!m_hWnd || !m_bVisible) {
		return false;
	}
	::Shell_NotifyIconW(NIM_DELETE, &m_Nid);
	m_Nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
	if (!::Shell_NotifyIconW(NIM_ADD, &m_Nid)) {
		m_bVisible = false;
		return false;
	}
	return true;
}

void TrayIcon::RemoveIcon()
{
	if (!m_hWnd) {
		return;
	}
	::Shell_NotifyIconW(NIM_DELETE, &m_Nid);
	m_bVisible = false;
}

void TrayIcon::SetTooltip(const std::wstring& refText)
{
	::lstrcpynW(m_Nid.szTip, refText.c_str(), static_cast<int>(std::size(m_Nid.szTip)));

	if (m_bVisible) {
		ModifyIcon();
	}
}

void TrayIcon::Show(bool bVisible)
{
	if (bVisible == m_bVisible) {
		return;
	}
	if (bVisible) {
		AddIcon();
	} else {
		RemoveIcon();
	}
}

void TrayIcon::ShowContextMenu()
{
	if (!m_hWnd) {
		return;
	}

	bool bAllowMultiple = false;
	if (m_pOwner) {
		bAllowMultiple = m_pOwner->GetSettings().allow_multiple_windows_from_tray;
	}
	const bool bShiftDown = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const bool bNewFirst = (bAllowMultiple != bShiftDown);
	HMENU hMenu = ::CreatePopupMenu();
	if (!hMenu) {
		return;
	}
	const auto add = [hMenu](UINT id, const wchar_t* text) {
		::AppendMenuW(hMenu, MF_STRING, id, LanguageTranslate(text));
	};
	if (bNewFirst) {
		add(IDM_TRAY_NEW_WINDOW, L"&New Search Window");
		add(IDM_TRAY_SHOW, L"&Show Search Window");
	} else {
		add(IDM_TRAY_SHOW, L"&Show Search Window");
		add(IDM_TRAY_NEW_WINDOW, L"&New Search Window");
	}
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	add(IDM_TRAY_CONNECT_ETP, L"&Connect to ETP Server...");
	add(IDM_TRAY_OPEN_FILE_LIST, L"&Open File List...");
	add(IDM_TRAY_FILE_LIST_EDITOR, L"File List &Editor...");
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	add(IDM_TRAY_OPTIONS, L"&Options...");
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	add(IDM_TRAY_EXIT, L"E&xit");
	::SetMenuDefaultItem(hMenu, bNewFirst ? IDM_TRAY_NEW_WINDOW : IDM_TRAY_SHOW, FALSE);

	POINT cursor{};
	::GetCursorPos(&cursor);

	::SetForegroundWindow(m_hWnd);
	const UINT ulCommand = ::TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN,
											cursor.x, cursor.y, 0, m_hWnd, nullptr);
	::PostMessageW(m_hWnd, WM_NULL, 0, 0);
	::DestroyMenu(hMenu);

	if (!ulCommand || !m_pOwner) {
		return;
	}
	switch (ulCommand) {
	case IDM_TRAY_SHOW:
		m_pOwner->Show(SW_SHOWNORMAL);
		m_pOwner->FocusSearch();
		break;
	case IDM_TRAY_NEW_WINDOW:

		m_pOwner->SetSearchText(L"", true);
		m_pOwner->Show(SW_SHOWNORMAL);
		break;
	case IDM_TRAY_CONNECT_ETP:

		::PostMessageW(m_pOwner->Hwnd(), WM_COMMAND, IDM_TOOLS_CONNECT_ETP, 0);
		break;
	case IDM_TRAY_OPEN_FILE_LIST:
		m_pOwner->SetIndexStatus(L"Open File List");
		break;
	case IDM_TRAY_FILE_LIST_EDITOR:
		m_pOwner->SetIndexStatus(L"Everything File List Editor");
		break;
	case IDM_TRAY_OPTIONS: {
		Settings& refSettings = m_pOwner->GetSettings();
		const INT_PTR nResult = ShowOptions(
			m_hWnd, &refSettings, refSettings.last_options_page, std::wstring(),
			[this, &refSettings]() {
				m_pOwner->ApplyOptionsChanges();
				Show(refSettings.show_tray_icon);
			});
		if (OptionsLanguageRestartPending()) {
			OptionsLanguageRestartClear();
			RestartApplication();
			break;
		}
		if (nResult == IDOK) {
			m_pOwner->ApplyOptionsChanges();
			Show(refSettings.show_tray_icon);
		}
		break;
	}
	case IDM_TRAY_EXIT:
		m_pOwner->SetQuitOnClose(true);
		::PostMessageW(m_pOwner->Hwnd(), WM_CLOSE, 0, 0);
		break;
	default:
		break;
	}
}

void TrayIcon::OnCopyData(COPYDATASTRUCT* pData)
{
	if (!pData || !pData->lpData || pData->cbData == 0) {
		return;
	}

	const char* pBytes = static_cast<const char*>(pData->lpData);
	std::string strText(pBytes, pBytes + pData->cbData);
	while (!strText.empty()
		&& (strText.back() == '\0'
		|| strText.back() == '\n'
		|| strText.back() == '\r'))
	{
		strText.pop_back();
	}
	if (strText.empty()) {
		return;
	}
	const std::wstring wstrCommandLine = Utf8ToWide(strText);
	if (!m_pOwner || wstrCommandLine.empty()) {
		return;
	}

	std::wstring wstrSearch = wstrCommandLine;
	TrimInPlace(wstrSearch);
	m_pOwner->SetSearchText(wstrSearch.c_str(), true);
	m_pOwner->Show(SW_SHOWNORMAL);
}

LRESULT CALLBACK TrayIcon::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	if (msg == WM_NCCREATE) {
		auto* pCreate = reinterpret_cast<CREATESTRUCTW*>(lparam);
		auto* pSelf = static_cast<TrayIcon*>(pCreate->lpCreateParams);
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pSelf));
		if (pSelf) {
			pSelf->m_hWnd = hwnd;
		}
		return TRUE;
	}
	auto* pSelf = reinterpret_cast<TrayIcon*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (pSelf) {
		return pSelf->HandleMessage(hwnd, msg, wparam, lparam);
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool DispatchTrayNotificationMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
									 LRESULT* result)
{
	if (!s_pTrayInstance) {
		return false;
	}
	const LRESULT lr = s_pTrayInstance->HandleForwardedMessage(hwnd, msg, wparam, lparam);
	if (result) {
		*result = lr;
	}
	return true;
}

void SetTrayIconVisible(bool visible)
{
	if (s_pTrayInstance) {
		s_pTrayInstance->Show(visible);
	}
}

LRESULT TrayIcon::HandleForwardedMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	return HandleMessage(hwnd, msg, wparam, lparam);
}

LRESULT TrayIcon::HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{

	if (m_ulTaskbarCreated != 0 && msg == m_ulTaskbarCreated) {
		m_bVisible = false;
		AddIcon();
		return 0;
	}

	if (msg == WM_COPYDATA) {

		if (m_pCopyDataHost) {
			LRESULT lrResult = 0;
			if (ev::ipc::ProcessCopyData(msg, wparam, lparam, hwnd, m_pCopyDataHost, &lrResult)) {
				return lrResult;
			}

			return ::DefWindowProcW(hwnd, msg, wparam, lparam);
		}
		OnCopyData(reinterpret_cast<COPYDATASTRUCT*>(lparam));
		return TRUE;
	}

	// EVERYTHING_WM_IPC: the integer commands the SDK sends with SendMessage.
	if (msg == WM_USER) {
		if (m_pCopyDataHost) {
			return m_pCopyDataHost->OnIpcCommand(static_cast<DWORD>(wparam),
											   static_cast<DWORD>(lparam));
		}
		return 0;
	}

	if (msg == kTrayCallbackMessage) {
		switch (LOWORD(lparam)) {
		case WM_LBUTTONDBLCLK:
			if (m_pOwner) {
				m_pOwner->Show(SW_SHOWNORMAL);
				m_pOwner->FocusSearch();
			}
			return 0;
		case WM_LBUTTONUP:
			if (m_pOwner && m_pOwner->GetSettings().single_click_tray) {
				m_pOwner->ToggleVisible();
			}
			return 0;
		case WM_RBUTTONUP:
		case WM_CONTEXTMENU:
			ShowContextMenu();
			return 0;
		default:
			return 0;
		}
	}

	switch (msg) {
	case WM_DESTROY:
		RemoveIcon();
		return 0;
	case WM_CLOSE:
		RemoveIcon();
		return 0;
	default:
		break;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}
