#include "ev/ui.h"
#include "ev/net.h"

#include <cstdio>
#include <iterator>

namespace ev::ui {
namespace {

class TestSource : public ResultSource {

	public:
	TestSource()
	{
		for (int i = 0; i < 3; ++i) {
			ResultRow row;
			row.name = L"file" + std::to_wstring(i) + L".txt";
			row.path = L"C:\\Test";
			row.extension = L".txt";
			row.type = L"Text Document";
			row.size = static_cast<uint64_t>(1024 * (i + 1));
			row.attributes = FILE_ATTRIBUTE_ARCHIVE;

			row.date_modified.dwLowDateTime = 0x2A8F5C00;
			row.date_modified.dwHighDateTime = 0x01BF5A2E;
			row.date_created = row.date_modified;
			m_vecRows.push_back(std::move(row));
		}
	}

	uint64_t Count() const override { return m_vecRows.size(); }

	bool GetRow(uint64_t index, ResultRow& row) const override
	{
		++m_ullGetRowCalls;
		if (index >= m_vecRows.size()) {
			return false;
		}

		row = m_vecRows[static_cast<size_t>(index)];
		return true;
	}

	void SetQuery(const std::wstring& text, const QueryOptions& options) override
	{
		m_wstrLastQuery = text;
		m_LastOptions = options;
		++m_ullQueryCalls;
	}

	void SetSort(const SortKey& key) override
	{
		m_LastSort = key;
		++m_ullSortCalls;
	}

	void Refresh() override { ++m_ullRefreshCalls; }

	std::wstring StatusText() const override { return L"Test index"; }

	mutable uint64_t m_ullGetRowCalls = 0;
	uint64_t m_ullQueryCalls = 0;
	uint64_t m_ullSortCalls = 0;
	uint64_t m_ullRefreshCalls = 0;
	std::wstring m_wstrLastQuery;
	QueryOptions m_LastOptions{};
	SortKey m_LastSort{};

	private:
	std::vector<ResultRow> m_vecRows;
};

void Report(const wchar_t* lpcwszText)
{
	::OutputDebugStringW(lpcwszText);
	::OutputDebugStringW(L"\n");

	if (::GetConsoleWindow() != nullptr) {
		std::fwprintf(stderr, L"%ls\n", lpcwszText);
		std::fflush(stderr);
	}

	wchar_t wszAryLogPath[512] = {};
	const DWORD dwEnvLen = ::GetEnvironmentVariableW(L"EV_UI_SELFTEST_LOG", wszAryLogPath, 512);
	if (dwEnvLen > 0 && dwEnvLen < 512) {
		HANDLE file =
			::CreateFileW(wszAryLogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
						  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			std::wstring line(lpcwszText);
			line += L"\r\n";
			const int nBytes =
				::WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
			if (nBytes > 1) {
				std::string utf8(static_cast<size_t>(nBytes - 1), '\0');
				::WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, utf8.data(), nBytes, nullptr,
									  nullptr);
				DWORD dwWritten = 0;
				::WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &dwWritten,
							nullptr);
			}
			::CloseHandle(file);
		}
	}
}

void ReportCheck(bool bOk, const wchar_t* lpcwszWhat, int* pFailures)
{
	if (bOk) {
		std::wstring line = L"[PASS] ";
		line += lpcwszWhat;
		Report(line.c_str());
		return;
	}
	++(*pFailures);
	std::wstring line = L"[FAIL] ";
	line += lpcwszWhat;
	Report(line.c_str());
}

std::wstring ReadCell(HWND hList, int nRow, int nColumn)
{
	wchar_t buffer[256] = {};
	LVITEMW item{};
	item.mask = LVIF_TEXT;
	item.iItem = nRow;
	item.iSubItem = nColumn;
	item.pszText = buffer;
	item.cchTextMax = static_cast<int>(std::size(buffer));
	const LRESULT copied = ::SendMessageW(hList, LVM_GETITEMTEXTW, static_cast<WPARAM>(nRow),
										  reinterpret_cast<LPARAM>(&item));
	if (copied <= 0) {
		return {};
	}
	return buffer;
}

int CheckPureFunctions()
{
	int failures = 0;

	ReportCheck(FormatSelectionStatus(0, 3) == L"3 objects", L"FormatSelectionStatus(0,3)",
				&failures);
	ReportCheck(FormatSelectionStatus(1, 1) == L"1 object selected", L"FormatSelectionStatus(1,1)",
				&failures);
	ReportCheck(FormatSelectionStatus(3, 3) == L"3 objects selected", L"FormatSelectionStatus(3,3)",
				&failures);
	ReportCheck(FormatSelectionStatus(1, 3) == L"1 of 3 objects selected",
				L"FormatSelectionStatus(1,3)", &failures);

	ReportCheck(std::wstring(ColumnTitle(Column::Name)) == L"Name", L"ColumnTitle(Name)",
				&failures);
	ReportCheck(std::wstring(ColumnTitle(Column::DateModified)) == L"Date Modified",
				L"ColumnTitle(Date Modified)", &failures);
	ReportCheck(std::wstring(ColumnTitle(Column::DateCreated)) == L"Date Created",
				L"ColumnTitle(Date Created)", &failures);
	return failures;
}

int CheckMenu()
{
	int failures = 0;
	HMENU menu = CreateMainMenu();
	ReportCheck(menu != nullptr, L"CreateMainMenu()", &failures);
	if (!menu) {
		return failures;
	}

	ReportCheck(::GetMenuItemCount(menu) == 7, L"main menu has 7 top-level items", &failures);

	HMENU file = ::GetSubMenu(menu, 0);
	ReportCheck(file != nullptr, L"File submenu exists", &failures);
	if (file) {
		const int count = ::GetMenuItemCount(file);
		bool bFoundExit = false;
		for (int i = 0; i < count; ++i) {
			if (static_cast<int>(::GetMenuItemID(file, i)) == IDM_FILE_EXIT) {
				bFoundExit = true;
			}
		}
		ReportCheck(bFoundExit, L"File menu contains IDM_FILE_EXIT", &failures);
	}
	::DestroyMenu(menu);
	return failures;
}

int CheckShellActions()
{
	int failures = 0;

	ReportCheck(IDT_SEARCH_DEBOUNCE == 3, L"timer: debounce timer id == 3", &failures);
	ReportCheck(kSearchDebounceMs == 250, L"timer: debounce interval == 250 (250)", &failures);

	ReportCheck(ShellDeleteFlags() == 0x40u,
				L"shell: delete flags == FOF_ALLOWUNDO (0x40, 0x4AC5C2)", &failures);
	ReportCheck(std::wcscmp(ShellFileOperationClassName(), L"EVERYTHING_SHFILEOPERATION") == 0,
				L"shell: progress window class name (0x4AC5D3)", &failures);
	ReportCheck(RegisterShellFileOperationClass(::GetModuleHandleW(nullptr)),
				L"shell: progress window class registers", &failures);

	ReportCheck(std::wcscmp(ShellRenameVerb(), L"rename") == 0, L"shell: rename verb == rename",
				&failures);
	ReportCheck(!ShellRenameFile(nullptr, L"Z:\\definitely_missing\\x.txt"),
				L"shell: ShellRenameFile reports failure for missing path", &failures);
	return failures;
}

int CheckColumnStateClamp()
{
	int failures = 0;
	Settings settings;
	settings.ApplyDefaults();
	for (int i = 0; i < kColumnCount; ++i) {
		settings.column_visible[i] = true;
	}
	settings.column_pos[0] = -7;
	settings.column_pos[1] = 999;
	settings.column_pos[2] = 2;
	settings.column_pos[3] = 2;
	settings.column_width[0] = -100;
	settings.column_width[1] = 999999;
	settings.Sanitize();

	bool pos_ok = true;
	bool used[kColumnCount] = {};
	int visible_count = 0;
	for (int i = 0; i < kColumnCount; ++i) {
		if (!settings.column_visible[i]) {
			continue;
		}
		++visible_count;
		const int pos = settings.column_pos[i];
		if (pos < 0 || pos >= kColumnCount || used[pos]) {
			pos_ok = false;
		} else {
			used[pos] = true;
		}
	}
	ReportCheck(visible_count == kColumnCount, L"clamp: all columns visible", &failures);
	ReportCheck(pos_ok, L"clamp: visible column_pos unique and in range", &failures);
	ReportCheck(settings.column_width[0] > 0, L"clamp: negative column_width replaced by default",
				&failures);
	ReportCheck(settings.column_width[1] == 4000, L"clamp: oversized column_width clamped to 4000",
				&failures);

	Settings defaults;
	defaults.ApplyDefaults();
	defaults.Sanitize();
	ReportCheck(defaults.column_width[static_cast<int>(Column::Name)] == 320
		&& defaults.column_width[static_cast<int>(Column::Size)] == 120
		&& defaults.column_width[static_cast<int>(Column::Attributes)] == 87,
				L"clamp: default column widths (name 320 / size 120 / attribute 87)", &failures);
	return failures;
}

int CheckMenuSync()
{
	int failures = 0;
	Settings settings;
	settings.ApplyDefaults();
	settings.Sanitize();
	settings.sort_column = static_cast<int>(Column::Size);
	settings.sort_ascending = false;

	settings.show_preview = true;
	settings.show_status_bar = false;
	settings.view_mode = 2;
	settings.on_top_mode = 1;

	HMENU menu = CreateMainMenu();
	ReportCheck(menu != nullptr, L"sync: CreateMainMenu()", &failures);
	if (!menu) {
		return failures;
	}

	std::function<bool(HMENU, UINT, UINT*)> find_state = [&](HMENU parent, UINT id,
															 UINT* state) -> bool {
		const int count = ::GetMenuItemCount(parent);
		for (int i = 0; i < count; ++i) {
			if (::GetMenuItemID(parent, i) == id) {
				*state = ::GetMenuState(parent, id, MF_BYCOMMAND);
				return true;
			}
		}
		for (int i = 0; i < count; ++i) {
			if (::GetMenuItemID(parent, i) != static_cast<UINT>(-1)) {
				continue;
			}
			if (HMENU sub = ::GetSubMenu(parent, i)) {
				if (find_state(sub, id, state)) {
					return true;
				}
			}
		}
		return false;
	};
	const auto state_of = [&](int id) -> UINT {
		UINT state = 0xFFFFFFFFu;
		find_state(menu, static_cast<UINT>(id), &state);
		return state;
	};

	SyncMainMenu(menu, &settings, false, false);

	const UINT size_state = state_of(IDM_SORT_SIZE);
	const UINT name_state = state_of(IDM_SORT_NAME);
	ReportCheck(size_state != 0xFFFFFFFFu && (size_state & MF_CHECKED) != 0,
				L"sync: IDM_SORT_SIZE checked when sort_column == Size", &failures);
	ReportCheck(name_state != 0xFFFFFFFFu && (name_state & MF_CHECKED) == 0,
				L"sync: IDM_SORT_NAME unchecked when sort_column == Size", &failures);
	const UINT asc_state = state_of(IDM_SORT_ASCENDING);
	const UINT desc_state = state_of(IDM_SORT_DESCENDING);
	ReportCheck((desc_state & MF_CHECKED) != 0 && (asc_state & MF_CHECKED) == 0,
				L"sync: Descending checked / Ascending unchecked (ascending=false)", &failures);

	ReportCheck((state_of(IDM_VIEW_PREVIEW) & MF_CHECKED) != 0,
				L"sync: IDM_VIEW_PREVIEW checked (show_preview=true)", &failures);
	ReportCheck((state_of(IDM_VIEW_STATUS_BAR) & MF_CHECKED) == 0,
				L"sync: IDM_VIEW_STATUS_BAR unchecked (show_status_bar=false)", &failures);
	ReportCheck((state_of(IDM_VIEW_LARGE_THUMBNAILS) & MF_CHECKED) != 0,
				L"sync: IDM_VIEW_LARGE_THUMBNAILS checked (view_mode=2)", &failures);
	ReportCheck((state_of(IDM_VIEW_DETAILS) & MF_CHECKED) == 0,
				L"sync: IDM_VIEW_DETAILS unchecked (view_mode=2)", &failures);
	ReportCheck((state_of(IDM_VIEW_ON_TOP_ALWAYS) & MF_CHECKED) != 0,
				L"sync: IDM_VIEW_ON_TOP_ALWAYS checked (on_top_mode=1)", &failures);
	ReportCheck((state_of(IDM_VIEW_ON_TOP_NEVER) & MF_CHECKED) == 0,
				L"sync: IDM_VIEW_ON_TOP_NEVER unchecked (on_top_mode=1)", &failures);

	const UINT open_state = state_of(IDM_EDIT_COPY_TO_FOLDER);
	ReportCheck((open_state & (MF_GRAYED | MF_DISABLED)) != 0,
				L"sync: IDM_EDIT_COPY_TO_FOLDER grayed when no selection", &failures);

	SyncMainMenu(menu, &settings, true, true);
	const UINT open_state2 = state_of(IDM_EDIT_COPY_TO_FOLDER);
	ReportCheck((open_state2 & (MF_GRAYED | MF_DISABLED)) == 0,
				L"sync: IDM_FILE_OPEN enabled when has selection", &failures);

	::DestroyMenu(menu);
	return failures;
}

int CheckMainWindow()
{
	int failures = 0;
	TestSource source;

	Settings settings;
	settings.ApplyDefaults();
	settings.Sanitize();
	settings.show_tray_icon = false;

	settings.new_window_key = 0x044E;
	settings.show_window_key = 0x0176;
	settings.toggle_window_key = 0x0077;
	settings.show_preview = false;

	settings.window_x = 60;
	settings.window_y = 60;
	settings.window_wide = 1111;
	settings.window_high = 666;
	const int want_w = settings.window_wide;
	const int want_h = settings.window_high;

	MainWindow window;
	window.SetPersistEnabled(false);
	const bool created = window.Create(::GetModuleHandleW(nullptr), &source, L"", &settings);
	ReportCheck(created, L"MainWindow::Create (hidden, no WS_VISIBLE)", &failures);
	if (!created) {
		return failures;
	}

	ReportCheck(window.Hwnd() != nullptr, L"main window handle", &failures);

	{
		int dpi_window = 0;
		if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
			using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
			auto get_dpi =
				reinterpret_cast<GetDpiForWindowFn>(::GetProcAddress(user32, "GetDpiForWindow"));
			if (get_dpi) {
				dpi_window = static_cast<int>(get_dpi(window.Hwnd()));
			}
		}
		HDC screen_dc = ::GetDC(nullptr);
		const int dpi_screen = screen_dc ? ::GetDeviceCaps(screen_dc, LOGPIXELSX) : 0;
		if (screen_dc) {
			::ReleaseDC(nullptr, screen_dc);
		}

		RECT wr{};
		::GetWindowRect(window.Hwnd(), &wr);
		WINDOWPLACEMENT wp{};
		wp.length = sizeof(wp);
		::GetWindowPlacement(window.Hwnd(), &wp);
		const RECT& nr = wp.rcNormalPosition;

		wchar_t line[512] = {};
		std::swprintf(line, std::size(line), L"[GEOM] GetWindowRect=(%ld,%ld) %ldx%ld",
					  static_cast<long>(wr.left), static_cast<long>(wr.top),
					  static_cast<long>(wr.right - wr.left), static_cast<long>(wr.bottom - wr.top));
		Report(line);
		std::swprintf(line, std::size(line), L"[GEOM] settings=(%d,%d) %dx%d",
					  static_cast<int>(settings.window_x), static_cast<int>(settings.window_y),
					  want_w, want_h);
		Report(line);
		std::swprintf(line, std::size(line),
					  L"[GEOM] rcNormalPosition=(%ld,%ld) %ldx%ld showCmd=%u",
					  static_cast<long>(nr.left), static_cast<long>(nr.top),
					  static_cast<long>(nr.right - nr.left), static_cast<long>(nr.bottom - nr.top),
					  static_cast<unsigned>(wp.showCmd));
		Report(line);
		std::swprintf(line, std::size(line),
					  L"[GEOM] GetDpiForWindow=%d GetDeviceCaps(LOGPIXELSX)=%d", dpi_window,
					  dpi_screen);
		Report(line);

		ReportCheck((wr.right - wr.left) == want_w && (wr.bottom - wr.top) == want_h,
					L"GetWindowRect size == settings.window_wide/high", &failures);
		ReportCheck((nr.right - nr.left) == want_w && (nr.bottom - nr.top) == want_h,
					L"GetWindowPlacement rcNormalPosition size == settings", &failures);
	}
	ReportCheck(window.ListView() != nullptr, L"result ListView handle", &failures);
	ReportCheck(window.SearchEdit() != nullptr, L"search EDIT handle", &failures);
	ReportCheck(!::IsWindowVisible(window.Hwnd()), L"main window is NOT visible", &failures);

	{
		const bool before = settings.filters_visible;
		::SendMessageW(window.Hwnd(), WM_COMMAND, IDM_VIEW_FILTERS, 0);
		::SendMessageW(window.Hwnd(), WM_INITMENUPOPUP, 0, 0);
		bool checked = false;
		std::function<void(HMENU, UINT)> find_checked = [&](HMENU parent, UINT id) {
			const int count = ::GetMenuItemCount(parent);
			for (int i = 0; i < count; ++i) {
				const UINT item = ::GetMenuItemID(parent, i);
				if (item == id) {
					const UINT state = ::GetMenuState(parent, id, MF_BYCOMMAND);
					checked = (state & MF_CHECKED) != 0;
					return;
				}
			}
			for (int i = 0; i < count; ++i) {
				if (::GetMenuItemID(parent, i) != static_cast<UINT>(-1)) {
					continue;
				}
				if (HMENU sub = ::GetSubMenu(parent, i)) {
					find_checked(sub, id);
					if (checked) {
						return;
					}
				}
			}
		};
		if (HMENU menu = ::GetMenu(window.Hwnd())) {
			find_checked(menu, IDM_VIEW_FILTERS);
		}
		ReportCheck(checked == !before, L"external WM_COMMAND (lParam=0) routes to OnCommand",
					&failures);
		::SendMessageW(window.Hwnd(), WM_COMMAND, IDM_VIEW_FILTERS, 0);
	}

	{
		wchar_t class_name[128] = {};
		::GetClassNameW(window.Hwnd(), class_name, static_cast<int>(std::size(class_name)));
		ReportCheck(std::wstring(class_name) == MainWindowClassName(),
					L"main window class == MainWindowClassName()", &failures);
		ReportCheck(FormatMainWindowClassName(L"") == L"EVERYTHING",
					L"class format: no instance -> EVERYTHING", &failures);
		ReportCheck(FormatMainWindowClassName(L"CLST") == L"EVERYTHING_(CLST)",
					L"class format: instance CLST -> EVERYTHING_(CLST)", &failures);
	}

	{

		const BOOL bAgain = ::RegisterHotKey(window.Hwnd(), 0x7F01, MOD_CONTROL, VK_F7);
		const DWORD dwErr = ::GetLastError();
		if (bAgain) {
			::UnregisterHotKey(window.Hwnd(), 0x7F01);
		}
		ReportCheck(!bAgain && dwErr == ERROR_HOTKEY_ALREADY_REGISTERED,
					L"global hotkey registered (Ctrl+F7 already taken)", &failures);
		::SendMessageW(window.Hwnd(), WM_HOTKEY, kHotkeyIdShowWindow, 0);
		ReportCheck(::IsWindowVisible(window.Hwnd()) != FALSE,
					L"WM_HOTKEY show-window shows main window", &failures);
		::SendMessageW(window.Hwnd(), WM_HOTKEY, kHotkeyIdToggleWindow, 0);
		ReportCheck(::IsWindowVisible(window.Hwnd()) == FALSE,
					L"WM_HOTKEY toggle-window hides main window", &failures);
		::SendMessageW(window.Hwnd(), WM_HOTKEY, kHotkeyIdNewWindow, 0);
		ReportCheck(::IsWindowVisible(window.Hwnd()) != FALSE,
					L"WM_HOTKEY new-window shows main window", &failures);
		::ShowWindow(window.Hwnd(), SW_HIDE);
		window.SetIndexStatus(L"");
	}

	{
		HINSTANCE selftest_instance = reinterpret_cast<HINSTANCE>(::GetModuleHandleW(nullptr));
		auto class_registered = [selftest_instance](const wchar_t* name) {
			WNDCLASSEXW info{};
			info.cbSize = sizeof(info);
			return ::GetClassInfoExW(selftest_instance, name, &info) != FALSE;
		};
		ReportCheck(class_registered(L"EVERYTHING_TOOLBAR"),
					L"wndclass: startup registers EVERYTHING_TOOLBAR (startup set)", &failures);
		const wchar_t* const kLazyClasses[] = {
			L"EVERYTHING_LINK",
			L"EVERYTHING_HELP",
			L"EVERYTHING_DROPDOWNLIST",
			L"EVERYTHING_DROPDOWNLIST_BORDER",
			L"EVERYTHING_NOTASKBAR",
			L"EVERYTHING_SHELL_EXECUTE",
			L"EVERYTHING_ETP_CLIENT",
			L"EVERYTHING_PREVIEW",
			L"EVERYTHING_UI_EDITOR_LISTVIEW",
		};
		int lazy_leaks = 0;
		for (const wchar_t* name : kLazyClasses) {
			if (class_registered(name)) {
				++lazy_leaks;
			}
		}
		ReportCheck(lazy_leaks == 0, L"wndclass: no eager registration of lazy window classes",
					&failures);

		ReportCheck(!class_registered(L"EVERYTHING_LICENCE"),
					L"wndclass: licence window no longer uses self-invented class", &failures);
		ReportCheck(!class_registered(L"EVERYTHING_SHORTCUT_CAPTURE"),
					L"wndclass: shortcut capture no longer uses self-invented class", &failures);

		ReportCheck(::FindWindowW(L"EVERYTHING_EDITOR", nullptr) != nullptr
			|| ::FindWindowW(L"EVERYTHING_FILE_LIST_EDITOR", nullptr) == nullptr,
					L"wndclass: editor uses class name EVERYTHING_EDITOR", &failures);
	}

	{

		ReportCheck(::GetDlgItem(window.Hwnd(), IDC_PREVIEW) == nullptr,
					L"preview pane not created before View>Preview (lazy)", &failures);
		::SendMessageW(window.Hwnd(), WM_COMMAND, IDM_VIEW_PREVIEW, 0);
		HWND pane = ::GetDlgItem(window.Hwnd(), IDC_PREVIEW);
		ReportCheck(pane != nullptr, L"View>Preview creates preview pane", &failures);
		if (pane) {
			RECT pr{};
			::GetWindowRect(pane, &pr);
			ReportCheck((::GetWindowLongW(pane, GWL_STYLE) & WS_VISIBLE) != 0,
						L"View>Preview shows preview pane", &failures);
			ReportCheck((pr.right - pr.left) > 0 && (pr.bottom - pr.top) > 0,
						L"preview pane laid out with size", &failures);
			HWND list = window.ListView();
			if (list) {
				LVITEMW item{};
				item.mask = LVIF_STATE;
				item.iItem = 0;
				item.state = LVIS_SELECTED | LVIS_FOCUSED;
				item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
				::SendMessageW(list, LVM_SETITEMSTATE, 0, reinterpret_cast<LPARAM>(&item));

				NMLISTVIEW changed{};
				changed.hdr.hwndFrom = list;
				changed.hdr.idFrom = IDC_RESULTS_LIST;
				changed.hdr.code = LVN_ITEMCHANGED;
				changed.iItem = 0;
				changed.uChanged = LVIF_STATE;
				::SendMessageW(window.Hwnd(), WM_NOTIFY, IDC_RESULTS_LIST,
							   reinterpret_cast<LPARAM>(&changed));
				wchar_t wszAryPreview[1024] = {};
				::GetWindowTextW(pane, wszAryPreview, static_cast<int>(std::size(wszAryPreview)));
				ReportCheck(std::wstring(wszAryPreview).find(L"file0.txt") != std::wstring::npos,
							L"preview pane shows selected row", &failures);
			}

			if (HWND list_reset = window.ListView()) {
				LVITEMW clear_item{};
				clear_item.mask = LVIF_STATE;
				clear_item.iItem = 0;
				clear_item.state = 0;
				clear_item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
				::SendMessageW(list_reset, LVM_SETITEMSTATE, 0,
							   reinterpret_cast<LPARAM>(&clear_item));
				NMLISTVIEW cleared{};
				cleared.hdr.hwndFrom = list_reset;
				cleared.hdr.idFrom = IDC_RESULTS_LIST;
				cleared.hdr.code = LVN_ITEMCHANGED;
				cleared.iItem = 0;
				cleared.uChanged = LVIF_STATE;
				::SendMessageW(window.Hwnd(), WM_NOTIFY, IDC_RESULTS_LIST,
							   reinterpret_cast<LPARAM>(&cleared));
			}
			::SendMessageW(window.Hwnd(), WM_COMMAND, IDM_VIEW_PREVIEW, 0);
			ReportCheck((::GetWindowLongW(pane, GWL_STYLE) & WS_VISIBLE) == 0,
						L"View>Preview hides preview pane", &failures);
			window.SetIndexStatus(L"");
		}
	}

	HWND list = window.ListView();
	if (list) {

		HWND header = ListView_GetHeader(list);
		const int columns = header ? Header_GetItemCount(header) : 0;
		ReportCheck(columns == kDefaultVisibleColumns, L"ListView has 5 default columns",
					&failures);

		const int rows = ListView_GetItemCount(list);
		ReportCheck(rows == 3, L"ListView item count == 3 (LVS_OWNERDATA)", &failures);

		ReportCheck(ReadCell(list, 0, 0) == L"file0.txt", L"cell(0,Name) == file0.txt", &failures);
		ReportCheck(ReadCell(list, 1, 0) == L"file1.txt", L"cell(1,Name) == file1.txt", &failures);
		ReportCheck(ReadCell(list, 2, 0) == L"file2.txt", L"cell(2,Name) == file2.txt", &failures);
		ReportCheck(ReadCell(list, 0, 1) == L"C:\\Test", L"cell(0,Path) == C:\\Test", &failures);
		ReportCheck(!ReadCell(list, 0, static_cast<int>(Column::Size)).empty(),
					L"cell(0,Size) not empty", &failures);
		ReportCheck(!ReadCell(list, 0, static_cast<int>(Column::DateModified)).empty(),
					L"cell(0,Date Modified) not empty", &failures);
		ReportCheck(!ReadCell(list, 0, static_cast<int>(Column::DateCreated)).empty(),
					L"cell(0,Date Created) not empty", &failures);

		{
			wchar_t buffer[128] = {};
			LVITEMW item{};
			item.mask = LVIF_TEXT;
			item.iItem = 2;
			item.iSubItem = 0;
			item.pszText = buffer;
			item.cchTextMax = static_cast<int>(std::size(buffer));
			NMLVDISPINFOW info{};
			info.hdr.hwndFrom = list;
			info.hdr.idFrom = IDC_RESULTS_LIST;
			info.hdr.code = LVN_GETDISPINFOW;
			info.item = item;
			::SendMessageW(window.Hwnd(), WM_NOTIFY, IDC_RESULTS_LIST,
						   reinterpret_cast<LPARAM>(&info));
			ReportCheck(std::wstring(buffer) == L"file2.txt",
						L"synthetic LVN_GETDISPINFO fills buffer", &failures);
		}

		ReportCheck(source.m_ullGetRowCalls > 0, L"ResultSource::GetRow was called", &failures);
	}

	{
		HWND status = ::GetDlgItem(window.Hwnd(), IDC_STATUS_BAR);
		ReportCheck(status != nullptr, L"status bar exists", &failures);
		if (status) {

			wchar_t buffer[256] = {};
			::SendMessageW(status, SB_GETTEXTW, 0, reinterpret_cast<LPARAM>(buffer));
			const std::wstring text(buffer);
			ReportCheck(text == L"3 objects", L"status bar shows \"3 objects\"", &failures);
		}
	}

	if (window.SearchEdit()) {
		window.SetSearchText(L"abc", false);
		wchar_t buffer[64] = {};
		::GetWindowTextW(window.SearchEdit(), buffer, static_cast<int>(std::size(buffer)));
		ReportCheck(std::wstring(buffer) == L"abc", L"SetSearchText writes into the search edit",
					&failures);
	}

	{
		HWND list = window.ListView();
		NMLISTVIEW click{};
		click.hdr.hwndFrom = list;
		click.hdr.idFrom = IDC_RESULTS_LIST;
		click.hdr.code = LVN_COLUMNCLICK;
		click.iSubItem = static_cast<int>(Column::Size);
		::SendMessageW(window.Hwnd(), WM_NOTIFY, IDC_RESULTS_LIST,
					   reinterpret_cast<LPARAM>(&click));
		ReportCheck(source.m_ullSortCalls > 0 && source.m_LastSort.column == Column::Size,
					L"LVN_COLUMNCLICK forwards sort to ResultSource", &failures);
	}

	{
		const bool bEditor = ShowFileListEditor(window.Hwnd());
		HWND editor = ::FindWindowW(L"EVERYTHING_EDITOR", nullptr);
		ReportCheck(bEditor && editor != nullptr, L"file list editor created", &failures);
		if (editor) {
			wchar_t wszAryTitle[256] = {};
			::GetWindowTextW(editor, wszAryTitle, static_cast<int>(std::size(wszAryTitle)));
			ReportCheck(std::wstring(wszAryTitle) == L"Untitled - Everything File List Editor",
						L"editor title == Untitled - Everything File List Editor", &failures);
			HWND editor_list = ::GetDlgItem(editor, 20000);
			HWND header = editor_list ? ListView_GetHeader(editor_list) : nullptr;
			ReportCheck(header && Header_GetItemCount(header) == 7, L"editor list has 7 columns",
						&failures);
			HWND editor_status = ::GetDlgItem(editor, 20001);
			wchar_t wszAryStatus[64] = {};
			if (editor_status) {
				::SendMessageW(editor_status, SB_GETTEXTW, 0,
							   reinterpret_cast<LPARAM>(wszAryStatus));
			}
			ReportCheck(std::wstring(wszAryStatus) == L"0 objects", L"editor status == 0 objects",
						&failures);
			::DestroyWindow(editor);
		}

		const std::wstring wstrBefore = source.m_wstrLastQuery;
		::SendMessageW(window.Hwnd(), WM_COMMAND, 45001, 0);
		ReportCheck(source.m_wstrLastQuery != wstrBefore && !source.m_wstrLastQuery.empty(),
					L"builtin filter Audio feeds filter_search into query", &failures);
		::SendMessageW(window.Hwnd(), WM_COMMAND, 45000, 0);

		ReportCheck(source.m_wstrLastQuery == L"abc", L"builtin filter Everything clears filter",
					&failures);
	}

	{
		ev::net::EtpClient etp_client;
		etp_client.SetRewriteRules({L"C:\\Remote"}, {L"C:\\Rewritten"});
		ReportCheck(etp_client.RewritePath(L"C:\\Remote\\alpha.txt") == L"C:\\Rewritten\\alpha.txt",
					L"ETP RewritePath maps remote prefix", &failures);
		ReportCheck(etp_client.RewritePath(L"D:\\Other\\beta.txt").empty(),
					L"ETP RewritePath no-match returns empty", &failures);
		std::wstring help_err;
		::SetEnvironmentVariableW(L"EV_HELP_NO_BROWSER", L"1");
		const bool help_ok = ev::app::D4OpenHelpChm(nullptr, &help_err);
		::SetEnvironmentVariableW(L"EV_HELP_NO_BROWSER", nullptr);

		ReportCheck(help_ok && help_err.find(L"support website") != std::wstring::npos,
					L"Help falls back to the support website when Everything.chm is absent",
					&failures);
	}

	window.SetQuitOnClose(false);
	::DestroyWindow(window.Hwnd());
	return failures;
}

}

int CheckCsvPersistence()
{
	int failures = 0;
	wchar_t wszTemp[MAX_PATH] = {};
	if (!::GetTempPathW(MAX_PATH, wszTemp)) {
		return 0;
	}
	std::wstring dir = wszTemp;
	if (!dir.empty() && dir.back() != L'\\') {
		dir += L'\\';
	}
	dir += L"evcsv_" + std::to_wstring(::GetCurrentProcessId());
	::CreateDirectoryW(dir.c_str(), nullptr);
	const std::wstring ini_path = dir + L"\\Everything-R54T.ini";
	Settings settings;
	SearchEntry bookmark;
	bookmark.name = L"CSV Name";
	bookmark.search = L"csv search";
	bookmark.sort = L"Run Count";
	bookmark.descending = true;
	bookmark.filter = L"EVERYTHING";
	settings.bookmarks.push_back(bookmark);
	SearchEntry filter_entry;
	filter_entry.name = L"CSVFilter";
	filter_entry.search = L"ext:mp3";
	filter_entry.whole_word = true;
	settings.filters.push_back(filter_entry);
	settings.bookmarks_dirty = true;
	settings.filters_dirty = true;
	settings.run_history[L"c:\\test\\run.exe"] = {2u, 0x01BF000000000000ull};
	settings.run_history_dirty = true;
	settings.search_history.push_back(L"csv query");
	settings.search_history_meta[L"csv query"] = {3u, 0x01BF000000000000ull};
	ReportCheck(settings.Save(ini_path), L"CSV persistence: Settings::Save succeeds", &failures);

	settings.SaveRunHistoryCsv(ini_path);
	auto read_all = [](const std::wstring& refPath) {
		std::string out;
		HANDLE h = ::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
								 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE) {
			return out;
		}
		LARGE_INTEGER size{};
		if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
			out.resize(static_cast<size_t>(size.QuadPart));
			DWORD dwNRead = 0;
			if (!::ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &dwNRead, nullptr)) {
				out.clear();
			} else {
				out.resize(dwNRead);
			}
		}
		::CloseHandle(h);
		return out;
	};
	const std::wstring bookmarks_path = dir + L"\\Bookmarks-R54T.csv";
	const std::wstring filters_path = dir + L"\\Filters-R54T.csv";
	const std::string bookmarks_bytes = read_all(bookmarks_path);
	const std::string filters_bytes = read_all(filters_path);
	const std::string expected_header =
		"Name,Case,Whole Word,Path,Diacritic,Regex,Sort,Descending,Filter,Search,Index,File List,Host,"
		"Link Type,Macro,Key,View";
	const std::string expected_row =
		"\"CSV Name\",0,0,0,0,0,\"Run Count\",1,\"EVERYTHING\",\"csv search\",0,\"\",\"\",0,,,0";
	ReportCheck(!bookmarks_bytes.empty() && bookmarks_bytes.rfind(expected_header, 0) == 0,
				L"CSV persistence: Bookmarks header 17 columns", &failures);
	ReportCheck(bookmarks_bytes.find(expected_row) != std::string::npos,
				L"CSV persistence: Bookmarks row quoting", &failures);
	ReportCheck(bookmarks_bytes.find("\r\n") != std::string::npos
		&& bookmarks_bytes.find(char(0xEF)) == std::string::npos,
				L"CSV persistence: CRLF + ANSI without BOM", &failures);
	ReportCheck(::GetFileAttributesW((bookmarks_path + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
				L"CSV persistence: .csv.tmp removed after atomic replace", &failures);
	ReportCheck(!filters_bytes.empty()
		&& filters_bytes.rfind(
						"Name,Case,Whole Word,Path,Diacritics,Regex,Search,Macro,Key", 0) == 0,
				L"CSV persistence: Filters header 9 columns", &failures);
	ReportCheck(filters_bytes.find("\"CSVFilter\",0,1,0,0,0,\"ext:mp3\",,\r\n") !=
					std::string::npos,
				L"CSV persistence: Filters row", &failures);
	const std::wstring history_path = dir + L"\\Search History-R54T.csv";
	const std::string history_bytes = read_all(history_path);
	ReportCheck(!history_bytes.empty()
		&& history_bytes.rfind("Search,Search Count,Last Search Date\r\n", 0) == 0,
				L"CSV persistence: Search History 3-column header", &failures);
	ReportCheck(history_bytes.find("\"csv query\",3,125819314589663232\r\n") != std::string::npos,
				L"CSV persistence: Search History count/date row", &failures);
	const std::wstring run_history_path = dir + L"\\Run History-R54T.csv";
	const std::string run_history_bytes = read_all(run_history_path);
	ReportCheck(!run_history_bytes.empty()
		&& run_history_bytes.rfind("Filename,Run Count,Last Run Date\r\n", 0) == 0,
				L"CSV persistence: Run History 3-column header", &failures);
	ReportCheck(run_history_bytes.find("\"c:\\test\\run.exe\",2,125819314589663232\r\n") !=
					std::string::npos,
				L"CSV persistence: Run History count/date row", &failures);

	{
		const std::wstring clean_dir = dir + L"\\clean";
		::CreateDirectoryW(clean_dir.c_str(), nullptr);
		const std::wstring clean_ini = clean_dir + L"\\Everything-R54T.ini";
		Settings clean_settings;
		clean_settings.Save(clean_ini);
		const bool no_bookmarks =
			::GetFileAttributesW((clean_dir + L"\\Bookmarks-R54T.csv").c_str()) ==
			INVALID_FILE_ATTRIBUTES;
		const bool no_filters = ::GetFileAttributesW((clean_dir + L"\\Filters-R54T.csv").c_str()) ==
								INVALID_FILE_ATTRIBUTES;
		const bool no_run_history =
			::GetFileAttributesW((clean_dir + L"\\Run History-R54T.csv").c_str()) ==
			INVALID_FILE_ATTRIBUTES;
		ReportCheck(no_bookmarks && no_filters && no_run_history,
					L"CSV persistence: unmodified settings write no sibling CSV files", &failures);
		::DeleteFileW(clean_ini.c_str());
		::RemoveDirectoryW(clean_dir.c_str());
	}
	Settings loaded;
	loaded.Load(ini_path);
	ReportCheck(loaded.bookmarks.size() == 1
		&& loaded.bookmarks[0].name == L"CSV Name"
		&& loaded.bookmarks[0].sort == L"Run Count"
		&& loaded.bookmarks[0].descending
		&& loaded.bookmarks[0].filter == L"EVERYTHING",
				L"CSV persistence: bookmark round-trip (name/sort/descending/filter)", &failures);
	ReportCheck(loaded.filters.size() == 1
		&& loaded.filters[0].name == L"CSVFilter"
		&& loaded.filters[0].whole_word
		&& loaded.filters[0].search == L"ext:mp3",
				L"CSV persistence: filter round-trip", &failures);
	ReportCheck(loaded.search_history.size() == 1
		&& loaded.search_history[0] == L"csv query"
		&& loaded.search_history_meta.count(L"csv query") == 1
		&& loaded.search_history_meta[L"csv query"].first == 3
		&& loaded.search_history_meta[L"csv query"].second == 0x01BF000000000000ull,
				L"CSV persistence: Search History round-trip (count/date)", &failures);
	::DeleteFileW(history_path.c_str());
	::DeleteFileW(run_history_path.c_str());
	::DeleteFileW(bookmarks_path.c_str());
	::DeleteFileW(filters_path.c_str());
	::DeleteFileW(ini_path.c_str());
	::RemoveDirectoryW(dir.c_str());
	return failures;
}

int SelfTest()
{
	int failures = 0;
	Report(L"=== ev::ui::SelfTest BEGIN ===");

	const bool controls_ok = InitializeCommonControls();
	ReportCheck(controls_ok, L"InitCommonControlsEx", &failures);

	failures += CheckPureFunctions();
	failures += CheckMenu();
	failures += CheckColumnStateClamp();
	failures += CheckMenuSync();
	failures += CheckShellActions();
	failures += CheckMainWindow();
	failures += CheckCsvPersistence();

	{
		const int dialog_failures = SelfTestDialogTemplates();
		if (dialog_failures == 0) {
			Report(L"[PASS] all runtime DLGTEMPLATEs parse (Options + 8 pages + 6 dialogs)");
		} else {
			failures += dialog_failures;
			Report(L"[FAIL] some runtime DLGTEMPLATEs did not parse");
		}
	}

	wchar_t summary[160] = {};

	std::swprintf(summary, std::size(summary), L"=== ev::ui::SelfTest END: %ls (%d failure(s)) ===",
				  failures == 0 ? L"PASS" : L"FAIL", failures);
	Report(summary);
	return failures;
}

}
