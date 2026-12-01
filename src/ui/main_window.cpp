#include "ev/search.h"

#include <map>
#include "ev/index.h"
#include "ev/ui.h"
#include "ev/net.h"
#include "ev/ui_debug.h"
#include "ev/search.h"
#include "ev/util.h"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <iterator>

#include <commdlg.h>
#include <shlobj.h>

namespace ev::ui {

constexpr UINT_PTR kIdtRefreshCoalesce = 6;
constexpr UINT_PTR kIdtMarquee = 7;
static ULONGLONG g_ullLastSourceRefreshMs = 0;
static bool g_bRefreshTimerActive = false;
static void UiTrace(const char* msg);

namespace {

constexpr UINT kShellContextFirst = 0x6000;
constexpr DWORD kMsgUiDump = 0x4D444955; // 'MDIU': ui-dump request marker
constexpr wchar_t kUiDumpRequestPath[] = L"C:\\evout\\ui_dump_request.txt";
constexpr uint64_t kUnknownFileTime = 0xFFFFFFFFFFFFFFFFull;
constexpr uint64_t kMaxListRows = 0x7FFFFFFF;
constexpr size_t kDateTextCacheLimit = 8192;

constexpr UINT kShellContextCount = 0x0800;
struct ShellContextMenuState {
	IContextMenu* m_pMenu = nullptr;
	HWND m_hWnd = nullptr;
};
ShellContextMenuState g_shell_context_menu;

void ReleaseShellContextMenu()
{
	if (g_shell_context_menu.m_pMenu) {
		g_shell_context_menu.m_pMenu->Release();
		g_shell_context_menu.m_pMenu = nullptr;
	}
	g_shell_context_menu.m_hWnd = nullptr;
}

bool AppendShellContextMenu(HWND owner, HMENU menu, const std::wstring& full_path)
{
	ReleaseShellContextMenu();
	if (full_path.empty()) {
		return false;
	}
	PIDLIST_ABSOLUTE pidl = nullptr;
	if (FAILED(::SHParseDisplayName(full_path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) {
		return false;
	}
	bool appended = false;
	IShellFolder* parent = nullptr;
	PCUITEMID_CHILD child = nullptr;
	if (SUCCEEDED(
			::SHBindToParent(pidl, IID_IShellFolder, reinterpret_cast<void**>(&parent), &child))
		&& parent)
	{
		IContextMenu* context = nullptr;
		if (SUCCEEDED(parent->GetUIObjectOf(owner, 1, &child, IID_IContextMenu, nullptr,
											reinterpret_cast<void**>(&context))))
		{
			const int count = ::GetMenuItemCount(menu);
			if (SUCCEEDED(context->QueryContextMenu(menu, count, kShellContextFirst,
													kShellContextFirst + kShellContextCount - 1,
													CMF_NORMAL)))
			{
				g_shell_context_menu.m_pMenu = context;
				g_shell_context_menu.m_hWnd = owner;
				appended = true;
			} else {
				context->Release();
			}
		}
		parent->Release();
	}
	::CoTaskMemFree(pidl);
	return appended;
}

void InvokeShellContextMenuCommand(UINT command)
{
	if (!g_shell_context_menu.m_pMenu) {
		return;
	}
	CMINVOKECOMMANDINFO info{};
	info.cbSize = sizeof(info);
	info.hwnd = g_shell_context_menu.m_hWnd;
	info.lpVerb = MAKEINTRESOURCEA(command - kShellContextFirst);
	info.nShow = SW_SHOWNORMAL;
	g_shell_context_menu.m_pMenu->InvokeCommand(&info);
	ReleaseShellContextMenu();
}

struct MenuHelpEntry {
	int m_nId;
	const wchar_t* m_pText;
};
const MenuHelpEntry kMenuHelp[] = {
	{IDM_FILE_NEW_SEARCH_WINDOW,
	 L"Create a new window or show an existing window when running Everything."},
	{IDM_FILE_NEW_WINDOW,
	 L"Create a new window or show an existing window when running Everything."},
	{IDM_FILE_OPEN, L"Open the selected file or folder."},
	{IDM_FILE_OPEN_FILE_LIST, L"Open a file list."},
	{IDM_FILE_EXPORT, L"Export the current result list to a file."},
	{IDM_FILE_EXIT, L"Exit \"Everything\"."},
	{IDM_EDIT_COPY,
	 L"Copy the selected items into the Clipboard. To put them in a new location, use the Paste command."},
	{IDM_EDIT_COPY_NAME, L"Copy the file name part only to the clipboard."},
	{IDM_EDIT_COPY_PATH, L"Copy the full path to the clipboard."},
	{IDM_EDIT_COPY_FULL_NAME, L"Copy the full path and file name to the clipboard."},
	{IDM_EDIT_COPY_CSV, L"Copy the current result list as CSV to the clipboard."},
	{IDM_EDIT_SELECT_ALL, L"Select all files and folders."},
	{IDM_EDIT_INVERT_SELECTION, L"Invert the current selection."},
	{IDM_EDIT_DELETE, L"Deletes the selected items."},
	{IDM_EDIT_RENAME, L"Rename the selected file or folder."},
	{IDM_EDIT_PASTE, L"Paste."},
	{IDM_EDIT_OPEN, L"Open the selected file or folder."},
	{IDM_VIEW_FILTERS, L"Shows or hides the filter bar."},
	{IDM_VIEW_BOOKMARKS, L"Shows or hides the bookmarks."},
	{IDM_VIEW_PREVIEW, L"Shows or hides the preview pane."},
	{IDM_VIEW_REFRESH, L"Refresh all extended information, icon and thumbnail cache."},
	{IDM_VIEW_FULL_ROW_SELECT, L"Select the entire row when selecting an item."},
	{IDM_VIEW_ALTERNATE_ROW, L"Use an alternate color for every second row."},
	{IDM_VIEW_DOUBLE_BUFFER, L"Use double buffering to reduce flicker."},
	{IDM_VIEW_AUTO_FIT, L"Resize all columns to fit their contents."},
	{IDM_VIEW_SIZE_COLUMN_TO_FIT, L"Resize the selected column to fit its contents."},
	{IDM_VIEW_ZOOM_IN, L"Increase the font and icon size."},
	{IDM_VIEW_ZOOM_OUT, L"Decrease the font and icon size."},
	{IDM_VIEW_ZOOM_RESET,
	 L"Restore the font and icon size to the default desktop font and icon size."},
	{IDM_VIEW_DETAILS, L"Displays information about each item in the window."},
	{IDM_VIEW_WINDOW_SIZE, L"Set the window size."},
	{IDM_VIEW_GO_TO, L"Go to the specified file or folder."},
	{IDM_VIEW_BACK, L"Go to the previous search."},
	{IDM_VIEW_FORWARD, L"Go to the next search."},
	{IDM_VIEW_HOME, L"Open the home search."},
	{IDM_VIEW_SHOW_ALL_HISTORY, L"A list of all previous searches."},
	{IDM_VIEW_LTR_RTL, L"Toggle LTR/RTL direction"},
	{IDM_SORT_NAME, L"Sort by name."},
	{IDM_SORT_PATH, L"Sort by path."},
	{IDM_SORT_SIZE, L"Sort by size."},
	{IDM_SORT_DATE_MODIFIED, L"Sort by date modified."},
	{IDM_SORT_DATE_CREATED, L"Sort by date created."},
	{IDM_SORT_ATTRIBUTES, L"Sort by attributes."},
	{IDM_SORT_EXTENSION, L"Sort by extension."},
	{IDM_SORT_TYPE, L"Sort by type."},
	{IDM_SORT_RUN_COUNT, L"Sort by run count."},
	{IDM_SORT_ASCENDING, L"Sort by ascending order."},
	{IDM_SORT_DESCENDING, L"Sort by descending order."},
	{IDM_SEARCH_MATCH_CASE, L"Toggles the search to match case or ignore case."},
	{IDM_SEARCH_MATCH_WHOLE_WORD,
	 L"Toggles the search to match whole words only or allow matches to be found inside words."},
	{IDM_SEARCH_MATCH_PATH, L"Match path and file name."},
	{IDM_SEARCH_MATCH_REGEX, L"Enable or disable regex."},
	{IDM_SEARCH_MATCH_DIACRITICS, L"Toggles the search to match or ignore diacritical marks."},
	{IDM_SEARCH_ADVANCED, L"Advanced search options."},
	{IDM_SEARCH_ADD_BOOKMARK, L"Adds the current search to your Bookmarks."},
	{IDM_SEARCH_ORGANIZE_BOOKMARKS, L"Opens the bookmarks manager."},
	{IDM_SEARCH_ADD_FILTER, L"Adds the current search to your Filters."},
	{IDM_SEARCH_ORGANIZE_FILTERS, L"Opens the filters manager."},
	{IDM_SEARCH_AS_YOU_TYPE, L"Search as you type."},
	{IDM_SEARCH_ENABLE_HISTORY, L"Enable search history."},
	{IDM_SEARCH_CLEAR_HISTORY, L"Clear Now."},
	{IDM_TOOLS_OPTIONS, L"Edit options."},
	{IDM_TOOLS_HTTP_SERVER,
	 L"Starts a HTTP server allowing remote users to search and access your folders and files with a web browser."},
	{IDM_TOOLS_ETP_SERVER,
	 L"Starts an ETP/FTP server allowing remote users to search and access your folders and files with an ETP/FTP client."},
	{IDM_TOOLS_CONNECT_ETP,
	 L"Connects to an ETP server, allowing you to search and access the host folders and files."},
	{IDM_TOOLS_DISCONNECT_ETP, L"Disconnects from a connected ETP server."},
	{IDM_TOOLS_INSTALL_SERVICE, L"Install and start the \"Everything\" service."},
	{IDM_TOOLS_UNINSTALL_SERVICE, L"Uninstall the \"Everything\" service."},
	{IDM_TOOLS_START_SERVICE, L"Start the \"Everything\" service."},
	{IDM_TOOLS_STOP_SERVICE, L"Stop the \"Everything\" service."},
	{IDM_TOOLS_ADMIN, L"Run \"Everything\" as Administrator."},
	{IDM_TOOLS_FILE_LIST_EDITOR,
	 L"Open the Everything file list editor to create new file lists or modify existing file lists."},
	{IDM_TOOLS_IMPORT, L"Import bookmarks from a Comma Separated Values (CSV) file."},

	{IDM_HELP_TOPICS, L"Show Help Topics."},
	{IDM_HELP_SEARCH_SYNTAX, L"Show search syntax help."},
	{IDM_HELP_REGEX_SYNTAX, L"Show regex syntax help."},
	{IDM_HELP_COMMAND_LINE, L"Show help on command line options."},
	{IDM_HELP_WEBSITE, L"Open the Everything website in your web browser."},
	{IDM_HELP_DONATE, L"Help support the future development of \"Everything\"."},
	{IDM_HELP_CHECK_UPDATES, L"Connects to the Everything website and checks for program updates."},
	{IDM_HELP_LICENSE, L"Show the license."},
	{IDM_HELP_CREDITS, L"Show the credits."},
	{IDM_HELP_ABOUT, L"Displays program information, version number, and copyright."},

	{IDM_FILE_CLOSE_FILE_LIST, L"Save the current file list."},
	{IDM_VIEW_STATUS_BAR, L"Shows or hides the status bar."},
	{IDM_EDIT_COPY_TO_FOLDER, L"Copy the selected files to another location."},
	{IDM_EDIT_MOVE_TO_FOLDER, L"Move the selected files to another location."},

	{IDM_FILE_CLOSE, L"Close the current search window."},
	{IDM_EDIT_CUT, L"Removes the selected items and copies them onto the Clipboard."},
	{IDM_VIEW_MEDIUM_THUMBNAILS, L"Displays items by using medium thumbnails."},
	{IDM_VIEW_LARGE_THUMBNAILS, L"Displays items by using large thumbnails."},
	{IDM_VIEW_EXTRA_LARGE_THUMBNAILS, L"Displays items by using extra-large thumbnails."},
	{static_cast<int>(BuiltinFilterCommand::SearchEverything), L"Include all files."},
	{static_cast<int>(BuiltinFilterCommand::SearchAudio), L"Search for audio files."},
	{static_cast<int>(BuiltinFilterCommand::SearchCompressed), L"Search for compressed files."},
	{static_cast<int>(BuiltinFilterCommand::SearchDocument), L"Search for document files."},
	{static_cast<int>(BuiltinFilterCommand::SearchExecutable), L"Search for executable files."},
	{static_cast<int>(BuiltinFilterCommand::SearchFolder), L"Search for folders."},
	{static_cast<int>(BuiltinFilterCommand::SearchPicture), L"Search for picture files."},
	{static_cast<int>(BuiltinFilterCommand::SearchVideo), L"Search for video files."},
};

struct PopupHelpEntry {
	const wchar_t* m_pLabel;
	const wchar_t* m_pText;
};
const PopupHelpEntry kPopupHelp[] = {
	{L"File", L"Contains commands for working with everything."},
	{L"Edit", L"Contains commands for editing search results."},
	{L"View", L"Contains commands for manipulating the view."},
	{L"Search", L"Contains search toggles."},
	{L"Bookmarks", L"Contains commands for working with bookmarks."},
	{L"Tools", L"Contains tools commands."},
	{L"Help", L"Contains help commands."},
	{L"Advanced", L"Contains advanced commands."},
	{L"Window Size", L"Contains commands for adjusting the size of the window."},
	{L"Zoom", L"Contains commands for adjusting the font and icon size."},
	{L"Sort by", L"Contains commands for sorting the result list."},
	{L"Go to", L"Contains commands for browsing search history."},
	{L"On Top", L"Contains commands for keeping this window on top of other windows."},
};

std::wstring StripMenuAmpersands(const std::wstring& text)
{
	std::wstring out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] == L'&') {
			if (i + 1 < text.size() && text[i + 1] == L'&') {
				out.push_back(L'&');
				++i;
			}
			continue;
		}
		out.push_back(text[i]);
	}
	return out;
}

const wchar_t* PopupHelpText(const std::wstring& label)
{
	for (const PopupHelpEntry& e : kPopupHelp) {
		if (label == e.m_pLabel) {
			return e.m_pText;
		}
	}
	return nullptr;
}

bool FindPopupLabel(HMENU menu, HMENU target, std::wstring* label, int depth)
{
	if (!menu || depth > 4) {
		return false;
	}
	const int count = ::GetMenuItemCount(menu);
	for (int i = 0; i < count; ++i) {
		wchar_t text[128] = {};
		if (!::GetMenuStringW(menu, static_cast<UINT>(i), text, static_cast<int>(std::size(text)),
							  MF_BYPOSITION))
		{
			continue;
		}
		HMENU sub = ::GetSubMenu(menu, i);
		if (sub == target) {
			*label = StripMenuAmpersands(text);
			return true;
		}
		if (sub && FindPopupLabel(sub, target, label, depth + 1)) {
			return true;
		}
	}
	return false;
}

}
namespace {

std::vector<MainWindow*> g_pMainWindows;

// True while MainWindow::RunMessageLoop is pumping messages. Windows destroyed
// before the loop starts (self-tests) must not post WM_QUIT into the queue.
bool g_bMessageLoopRunning = false;

CommandHost g_CommandHost;

constexpr int kCmdFocusSearch = 40500;
constexpr int kCmdSearchHistoryBase = IDM_HISTORY_BASE;

constexpr int kListStyle = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN |
						   WS_TABSTOP | LVS_OWNERDATA | LVS_SHOWSELALWAYS;

constexpr DWORD kListExStyle = LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT;

constexpr DWORD kToolbarStyle = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
constexpr DWORD kEditStyle = kToolbarStyle | WS_TABSTOP | ES_AUTOHSCROLL;
constexpr DWORD kStatusBarStyle = kToolbarStyle | SBARS_SIZEGRIP;

constexpr DWORD kMainWindowStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;

constexpr DWORD kMainWindowExStyle = WS_EX_APPWINDOW;

std::wstring FormatFileTime(const FILETIME& utc)
{
	if (utc.dwLowDateTime == 0 && utc.dwHighDateTime == 0) {
		return {};
	}
	FILETIME source = utc;
	FILETIME local{};
	if (!::FileTimeToLocalFileTime(&source, &local)) {
		return {};
	}
	SYSTEMTIME st{};
	if (!::FileTimeToSystemTime(&local, &st)) {
		return {};
	}

	const LCID date_locale = [] {
		wchar_t buffer[16] = {};
		if (::GetEnvironmentVariableW(L"EV_UI_DATE_LOCALE", buffer, 16) > 0
			&& std::wstring(buffer) == L"en-US")
		{
			return static_cast<LCID>(
				MAKELCID(MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), SORT_DEFAULT));
		}
		return static_cast<LCID>(LOCALE_USER_DEFAULT);
	}();
	wchar_t date[64] = {};
	wchar_t time[64] = {};
	if (::GetDateFormatW(date_locale, DATE_SHORTDATE, &st, nullptr, date,
						 static_cast<int>(std::size(date))) > 0
		&& ::GetTimeFormatW(date_locale, TIME_NOSECONDS, &st, nullptr, time,
						 static_cast<int>(std::size(time))) > 0)
	{
		std::wstring text = date;
		text += L" ";
		text += time;
		return text;
	}
	wchar_t buffer[64] = {};
	std::swprintf(buffer, std::size(buffer), L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth,
				  st.wDay, st.wHour, st.wMinute);
	return buffer;
}

namespace {
constexpr int64_t kUiUnixEpochOffsetSec = 11644473600LL;
FILETIME UiTicksToFileTime(uint64_t ticks)
{
	FILETIME ft{};
	ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFull);
	ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
	return ft;
}
FILETIME UiUnknownFileTime()
{
	FILETIME ft{};
	ft.dwLowDateTime = 0xFFFFFFFFu;
	ft.dwHighDateTime = 0xFFFFFFFFu;
	return ft;
}
FILETIME UiUnixToFileTime(int64_t nSec)
{
	FILETIME ft{};
	if (nSec > 0) {
		const uint64_t nTicks =
			(static_cast<uint64_t>(nSec) + static_cast<uint64_t>(kUiUnixEpochOffsetSec)) *
			10000000ull;
		ft.dwLowDateTime = static_cast<DWORD>(nTicks & 0xFFFFFFFFull);
		ft.dwHighDateTime = static_cast<DWORD>(nTicks >> 32);
	}
	return ft;
}
FILETIME UiEntryFileTime(int64_t unix_seconds, uint64_t raw_ticks, bool raw_valid)
{
	if (raw_valid) {
		if (raw_ticks == 0 || raw_ticks == kUnknownFileTime) {
			return UiUnknownFileTime();
		}
		return UiTicksToFileTime(raw_ticks);
	}
	if (unix_seconds <= INT64_MIN / 2) {
		return UiUnknownFileTime();
	}
	return UiUnixToFileTime(unix_seconds);
}
FILETIME UiEntryModifiedFileTime(const ev::search::FileEntry& entry)
{
	if (entry.date_modified_raw != 0 || entry.date_modified != 0) {
		return UiEntryFileTime(entry.date_modified, entry.date_modified_raw,
							   entry.date_modified_raw != 0);
	}
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (::GetFileAttributesExW(ev::search::FullPath(entry).c_str(), GetFileExInfoStandard, &data)) {
		return data.ftLastWriteTime;
	}
	return UiUnknownFileTime();
}
FILETIME UiEntryCreatedFileTime(const ev::search::FileEntry& entry)
{
	if (entry.date_created != 0) {
		return UiUnixToFileTime(entry.date_created);
	}
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (::GetFileAttributesExW(ev::search::FullPath(entry).c_str(), GetFileExInfoStandard, &data)) {
		return data.ftCreationTime;
	}
	return UiUnknownFileTime();
}
FILETIME UiEntryAccessedFileTime(const ev::search::FileEntry& entry)
{
	if (entry.date_accessed != 0) {
		return UiUnixToFileTime(entry.date_accessed);
	}
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (::GetFileAttributesExW(ev::search::FullPath(entry).c_str(), GetFileExInfoStandard, &data)) {
		return data.ftLastAccessTime;
	}
	return UiUnknownFileTime();
}
}

bool DecodeHotkeyValue(int value, UINT* pModifiers, UINT* pVk)
{
	if (value == 0) {
		return false;
	}
	const UINT vk = static_cast<UINT>(value & 0xFF);
	const UINT mods = (static_cast<UINT>(value) >> 8) & 0xFF;
	if (vk == 0) {
		return false;
	}
	UINT flags = 0;
	if (mods & 0x1) {
		flags |= MOD_CONTROL;
	}
	if (mods & 0x2) {
		flags |= MOD_ALT;
	}
	if (mods & 0x4) {
		flags |= MOD_SHIFT;
	}
	*pModifiers = flags;
	*pVk = vk;
	return true;
}

void PutClipboardText(HWND owner, const std::wstring& text)
{
	if (!::OpenClipboard(owner)) {
		return;
	}
	::EmptyClipboard();

	const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
	if (HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
		if (void* target = ::GlobalLock(memory)) {
			std::memcpy(target, text.c_str(), bytes);
			::GlobalUnlock(memory);
			if (!::SetClipboardData(CF_UNICODETEXT, memory)) {
				::GlobalFree(memory);
			}
		} else {
			::GlobalFree(memory);
		}
	}
	::CloseClipboard();
}

void PutClipboardTextCsv(HWND owner, const std::wstring& text)
{
	if (!::OpenClipboard(owner)) {
		return;
	}
	::EmptyClipboard();
	const std::string utf8 = ev::WideToUtf8(text);
	const size_t ansi_bytes = utf8.size() + 1;
	if (HGLOBAL ansi = ::GlobalAlloc(GMEM_MOVEABLE, ansi_bytes)) {
		if (void* target = ::GlobalLock(ansi)) {
			std::memcpy(target, utf8.c_str(), ansi_bytes);
			::GlobalUnlock(ansi);
			if (!::SetClipboardData(CF_TEXT, ansi)) {
				::GlobalFree(ansi);
			}
		} else {
			::GlobalFree(ansi);
		}
	}
	const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
	if (HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
		if (void* target = ::GlobalLock(memory)) {
			std::memcpy(target, text.c_str(), bytes);
			::GlobalUnlock(memory);
			if (!::SetClipboardData(CF_UNICODETEXT, memory)) {
				::GlobalFree(memory);
			}
		} else {
			::GlobalFree(memory);
		}
	}
	::CloseClipboard();
}

void PutClipboardFiles(HWND owner, const std::vector<std::wstring>& paths)
{
	if (paths.empty()) {
		return;
	}
	size_t chars = 0;
	for (const auto& path : paths) {
		chars += path.size() + 1;
	}
	chars += 1;
	const size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
	HGLOBAL drop_memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (!drop_memory) {
		return;
	}
	auto* drop = static_cast<DROPFILES*>(::GlobalLock(drop_memory));
	if (!drop) {
		::GlobalFree(drop_memory);
		return;
	}
	std::memset(drop, 0, sizeof(DROPFILES));
	drop->pFiles = sizeof(DROPFILES);
	drop->fWide = TRUE;
	auto* buffer = reinterpret_cast<wchar_t*>(reinterpret_cast<char*>(drop) + sizeof(DROPFILES));
	size_t offset = 0;
	for (const auto& path : paths) {
		std::memcpy(buffer + offset, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
		offset += path.size() + 1;
	}
	buffer[offset] = L'\0';
	::GlobalUnlock(drop_memory);

	HGLOBAL idl_memory = nullptr;
	PIDLIST_ABSOLUTE desktop = nullptr;
	if (SUCCEEDED(::SHGetFolderLocation(nullptr, CSIDL_DESKTOP, nullptr, 0, &desktop)) && desktop) {
		const UINT cidl = static_cast<UINT>(paths.size());
		std::vector<PIDLIST_ABSOLUTE> children;
		children.reserve(cidl);
		for (const auto& path : paths) {
			PIDLIST_ABSOLUTE pidl = ::ILCreateFromPathW(path.c_str());
			if (!pidl) {
				break;
			}
			children.push_back(pidl);
		}
		if (children.size() == cidl) {
			const UINT parent_bytes = ::ILGetSize(desktop);
			const UINT header_bytes = sizeof(UINT) * (2 + cidl);
			size_t total = header_bytes + parent_bytes;
			std::vector<UINT> child_offset(cidl, 0);
			for (UINT i = 0; i < cidl; ++i) {
				child_offset[i] = static_cast<UINT>(total);
				total += ::ILGetSize(children[i]);
			}
			idl_memory = ::GlobalAlloc(GMEM_MOVEABLE, total);
			if (idl_memory) {
				auto* base = static_cast<unsigned char*>(::GlobalLock(idl_memory));
				if (base) {
					auto* cida = reinterpret_cast<UINT*>(base);
					cida[0] = cidl;
					UINT* aoffset = cida + 1;
					aoffset[0] = header_bytes;
					for (UINT i = 0; i < cidl; ++i) {
						aoffset[i + 1] = child_offset[i];
					}
					std::memcpy(base + header_bytes, desktop, parent_bytes);
					for (UINT i = 0; i < cidl; ++i) {
						std::memcpy(base + child_offset[i], children[i], ::ILGetSize(children[i]));
					}
					::GlobalUnlock(idl_memory);
				} else {
					::GlobalFree(idl_memory);
					idl_memory = nullptr;
				}
			}
		}
		for (PIDLIST_ABSOLUTE pidl : children) {
			::ILFree(pidl);
		}
	}
	if (desktop) {
		::ILFree(desktop);
	}

	HGLOBAL effect_memory = nullptr;
	if (HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
		if (auto* value = static_cast<DWORD*>(::GlobalLock(memory))) {
			*value = 5;
			::GlobalUnlock(memory);
			effect_memory = memory;
		} else {
			::GlobalFree(memory);
		}
	}

	if (!::OpenClipboard(owner)) {
		::GlobalFree(drop_memory);
		if (idl_memory) {
			::GlobalFree(idl_memory);
		}
		if (effect_memory) {
			::GlobalFree(effect_memory);
		}
		return;
	}
	::EmptyClipboard();
	if (!::SetClipboardData(CF_HDROP, drop_memory)) {
		::GlobalFree(drop_memory);
	}
	const UINT idl_format = ::RegisterClipboardFormatW(L"Shell IDList Array");
	if (idl_memory) {
		if (!::SetClipboardData(idl_format, idl_memory)) {
			::GlobalFree(idl_memory);
		}
	}
	const UINT effect_format = ::RegisterClipboardFormatW(L"Preferred DropEffect");
	if (effect_memory) {
		if (!::SetClipboardData(effect_format, effect_memory)) {
			::GlobalFree(effect_memory);
		}
	}
	::CloseClipboard();
}

constexpr int kBuiltinFilterFirst = 45000;
constexpr int kBuiltinFilterLast = 45007;

bool DeletePermanently(HWND owner, const std::vector<std::wstring>& paths)
{
	if (paths.empty()) {
		return false;
	}
	std::wstring list;
	for (const auto& path : paths) {
		list += path;
		list.push_back(L'\0');
	}
	list.push_back(L'\0');
	SHFILEOPSTRUCTW op{};
	op.hwnd = owner;
	op.wFunc = FO_DELETE;
	op.pFrom = list.c_str();
	op.fFlags = 0;
	const int result = ::SHFileOperationW(&op);
	return result == 0 && !op.fAnyOperationsAborted;
}
bool DeleteToRecycleBin(HWND owner, const std::vector<std::wstring>& paths)
{
	if (paths.empty()) {
		return false;
	}
	std::wstring list;
	for (const auto& path : paths) {
		list += path;
		list.push_back(L'\0');
	}
	list.push_back(L'\0');
	SHFILEOPSTRUCTW op{};
	op.hwnd = owner;
	op.wFunc = FO_DELETE;
	op.pFrom = list.c_str();
	op.fFlags = ShellDeleteFlags();

	HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetModuleHandleW(nullptr));
	HWND progress = nullptr;
	if (RegisterShellFileOperationClass(instance)) {
		progress = ::CreateWindowExW(0, ShellFileOperationClassName(), L"", WS_POPUP | WS_VISIBLE,
									 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
		if (progress) {
			::SetFocus(progress);
			if (owner) {
				::EnableWindow(owner, FALSE);
			}
		}
	}
	const int result = ::SHFileOperationW(&op);
	if (progress) {
		if (owner) {
			::EnableWindow(owner, TRUE);
		}
		::SetFocus(progress);
		::DestroyWindow(progress);
	}
	return result == 0 && !op.fAnyOperationsAborted;
}

}

namespace {

constexpr const wchar_t* kCsvColumnNames[13] = {
	L"Name",
	L"Path",
	L"Size",
	L"Extension",
	L"Type",
	L"Date Modified",
	L"Date Created",
	L"Date Accessed",
	L"Attributes",
	L"Date Recently Changed",
	L"Run Count",
	L"Date Run",
	L"File List Filename",
};

int CsvColumnType(Column column)
{
	switch (column) {
	case Column::Name:
		return 0;
	case Column::Path:
		return 1;
	case Column::Size:
		return 2;
	case Column::Extension:
		return 3;
	case Column::Type:
		return 4;
	case Column::DateModified:
		return 5;
	case Column::DateCreated:
		return 6;
	case Column::DateAccessed:
		return 7;
	case Column::Attributes:
		return 8;
	case Column::DateRecentlyChanged:
		return 9;
	case Column::RunCount:
		return 10;
	case Column::FileListFilename:
		return 12;
	default:
		return 0;
	}
}

void AppendQuotedField(std::string& out, const std::wstring& text)
{
	const std::string utf8 = ev::WideToUtf8(text);
	out.push_back('"');
	for (char byte : utf8) {
		if (byte == '"') {
			out.push_back('"');
		}
		out.push_back(byte);
	}
	out.push_back('"');
}

void AppendDecimal(std::string& out, uint64_t value)
{
	char buffer[32] = {};
	std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
	out += buffer;
}

std::wstring AttributeText(uint32_t attributes)
{
	std::wstring text;
	const auto append = [&attributes, &text](uint32_t bit, wchar_t letter) {
		if ((attributes & bit) != 0) {
			text.push_back(letter);
		}
	};
	append(0x0001, L'R');
	append(0x0002, L'H');
	append(0x0004, L'S');
	append(0x0010, L'D');
	append(0x0020, L'A');
	append(0x0040, L'V');
	append(0x0080, L'N');
	append(0x0100, L'T');
	append(0x0200, L'P');
	append(0x0400, L'L');
	append(0x0800, L'C');
	append(0x1000, L'O');
	append(0x2000, L'I');
	append(0x4000, L'E');
	return text;
}

uint64_t FileTimeValue(const FILETIME& value)
{
	return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

bool IsUnknownFileTime(const FILETIME& value)
{
	return FileTimeValue(value) == kUnknownFileTime;
}

bool IsUnknownSize(const ResultRow& row)
{
	if (row.size == kUnknownFileTime) {
		return true;
	}
	return row.is_folder && row.size == 0;
}

bool FileTimeToLocalText(const FILETIME& utc, std::wstring* text)
{
	SYSTEMTIME system_time{};
	SYSTEMTIME local_time{};
	bool ok = ::FileTimeToSystemTime(&utc, &system_time) != FALSE
		&& ::SystemTimeToTzSpecificLocalTime(nullptr, &system_time, &local_time) != FALSE;
	if (!ok) {
		FILETIME local_file_time{};
		ok = ::FileTimeToLocalFileTime(&utc, &local_file_time) != FALSE
			&& ::FileTimeToSystemTime(&local_file_time, &local_time) != FALSE;
	}
	if (!ok) {
		return false;
	}
	wchar_t buffer[32] = {};
	std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"%04d-%02d-%02d %02d:%02d:%02d",
				  local_time.wYear, local_time.wMonth, local_time.wDay, local_time.wHour,
				  local_time.wMinute, local_time.wSecond);
	*text = buffer;
	return true;
}

std::wstring FullPathOfRow(const ResultRow& row)
{
	if (row.path.empty()) {
		return row.name;
	}
	if (row.name.empty()) {
		return row.path;
	}
	return row.path + L"\\" + row.name;
}

struct RawFileListContext {
	bool m_bReady = false;
	std::wstring m_wstrPath;
	std::map<std::wstring, std::string> m_MapByKey;
};
RawFileListContext g_RawFileList;

bool RawReadBytes(const std::wstring& path, std::string* bytes)
{
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
								nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER size{};
	bool ok = false;
	if (::GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= (64ll << 20)) {
		bytes->resize(static_cast<size_t>(size.QuadPart));
		DWORD dwRead = 0;
		ok = bytes->empty()
			|| (::ReadFile(file, bytes->data(), static_cast<DWORD>(bytes->size()), &dwRead, nullptr)
			&& dwRead == bytes->size());
		if (ok) {
			bytes->resize(dwRead);
		}
	}
	::CloseHandle(file);
	return ok;
}

std::wstring RawDecodeUtf8(const std::string& bytes)
{
	if (bytes.empty()) {
		return {};
	}
	const int length =
		::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
	if (length <= 0) {
		return {};
	}
	std::wstring text(static_cast<size_t>(length), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(),
						  length);
	return text;
}

bool RawParseFirstCsvField(const std::string& line, std::string* field)
{
	field->clear();
	size_t i = 0;
	if (i < line.size() && line[i] == '"') {
		++i;
		for (; i < line.size(); ++i) {
			const char ch = line[i];
			if (ch == '"') {
				if (i + 1 < line.size() && line[i + 1] == '"') {
					field->push_back('"');
					++i;
					continue;
				}
				return true;
			}
			field->push_back(ch);
		}
		return true;
	}
	while (i < line.size() && line[i] != ',') {
		field->push_back(line[i++]);
	}
	return true;
}

void RawInsertKey(const std::wstring& wide_path, const std::string& raw)
{
	if (wide_path.empty()) {
		return;
	}
	const std::wstring key = ev::search::FoldCase(wide_path);
	if (!g_RawFileList.m_MapByKey.count(key)) {
		g_RawFileList.m_MapByKey[key] = raw;
	}
}

void PrepareRawFileListExport(const std::wstring& path)
{
	g_RawFileList = RawFileListContext();
	g_RawFileList.m_wstrPath = path;
	if (path.empty()) {
		return;
	}
	std::string bytes;
	if (!RawReadBytes(path, &bytes) || bytes.empty()) {
		return;
	}
	size_t start = 0;
	bool first_line = true;
	while (start < bytes.size()) {
		size_t end = bytes.find('\n', start);
		if (end == std::string::npos) {
			end = bytes.size();
		}
		std::string line = bytes.substr(start, end - start);
		start = end + 1;
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line.empty()) {
			continue;
		}
		if (first_line) {
			first_line = false;
			if (line.rfind("Filename,", 0) == 0) {
				continue;
			}
		}
		std::string raw;
		if (!RawParseFirstCsvField(line, &raw)) {
			continue;
		}
		const std::wstring wide = RawDecodeUtf8(raw);
		if (wide.empty()) {
			continue;
		}
		RawInsertKey(wide, raw);

		std::wstring wide_ancestor = wide;
		std::string raw_ancestor = raw;
		for (;;) {
			const size_t slash = wide_ancestor.find_last_of(L'\\');
			if (slash == std::wstring::npos || slash == 0) {
				break;
			}
			wide_ancestor = wide_ancestor.substr(0, slash);
			const size_t raw_slash = raw_ancestor.find_last_of("\\/");
			if (raw_slash != std::string::npos) {
				raw_ancestor = raw_ancestor.substr(0, raw_slash);
			}
			RawInsertKey(wide_ancestor, raw_ancestor);
		}
	}
	g_RawFileList.m_bReady = !g_RawFileList.m_MapByKey.empty();
}

bool RawPathForRow(const ResultRow& row, std::string* raw)
{
	if (!g_RawFileList.m_bReady || !raw) {
		return false;
	}
	const auto it = g_RawFileList.m_MapByKey.find(ev::search::FoldCase(FullPathOfRow(row)));
	if (it == g_RawFileList.m_MapByKey.end()) {
		return false;
	}
	*raw = it->second;
	return true;
}

bool RawSplitPathForRow(const ResultRow& row, std::string* name, std::string* path)
{
	std::string raw;
	if (!RawPathForRow(row, &raw)) {
		return false;
	}
	const size_t slash = raw.find_last_of("\\/");
	if (slash == std::string::npos) {
		*name = raw;
		path->clear();
	} else {
		*name = raw.substr(slash + 1);
		*path = raw.substr(0, slash);
	}
	return true;
}

std::string RawQuoteBytes(const std::string& refBytes)
{
	std::string out;
	out.reserve(refBytes.size() + 2);
	out.push_back('"');
	for (char byte : refBytes) {
		if (byte == '"') {
			out.push_back('"');
		}
		out.push_back(byte);
	}
	out.push_back('"');
	return out;
}

std::wstring FileListPathFromCommandLine()
{
	static std::wstring cached;
	static bool loaded = false;
	if (loaded) {
		return cached;
	}
	loaded = true;
	int argc = 0;
	wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (!argv) {
		return cached;
	}
	for (int i = 1; i + 1 < argc; ++i) {
		if (::_wcsicmp(argv[i], L"-file-list") == 0 || ::_wcsicmp(argv[i], L"-filelist") == 0) {
			cached = argv[i + 1];
			break;
		}
	}
	::LocalFree(argv);
	return cached;
}

std::vector<std::wstring> SplitListValue(const std::wstring& value)
{
	std::vector<std::wstring> parts;
	std::wstring current;
	const wchar_t separator = value.find(L';') != std::wstring::npos ? L';' : L',';
	for (wchar_t ch : value) {
		if (ch == separator) {
			parts.push_back(current);
			current.clear();
		} else {
			current.push_back(ch);
		}
	}
	parts.push_back(current);
	for (auto& part : parts) {
		size_t begin = 0;
		size_t end = part.size();
		while (begin < end && iswspace(part[begin])) {
			++begin;
		}
		while (end > begin && iswspace(part[end - 1])) {
			--end;
		}
		part = part.substr(begin, end - begin);
	}
	return parts;
}

std::vector<std::wstring> ReadIniListValue(const std::wstring& ini_path, const wchar_t* key)
{
	std::vector<std::wstring> out;
	std::string bytes;
	if (!RawReadBytes(ini_path, &bytes) || bytes.empty() || !key) {
		return out;
	}
	const std::wstring text = RawDecodeUtf8(bytes);
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find(L'\n', start);
		if (end == std::wstring::npos) {
			end = text.size();
		}
		std::wstring line = text.substr(start, end - start);
		start = end + 1;
		if (!line.empty() && line.back() == L'\r') {
			line.pop_back();
		}
		const size_t equals = line.find(L'=');
		if (equals == std::wstring::npos) {
			continue;
		}
		if (line.substr(0, equals) != key) {
			continue;
		}
		out = SplitListValue(line.substr(equals + 1));
		break;
	}
	return out;
}

int LinkTypeIndexFromText(const std::wstring& text)
{
	if (text.find(L"ftp://") != std::wstring::npos) {
		return 3;
	}
	if (text.find(L"$") != std::wstring::npos) {
		return 2;
	}
	if (text.find(L"\\\\") != std::wstring::npos) {
		return 1;
	}
	return 0;
}

void AppendUtf8LogFile(const wchar_t* path, const std::string& bytes)
{
	HANDLE file = ::CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
								OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return;
	}
	DWORD dwWritten = 0;
	::WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &dwWritten, nullptr);
	::CloseHandle(file);
}

class EtpResultSource final : public ResultSource {
	public:
	bool Connect(const ConnectEtpValues& values, std::wstring* err)
	{
		m_Values = values;
		m_pClient = std::make_unique<ev::net::EtpClient>();

		ev::net::EtpConnectionOptions options;
		options.host = values.host;
		options.port = static_cast<uint16_t>(values.port > 0 ? values.port : 21);
		options.username = values.username.empty() ? L"anonymous" : values.username;
		options.password = values.password;
		options.link_type = values.link_type_index;
		options.rewrite_patterns = values.rewrite_patterns;
		options.rewrite_substitutions = values.rewrite_substitutions;
		options.dwTimeoutMs = 4000;
		std::wstring wstrError;
		if (!m_pClient->Connect(options, &wstrError)) {
			if (err) {
				*err = wstrError;
			}
			return false;
		}
		m_wstrStatus = L"ETP: " + values.host + L":" + std::to_wstring(options.port);
		if (!values.rewrite_patterns.empty()) {
			m_wstrStatus += L" (rewrite=" + std::to_wstring(values.rewrite_patterns.size()) + L")";
		}
		return true;
	}
	void Disconnect()
	{
		if (m_pClient) {
			m_pClient->Disconnect();
		}
		m_pClient.reset();
	}
	bool IsConnected() const { return m_pClient && m_pClient->IsConnected(); }

	uint64_t Count() const override
	{
		const_cast<EtpResultSource*>(this)->EnsureQuery();
		return m_ullCount;
	}
	bool GetRow(uint64_t index, ResultRow& row) const override
	{
		const_cast<EtpResultSource*>(this)->EnsureQuery();
		if (index >= m_Result.items.size()) {
			return false;
		}
		const ev::net::EtpQueryItem& item = m_Result.items[static_cast<size_t>(index)];
		row = ResultRow();
		row.name = item.name;
		row.path = item.path;
		row.is_folder = item.is_folder;
		row.size = item.size;
		row.attributes = item.attributes;
		row.date_modified.dwLowDateTime = static_cast<DWORD>(item.date_modified & 0xFFFFFFFFull);
		row.date_modified.dwHighDateTime = static_cast<DWORD>(item.date_modified >> 32);
		row.date_created.dwLowDateTime = static_cast<DWORD>(item.date_created & 0xFFFFFFFFull);
		row.date_created.dwHighDateTime = static_cast<DWORD>(item.date_created >> 32);
		row.date_recently_changed.dwLowDateTime =
			static_cast<DWORD>(item.date_recently_changed & 0xFFFFFFFFull);
		row.date_recently_changed.dwHighDateTime =
			static_cast<DWORD>(item.date_recently_changed >> 32);
		const size_t dot = item.name.rfind(L'.');
		if (dot != std::wstring::npos && dot + 1 < item.name.size()) {
			row.extension = item.name.substr(dot);
		}
		row.type = item.is_folder ? L"Folder" : L"File";

		if (m_pClient) {
			const std::wstring wstrRewritten = m_pClient->RewritePath(item.FullPath());
			if (!wstrRewritten.empty()) {
				const size_t slash = wstrRewritten.find_last_of(L'\\');
				if (slash == std::wstring::npos) {
					row.name = wstrRewritten;
					row.path.clear();
				} else {
					row.name = wstrRewritten.substr(slash + 1);
					row.path = wstrRewritten.substr(0, slash);
				}
			}
		}
		return true;
	}
	void SetQuery(const std::wstring& text, const QueryOptions& options) override
	{
		m_wstrSearch = text;
		m_Query = options;
		m_bNeedQuery = true;
	}
	void SetSort(const SortKey& key) override
	{
		m_Sort = key;
		m_bNeedQuery = true;
	}
	void Refresh() override { m_bNeedQuery = true; }
	std::wstring StatusText() const override { return m_wstrStatus; }

	private:
	void EnsureQuery()
	{
		if (!m_bNeedQuery) {
			return;
		}
		m_bNeedQuery = false;
		m_Result = ev::net::EtpQueryResult();
		if (!m_pClient || !m_pClient->IsConnected()) {
			m_ullCount = 0;
			m_wstrStatus = L"ETP: not connected";
			return;
		}
		ev::net::EtpQueryOptions options;
		options.search = m_wstrSearch;
		options.match_case = m_Query.match_case;
		options.whole_word = m_Query.match_whole_word;
		options.match_path = m_Query.match_path;
		options.regex = m_Query.match_regex;
		options.match_diacritics = m_Query.match_diacritics;
		options.path_column = true;
		options.size_column = true;
		options.attributes_column = true;
		options.date_modified_column = true;
		options.date_created_column = true;
		options.count = 1000;
		switch (m_Sort.column) {
		case Column::Path:
			options.sort_code = m_Sort.ascending ? 2 : 3;
			break;
		case Column::Size:
			options.sort_code = m_Sort.ascending ? 4 : 5;
			break;
		case Column::DateModified:
			options.sort_code = m_Sort.ascending ? 12 : 13;
			break;
		case Column::DateCreated:
			options.sort_code = m_Sort.ascending ? 10 : 11;
			break;
		default:
			options.sort_code = m_Sort.ascending ? 0 : 1;
			break;
		}
		std::wstring wstrError;
		if (!m_pClient->Query(options, &m_Result, &wstrError)) {
			m_wstrStatus = L"ETP query failed: " + wstrError;
			m_ullCount = 0;
			return;
		}
		m_ullCount = m_Result.items.size();
		m_wstrStatus = L"ETP: " + m_Values.host + L":" + std::to_wstring(m_Values.port) + L" (" +
					   std::to_wstring(m_Result.result_count) + L" result" +
					   (m_Result.result_count == 1 ? L"" : L"s") + L")";
	}

	ConnectEtpValues m_Values;
	std::unique_ptr<ev::net::EtpClient> m_pClient;
	mutable ev::net::EtpQueryResult m_Result;
	std::wstring m_wstrSearch;
	QueryOptions m_Query;
	SortKey m_Sort;
	mutable uint64_t m_ullCount = 0;
	mutable bool m_bNeedQuery = true;
	std::wstring m_wstrStatus;
};

bool ReadWholeFileBytes(const std::wstring& path, std::string* bytes)
{
	bytes->clear();
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
								nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER size{};
	bool ok = false;
	if (::GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= (4ll << 20)) {
		bytes->resize(static_cast<size_t>(size.QuadPart));
		DWORD dwRead = 0;
		ok = bytes->empty()
			|| (::ReadFile(file, bytes->data(), static_cast<DWORD>(bytes->size()), &dwRead, nullptr)
			&& dwRead == bytes->size());
		if (ok) {
			bytes->resize(dwRead);
		}
	}
	::CloseHandle(file);
	return ok;
}

bool AsciiStartsWithIgnoreCase(const std::string& line, const char* prefix)
{
	size_t i = 0;
	for (; prefix[i] != '\0'; ++i) {
		if (i >= line.size()) {
			return false;
		}
		char a = line[i];
		char b = prefix[i];
		if (a >= 'A' && a <= 'Z') {
			a = static_cast<char>(a - 'A' + 'a');
		}
		if (b >= 'A' && b <= 'Z') {
			b = static_cast<char>(b - 'A' + 'a');
		}
		if (a != b) {
			return false;
		}
	}
	return true;
}

int ParseIniInt(const std::string& text)
{
	size_t pos = 0;
	while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) {
		++pos;
	}
	bool negative = false;
	if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) {
		negative = text[pos] == '-';
		++pos;
	}
	int base = 10;
	if (pos + 1 < text.size()
		&& text[pos] == '0'
		&& (text[pos + 1] == 'x'
		|| text[pos + 1] == 'X'))
	{
		base = 16;
		pos += 2;
	}
	long long value = 0;
	while (pos < text.size()) {
		const char c = text[pos];
		int digit = -1;
		if (c >= '0' && c <= '9') {
			digit = c - '0';
		} else if (base == 16 && c >= 'a' && c <= 'f') {
			digit = c - 'a' + 10;
		} else if (base == 16 && c >= 'A' && c <= 'F') {
			digit = c - 'A' + 10;
		}
		if (digit < 0) {
			break;
		}
		value = value * base + digit;
		++pos;
	}
	return static_cast<int>(negative ? -value : value);
}

constexpr char kLastExportTypeKey[] = "last_export_type";

int ReadLastExportType(const std::wstring& ini_path)
{
	std::string bytes;
	if (!ReadWholeFileBytes(ini_path, &bytes)) {
		return 0;
	}
	size_t pos = 0;
	if (bytes.size() >= 3
		&& static_cast<unsigned char>(bytes[0]) == 0xEF
		&& static_cast<unsigned char>(bytes[1]) == 0xBB
		&& static_cast<unsigned char>(bytes[2]) == 0xBF)
	{
		pos = 3;
	}
	while (pos <= bytes.size()) {
		size_t end = bytes.find('\n', pos);
		if (end == std::string::npos) {
			end = bytes.size();
		}
		std::string line = bytes.substr(pos, end - pos);
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (AsciiStartsWithIgnoreCase(line, kLastExportTypeKey)) {
			const size_t after_key = sizeof(kLastExportTypeKey) - 1;
			if (after_key < line.size() && line[after_key] == '=') {
				return ParseIniInt(line.substr(after_key + 1));
			}
		}
		if (end >= bytes.size()) {
			break;
		}
		pos = end + 1;
	}
	return 0;
}

bool WriteLastExportType(const std::wstring& ini_path, int value)
{
	if (ini_path.empty()) {
		return false;
	}
	std::string bytes;
	const bool existed = ReadWholeFileBytes(ini_path, &bytes);

	if (!existed) {
		return false;
	}
	std::string value_text = std::to_string(value);
	bool replaced = false;
	std::string out;
	out.reserve(bytes.size() + 32);
	size_t pos = 0;
	while (pos < bytes.size()) {
		size_t end = bytes.find('\n', pos);
		if (end == std::string::npos) {
			end = bytes.size();
		}
		std::string line = bytes.substr(pos, end - pos);
		std::string bare = line;
		if (!bare.empty() && bare.back() == '\r') {
			bare.pop_back();
		}
		if (!replaced
			&& AsciiStartsWithIgnoreCase(bare, kLastExportTypeKey)
			&& bare.size() > sizeof(kLastExportTypeKey) - 1
			&& bare[sizeof(kLastExportTypeKey) - 1] == '=')
		{
			out += kLastExportTypeKey;
			out += '=';
			out += value_text;
			if (!line.empty() && line.back() == '\r') {
				out += '\r';
			}
			replaced = true;
			if (end < bytes.size()) {
				out += '\n';
			}
			if (end >= bytes.size()) {
				break;
			}
			pos = end + 1;
			continue;
		}
		out.append(bytes, pos, end - pos);
		if (end < bytes.size()) {
			out += '\n';
		}
		pos = end + 1;
	}
	if (!replaced) {
		if (!out.empty() && out.back() != '\n') {
			out += "\r\n";
		}
		out += kLastExportTypeKey;
		out += '=';
		out += value_text;
		out += "\r\n";
	}
	const std::wstring temp_path = ini_path + L".tmp";
	HANDLE file = ::CreateFileW(temp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool ok = true;
	size_t written = 0;
	while (written < out.size()) {
		const DWORD dwChunk = static_cast<DWORD>(std::min<size_t>(out.size() - written, 1u << 20));
		DWORD dwWrote = 0;
		if (!::WriteFile(file, out.data() + written, dwChunk, &dwWrote, nullptr) || dwWrote == 0) {
			ok = false;
			break;
		}
		written += dwWrote;
	}
	::CloseHandle(file);
	if (!ok) {
		::DeleteFileW(temp_path.c_str());
		return false;
	}
	if (!::MoveFileExW(temp_path.c_str(), ini_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		::DeleteFileW(temp_path.c_str());
		return false;
	}
	return true;
}

std::vector<Column> CurrentViewColumns(const Settings& settings)
{
	std::vector<Column> columns;
	for (int i = 0; i < kColumnCount; ++i) {
		if (settings.column_visible[i]) {
			columns.push_back(static_cast<Column>(i));
		}
	}
	std::stable_sort(columns.begin(), columns.end(), [&settings](Column a, Column b) {
		const int ia = static_cast<int>(a);
		const int ib = static_cast<int>(b);
		if (settings.column_pos[ia] != settings.column_pos[ib]) {
			return settings.column_pos[ia] < settings.column_pos[ib];
		}
		return ia < ib;
	});
	return columns;
}

std::string BuildCsvData(ResultSource* source, const Settings& settings)
{
	std::string out;
	const std::vector<Column> columns = CurrentViewColumns(settings);
	const uint64_t total = source ? source->Count() : 0;
	out.reserve(static_cast<size_t>(total) * 96 + 128);
	for (size_t i = 0; i < columns.size(); ++i) {
		if (i) {
			out.push_back(',');
		}
		const int type = CsvColumnType(columns[i]);
		AppendQuotedField(out, kCsvColumnNames[type > 12 ? 0 : type]);
	}
	out += "\r\n";
	ResultRow row{};
	for (uint64_t index = 0; index < total; ++index) {
		if (!source->GetRow(index, row)) {
			continue;
		}
		std::string raw_name;
		std::string raw_path;
		const bool has_raw = RawSplitPathForRow(row, &raw_name, &raw_path);
		for (size_t i = 0; i < columns.size(); ++i) {
			if (i) {
				out.push_back(',');
			}
			const int type = CsvColumnType(columns[i]);
			switch (type) {
			case 0:
				if (has_raw) {
					out += RawQuoteBytes(raw_name);
				} else {
					AppendQuotedField(out, row.name);
				}
				break;
			case 1:
				if (has_raw) {
					out += RawQuoteBytes(raw_path);
				} else {
					AppendQuotedField(out, row.path);
				}
				break;
			case 2:
				if (!IsUnknownSize(row)) {
					AppendDecimal(out, row.size);
				}
				break;
			case 3:
				AppendQuotedField(out, row.extension);
				break;
			case 4:
				if (!row.type.empty()) {
					AppendQuotedField(out, row.type);
				}
				break;
			case 5:
			case 6:
			case 7:
			case 9: {
				const FILETIME* date = type == 5   ? &row.date_modified
									   : type == 6 ? &row.date_created
									   : type == 7 ? &row.date_accessed
												   : &row.date_recently_changed;
				std::wstring text;
				if (!IsUnknownFileTime(*date) && FileTimeToLocalText(*date, &text)) {
					out += ev::WideToUtf8(text);
				}
				break;
			}
			case 8:
				AppendQuotedField(out, AttributeText(row.attributes));
				break;
			case 10:
				if (row.run_count != 0) {
					AppendDecimal(out, row.run_count);
				}
				break;
			case 12:
				AppendQuotedField(out, row.file_list ? row.file_list : L"");
				break;
			default:
				break;
			}
		}
		out += "\r\n";
	}
	return out;
}

std::string BuildEfuData(ResultSource* source)
{
	std::string out;
	const uint64_t total = source ? source->Count() : 0;
	out.reserve(static_cast<size_t>(total) * 80 + 96);
	out += "Filename,Size,Date Modified,Date Created,Attributes\r\n";
	ResultRow row{};
	for (uint64_t index = 0; index < total; ++index) {
		if (!source->GetRow(index, row)) {
			continue;
		}
		std::string raw_name;
		if (RawPathForRow(row, &raw_name)) {
			out += RawQuoteBytes(raw_name);
		} else {
			AppendQuotedField(out, FullPathOfRow(row));
		}
		out.push_back(',');
		if (!IsUnknownSize(row)) {
			AppendDecimal(out, row.size);
		}
		out.push_back(',');
		if (!IsUnknownFileTime(row.date_modified)) {
			AppendDecimal(out, FileTimeValue(row.date_modified));
		}
		out.push_back(',');
		if (!IsUnknownFileTime(row.date_created)) {
			AppendDecimal(out, FileTimeValue(row.date_created));
		}
		out.push_back(',');
		AppendDecimal(out, row.attributes);
		out += "\r\n";
	}
	return out;
}

}

UINT ShellDeleteFlags()
{
	return FOF_ALLOWUNDO;
}

const wchar_t* ShellFileOperationClassName()
{
	return L"EVERYTHING_SHFILEOPERATION";
}

bool RegisterShellFileOperationClass(HINSTANCE instance)
{
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = ::DefWindowProcW;
	wc.hInstance = instance;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
	wc.lpszClassName = ShellFileOperationClassName();
	if (::RegisterClassExW(&wc)) {
		return true;
	}
	return ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

std::wstring IniPathFromCommandLine()
{
	int argc = 0;
	wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	std::wstring path;
	if (argv) {
		for (int i = 1; i + 1 < argc; ++i) {
			if (::_wcsicmp(argv[i], L"-config") == 0) {
				path = argv[i + 1];
				break;
			}
		}
		::LocalFree(argv);
	}
	if (path.empty()) {
		path = Settings::DefaultIniPath();
	}
	return path;
}

std::wstring InstanceNameFromCommandLine()
{
	static std::wstring cached;
	static bool loaded = false;
	if (loaded) {
		return cached;
	}
	loaded = true;
	int argc = 0;
	wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (!argv) {
		return cached;
	}
	for (int i = 1; i + 1 < argc; ++i) {
		if (::_wcsicmp(argv[i], L"-instance") == 0) {
			cached = argv[i + 1];
			break;
		}
	}
	::LocalFree(argv);
	return cached;
}

namespace {
NewWindowCallback g_pNewWindowCallback;
void (*g_pWindowDestroyCallback)(MainWindow*) = nullptr;
}

void SetNewWindowCallback(NewWindowCallback callback)
{
	g_pNewWindowCallback = callback;
}
void RequestNewWindow()
{
	if (g_pNewWindowCallback) {
		g_pNewWindowCallback();
	}
}

void MainWindow::SetDestroyCallback(void (*callback)(MainWindow*))
{
	g_pWindowDestroyCallback = callback;
}

void MainWindow::SetAutoDestroy(bool auto_destroy)
{
	m_bAutoDestroy = auto_destroy;
}

MainWindow::MainWindow() = default;

MainWindow::~MainWindow()
{

	if (m_Theme.font && !ThemeIsStockFont(m_Theme.font)) {
		::DeleteObject(m_Theme.font);
	}
	m_Theme.font = nullptr;

	if (m_hStatusBarFont) {
		::DeleteObject(m_hStatusBarFont);
		m_hStatusBarFont = nullptr;
	}

	if (m_hBoldListFont) {
		::DeleteObject(m_hBoldListFont);
		m_hBoldListFont = nullptr;
	}
}

std::wstring FormatMainWindowClassName(const std::wstring& instance_name)
{
	if (instance_name.empty()) {
		return kMainWindowClassName;
	}
	std::wstring name = kMainWindowClassName;
	name += L"_(";
	name += instance_name;
	name += L")";
	return name;
}

std::wstring MainWindowClassName()
{
	return FormatMainWindowClassName(InstanceNameFromCommandLine());
}

ATOM MainWindow::RegisterWindowClass(HINSTANCE instance)
{
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);

	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = &MainWindow::WndProc;
	wc.hInstance = instance;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
	const std::wstring class_name = MainWindowClassName();
	wc.lpszClassName = class_name.c_str();
	wc.lpszMenuName = nullptr;

	wc.hIcon = static_cast<HICON>(::LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
											   ::GetSystemMetrics(SM_CXICON),
											   ::GetSystemMetrics(SM_CYICON), 0));
	wc.hIconSm = static_cast<HICON>(::LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
												 ::GetSystemMetrics(SM_CXSMICON),
												 ::GetSystemMetrics(SM_CYSMICON), 0));
	if (!wc.hIcon) {
		wc.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
	}
	if (!wc.hIconSm) {
		wc.hIconSm = wc.hIcon;
	}
	const ATOM atom = ::RegisterClassExW(&wc);
	if (atom == 0) {

		if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			return 0;
		}
		return 1;
	}
	return atom;
}

bool MainWindow::Create(HINSTANCE instance, ResultSource* source, const wchar_t* initial_search,
						const Settings* initial_settings)
{
	m_hInstance = instance;
	m_pSource = source;
	if (initial_settings) {
		m_Settings = *initial_settings;
		m_Settings.Sanitize();
	} else {
		m_wstrIniPath = Settings::DefaultIniPath();
		m_Settings.instance_name = InstanceNameFromCommandLine();
		m_Settings.Load(m_wstrIniPath);
		m_Settings.Sanitize();
	}

	if (m_wstrIniPath.empty()) {
		m_wstrIniPath = IniPathFromCommandLine();
	}
	m_Sort.column = static_cast<Column>(m_Settings.sort_column);
	m_Sort.ascending = m_Settings.sort_ascending;

	if (!RegisterWindowClass(instance)) {
		return false;
	}

	WNDCLASSEXW toolbar_class{};
	toolbar_class.cbSize = sizeof(toolbar_class);
	toolbar_class.style = CS_DBLCLKS;
	toolbar_class.lpfnWndProc = &MainWindow::ToolbarProc;
	toolbar_class.hInstance = instance;
	toolbar_class.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	toolbar_class.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
	toolbar_class.lpszClassName = L"EVERYTHING_TOOLBAR";
	::RegisterClassExW(&toolbar_class);

	int x = m_Settings.window_x;
	int y = m_Settings.window_y;
	int cx = m_Settings.window_wide;
	int cy = m_Settings.window_high;
	if (x <= -30000 || y <= -30000) {
		x = CW_USEDEFAULT;
		y = CW_USEDEFAULT;
	}

	HMENU menu = CreateMainMenu();

	const std::wstring title =
		FormatWindowTitle(m_Settings.window_title_format, initial_search ? initial_search : L"",
						  L"Everything", InstanceNameFromCommandLine());

	m_bCreating = true;
	HWND hwnd = ::CreateWindowExW(kMainWindowExStyle, MainWindowClassName().c_str(), title.c_str(),
								  kMainWindowStyle, x, y, cx, cy, nullptr, menu, instance, this);
	m_bCreating = false;
	if (!hwnd) {
		return false;
	}
	m_hWnd = hwnd;

	if (m_Settings.maximized) {
		::ShowWindow(m_hWnd, SW_MAXIMIZE);
	}
	if (initial_search && *initial_search) {
		SetSearchText(initial_search, true);
	} else {
		Requery();
	}
	return true;
}

LRESULT CALLBACK MainWindow::ToolbarProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps{};
		HDC dc = ::BeginPaint(hwnd, &ps);
		RECT rc{};
		::GetClientRect(hwnd, &rc);
		::FillRect(dc, &rc, static_cast<HBRUSH>(::GetStockObject(WHITE_BRUSH)));

		UINT dpi = 96;
		if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
			using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
			auto get_dpi = reinterpret_cast<GetDpiForWindowFn>(
				reinterpret_cast<void*>(::GetProcAddress(user32, "GetDpiForWindow")));
			if (get_dpi) {
				dpi = get_dpi(hwnd);
			}
		}
		const int left = ::MulDiv(3, dpi, 120);
		const int top = ::MulDiv(2, dpi, 120);
		const int right = rc.right - ::MulDiv(4, dpi, 120);
		const int bottom = ::MulDiv(27, dpi, 120);
		HPEN pen = ::CreatePen(PS_SOLID, 1, RGB(0xAB, 0xAD, 0xB3));
		HGDIOBJ old_pen = ::SelectObject(dc, pen);
		HGDIOBJ old_brush = ::SelectObject(dc, ::GetStockObject(NULL_BRUSH));
		::Rectangle(dc, left, top, right, bottom);
		::SelectObject(dc, old_brush);
		::SelectObject(dc, old_pen);
		::DeleteObject(pen);

		RECT separator{0, rc.bottom - 1, rc.right, rc.bottom};
		HBRUSH sep = ::CreateSolidBrush(RGB(0xDC, 0xDC, 0xDC));
		::FillRect(dc, &separator, sep);
		::DeleteObject(sep);
		::EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_LBUTTONUP: {
		RECT rc{};
		::GetClientRect(hwnd, &rc);
		const int x = static_cast<short>(LOWORD(lparam));
		if (x > rc.right - 24) {
			::SendMessageW(::GetParent(hwnd), WM_COMMAND,
						   MAKEWPARAM(IDC_SEARCH_HISTORY_BTN, BN_CLICKED), 0);
		}
		return 0;
	}

	case WM_COMMAND:
		if (HWND parent = ::GetParent(hwnd)) {
			::SendMessageW(parent, WM_COMMAND, wparam, lparam);
		}
		return 0;
	default:
		break;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK MainWindow::HeaderSubclassProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
												UINT_PTR id, DWORD_PTR ref)
{
	auto* self = reinterpret_cast<MainWindow*>(ref);
	if (self) {
		if (msg == WM_CONTEXTMENU) {
			POINT pt{};
			if (lparam == static_cast<LPARAM>(-1)) {
				::GetCursorPos(&pt);
			} else {
				pt.x = static_cast<short>(LOWORD(lparam));
				pt.y = static_cast<short>(HIWORD(lparam));
				::ClientToScreen(hwnd, &pt);
			}
			self->ShowHeaderContextMenu(pt);
			return 0;
		}
		if (msg == WM_RBUTTONUP) {
			POINT pt{};
			::GetCursorPos(&pt);
			self->ShowHeaderContextMenu(pt);
			return 0;
		}
	}
	return ::DefSubclassProc(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK MainWindow::ListSubclassProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
											  UINT_PTR, DWORD_PTR ref)
{
	auto* self = reinterpret_cast<MainWindow*>(ref);
	if (!self) return ::DefSubclassProc(hwnd, msg, wparam, lparam);

	if (msg == WM_LBUTTONDOWN) {
		self->m_bMarqueeActive = false;
		self->m_bMarqueeMoved = false;
		self->m_bMarqueeSelectionStarted = false;
		self->m_bToggleClick = false;
		self->m_vecMarqueeRows.clear();
		POINT pt{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
		RECT client{};
		::GetClientRect(hwnd, &client);
		const bool details = ::SendMessageW(hwnd, LVM_GETVIEW, 0, 0) == LV_VIEW_DETAILS;
		const bool plain_click = (wparam & (MK_CONTROL | MK_SHIFT)) == 0;
		if (details && (wparam & MK_LBUTTON) != 0 && ::PtInRect(&client, pt)) {
			// Start tracking on every left press. The list runs its own modal
			// marquee loop, so a timer (not mouse messages) follows the drag.
			self->m_bMarqueeActive = true;
			self->m_bMarqueeAdd = (wparam & MK_CONTROL) != 0;
			self->m_ptMarqueeStart = pt;
			self->m_ptMarqueeCurrent = pt;
			::SetTimer(self->m_hWnd, kIdtMarquee, 25, nullptr);

			// Clicking an already-selected row toggles it off. The press and
			// release are swallowed so the list does not collapse the rest of
			// the selection; a double click still reaches the list normally.
			if (plain_click) {
				LVHITTESTINFO hit{};
				hit.pt = pt;
				ListView_HitTest(hwnd, &hit);
				if (hit.iItem >= 0 &&
					(ListView_GetItemState(hwnd, hit.iItem, LVIS_SELECTED) &
					 LVIS_SELECTED) != 0) {
					self->m_bToggleClick = true;
					self->m_nToggleItem = hit.iItem;
					::SetFocus(hwnd);
					return 0;
				}
			}
		}
	} else if (msg == WM_LBUTTONUP) {
		if (self->m_bToggleClick) {
			const int item = self->m_nToggleItem;
			const bool dragged = self->m_bMarqueeMoved;
			self->m_bToggleClick = false;
			self->m_nToggleItem = -1;
			if (!dragged && item >= 0) {
				ListView_SetItemState(hwnd, item, 0, LVIS_SELECTED);
				ListView_SetItemState(hwnd, item, LVIS_FOCUSED, LVIS_FOCUSED);
				self->UpdatePreviewPane();
				self->UpdateStatusBar();
			}
			return 0;
		}
	} else if (msg == WM_NCDESTROY) {
		::RemoveWindowSubclass(hwnd, &MainWindow::ListSubclassProc, 1);
	}
	return ::DefSubclassProc(hwnd, msg, wparam, lparam);
}

void MainWindow::SelectRowsInRect(const RECT& rect, bool add)
{
	if (!m_hListView || !::IsWindow(m_hListView)) return;
	RECT sel = rect;
	if (sel.right <= sel.left) sel.right = sel.left + 1;
	if (sel.bottom <= sel.top) sel.bottom = sel.top + 1;

	std::vector<int> rows;
	const int count = ListView_GetItemCount(m_hListView);
	const int top = ListView_GetTopIndex(m_hListView);
	for (int i = top; i < count; ++i) {
		RECT item_rect{};
		if (!ListView_GetItemRect(m_hListView, i, &item_rect, LVIR_BOUNDS)) break;
		if (item_rect.top > sel.bottom) break;
		if (item_rect.bottom <= sel.top) continue;
		rows.push_back(i);
	}

	const bool changed = rows != m_vecMarqueeRows;
	m_bBulkSelection = true;
	if (!add) {
		if (!m_bMarqueeSelectionStarted) {
			// Clear the previous selection once at the start of the drag; after
			// that only rows entering/leaving the range are changed.
			ListView_SetItemState(m_hListView, -1, 0, LVIS_SELECTED);
			m_bMarqueeSelectionStarted = true;
		}
		for (int old_row : m_vecMarqueeRows) {
			if (std::find(rows.begin(), rows.end(), old_row) == rows.end()) {
				ListView_SetItemState(m_hListView, old_row, 0, LVIS_SELECTED);
			}
		}
	}
	for (int row : rows) {
		ListView_SetItemState(m_hListView, row, LVIS_SELECTED, LVIS_SELECTED);
	}
	if (!rows.empty()) {
		ListView_SetItemState(m_hListView, rows.front(), LVIS_FOCUSED, LVIS_FOCUSED);
	}
	m_vecMarqueeRows = rows;
	m_bBulkSelection = false;
	if (changed) {
		// The list's own drag loop can defer selection repaints until the drag
		// ends; repaint now so the rows under the marquee highlight live.
		::InvalidateRect(m_hListView, nullptr, FALSE);
		::UpdateWindow(m_hListView);
		UpdatePreviewPane();
		UpdateStatusBar();
	}
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	MainWindow* self = reinterpret_cast<MainWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (msg == WM_NCCREATE) {
		auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
		self = static_cast<MainWindow*>(create->lpCreateParams);
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
		if (self) {
			self->m_hWnd = hwnd;
		}
	}
	if (self) {

		try {
			return self->HandleMessage(msg, wparam, lparam);
		} catch (const std::bad_alloc&) {
			return 0;
		} catch (...) {
			return 0;
		}
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

namespace {

// Rebuild-only debugging hook: the ui-dump harness writes a target path to a
// request file and posts WM_COPYDATA with the kMsgUiDump marker.
bool TryHandleUiDumpMessage(LPARAM lparam)
{
	auto* data = reinterpret_cast<COPYDATASTRUCT*>(lparam);
	if (!data || data->dwData != kMsgUiDump) {
		return false;
	}
	std::wstring path;
	UniqueFile file(::CreateFileW(kUiDumpRequestPath, GENERIC_READ,
								  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
								  FILE_ATTRIBUTE_NORMAL, nullptr));
	if (file.get() == INVALID_HANDLE_VALUE) {
		return true;
	}
	char buffer[1024] = {};
	DWORD dwRead = 0;
	if (::ReadFile(file.get(), buffer, sizeof(buffer) - 1, &dwRead, nullptr) && dwRead > 0) {
		const int length = ::MultiByteToWideChar(CP_UTF8, 0, buffer, static_cast<int>(dwRead),
												 nullptr, 0);
		if (length > 0) {
			path.resize(static_cast<size_t>(length));
			::MultiByteToWideChar(CP_UTF8, 0, buffer, static_cast<int>(dwRead), path.data(),
								  length);
		}
	}
	if (!path.empty()) {
		ev::ui::DumpUiTree(path, false, {});
	}
	return true;
}

} // namespace

bool MainWindow::HandleListContextMenu(WPARAM wparam, LPARAM lparam)
{
	if (!m_hListView || !::IsWindow(m_hListView)) {
		return false;
	}
	POINT pt{};
	::GetCursorPos(&pt);
	HWND target = reinterpret_cast<HWND>(wparam);
	HWND header = ListView_GetHeader(m_hListView);
	RECT header_rect{};
	if (header) {
		::GetWindowRect(header, &header_rect);
	}
	if (header && target == header) {
		ShowHeaderContextMenu(pt);
		return true;
	}
	RECT list_rect{};
	::GetWindowRect(m_hListView, &list_rect);
	if (!target && header && ::PtInRect(&header_rect, pt)) {
		ShowHeaderContextMenu(pt);
		return true;
	}
	const bool keyboard = (lparam == static_cast<LPARAM>(-1));
	if (!keyboard && !::PtInRect(&list_rect, pt)) {
		return false;
	}
	if (keyboard) {
		pt.x = list_rect.left + ::MulDiv(10, m_Theme.dpi, 96);
		pt.y = list_rect.top + ::MulDiv(30, m_Theme.dpi, 96);
	}
	ShowResultContextMenu(pt.x, pt.y);
	return true;
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wparam, LPARAM lparam)
{
	if (msg == WM_COPYDATA && TryHandleUiDumpMessage(lparam)) {
		return 0;
	}
	if (msg == WM_CONTEXTMENU && HandleListContextMenu(wparam, lparam)) {
		return 0;
	}
	switch (msg) {
	case WM_CREATE:
		if (!OnCreate()) {
			return -1;
		}
		return 0;

	case WM_SIZE:
		OnSize(LOWORD(lparam), HIWORD(lparam));

		UpdateStatusBar();
		return 0;

	case WM_GETMINMAXINFO: {
		auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
		info->ptMinTrackSize.x = ::MulDiv(360, m_Theme.dpi > 0 ? m_Theme.dpi : 96, 96);
		info->ptMinTrackSize.y = ::MulDiv(220, m_Theme.dpi > 0 ? m_Theme.dpi : 96, 96);
		return 0;
	}

	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		const int code = HIWORD(wparam);
		HWND control = reinterpret_cast<HWND>(lparam);
		if (control && control == m_hFilterCombo && code == CBN_SELCHANGE) {
			const int sel = static_cast<int>(::SendMessageW(m_hFilterCombo, CB_GETCURSEL, 0, 0));

			if (sel >= 0 && sel < static_cast<int>(m_Settings.filters.size())) {
				const FilterEntry& filter = m_Settings.filters[static_cast<size_t>(sel)];
				SetSearchText(filter.search.empty() ? filter.macro.c_str() : filter.search.c_str(),
							  true);
			}
			return 0;
		}
		OnCommand(id, code, control);
		return 0;
	}

	case WM_NOTIFY: {
		auto* header = reinterpret_cast<NMHDR*>(lparam);
		if (header && header->code == NM_CUSTOMDRAW && header->hwndFrom == m_hListView) {
			return OnListCustomDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(header));
		}
		if (header && OnNotify(header)) {
			return TRUE;
		}
		return 0;
	}

	case WM_HOTKEY:
		OnHotkey(static_cast<int>(wparam));
		return 0;

	case WM_TIMER:
		OnTimer(wparam);
		return 0;

	case kMsgSourceChanged: {

		if (m_pIndexBuilt && !m_pIndexBuilt->load(std::memory_order_relaxed)) {
			return 0;
		}
		const ULONGLONG now = ::GetTickCount64();

		if (now - g_ullLastSourceRefreshMs < RefreshMinGapMs()) {
			if (!g_bRefreshTimerActive) {
				g_bRefreshTimerActive = true;
				::SetTimer(m_hWnd, kIdtRefreshCoalesce, 700, nullptr);
			}
			return 0;
		}
		g_ullLastSourceRefreshMs = now;
		Refresh();
		return 0;
	}

	case kMsgRefreshStatus:
		RefreshStatusBar();
		return 0;

	case WM_DROPFILES:
		OnDropFiles(reinterpret_cast<HDROP>(wparam));
		return 0;

	case WM_INITMENUPOPUP:
		SyncMenuState();
		{
			std::wstring label;
			if (FindPopupLabel(m_hWnd ? ::GetMenu(m_hWnd) : nullptr,
							   reinterpret_cast<HMENU>(wparam), &label, 0))
			{
				if (const wchar_t* help = PopupHelpText(label)) {
					SetStatusBarText(0, help);
				}
			}
		}
		return 0;

	case WM_MENUSELECT: {
		const UINT flags = HIWORD(wparam);
		const int id = LOWORD(wparam);
		if (flags == 0xFFFF && lparam == 0) {
			UpdateStatusBar();
			return 0;
		}
		if ((flags & MF_POPUP) != 0) {
			if (const wchar_t* help =
					ev::ui::PopupHelpForSubmenu(reinterpret_cast<HMENU>(lparam)))
			{
				SetStatusBarText(0, help);
			}
			return 0;
		}
		for (const MenuHelpEntry& entry : kMenuHelp) {
			if (entry.m_nId != id) {
				continue;
			}
			if (entry.m_pText && *entry.m_pText) {
				SetStatusBarText(0, entry.m_pText);
			}
			break;
		}
		return 0;
	}

	case WM_SETFOCUS:
		if (m_hListView) {
			::SetFocus(m_hListView);
		}
		return 0;

	case WM_ENDSESSION:

		if (wparam) {
			m_Settings.SaveRunHistoryCsv(m_wstrIniPath);
		}
		return 0;
	case WM_CLOSE:
		UiTrace("WM_CLOSE received");
		// The title bar X (and anything routed through WM_CLOSE) exits the
		// process unless "Run in background" is enabled and the tray icon can
		// bring the window back.
		if (m_bAutoDestroy || m_bQuitOnClose || !m_bTrayIconAvailable) {
			::DestroyWindow(m_hWnd);
			return 0;
		}
		::ShowWindow(m_hWnd, SW_HIDE);
		return 0;

	case WM_DESTROY:
		UiTrace("WM_DESTROY begin");
		OnDestroy();
		UiTrace("WM_DESTROY end");
		return 0;

	default:
		break;
	}
	return ::DefWindowProcW(m_hWnd, msg, wparam, lparam);
}

bool MainWindow::OnCreate()
{

	ThemeInit(m_Theme, m_hWnd);
	BuildChildControls();
	ApplySettingsToUi();
	RebuildGlobalHotkeys();
	UpdateEtpMenuState();
	g_pMainWindows.push_back(this);
	UpdateWindowTitle();

	::DragAcceptFiles(m_hWnd, TRUE);

	RebuildAccelerators();
	::SetFocus(m_hSearchEdit);
	return true;
}

void MainWindow::BuildChildControls()
{

	m_hToolbar = ::CreateWindowExW(
		0, L"EVERYTHING_TOOLBAR", L"", kToolbarStyle, 0, 0, 10, 10, m_hWnd,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_TOOLBAR)), m_hInstance, nullptr);
	m_hSearchEdit = ::CreateWindowExW(
		0, L"EDIT", L"", kEditStyle, 5, 7, 10, 16, m_hToolbar ? m_hToolbar : m_hWnd,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SEARCH_EDIT)), m_hInstance, nullptr);
	m_hHistoryButton = nullptr;

	if (m_Settings.filters_visible) {
		EnsureFilterCombo();
	}

	m_hListView = ::CreateWindowExW(0, WC_LISTVIEWW, L"", kListStyle, 0, 0, 10, 10, m_hWnd,
									reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_RESULTS_LIST)),
									m_hInstance, nullptr);
	if (m_hListView) {

		::SendMessageW(m_hListView, LVM_SETVIEW, LV_VIEW_DETAILS, 0);
		::SendMessageW(m_hListView, LVM_SETEXTENDEDLISTVIEWSTYLE, kListExStyle, kListExStyle);

		LoadColumnState();
		InitializeShellIcons();
		ApplyViewMode();
		::SetWindowSubclass(m_hListView, &MainWindow::ListSubclassProc, 1,
							reinterpret_cast<DWORD_PTR>(this));

		if (HWND header = ListView_GetHeader(m_hListView)) {
			::SetWindowLongW(header, GWL_ID, IDC_HEADER);
			::SetWindowSubclass(header, &MainWindow::HeaderSubclassProc, 1,
								reinterpret_cast<DWORD_PTR>(this));
			const LONG nStyle = ::GetWindowLongW(header, GWL_STYLE);

			::SetWindowLongW(header, GWL_STYLE,
							 nStyle | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
			::ShowWindow(header, SW_SHOW);
		}
	}

	m_hStatusBar = ::CreateWindowExW(
		0, STATUSCLASSNAMEW, L"", kStatusBarStyle, 0, 0, 10, 10, m_hWnd,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATUS_BAR)), m_hInstance, nullptr);
	if (m_hStatusBar && ::IsWindow(m_hStatusBar)) {

		const int body_parts[1] = {-1};
		::SendMessageW(m_hStatusBar, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(body_parts));

		const int nStatusH = ::MulDiv(24, m_Theme.dpi, 120);
		const int nBorder = 2 * ::GetSystemMetrics(SM_CYBORDER);
		::SendMessageW(m_hStatusBar, SB_SETMINHEIGHT, nStatusH - nBorder, 0);

		LOGFONTW tagStatusFont{};
		tagStatusFont.lfHeight = -::MulDiv(13, m_Theme.dpi, 120);
		tagStatusFont.lfWeight = FW_NORMAL;
		::lstrcpynW(tagStatusFont.lfFaceName, L"MS Shell Dlg 2",
					static_cast<int>(std::size(tagStatusFont.lfFaceName)));
		m_hStatusBarFont = ::CreateFontIndirectW(&tagStatusFont);
		if (m_hStatusBarFont) {
			::SendMessageW(m_hStatusBar, WM_SETFONT, reinterpret_cast<WPARAM>(m_hStatusBarFont),
						   FALSE);
		}
	}

	if (m_Settings.show_preview) {
		EnsurePreviewPane();
	}

	if (m_Theme.font) {
		ThemeApplyFont(m_hWnd, m_Theme.font);
	}
	UpdateStatusBar();

	::PostMessageW(m_hWnd, kMsgRefreshStatus, 0, 0);
}

void MainWindow::EnsureFilterCombo()
{
	if (m_hFilterCombo && ::IsWindow(m_hFilterCombo)) {
		return;
	}
	m_hFilterCombo = ::CreateWindowExW(
		0, WC_COMBOBOXW, L"",
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_VSCROLL | CBS_DROPDOWNLIST |
			CBS_AUTOHSCROLL,
		0, 0, 10, 10, m_hToolbar ? m_hToolbar : m_hWnd,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_FILTER_BAR)), m_hInstance, nullptr);
	if (!m_hFilterCombo) {
		return;
	}
	if (m_Theme.font) {
		::SendMessageW(m_hFilterCombo, WM_SETFONT, reinterpret_cast<WPARAM>(m_Theme.font), TRUE);
	}

	for (const auto& filter : m_Settings.filters) {
		::SendMessageW(m_hFilterCombo, CB_ADDSTRING, 0,
					   reinterpret_cast<LPARAM>(filter.name.c_str()));
	}
	::SendMessageW(m_hFilterCombo, CB_SETCURSEL, 0, 0);
}

void MainWindow::EnsurePreviewPane()
{
	if (m_hPreviewPane && ::IsWindow(m_hPreviewPane)) {
		return;
	}
	m_hPreviewPane = CreatePreviewPane(m_hWnd, IDC_PREVIEW);
	if (!m_hPreviewPane) {
		return;
	}
	m_pPreviewHost = CreateTextPreviewHost();
	if (m_pPreviewHost) {
		m_pPreviewHost->Attach(m_hPreviewPane);
	}
	::ShowWindow(m_hPreviewPane, SW_HIDE);
}

void MainWindow::LoadColumnState()
{
	if (!m_hListView) {
		return;
	}

	while (::SendMessageW(m_hListView, LVM_DELETECOLUMN, 0, 0)) {
	}
	m_ViewColumns = CurrentViewColumns(m_Settings);
	for (size_t position = 0; position < m_ViewColumns.size(); ++position) {
		const Column logical = m_ViewColumns[position];
		const int i = static_cast<int>(logical);
		LVCOLUMNW column{};
		column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM | LVCF_FMT;
		column.iSubItem = static_cast<int>(position);
		column.cx = m_Settings.column_width[i] > 0
						? m_Settings.column_width[i]
						: ColumnDefaultWidth(logical, m_Theme.dpi);
		column.pszText = const_cast<wchar_t*>(LanguageTranslate(ColumnTitle(logical)));
		column.fmt = (logical == Column::Size) ? LVCFMT_RIGHT : LVCFMT_LEFT;
		::SendMessageW(m_hListView, LVM_INSERTCOLUMNW, static_cast<WPARAM>(position),
					   reinterpret_cast<LPARAM>(&column));
	}
}

void MainWindow::SaveColumnState()
{
	if (!m_hListView) {
		return;
	}

	HWND header = ListView_GetHeader(m_hListView);
	if (!header) {
		return;
	}
	const int count = Header_GetItemCount(header);
	if (count <= 0) {
		return;
	}
	std::vector<int> order(static_cast<size_t>(count));
	::SendMessageW(header, HDM_GETORDERARRAY, static_cast<WPARAM>(count),
				   reinterpret_cast<LPARAM>(order.data()));
	std::vector<Column> view;
	view.reserve(static_cast<size_t>(count));
	for (int position = 0; position < count; ++position) {
		const int column_index = order[position];
		const Column logical =
			column_index >= 0 && static_cast<size_t>(column_index) < m_ViewColumns.size()
				? m_ViewColumns[static_cast<size_t>(column_index)]
				: Column::Name;
		const int nWidth = ListView_GetColumnWidth(m_hListView, column_index);
		if (nWidth > 0) {
			m_Settings.column_width[static_cast<int>(logical)] = nWidth;
		}
		m_Settings.column_pos[static_cast<int>(logical)] = position;
		view.push_back(logical);
	}
	if (!view.empty()) {
		m_ViewColumns = std::move(view);
	}
}

void MainWindow::ApplySettingsToUi()
{
	if (m_hListView) {
		DWORD dwEx = kListExStyle;
		if (!m_Settings.full_row_select) {
			dwEx &= ~LVS_EX_FULLROWSELECT;
		}
		if (!m_Settings.double_buffer) {
			dwEx &= ~LVS_EX_DOUBLEBUFFER;
		}
		::SendMessageW(m_hListView, LVM_SETEXTENDEDLISTVIEWSTYLE, dwEx, dwEx);
		// The native list background (the area below the last item) follows the
		// normal item state, like the item rows drawn by the custom draw.
		const ItemStateStyle& normal = m_Settings.item_state[kItemStateNormal];
		COLORREF list_background = ::GetSysColor(COLOR_WINDOW);
		ParseColorValue(normal.background, &list_background);
		::SendMessageW(m_hListView, LVM_SETBKCOLOR, 0, list_background);
		COLORREF list_text = ::GetSysColor(COLOR_WINDOWTEXT);
		ParseColorValue(normal.foreground, &list_text);
		::SendMessageW(m_hListView, LVM_SETTEXTCOLOR, 0, list_text);
	}
	RecreateFont();
	if (m_Settings.filters_visible) {
		EnsureFilterCombo();
	}
	if (m_Settings.show_preview) {
		EnsurePreviewPane();
	}
	if (m_hPreviewPane) {
		::ShowWindow(m_hPreviewPane, m_Settings.show_preview ? SW_SHOW : SW_HIDE);
	}
	UpdatePreviewPane();

	if (m_hSearchEdit) {
		m_bSuppressChange = true;
		::SetWindowTextW(m_hSearchEdit, m_wstrCurrentSearch.c_str());
		m_bSuppressChange = false;
	}
	UpdateStatusBar();
}

void MainWindow::ApplyOptionsChanges()
{
	// Keep the close button behaviour in sync with "Run in background" and the
	// tray icon: closing only hides when both are enabled.
	SetQuitOnClose(!(m_Settings.run_in_background && m_Settings.show_tray_icon));
	SetTrayIconVisible(m_Settings.show_tray_icon);
	RecreateFont();
	ApplySettingsToUi();
	RebuildAccelerators();
	RebuildGlobalHotkeys();
	ExecuteSearch();
	std::wstring wstrServerError;
	if (g_CommandHost.set_http_server
		&& !g_CommandHost.set_http_server(m_Settings.http_server_enabled, &wstrServerError))
	{
		SetIndexStatus(L"HTTP server error: " + wstrServerError);
	}
	if (g_CommandHost.set_etp_server
		&& !g_CommandHost.set_etp_server(m_Settings.etp_server_enabled, &wstrServerError))
	{
		SetIndexStatus(L"ETP server error: " + wstrServerError);
	}
}

void MainWindow::RecreateFont()
{

	HFONT old = m_Theme.font;
	m_Theme.font = ThemeCreateFont(m_Settings.font_face, m_Settings.font_point_size, m_Theme.dpi);

	if (!m_Theme.font) {
		m_Theme.font = old;
	}

	if (m_hBoldListFont) {
		::DeleteObject(m_hBoldListFont);
		m_hBoldListFont = nullptr;
	}
	LOGFONTW bold_font{};
	if (m_Theme.font && ::GetObjectW(m_Theme.font, static_cast<int>(sizeof(bold_font)),
									 &bold_font) == static_cast<int>(sizeof(bold_font)))
	{
		bold_font.lfWeight = FW_BOLD;
		m_hBoldListFont = ::CreateFontIndirectW(&bold_font);
	}

	ThemeApplyFont(m_hWnd, m_Theme.font);
	if (old && old != m_Theme.font && !ev::ui::ThemeIsStockFont(old)) {
		::DeleteObject(old);
	}

	if (m_hListView) {
		::SendMessageW(m_hListView, WM_SETFONT, reinterpret_cast<WPARAM>(m_Theme.font), TRUE);
		if (HWND header = ListView_GetHeader(m_hListView)) {

			const int nHeaderCount = Header_GetItemCount(header);
			const int nWidth0 = nHeaderCount > 0 ? ListView_GetColumnWidth(m_hListView, 0) : 0;
			HDITEMW item{};
			item.mask = HDI_HEIGHT;
			item.cxy = ::MulDiv(29, m_Theme.dpi, 120);
			::SendMessageW(header, HDM_SETITEMW, 0, reinterpret_cast<LPARAM>(&item));
			if (nWidth0 > 0) {
				ListView_SetColumnWidth(m_hListView, 0, nWidth0);
			}
		}
	}

	if (m_hWnd) {

		RECT client{};
		::GetClientRect(m_hWnd, &client);
		LayoutChildren(client.right, client.bottom);
		::InvalidateRect(m_hWnd, nullptr, TRUE);
	}
}

namespace {
bool g_in_layout = false;
int g_last_min_height = -1;
}

void MainWindow::LayoutChildren(int cx, int cy)
{
	if (!m_hSearchEdit || !m_hListView || !m_hStatusBar) {
		return;
	}
	if (g_in_layout) {
		return;
	}
	g_in_layout = true;
	struct LayoutGuard {
		~LayoutGuard() { g_in_layout = false; }
	} layout_guard;
	const int dpi = m_Theme.dpi;

	const int band = ::MulDiv(33, dpi, 120);
	const int edit_y = ::MulDiv(7, dpi, 120);
	const int edit_h = ::MulDiv(16, dpi, 120);
	const int inset = ::MulDiv(5, dpi, 120);
	const int status_h = ::MulDiv(24, dpi, 120);

	if (m_hToolbar) {
		::SetWindowPos(m_hToolbar, nullptr, 0, 0, cx, band, SWP_NOZORDER | SWP_NOACTIVATE);
	}

	const int filter_gap = ::MulDiv(3, dpi, 96);
	const int combo_h = edit_h + ::MulDiv(6, dpi, 96);
	const int combo_y = edit_y - ::MulDiv(3, dpi, 96);
	const bool show_filter =
		m_Settings.filters_visible && m_hFilterCombo && ::IsWindow(m_hFilterCombo);
	int filter_w = ::MulDiv(98, dpi, 120);
	if (show_filter) {
		// Everything sizes the filter combo to its longest filter name, not
		// to the sidebar width stored in filters_wide.
		HDC dc = ::GetDC(m_hFilterCombo);
		if (dc) {
			HGDIOBJ old_font = m_Theme.font ? ::SelectObject(dc, m_Theme.font) : nullptr;
			int widest = 0;
			for (const FilterEntry& filter : m_Settings.filters) {
				if (filter.name.empty()) {
					continue;
				}
				SIZE size{};
				if (::GetTextExtentPoint32W(dc, filter.name.c_str(),
											static_cast<int>(filter.name.size()), &size))
				{
					widest = std::max<int>(widest, size.cx);
				}
			}
			if (old_font) {
				::SelectObject(dc, old_font);
			}
			::ReleaseDC(m_hFilterCombo, dc);
			if (widest > 0) {
				filter_w = std::max<int>(filter_w, widest + ::MulDiv(24, dpi, 96));
			}
		}
	}
	int edit_w = cx - inset * 2;
	if (show_filter) {
		edit_w -= filter_w + filter_gap;
	}
	if (edit_w < 40) {
		edit_w = 40;
	}
	::SetWindowPos(m_hSearchEdit, nullptr, inset, edit_y, edit_w, edit_h,
				   SWP_NOZORDER | SWP_NOACTIVATE);
	if (m_hFilterCombo && ::IsWindow(m_hFilterCombo)) {
		if (show_filter) {
			::SetWindowPos(m_hFilterCombo, HWND_TOP, cx - ::MulDiv(2, dpi, 96) - filter_w, combo_y,
						   filter_w, combo_h, SWP_NOACTIVATE);
			::ShowWindow(m_hFilterCombo, SW_SHOW);
		} else {
			::ShowWindow(m_hFilterCombo, SW_HIDE);
		}
	}

	if (m_hStatusBar && ::IsWindow(m_hStatusBar)) {

		(void)g_last_min_height;
		::SetWindowPos(m_hStatusBar, nullptr, 0, cy - status_h, cx, status_h,
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
	int list_height = cy - band - status_h;
	if (list_height < 40) {
		list_height = 40;
	}

	int nListWidth = cx;
	const bool bPreviewVisible =
		m_Settings.show_preview && m_hPreviewPane && ::IsWindow(m_hPreviewPane);
	if (bPreviewVisible) {

		const int nPreviewGap = ::MulDiv(5, dpi, 96);
		int nPreviewWidth = cx / 3;
		if (nPreviewWidth < ::MulDiv(160, dpi, 96)) {
			nPreviewWidth = ::MulDiv(160, dpi, 96);
		}
		if (nPreviewWidth > cx / 2) {
			nPreviewWidth = cx / 2;
		}
		nListWidth = cx - nPreviewWidth - nPreviewGap;
		if (nListWidth < 80) {
			nListWidth = 80;
		}
		::SetWindowPos(m_hPreviewPane, nullptr, nListWidth + nPreviewGap, band, nPreviewWidth,
					   list_height, SWP_NOZORDER | SWP_NOACTIVATE);
		::ShowWindow(m_hPreviewPane, SW_SHOW);
		UpdatePreviewPane();
	} else if (m_hPreviewPane && ::IsWindow(m_hPreviewPane)) {
		::ShowWindow(m_hPreviewPane, SW_HIDE);
	}
	if (m_hListView) {
		::SetWindowPos(m_hListView, nullptr, 0, band, nListWidth, list_height,
					   SWP_NOZORDER | SWP_NOACTIVATE);

		if (HWND header = ListView_GetHeader(m_hListView)) {
			const int header_h = ::MulDiv(29, dpi, 120);
			::SetWindowPos(header, nullptr, 0, 0, cx, header_h, SWP_NOZORDER | SWP_NOACTIVATE);
			::ShowWindow(header, SW_SHOW);
		}

		::InvalidateRect(m_hListView, nullptr, FALSE);
	}
}

void MainWindow::OnSize(int cx, int cy)
{
	if (cx <= 0 || cy <= 0) {
		return;
	}
	LayoutChildren(cx, cy);

	const int parts[1] = {-1};
	if (m_hStatusBar) {
		::SendMessageW(m_hStatusBar, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(parts));
	}
	UpdateStatusBar();
}

void MainWindow::OnDestroy()
{
	g_pMainWindows.erase(std::remove(g_pMainWindows.begin(), g_pMainWindows.end(), this),
						 g_pMainWindows.end());

	if (m_hWnd && ::IsWindow(m_hWnd)) {
		::UnregisterHotKey(m_hWnd, kHotkeyIdNewWindow);
		::UnregisterHotKey(m_hWnd, kHotkeyIdShowWindow);
		::UnregisterHotKey(m_hWnd, kHotkeyIdToggleWindow);
	}
	DisconnectEtpServer();
	DestroyPreviewHost(m_pPreviewHost);
	m_pPreviewHost = nullptr;
	if (!m_bCreating) {
		PersistUiState();
	}
	::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
	::DragAcceptFiles(m_hWnd, FALSE);
	if (HMENU menu = ::GetMenu(m_hWnd)) {
		::SetMenu(m_hWnd, nullptr);
		::DestroyMenu(menu);
	}
	if (g_pWindowDestroyCallback) {
		g_pWindowDestroyCallback(this);
	}
	// The process lives as long as at least one search window exists. A window
	// that hides on close is never destroyed, so "Run in background" still
	// keeps Everything running.
	if (g_pMainWindows.empty() && g_bMessageLoopRunning) {
		::PostQuitMessage(0);
	}
}

void MainWindow::PersistUiState()
{
	if (!m_bPersistEnabled || m_wstrIniPath.empty()) {
		return;
	}
	WINDOWPLACEMENT placement{};
	placement.length = sizeof(placement);
	if (::GetWindowPlacement(m_hWnd, &placement)) {
		const RECT& normal = placement.rcNormalPosition;
		m_Settings.window_x = normal.left;
		m_Settings.window_y = normal.top;
		m_Settings.window_wide = normal.right - normal.left;
		m_Settings.window_high = normal.bottom - normal.top;
		m_Settings.maximized = placement.showCmd == SW_SHOWMAXIMIZED;
	}
	SaveColumnState();
	m_Settings.sort_column = static_cast<int>(m_Sort.column);
	m_Settings.sort_ascending = m_Sort.ascending;
	m_Settings.instance_name = InstanceNameFromCommandLine();
	m_Settings.Save(m_wstrIniPath);
}

void MainWindow::OnCommand(int id, int code, HWND control)
{

	if (id >= static_cast<int>(kShellContextFirst)
		&& id < static_cast<int>(kShellContextFirst + kShellContextCount))
	{
		InvokeShellContextMenuCommand(static_cast<UINT>(id));
		return;
	}

	if (const int custom_index = CustomVerbIndexFromCommand(static_cast<UINT>(id));
		custom_index >= 0)
	{
		ExecuteCustomVerb(custom_index);
		return;
	}
	if (control == m_hSearchEdit) {
		if (code == EN_CHANGE && !m_bSuppressChange) {
			wchar_t buffer[1024] = {};
			::GetWindowTextW(m_hSearchEdit, buffer, static_cast<int>(std::size(buffer)));
			m_wstrCurrentSearch = buffer;
			UpdateWindowTitle();
			if (m_Settings.search_as_you_type) {
				::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
				::SetTimer(m_hWnd, IDT_SEARCH_DEBOUNCE, kSearchDebounceMs, nullptr);
				m_bSearchPending = true;
			}
		}
		return;
	}

	if (m_hHistoryButton && control == m_hHistoryButton && code == BN_CLICKED) {
		ShowSearchHistoryMenu();
		return;
	}

	const bool edit_focused = ::GetFocus() == m_hSearchEdit;

	if (HandleKeyboardCommand(id)) {
		return;
	}

	switch (id) {
	case kCmdFocusSearch:
		FocusSearch();
		return;

	case IDM_FILE_NEW_SEARCH_WINDOW:
	case IDM_FILE_NEW_WINDOW: {

		if (g_pNewWindowCallback) {
			RequestNewWindow();
			return;
		}

		SetSearchText(L"", true);
		FocusSearch();
		return;
	}

	case IDM_FILE_OPEN:
	case IDM_EDIT_OPEN:
		if (edit_focused) {
			ExecuteSearch();
		} else {
			DoOpenSelection();
		}
		return;

	case IDM_FILE_OPEN_FILE_LIST: {

		static std::wstring last_open_path;
		wchar_t file_name[2048] = {};
		if (!last_open_path.empty()) {
			const size_t n = std::min<size_t>(last_open_path.size(), 2047);
			std::memcpy(file_name, last_open_path.c_str(), n * sizeof(wchar_t));
		}
		OPENFILENAMEW ofn{};
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = m_hWnd;
		ofn.lpstrFilter = L"Everything File List (*.efu)\0*.efu\0All Files (*.*)\0*.*\0\0";
		ofn.lpstrFile = file_name;
		ofn.nMaxFile = static_cast<DWORD>(std::size(file_name));
		ofn.lpstrTitle = L"Everything";
		ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;

		wchar_t test_path[2048] = {};
		if (::GetEnvironmentVariableW(L"EV_OPEN_FILE_LIST_PATH", test_path,
									  static_cast<DWORD>(std::size(test_path))) > 0)
		{
			const size_t copy_n = std::min<size_t>(::lstrlenW(test_path), std::size(file_name) - 1);
			std::memcpy(file_name, test_path, copy_n * sizeof(wchar_t));
		} else if (!::GetOpenFileNameW(&ofn)) {
			return;
		}
		last_open_path = file_name;
		if (!m_pSource || !m_pSource->LoadFileList(file_name)) {
			::MessageBoxW(m_hWnd, (L"Failed to open file list: " + last_open_path).c_str(),
						  L"Everything", MB_OK | MB_ICONERROR);
			return;
		}
		m_wstrOpenFileListPath = file_name;
		Refresh();
		return;
	}
	case IDM_FILE_EXPORT: {

		static std::wstring last_export_name;
		ExportFormat format = ExportFormat::Efu;
		std::wstring path;
		wchar_t test_path[1024] = {};
		const bool test_mode =
			::GetEnvironmentVariableW(L"EV_EXPORT_TEST_PATH", test_path, 1024) > 0;
		if (test_mode) {
			path = test_path;
			wchar_t test_fmt[16] = {};
			if (::GetEnvironmentVariableW(L"EV_EXPORT_TEST_FORMAT", test_fmt, 16) > 0) {
				format = test_fmt[0] == L'c' || test_fmt[0] == L'C'	  ? ExportFormat::Csv
						 : test_fmt[0] == L't' || test_fmt[0] == L'T' ? ExportFormat::Txt
																	  : ExportFormat::Efu;
			}
		} else {

			const int last_export_type = ReadLastExportType(m_wstrIniPath);
			DWORD dwFilterIndex = 2;
			const wchar_t* def_ext = L"efu";
			if (last_export_type == 1) {
				dwFilterIndex = 1;
				def_ext = L"csv";
			} else if (last_export_type == 2) {
				dwFilterIndex = 3;
				def_ext = L"txt";
			}
			wchar_t file_name[260] = {};
			if (!last_export_name.empty()) {
				const size_t copy_n =
					std::min<size_t>(last_export_name.size(), std::size(file_name) - 1);
				std::memcpy(file_name, last_export_name.c_str(), copy_n * sizeof(wchar_t));
			}
			OPENFILENAMEW ofn{};
			ofn.lStructSize = sizeof(ofn);
			ofn.hInstance = ::GetModuleHandleW(nullptr);
			ofn.hwndOwner = m_hWnd;

			ofn.lpstrFilter = L"CSV Files (*.csv)\0*.csv\0"
							  L"EFU Everything File List (*.efu)\0*.efu\0"
							  L"Text Files (*.txt)\0*.txt\0"
							  L"All Files (*.*)\0*.*\0\0";
			ofn.nFilterIndex = dwFilterIndex;
			ofn.lpstrFile = file_name;
			ofn.nMaxFile = static_cast<DWORD>(std::size(file_name));
			ofn.lpstrTitle = L"Export Result List";
			ofn.lpstrDefExt = def_ext;

			ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
			if (!::GetSaveFileNameW(&ofn)) {
				return;
			}
			last_export_name = file_name;
			path = file_name;
			if (path.empty()) {
				return;
			}
			format = ofn.nFilterIndex == 1	 ? ExportFormat::Csv
					 : ofn.nFilterIndex == 3 ? ExportFormat::Txt
											 : ExportFormat::Efu;

			WriteLastExportType(m_wstrIniPath, ofn.nFilterIndex == 1   ? 1
											   : ofn.nFilterIndex == 3 ? 2
																	   : 0);
		}
		if (path.empty() || !m_pSource) {
			return;
		}

		const std::wstring previous_status = m_wstrIndexStatus;
		SetIndexStatus(L"Exporting...");
		HCURSOR previous_cursor = ::SetCursor(::LoadCursorW(nullptr, IDC_WAIT));
		::RedrawWindow(m_hWnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);

		PrepareRawFileListExport(m_wstrOpenFileListPath.empty() ? FileListPathFromCommandLine()
																: m_wstrOpenFileListPath);
		std::string data;
		if (format == ExportFormat::Csv) {
			data = BuildCsvData(m_pSource, m_Settings);
		} else if (format == ExportFormat::Efu) {
			data = BuildEfuData(m_pSource);
		} else if (g_RawFileList.m_bReady) {

			ResultRow raw_row{};
			const uint64_t raw_total = m_pSource->Count();
			for (uint64_t index = 0; index < raw_total; ++index) {
				if (!m_pSource->GetRow(index, raw_row)) {
					continue;
				}
				std::string raw_name;
				if (RawPathForRow(raw_row, &raw_name)) {
					data += raw_name;
				} else {
					data += ev::WideToUtf8(FullPathOfRow(raw_row));
				}
				data += "\r\n";
			}
		} else {

			std::vector<const ev::search::FileEntry*> results;
			const uint64_t total = m_pSource->Count();
			results.reserve(static_cast<size_t>(total));
			for (uint64_t i = 0; i < total; ++i) {
				const ev::search::FileEntry* entry = m_pSource->EntryAt(i);
				if (entry) {
					results.push_back(entry);
				}
			}
			data = ev::search::ExportResults(results, ev::search::ExportFormat::Txt,
											 static_cast<uint64_t>(results.size()));
		}
		HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
									FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) {

			::MessageBoxW(m_hWnd, (L"Failed to create " + path).c_str(), L"Everything",
						  MB_OK | MB_ICONERROR);
		} else {
			bool write_ok = true;
			size_t written = 0;
			while (written < data.size()) {
				DWORD dwChunk = static_cast<DWORD>(std::min<size_t>(data.size() - written, 1u << 20));
				DWORD dwWrote = 0;
				if (!::WriteFile(file, data.data() + written, dwChunk, &dwWrote, nullptr)
					|| dwWrote == 0)
				{
					write_ok = false;
					break;
				}
				written += dwWrote;
			}
			::CloseHandle(file);
			if (!write_ok) {

				::MessageBoxW(m_hWnd, (L"Failed to write to " + path).c_str(), L"Everything",
							  MB_OK | MB_ICONERROR);
			}
		}

		SetIndexStatus(previous_status);
		::SetCursor(previous_cursor);

		return;
	}

	case IDM_FILE_EXIT:

		::PostQuitMessage(0);
		::DestroyWindow(m_hWnd);
		return;

	case IDM_EDIT_COPY:
		if (edit_focused) {
			::SendMessageW(m_hSearchEdit, WM_COPY, 0, 0);
		} else {
			DoCopyToClipboard(0);
		}
		return;
	case IDM_EDIT_COPY_NAME:
		DoCopyToClipboard(1);
		return;
	case IDM_EDIT_COPY_PATH:
		DoCopyToClipboard(2);
		return;
	case IDM_EDIT_COPY_FULL_NAME:
		DoCopyToClipboard(3);
		return;
	case IDM_EDIT_COPY_CSV:
		DoCopyToClipboard(4);
		return;
	case IDM_EDIT_PASTE:
		if (m_hSearchEdit) {
			::SendMessageW(m_hSearchEdit, WM_PASTE, 0, 0);
		}
		return;
	case IDM_EDIT_SELECT_ALL:
		// The search edit handles Ctrl+A itself; the menu command always
		// selects every result row.
		if (m_hListView) {
			LVITEMW sa_item{};
			sa_item.mask = LVIF_STATE;
			sa_item.state = LVIS_SELECTED;
			sa_item.stateMask = LVIS_SELECTED;
			::SendMessageW(m_hListView, LVM_SETITEMSTATE, static_cast<WPARAM>(-1),
						   reinterpret_cast<LPARAM>(&sa_item));
			UpdateStatusBar();
		}
		return;
	case IDM_EDIT_INVERT_SELECTION:
		if (m_hListView) {
			const int inv_count =
				static_cast<int>(::SendMessageW(m_hListView, LVM_GETITEMCOUNT, 0, 0));
			int inv_focus = static_cast<int>(
				::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1),
							   LVNI_FOCUSED));
			for (int inv_i = 0; inv_i < inv_count; ++inv_i) {
				const UINT inv_state = ListView_GetItemState(m_hListView, inv_i, LVIS_SELECTED);
				LVITEMW inv_item{};
				inv_item.mask = LVIF_STATE;
				inv_item.state = (inv_state & LVIS_SELECTED) ? 0 : LVIS_SELECTED;
				inv_item.stateMask = LVIS_SELECTED;
				::SendMessageW(m_hListView, LVM_SETITEMSTATE, static_cast<WPARAM>(inv_i),
							   reinterpret_cast<LPARAM>(&inv_item));
			}
			// Everything keeps a focused item: reuse the previous one, else the
			// first row.
			if (inv_count > 0) {
				if (inv_focus < 0 || inv_focus >= inv_count) {
					inv_focus = 0;
				}
				LVITEMW inv_focus_item{};
				inv_focus_item.mask = LVIF_STATE;
				inv_focus_item.state = LVIS_FOCUSED;
				inv_focus_item.stateMask = LVIS_FOCUSED;
				::SendMessageW(m_hListView, LVM_SETITEMSTATE,
							   static_cast<WPARAM>(inv_focus),
							   reinterpret_cast<LPARAM>(&inv_focus_item));
				::SendMessageW(m_hListView, LVM_ENSUREVISIBLE,
							   static_cast<WPARAM>(inv_focus), FALSE);
			}
			UpdateStatusBar();
		}
		return;
	case IDM_EDIT_DELETE:
		if (edit_focused) {
			::SendMessageW(m_hSearchEdit, WM_KEYDOWN, VK_DELETE, 0);
		} else {
			DoDeleteSelection();
		}
		return;
	case IDM_EDIT_RENAME:
		if (!edit_focused) {
			DoRenameSelection();
		}
		return;

	case IDM_VIEW_REFRESH:
		Refresh();
		return;

	case IDM_VIEW_FULL_ROW_SELECT:
		m_Settings.full_row_select = !m_Settings.full_row_select;
		ApplySettingsToUi();
		return;
	case IDM_VIEW_ALTERNATE_ROW:
		m_Settings.alternate_row = !m_Settings.alternate_row;
		::InvalidateRect(m_hListView, nullptr, TRUE);
		return;
	case IDM_VIEW_DOUBLE_BUFFER:
		m_Settings.double_buffer = !m_Settings.double_buffer;
		ApplySettingsToUi();
		return;
	case IDM_VIEW_FILTERS:
		m_Settings.filters_visible = !m_Settings.filters_visible;
		if (m_Settings.filters_visible) {
			EnsureFilterCombo();
		}
		{
			RECT client{};
			::GetClientRect(m_hWnd, &client);
			LayoutChildren(client.right, client.bottom);
		}
		SyncMenuState();
		return;
	case IDM_VIEW_BOOKMARKS:

		if (ShowBookmarks(m_hWnd, &m_Settings.bookmarks) == IDOK) {
			m_Settings.bookmarks_dirty = true;
			m_Settings.SaveBookmarksCsv(m_wstrIniPath);
		}
		return;
	case IDM_VIEW_PREVIEW:

		m_Settings.show_preview = !m_Settings.show_preview;
		if (m_Settings.show_preview) {
			EnsurePreviewPane();
		}
		if (m_hPreviewPane && ::IsWindow(m_hPreviewPane)) {
			if (!m_Settings.show_preview) {

				if (m_pPreviewHost) {
					DestroyPreviewHost(m_pPreviewHost);
					m_pPreviewHost = nullptr;
				}
				::DestroyWindow(m_hPreviewPane);
				m_hPreviewPane = nullptr;
			} else {
				::ShowWindow(m_hPreviewPane, SW_SHOW);
			}
		}
		{
			RECT client{};
			::GetClientRect(m_hWnd, &client);
			LayoutChildren(client.right, client.bottom);
		}
		UpdatePreviewPane();
		SetIndexStatus(m_Settings.show_preview ? L"Preview shown" : L"Preview hidden");
		SyncMenuState();
		return;
	case IDM_VIEW_AUTO_FIT:
	case IDM_VIEW_SIZE_COLUMN_TO_FIT: {

		if (!m_hListView || !m_pSource) {
			return;
		}
		const int rows = static_cast<int>(std::min<uint64_t>(m_pSource->Count(), 100));
		HDC dc = ::GetDC(m_hListView);
		if (!dc) {
			return;
		}
		HFONT old = nullptr;
		if (m_Theme.font) {
			old = static_cast<HFONT>(::SelectObject(dc, m_Theme.font));
		}
		for (size_t position = 0; position < m_ViewColumns.size(); ++position) {
			const Column logical = m_ViewColumns[position];
			int widest = ListView_GetColumnWidth(m_hListView, static_cast<int>(position));
			for (int row = 0; row < rows; ++row) {
				ResultRow data;
				if (!m_pSource->GetRow(static_cast<uint64_t>(row), data)) {
					continue;
				}
				const std::wstring text = DisplayTextForColumn(data, logical);
				SIZE size{};
				if (::GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()),
											&size))
				{
					widest = std::max<int>(
						widest, size.cx + ::MulDiv(18, m_Theme.dpi > 0 ? m_Theme.dpi : 96, 96));
				}
			}
			ListView_SetColumnWidth(m_hListView, static_cast<int>(position), widest);
		}
		if (old) {
			::SelectObject(dc, old);
		}
		::ReleaseDC(m_hListView, dc);
		return;
	}
	case IDM_VIEW_ZOOM_IN:
		m_Settings.font_point_size =
			std::min(24, (m_Settings.font_point_size > 0 ? m_Settings.font_point_size : 9) + 1);
		RecreateFont();
		return;
	case IDM_VIEW_ZOOM_OUT:
		m_Settings.font_point_size =
			std::max(6, (m_Settings.font_point_size > 0 ? m_Settings.font_point_size : 9) - 1);
		RecreateFont();
		return;
	case IDM_VIEW_ZOOM_RESET:
		m_Settings.font_point_size = 0;
		RecreateFont();
		return;

	case IDM_SEARCH_MATCH_CASE:
		m_Settings.query.match_case = !m_Settings.query.match_case;
		ExecuteSearch();
		return;
	case IDM_SEARCH_MATCH_WHOLE_WORD:
		m_Settings.query.match_whole_word = !m_Settings.query.match_whole_word;
		ExecuteSearch();
		return;
	case IDM_SEARCH_MATCH_PATH:
		m_Settings.query.match_path = !m_Settings.query.match_path;
		ExecuteSearch();
		return;
	case IDM_SEARCH_MATCH_REGEX:
		m_Settings.query.match_regex = !m_Settings.query.match_regex;
		ExecuteSearch();
		return;
	case IDM_SEARCH_MATCH_DIACRITICS:
		m_Settings.query.match_diacritics = !m_Settings.query.match_diacritics;
		ExecuteSearch();
		return;
	case IDM_SEARCH_AS_YOU_TYPE:
		m_Settings.search_as_you_type = !m_Settings.search_as_you_type;
		return;
	case IDM_SEARCH_ENABLE_HISTORY:
		m_Settings.search_history_add = !m_Settings.search_history_add;
		return;
	case IDM_SEARCH_CLEAR_HISTORY:
		m_Settings.search_history.clear();
		return;
	case IDM_SEARCH_ADVANCED: {
		std::wstring search = m_wstrCurrentSearch;
		if (ShowAdvancedSearch(m_hWnd, &search, &m_Settings) == IDOK) {
			SetSearchText(search.c_str(), true);
		}
		return;
	}
	case IDM_SEARCH_ADD_BOOKMARK: {
		Bookmark entry;
		entry.search = m_wstrCurrentSearch;
		if (ShowNewEntryDialog(m_hWnd, false, &entry)) {
			m_Settings.bookmarks.push_back(std::move(entry));
			m_Settings.bookmarks_dirty = true;
			SetIndexStatus(L"Bookmark added");
		}
		return;
	}
	case IDM_SEARCH_ORGANIZE_BOOKMARKS:
		if (ShowBookmarks(m_hWnd, &m_Settings.bookmarks) == IDOK) {
			m_Settings.bookmarks_dirty = true;
			m_Settings.SaveBookmarksCsv(m_wstrIniPath);
		}
		return;
	case IDM_SEARCH_ADD_FILTER: {
		FilterEntry entry;
		entry.search = m_wstrCurrentSearch;
		if (ShowNewEntryDialog(m_hWnd, true, &entry)) {
			m_Settings.filters.push_back(std::move(entry));
			m_Settings.filters_dirty = true;
			SetIndexStatus(L"Filter added");
		}
		return;
	}
	case IDM_SEARCH_ORGANIZE_FILTERS:
		if (ShowFilters(m_hWnd, &m_Settings.filters) == IDOK) {
			m_Settings.filters_dirty = true;
			m_Settings.SaveFiltersCsv(m_wstrIniPath);
		}
		return;

	case IDM_TOOLS_OPTIONS: {
		int page = m_Settings.last_options_page;
		if (m_nStartupOptionsPage >= 0) {
			page = m_nStartupOptionsPage;
			m_nStartupOptionsPage = -1;
		}
		const INT_PTR nResult = ShowOptions(m_hWnd, &m_Settings, page, m_wstrIniPath,
											[this]() { ApplyOptionsChanges(); });
		if (OptionsLanguageRestartPending()) {
			OptionsLanguageRestartClear();
			RestartApplication();
			return;
		}
		if (nResult == IDOK) {
			ApplyOptionsChanges();
		}
		return;
	}
	case IDM_TOOLS_HTTP_SERVER: {
		const bool bEnable = !m_Settings.http_server_enabled;
		std::wstring wstrError;
		const bool bOk =
			g_CommandHost.set_http_server && g_CommandHost.set_http_server(bEnable, &wstrError);
		m_Settings.http_server_enabled = bOk && bEnable;
		SetIndexStatus(bOk ? (bEnable ? L"HTTP server online." : L"HTTP server offline.")
						   : L"HTTP server error: " + wstrError);
		SyncMenuState();
		return;
	}
	case IDM_TOOLS_ETP_SERVER: {
		const bool bEnable = !m_Settings.etp_server_enabled;
		std::wstring wstrError;
		const bool bOk =
			g_CommandHost.set_etp_server && g_CommandHost.set_etp_server(bEnable, &wstrError);
		m_Settings.etp_server_enabled = bOk && bEnable;
		SetIndexStatus(bOk ? (bEnable ? L"ETP server online." : L"ETP server offline.")
						   : L"ETP server error: " + wstrError);
		SyncMenuState();
		return;
	}
	case IDM_TOOLS_CONNECT_ETP: {
		ConnectEtpValues values;
		if (ShowConnectEtp(m_hWnd, &values) == IDOK && !values.host.empty()) {

			values.rewrite_patterns =
				ReadIniListValue(m_wstrIniPath, L"etp_client_rewrite_patterns");
			values.rewrite_substitutions =
				ReadIniListValue(m_wstrIniPath, L"etp_client_rewrite_substitutions");
			values.link_type_index = LinkTypeIndexFromText(values.link_type);
			SetIndexStatus(L"Connecting to ETP Server...");
			ConnectEtpServer(values);
		}
		return;
	}
	case IDM_TOOLS_DISCONNECT_ETP:
		DisconnectEtpServer();
		SetIndexStatus(L"Disconnected from ETP server.");
		return;
	case IDM_TOOLS_ADMIN:
		m_Settings.run_as_admin = !m_Settings.run_as_admin;
		return;
	case IDM_TOOLS_FILE_LIST_EDITOR:

		ShowFileListEditor(m_hWnd);
		return;
	case IDM_TOOLS_IMPORT:
		SetIndexStatus(L"Import requested (skeleton)");
		return;
	case IDM_TOOLS_INSTALL_SERVICE:
	case IDM_TOOLS_UNINSTALL_SERVICE:
	case IDM_TOOLS_START_SERVICE:
	case IDM_TOOLS_STOP_SERVICE:

		SetIndexStatus(L"Service control requested");
		return;

	case IDM_HELP_ABOUT:
		ShowAbout(m_hWnd);
		return;
	case IDM_HELP_TOPICS: {

		std::wstring wstrErr;
		const bool bOpened = ev::app::D4OpenHelpChm(nullptr, &wstrErr);
		if (bOpened) {
			SetIndexStatus(L"Opened help: Everything.chm");
		} else {
			SetIndexStatus(L"Help: " + wstrErr);
		}

		{
			wchar_t wszAryLogPath[1024] = {};
			if (::GetEnvironmentVariableW(L"EV_HELP_TEST_LOG", wszAryLogPath,
										  static_cast<DWORD>(std::size(wszAryLogPath))) > 0)
			{
				const std::wstring wstrLine =
					std::wstring(bOpened ? L"opened=true " : L"opened=false ") + wstrErr + L"\r\n";
				AppendUtf8LogFile(wszAryLogPath, ev::WideToUtf8(wstrLine));
			}
		}
		return;
	}

	case IDM_HELP_SEARCH_SYNTAX:
		ShowHelpText(m_hWnd, 0);
		return;
	case IDM_HELP_REGEX_SYNTAX:
		ShowHelpText(m_hWnd, 1);
		return;
	case IDM_HELP_COMMAND_LINE:
		ShowHelpText(m_hWnd, 2);
		return;
	case IDM_HELP_WEBSITE:
		::ShellExecuteW(m_hWnd, L"open", L"https://www.voidtools.com/", nullptr, nullptr,
						SW_SHOWNORMAL);
		return;
	case IDM_HELP_DONATE:
		::ShellExecuteW(m_hWnd, L"open", L"https://www.voidtools.com/donate/", nullptr, nullptr,
						SW_SHOWNORMAL);
		return;
	case IDM_HELP_LICENSE:

		ShowLicence(m_hWnd);
		return;
	case IDM_HELP_CREDITS:
		ShowAbout(m_hWnd);
		return;
	case IDM_HELP_DEBUG_API: {

		if (ev::ui::debug::IsRunning()) {
			ev::ui::debug::Stop();
			m_Settings.debug_api_enabled = false;
			SetIndexStatus(L"Debug API stopped");
		} else {
			const int port = (m_Settings.debug_api_port > 0 && m_Settings.debug_api_port <= 65535)
								 ? m_Settings.debug_api_port
								 : 17891;
			const std::uint16_t actual =
				ev::ui::debug::Start(m_hWnd, static_cast<std::uint16_t>(port));
			m_Settings.debug_api_enabled = actual != 0;
			SetIndexStatus(actual != 0
							   ? L"Debug API listening on 127.0.0.1:" + std::to_wstring(actual)
							   : L"Debug API failed to start (port in use?)");
		}
		PersistUiState();
		if (HMENU menu = ::GetMenu(m_hWnd)) {
			SyncMainMenu(menu, &m_Settings, false, false);
		}
		::DrawMenuBar(m_hWnd);
		return;
	}
	case IDM_HELP_DEBUG_API_PORT: {
		std::wstring value = std::to_wstring(m_Settings.debug_api_port);
		if (!ShowInputBox(m_hWnd, L"Debug API Port", L"Port (1-65535, 0 = disabled):", &value)) {
			return;
		}
		const int port = _wtoi(value.c_str());
		if (port < 0 || port > 65535) {
			SetIndexStatus(L"Debug API: invalid port (must be 0-65535)");
			return;
		}
		if (ev::ui::debug::IsRunning()) {
			ev::ui::debug::Stop();
		}
		m_Settings.debug_api_port = port;
		if (port > 0) {
			const std::uint16_t actual =
				ev::ui::debug::Start(m_hWnd, static_cast<std::uint16_t>(port));
			m_Settings.debug_api_enabled = actual != 0;
			SetIndexStatus(actual != 0
							   ? L"Debug API listening on 127.0.0.1:" + std::to_wstring(actual)
							   : L"Debug API failed to start (port in use?)");
		} else {
			m_Settings.debug_api_enabled = false;
			SetIndexStatus(L"Debug API disabled");
		}
		PersistUiState();
		if (HMENU menu = ::GetMenu(m_hWnd)) {
			SyncMainMenu(menu, &m_Settings, false, false);
		}
		::DrawMenuBar(m_hWnd);
		return;
	}
	case IDM_HELP_CHECK_UPDATES:
		SetIndexStatus(L"Checking for updates...");
		return;

	case IDM_FILE_CLOSE:
		// Explicit "close window" (Ctrl+W) always hides to the tray and keeps
		// the process alive; the title bar X is what exits.
		if (m_bTrayIconAvailable && m_Settings.show_tray_icon) {
			::ShowWindow(m_hWnd, SW_HIDE);
		} else {
			::DestroyWindow(m_hWnd);
		}
		return;
	case IDM_FILE_CLOSE_FILE_LIST:

		m_wstrOpenFileListPath.clear();
		SetIndexStatus(L"Close File List");
		return;
	case IDM_FILE_OPEN_PATH:
	case IDM_FILE_EXPLORE:
	case IDM_FILE_EXPLORE_PATH: {

		if (!m_pSource || !m_hListView) {
			return;
		}
		const int index = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
		if (index < 0) {
			return;
		}
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			return;
		}
		const wchar_t* verb =
			(id == IDM_FILE_EXPLORE || id == IDM_FILE_EXPLORE_PATH) ? L"explore" : L"open";
		const std::wstring target = (id == IDM_FILE_OPEN_PATH || id == IDM_FILE_EXPLORE_PATH)
										? row.path
										: ev::core::PathJoin(row.path, row.name);

		const std::wstring& wstrTemplate =
			id == IDM_FILE_OPEN_PATH	  ? m_Settings.open_folder_path_command
			: id == IDM_FILE_EXPLORE	  ? m_Settings.explore_command
			: id == IDM_FILE_EXPLORE_PATH ? m_Settings.explore_path_command
										  : m_Settings.open_folder_command;
		if (RunConfiguredCommand(wstrTemplate, target)) {
			return;
		}
		::ShellExecuteW(m_hWnd, verb, target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		return;
	}
	case IDM_EDIT_PROPERTIES: {
		if (!m_pSource || !m_hListView) {
			return;
		}
		const int index = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
		if (index < 0) {
			return;
		}
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			return;
		}
		const std::wstring path = ev::core::PathJoin(row.path, row.name);
		SHELLEXECUTEINFOW info{};
		info.cbSize = sizeof(info);
		info.fMask = SEE_MASK_INVOKEIDLIST;
		info.hwnd = m_hWnd;
		info.lpVerb = L"properties";
		info.lpFile = path.c_str();
		info.nShow = SW_SHOWNORMAL;
		::ShellExecuteExW(&info);
		return;
	}
	case IDM_FILE_CREATE_SHORTCUT:
		SetIndexStatus(L"Create Shortcut (skeleton)");
		return;
	case IDM_FILE_SET_RUN_COUNT:
		SetIndexStatus(L"Set Run Count (skeleton)");
		return;
	case IDM_FILE_READ_EXTENDED_INFO:
		SetIndexStatus(L"Read Extended Information (skeleton)");
		return;
	case IDM_EDIT_CUT:
		if (edit_focused) {
			::SendMessageW(m_hSearchEdit, WM_CUT, 0, 0);
		} else {
			DoCopyToClipboard(0);
		}
		return;
	case IDM_EDIT_COPY_TO_FOLDER:
	case IDM_EDIT_MOVE_TO_FOLDER:
	case IDM_EDIT_ADV_COPY_TO_FOLDER:
	case IDM_EDIT_ADV_MOVE_TO_FOLDER:
		SetIndexStatus(L"Copy/Move to Folder (skeleton)");
		return;
	case IDM_VIEW_STATUS_BAR:

		m_Settings.show_status_bar = !m_Settings.show_status_bar;
		if (m_hStatusBar) {
			::ShowWindow(m_hStatusBar, m_Settings.show_status_bar ? SW_SHOW : SW_HIDE);
			RECT client{};
			::GetClientRect(m_hWnd, &client);
			LayoutChildren(client.right, client.bottom);
		}
		SyncMenuState();
		return;
	case IDM_VIEW_EXTRA_LARGE_THUMBNAILS:
		m_Settings.view_mode = 3;
		ApplyViewMode();
		SetIndexStatus(L"Extra large thumbnails");
		SyncMenuState();
		return;
	case IDM_VIEW_LARGE_THUMBNAILS:
		m_Settings.view_mode = 2;
		ApplyViewMode();
		SetIndexStatus(L"Large thumbnails");
		SyncMenuState();
		return;
	case IDM_VIEW_MEDIUM_THUMBNAILS:
		m_Settings.view_mode = 1;
		ApplyViewMode();
		SetIndexStatus(L"Medium thumbnails");
		SyncMenuState();
		return;
	case IDM_VIEW_DETAILS:
		m_Settings.view_mode = 0;
		ApplyViewMode();
		SetIndexStatus(L"Details");
		SyncMenuState();
		return;
	case IDM_VIEW_SMALL:
	case IDM_VIEW_MEDIUM:
	case IDM_VIEW_LARGE:
		SetIndexStatus(L"Window size requested (skeleton)");
		return;
	case IDM_VIEW_BACK:
		NavGo(-1);
		SetIndexStatus(L"Back");
		return;
	case IDM_VIEW_FORWARD:
		NavGo(1);
		SetIndexStatus(L"Forward");
		return;
	case IDM_VIEW_HOME:
		SetSearchText(L"", true);
		SetIndexStatus(L"Home");
		return;
	case IDM_VIEW_SHOW_ALL_HISTORY:
		ShowSearchHistoryMenu();
		return;
	case IDM_VIEW_LTR_RTL:
		NavToggleLayoutDirection();
		return;
	case IDM_VIEW_ON_TOP_NEVER:
	case IDM_VIEW_ON_TOP_ALWAYS:
	case IDM_VIEW_ON_TOP_SEARCHING: {

		m_Settings.on_top_mode =
			(id == IDM_VIEW_ON_TOP_ALWAYS) ? 1 : (id == IDM_VIEW_ON_TOP_SEARCHING ? 2 : 0);
		::SetWindowPos(m_hWnd, m_Settings.on_top_mode == 1 ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0,
					   0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		SetIndexStatus(
			m_Settings.on_top_mode == 1
				? L"Always on top"
				: (m_Settings.on_top_mode == 2 ? L"On top while searching" : L"Never on top"));
		SyncMenuState();
		return;
	}

	default:
		break;
	}

	if (id >= kCmdSearchHistoryBase && id <= IDM_HISTORY_MAX) {
		const size_t index = static_cast<size_t>(id - kCmdSearchHistoryBase);
		if (index < m_Settings.search_history.size()) {
			SetSearchText(m_Settings.search_history[index].c_str(), true);
		}
		return;
	}
	if (id >= IDM_BOOKMARK_BASE && id <= IDM_BOOKMARK_MAX) {
		const size_t index = static_cast<size_t>(id - IDM_BOOKMARK_BASE);
		if (index < m_Settings.bookmarks.size()) {
			SetSearchText(m_Settings.bookmarks[index].search.c_str(), true);
		}
		return;
	}
	if (id >= IDM_FILTER_BASE && id <= IDM_FILTER_MAX) {
		const size_t index = static_cast<size_t>(id - IDM_FILTER_BASE);
		if (index < m_Settings.filters.size()) {
			SetSearchText(m_Settings.filters[index].search.c_str(), true);
		}
		return;
	}
}

bool MainWindow::OnNotify(NMHDR* header)
{
	if (!header) {
		return false;
	}
	switch (header->code) {
	case LVN_GETDISPINFOW:
		OnGetDispInfo(reinterpret_cast<NMLVDISPINFOW*>(header));
		return true;
	case LVN_COLUMNCLICK:
		OnColumnClick(reinterpret_cast<NMLISTVIEW*>(header)->iSubItem);
		return true;
	case LVN_BEGINDRAG:
		// Dragging starts a row-range selection (the timer in
		// ListSubclassProc tracks it); cancel the list's built-in OLE drag so
		// the selection is painted while the mouse is still down.
		return true;
	case LVN_ITEMCHANGED: {
		OnItemChanged(reinterpret_cast<NMLISTVIEW*>(header));

		const auto* changed = reinterpret_cast<const NMLISTVIEW*>(header);
		if (changed && ((changed->uNewState ^ changed->uOldState) & LVIS_SELECTED) != 0) {
			UpdateStatusBar();
		}
		return true;
	}
	case NM_RCLICK:
		if (header->idFrom == IDC_HEADER) {
			POINT pt{};
			::GetCursorPos(&pt);
			ShowHeaderContextMenu(pt);
			return true;
		}
		break;
	case NM_DBLCLK:
		// A toggle click may have deselected the row just before the second
		// click; make sure the focused row is selected before opening it.
		if (m_hListView) {
			const int focused =
				ListView_GetNextItem(m_hListView, -1, LVNI_FOCUSED);
			if (focused >= 0) {
				ListView_SetItemState(m_hListView, focused, LVIS_SELECTED, LVIS_SELECTED);
			}
		}
		DoOpenSelection();
		return true;
	case NM_RETURN:
		DoOpenSelection();
		return true;
	case LVN_ODSTATECHANGED:
		if (!m_bBulkSelection) UpdateStatusBar();
		return true;
	default:
		break;
	}
	return false;
}

LRESULT MainWindow::OnListCustomDraw(NMLVCUSTOMDRAW* custom)
{
	if (!custom) {
		return CDRF_DODEFAULT;
	}
	if (custom->nmcd.dwDrawStage == CDDS_PREPAINT) {
		return CDRF_NOTIFYITEMDRAW;
	}
	if (custom->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) {
		return CDRF_DODEFAULT;
	}

	const auto row = static_cast<uint64_t>(custom->nmcd.dwItemSpec);
	const UINT item_state = custom->nmcd.uItemState;
	const bool selected = (item_state & CDIS_SELECTED) != 0;
	const bool focused = (item_state & CDIS_FOCUS) != 0;
	const bool list_focused = ::GetFocus() == m_hListView;

	int state_id = kItemStateNormal;
	if (!list_focused && selected) {
		state_id = kItemStateSelectedInactive;
	} else if (list_focused && focused) {
		state_id = kItemStateCurrentSort;
	} else if (selected) {
		state_id = kItemStateSelected;
	} else if (m_Settings.alternate_row && (row & 1ull) != 0) {
		state_id = kItemStateAlternateRow;
	}

	const ItemStateStyle& style = m_Settings.item_state[state_id];
	COLORREF color = 0;
	if (ParseColorValue(style.foreground, &color)) {
		custom->clrText = color;
	}
	if (ParseColorValue(style.background, &color)) {
		custom->clrTextBk = color;
	}
	if (style.bold_custom && style.bold && m_hBoldListFont) {
		::SelectObject(custom->nmcd.hdc, m_hBoldListFont);
		return CDRF_NEWFONT;
	}
	return CDRF_DODEFAULT;
}

void MainWindow::OnGetDispInfo(NMLVDISPINFOW* info)
{
	if (!info) {
		return;
	}
	const uint64_t index = static_cast<uint64_t>(info->item.iItem);
	const int sub = info->item.iSubItem;

	const ev::search::FileEntry* entry = m_pSource ? m_pSource->EntryAt(index) : nullptr;

	if ((info->item.mask & LVIF_IMAGE) != 0 && sub == 0 && entry) {
		info->item.iImage = m_Settings.view_mode != 0 ? ThumbImageIndex(*entry)
													  : IconIndexForEntry(*entry);
	}
	if ((info->item.mask & LVIF_TEXT) == 0) {
		return;
	}
	const Column column = (sub >= 0 && static_cast<size_t>(sub) < m_ViewColumns.size())
							  ? m_ViewColumns[static_cast<size_t>(sub)]
							  : Column::Name;
	if (entry) {
		FormatCellTextFast(*entry, column, m_wstrDispText);
	} else {
		m_wstrDispText.clear();
		ResultRow row;
		if (m_pSource && m_pSource->GetRow(index, row)) {
			m_wstrDispText = DisplayTextForColumn(row, column);
		}
	}
	const wchar_t* text = m_wstrDispText.empty() ? L"" : m_wstrDispText.c_str();
	if (info->item.pszText && info->item.cchTextMax > 0) {
		::lstrcpynW(info->item.pszText, text, info->item.cchTextMax);
	} else {

		info->item.pszText = const_cast<wchar_t*>(text);
	}
}

void MainWindow::InitializeShellIcons()
{
	if (!m_hListView) {
		return;
	}
	SHFILEINFOW info{};

	m_hShellImages = reinterpret_cast<HIMAGELIST>(
		::SHGetFileInfoW(L"C:\\", FILE_ATTRIBUTE_DIRECTORY, &info, sizeof(info),
						 SHGFI_SYSICONINDEX | SHGFI_SMALLICON));
	if (!m_hShellImages) {
		return;
	}
	::SendMessageW(m_hListView, LVM_SETIMAGELIST, LVSIL_SMALL,
				   reinterpret_cast<LPARAM>(m_hShellImages));
}

void MainWindow::EnsureThumbImageList(int pixels)
{
	if (m_hThumbImages && m_nThumbPixels == pixels) {
		return;
	}
	if (m_hThumbImages) {
		::ImageList_Destroy(m_hThumbImages);
		m_hThumbImages = nullptr;
	}
	m_ThumbCache.clear();
	const int dpi = m_Theme.dpi > 0 ? m_Theme.dpi : 96;
	const int size = std::max(16, ::MulDiv(pixels, dpi, 96));
	m_hThumbImages = ::ImageList_Create(size, size, ILC_COLOR32, 0, 64);
	m_nThumbPixels = pixels;
}

int MainWindow::ThumbImageIndex(const ev::search::FileEntry& entry)
{
	if (!m_hThumbImages) {
		return IconIndexForEntry(entry);
	}
	const std::wstring extension =
		entry.is_folder ? std::wstring() : ev::search::ExtensionOf(entry.name.view());
	const std::wstring key = entry.is_folder ? std::wstring(L"<dir>") : (L"." + extension);
	const auto found = m_ThumbCache.find(key);
	if (found != m_ThumbCache.end()) {
		return found->second;
	}

	const std::wstring probe = entry.is_folder ? std::wstring(L"folder") : (L"file." + extension);
	const DWORD dwAttributes = entry.is_folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	int index = -1;
	SHFILEINFOW info{};
	if (::SHGetFileInfoW(probe.c_str(), dwAttributes, &info, sizeof(info),
						 SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES)
		&& info.hIcon)
	{
		index = ::ImageList_AddIcon(m_hThumbImages, info.hIcon);
		::DestroyIcon(info.hIcon);
	}
	m_ThumbCache[key] = index;
	return index;
}

void MainWindow::ApplyViewMode()
{
	if (!m_hListView) {
		return;
	}
	const int mode = m_Settings.view_mode;
	const int dpi = m_Theme.dpi > 0 ? m_Theme.dpi : 96;
	const bool icon_view = mode > 0;
	LONG style = ::GetWindowLongW(m_hListView, GWL_STYLE);
	const bool is_report = (style & LVS_TYPEMASK) == LVS_REPORT;
	if (is_report == icon_view) {
		style &= ~LVS_TYPEMASK;
		style |= icon_view ? LVS_ICON : LVS_REPORT;
		::SetWindowLongW(m_hListView, GWL_STYLE, style);
		::SetWindowPos(m_hListView, nullptr, 0, 0, 0, 0,
					   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
	}
	if (!icon_view) {
		::RedrawWindow(m_hListView, nullptr, nullptr,
					   RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
		return;
	}
	const int pixels = mode == 1 ? 96 : (mode == 2 ? 160 : 256);
	EnsureThumbImageList(pixels);
	if (m_hThumbImages) {
		::SendMessageW(m_hListView, LVM_SETIMAGELIST, LVSIL_NORMAL,
					   reinterpret_cast<LPARAM>(m_hThumbImages));
	}
	const int gap_x = mode == 1 ? 119 : (mode == 2 ? 190 : 465);
	const int gap_y = mode == 1 ? 130 : (mode == 2 ? 210 : 370);
	::SendMessageW(m_hListView, LVM_SETICONSPACING, 0,
				   MAKELPARAM(::MulDiv(gap_x, dpi, 96), ::MulDiv(gap_y, dpi, 96)));
	{
		const int count =
			static_cast<int>(::SendMessageW(m_hListView, LVM_GETITEMCOUNT, 0, 0));
		::SendMessageW(m_hListView, LVM_SETITEMCOUNT, static_cast<WPARAM>(count),
					   LVSICF_NOINVALIDATEALL);
	}
	::SendMessageW(m_hListView, LVM_ARRANGE, LVA_DEFAULT, 0);
	::RedrawWindow(m_hListView, nullptr, nullptr,
				   RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

int MainWindow::IconIndexFor(const ResultRow& row)
{
	const std::wstring key =
		row.is_folder ? std::wstring(L"<dir>") : (L"." + ToLower(row.extension));
	const auto found = m_IconCache.find(key);
	if (found != m_IconCache.end()) {
		return found->second;
	}

	SHFILEINFOW info{};
	const std::wstring probe =
		row.is_folder ? std::wstring(L"folder") : (L"file." + ToLower(row.extension));
	const DWORD dwAttributes = row.is_folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	int index = 0;
	if (::SHGetFileInfoW(probe.c_str(), dwAttributes, &info, sizeof(info),
						 SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES))
	{
		index = info.iIcon;
	}
	m_IconCache[key] = index;
	return index;
}

int MainWindow::IconIndexForEntry(const ev::search::FileEntry& entry)
{
	const std::wstring extension =
		entry.is_folder ? std::wstring() : ev::search::ExtensionOf(entry.name.view());
	const std::wstring key = entry.is_folder ? std::wstring(L"<dir>") : (L"." + extension);
	const auto found = m_IconCache.find(key);
	if (found != m_IconCache.end()) {
		return found->second;
	}

	const std::wstring probe = entry.is_folder ? std::wstring(L"folder") : (L"file." + extension);
	const DWORD dwAttributes = entry.is_folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	int index = 0;
	SHFILEINFOW info{};
	if (::SHGetFileInfoW(probe.c_str(), dwAttributes, &info, sizeof(info),
						 SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES))
	{
		index = info.iIcon;
	}
	m_IconCache[key] = index;
	return index;
}

void MainWindow::FormatCellTextFast(const ev::search::FileEntry& entry, Column column,
									std::wstring& out)
{
	out.clear();
	switch (column) {
	case Column::Name:
		out.assign(entry.name.data(), entry.name.size());
		return;
	case Column::Path:
		out.assign(entry.path.data(), entry.path.size());
		return;
	case Column::Size: {
		if (entry.is_folder) {
			return;
		}
		if (entry.size == kUnknownFileTime) {
			return;
		}

		const unsigned long long kib =
			(static_cast<unsigned long long>(entry.size) + 512ull) / 1024ull;
		wchar_t digits[48] = {};
		int n = 0;
		int group = 0;
		unsigned long long value = kib;
		do {
			digits[n++] = static_cast<wchar_t>(L'0' + static_cast<wchar_t>(value % 10ull));
			value /= 10ull;
			if (++group == 3 && value != 0) {
				digits[n++] = L',';
				group = 0;
			}
		} while (value != 0);
		out.reserve(static_cast<size_t>(n) + 3);
		while (n > 0) {
			out.push_back(digits[--n]);
		}
		out.append(L" KB");
		return;
	}
	case Column::DateModified:
		out = CachedDateText(UiEntryModifiedFileTime(entry));
		return;
	case Column::DateCreated:
		out = CachedDateText(UiEntryCreatedFileTime(entry));
		return;
	case Column::DateAccessed:
		out = CachedDateText(UiEntryAccessedFileTime(entry));
		return;
	case Column::Attributes: {
		uint32_t attrs = entry.attributes;
		if (attrs == 0xFFFFFFFFu) {
			const DWORD dwFileAttrs =
				::GetFileAttributesW(ev::search::FullPath(entry).c_str());
			if (dwFileAttrs == INVALID_FILE_ATTRIBUTES) {
				return;
			}
			attrs = static_cast<uint32_t>(dwFileAttrs);
		}
		out = AttributeText(attrs);
		return;
	}
	case Column::Extension:
		out = ev::search::ExtensionOf(entry.name.view());
		return;
	default:

		return;
	}
}

const std::wstring& MainWindow::CachedDateText(const FILETIME& ft)
{
	const uint64_t key =
		(static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
	if (m_DateTextCache.size() > kDateTextCacheLimit) {
		m_DateTextCache.clear();
	}
	const auto it = m_DateTextCache.find(key);
	if (it != m_DateTextCache.end()) {
		return it->second;
	}
	return m_DateTextCache.emplace(key, FormatFileTime(ft)).first->second;
}

std::wstring MainWindow::DisplayTextForColumn(const ResultRow& row, Column column)
{
	switch (column) {
	case Column::Name:
		return row.name;
	case Column::Path:
		return row.path;
	case Column::Size: {
		if (row.is_folder) {
			return std::wstring();
		}
		if (row.size == kUnknownFileTime) {
			return std::wstring();
		}

		const unsigned long long kib =
			(static_cast<unsigned long long>(row.size) + 512ull) / 1024ull;
		wchar_t digits[32] = {};
		std::swprintf(digits, std::size(digits), L"%llu", kib);
		wchar_t grouped[64] = {};

		NUMBERFMTW fmt{};
		fmt.NumDigits = 0;
		fmt.LeadingZero = 0;
		fmt.Grouping = 3;
		fmt.lpDecimalSep = const_cast<wchar_t*>(L".");
		fmt.lpThousandSep = const_cast<wchar_t*>(L",");
		fmt.NegativeOrder = 1;
		if (::GetNumberFormatW(LOCALE_USER_DEFAULT, 0, digits, &fmt, grouped,
							   static_cast<int>(std::size(grouped))) <= 0)
		{
			std::wcsncpy(grouped, digits, std::size(grouped) - 1);
		}
		return std::wstring(grouped) + L" KB";
	}
	case Column::DateModified:
		return FormatFileTime(row.date_modified);
	case Column::DateCreated:
		return FormatFileTime(row.date_created);
	case Column::Attributes: {
		uint32_t attrs = row.attributes;
		if (attrs == 0xFFFFFFFFu) {
			const std::wstring path =
				row.path.empty() ? row.name : (row.path + L"\\" + row.name);
			const DWORD dwFileAttrs = ::GetFileAttributesW(path.c_str());
			if (dwFileAttrs == INVALID_FILE_ATTRIBUTES) {
				return std::wstring();
			}
			attrs = static_cast<uint32_t>(dwFileAttrs);
		}
		return AttributeText(attrs);
	}
	case Column::Extension:
		return row.extension;
	case Column::Type:
		return row.type;
	case Column::RunCount:
		return row.run_count ? std::to_wstring(row.run_count) : std::wstring();
	case Column::DateAccessed:
		return FormatFileTime(row.date_accessed);
	case Column::DateRecentlyChanged:
		return FormatFileTime(row.date_recently_changed);
	case Column::FileListFilename:
		return row.file_list ? row.file_list : L"";
	default:
		return {};
	}
}

void MainWindow::OnColumnClick(int column)
{
	const Column logical = (column >= 0 && static_cast<size_t>(column) < m_ViewColumns.size())
							   ? m_ViewColumns[static_cast<size_t>(column)]
							   : Column::Name;
	if (logical == m_Sort.column) {
		m_Sort.ascending = !m_Sort.ascending;
	} else {
		m_Sort.column = logical;
		m_Sort.ascending = true;
	}
	m_Settings.sort_ascending = m_Sort.ascending;
	if (m_pSource) {
		m_pSource->SetSort(m_Sort);
	}
	::InvalidateRect(m_hListView, nullptr, TRUE);
}

void MainWindow::OnItemChanged(NMLISTVIEW* item)
{
	if (m_bBulkSelection) return;
	UpdatePreviewPane();
	if (!item) {
		return;
	}
	if ((item->uChanged & LVIF_STATE) == 0) {
		return;
	}
	UpdateStatusBar();
}

void MainWindow::OnTimer(UINT_PTR timer_id)
{
	switch (timer_id) {
	case IDT_SEARCH_DEBOUNCE:
		::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
		if (m_bSearchPending) {
			m_bSearchPending = false;
			ExecuteSearch();
		}
		break;
	case kIdtMarquee: {
		if (!m_bMarqueeActive || !m_hListView || !::IsWindow(m_hListView)) {
			::KillTimer(m_hWnd, kIdtMarquee);
			m_bMarqueeActive = false;
			break;
		}
		POINT pt{};
		::GetCursorPos(&pt);
		::ScreenToClient(m_hListView, &pt);
		m_ptMarqueeCurrent = pt;
		const int dx = m_ptMarqueeCurrent.x > m_ptMarqueeStart.x
						   ? m_ptMarqueeCurrent.x - m_ptMarqueeStart.x
						   : m_ptMarqueeStart.x - m_ptMarqueeCurrent.x;
		const int dy = m_ptMarqueeCurrent.y > m_ptMarqueeStart.y
						   ? m_ptMarqueeCurrent.y - m_ptMarqueeStart.y
						   : m_ptMarqueeStart.y - m_ptMarqueeCurrent.y;
		if (dx >= ::GetSystemMetrics(SM_CXDRAG) || dy >= ::GetSystemMetrics(SM_CYDRAG)) {
			m_bMarqueeMoved = true;
		}
		if (m_bMarqueeMoved) {
			RECT sel{};
			sel.left = std::min(m_ptMarqueeStart.x, m_ptMarqueeCurrent.x);
			sel.top = std::min(m_ptMarqueeStart.y, m_ptMarqueeCurrent.y);
			sel.right = std::max(m_ptMarqueeStart.x, m_ptMarqueeCurrent.x);
			sel.bottom = std::max(m_ptMarqueeStart.y, m_ptMarqueeCurrent.y);
			// Update while the button is still down so the rows under the
			// marquee are highlighted as the mouse moves.
			SelectRowsInRect(sel, m_bMarqueeAdd);
		}
		if ((::GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
			::KillTimer(m_hWnd, kIdtMarquee);
			m_bMarqueeActive = false;
			m_bMarqueeMoved = false;
			m_bMarqueeAdd = false;
			m_vecMarqueeRows.clear();
			m_bMarqueeSelectionStarted = false;
		}
		break;
	}
	case IDT_STATUS_REFRESH:
		UpdateStatusBar();
		break;
	case kIdtRefreshCoalesce: {
		::KillTimer(m_hWnd, kIdtRefreshCoalesce);
		g_bRefreshTimerActive = false;
		const ULONGLONG n2 = ::GetTickCount64();
		const ULONGLONG gap2 = RefreshMinGapMs();
		if (n2 - g_ullLastSourceRefreshMs < gap2) {

			g_bRefreshTimerActive = true;
			::SetTimer(m_hWnd, kIdtRefreshCoalesce,
					   static_cast<UINT>(gap2 - (n2 - g_ullLastSourceRefreshMs)), nullptr);
			break;
		}
		g_ullLastSourceRefreshMs = n2;
		Refresh();
		break;
	}
	default:
		break;
	}
}

void MainWindow::OnDropFiles(HDROP drop)
{
	if (!drop) {
		return;
	}

	POINT point{};
	::DragQueryPoint(drop, &point);
	const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
	std::wstring text;
	for (UINT i = 0; i < count; ++i) {
		const UINT length = ::DragQueryFileW(drop, i, nullptr, 0);
		if (length == 0) {
			continue;
		}
		std::wstring path(length, L'\0');
		if (::DragQueryFileW(drop, i, path.data(), length + 1) == 0) {
			continue;
		}
		if (!text.empty()) {
			text += L' ';
		}

		if (path.find(L' ') != std::wstring::npos) {
			text += L'"';
			text += path;
			text += L'"';
		} else {
			text += path;
		}
	}
	::DragFinish(drop);
	if (!text.empty()) {
		SetSearchText(text.c_str(), true);
	}
}

void MainWindow::Requery()
{
	::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
	m_bSearchPending = false;
	if (!m_pSource) {
		{
			uint64_t ullSicCount = 0;
			if (ullSicCount > static_cast<uint64_t>(kMaxListRows)) {
				ullSicCount = kMaxListRows;
			}
			m_ullItemCount = ullSicCount;
			m_ullItemCountShown.store(ullSicCount, std::memory_order_relaxed);
			if (m_hListView) {
				::SendMessageW(m_hListView, LVM_SETITEMCOUNT, static_cast<WPARAM>(ullSicCount),
							   LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
			}
		}
		UpdateStatusBar();
		return;
	}
	UiTrace("Requery begin");

	std::wstring wstrQueryText = m_wstrCurrentSearch;
	if (!m_wstrBuiltinFilterText.empty()) {
		wstrQueryText = ev::search::CombineFilterSearch(m_wstrBuiltinFilterText, wstrQueryText);
	}
	m_pSource->SetQuery(wstrQueryText, m_Settings.query);
	UiTrace("Requery setquery-done");
	m_pSource->SetSort(m_Sort);
	UiTrace("Requery setsort-done");
	{
		uint64_t sic_count = m_pSource->Count();
		if (sic_count > static_cast<uint64_t>(kMaxListRows)) {
			sic_count = kMaxListRows;
		}
		m_ullItemCount = sic_count;
		m_ullItemCountShown.store(sic_count, std::memory_order_relaxed);
		if (m_hListView) {
			::SendMessageW(m_hListView, LVM_SETITEMCOUNT, static_cast<WPARAM>(sic_count),
						   LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
		}
	}
	UiTrace("Requery setcount-done");
	UpdateStatusBar();
	UiTrace("Requery status-done");
	::InvalidateRect(m_hListView, nullptr, TRUE);
	UiTrace("Requery end");
}

void MainWindow::UpdateStatusBarLayout()
{
	if (!m_hStatusBar || !::IsWindow(m_hStatusBar)) {
		return;
	}
	RECT rc{};
	::GetClientRect(m_hStatusBar, &rc);
	if (rc.right <= 0 || rc.bottom <= 0) {
		return;
	}

	std::vector<std::wstring> segs;
	if (m_Settings.query.match_case) {
		segs.push_back(L"CASE");
	}
	if (m_Settings.query.match_whole_word) {
		segs.push_back(L"WHOLE WORD");
	}
	if (m_Settings.query.match_path) {
		segs.push_back(L"PATH");
	}
	if (m_Settings.query.match_regex) {
		segs.push_back(L"REGEX");
	} else if (m_Settings.query.match_diacritics) {
		segs.push_back(L"DIACRITICS");
	}
	std::vector<bool> is_filename(segs.size(), false);
	if (!m_wstrOpenFileListPath.empty()) {
		std::wstring name = m_wstrOpenFileListPath;
		const size_t nSlash = name.find_last_of(L"\\/");
		if (nSlash != std::wstring::npos) {
			name = name.substr(nSlash + 1);
		}
		if (!name.empty()) {
			segs.push_back(name);
			is_filename.assign(segs.size(), false);
			is_filename.back() = true;
		}
	}
	int part2_part = -1;
	if (!m_wstrStatusPart2.empty()) {
		part2_part = static_cast<int>(segs.size()) + 1;
		segs.push_back(m_wstrStatusPart2);
		is_filename.assign(segs.size(), false);
	}
	m_nStatusPart2Part = part2_part;

	const int nEdge = ::GetSystemMetrics(SM_CXEDGE);
	std::vector<int> deltas(segs.size(), 0);
	int total = 0;
	if (!segs.empty()) {
		HDC dc = ::GetDC(m_hStatusBar);
		HFONT hFont = reinterpret_cast<HFONT>(::SendMessageW(m_hStatusBar, WM_GETFONT, 0, 0));
		if (!hFont) {
			hFont = reinterpret_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
		}
		HGDIOBJ old = (dc && hFont) ? ::SelectObject(dc, hFont) : nullptr;
		for (size_t i = 0; i < segs.size(); ++i) {
			SIZE sz{};
			int text_width = 0;
			if (dc && ::GetTextExtentPoint32W(dc, segs[i].c_str(), static_cast<int>(segs[i].size()),
											  &sz))
			{
				text_width = static_cast<int>(sz.cx);
			} else {
				text_width = static_cast<int>(segs[i].size()) * 8;
			}
			deltas[i] = text_width + 5 * nEdge + (is_filename[i] ? 5 : 0);
			total += deltas[i];
		}
		if (old) {
			::SelectObject(dc, old);
		}
		if (dc) {
			::ReleaseDC(m_hStatusBar, dc);
		}
	}

	std::vector<int> parts;
	if (segs.empty()) {
		parts.push_back(-1);
	} else {

		const int nRightMargin = 2 * nEdge + ::MulDiv(16, m_Theme.dpi, 120);
		int nFirst = rc.right - nRightMargin - total;
		if (nFirst < 50) {
			nFirst = 50;
		}
		parts.push_back(nFirst);
		int nAcc = nFirst;
		for (size_t i = 0; i < deltas.size(); ++i) {
			nAcc += deltas[i];
			parts.push_back((i + 1 == deltas.size()) ? -1 : nAcc);
		}
	}
	::SendMessageW(m_hStatusBar, SB_SETPARTS, static_cast<WPARAM>(parts.size()),
				   reinterpret_cast<LPARAM>(parts.data()));
	for (size_t i = 0; i < segs.size(); ++i) {
		::SendMessageW(m_hStatusBar, SB_SETTEXTW, static_cast<WPARAM>(i + 1) | SBT_NOBORDERS,
					   reinterpret_cast<LPARAM>(segs[i].c_str()));
	}
}

void MainWindow::SetStatusBarText(int part, const wchar_t* text)
{
	if (!m_hStatusBar || !::IsWindow(m_hStatusBar)) {
		return;
	}
	RECT bar_rect{};
	::GetClientRect(m_hStatusBar, &bar_rect);
	if (bar_rect.right <= 0 || bar_rect.bottom <= 0) {
		return;
	}
	::SendMessageW(m_hStatusBar, SB_SETTEXTW, static_cast<WPARAM>(part) | SBT_NOBORDERS,
				   reinterpret_cast<LPARAM>(text ? text : L""));
}

void MainWindow::UpdateStatusBar()
{
	if (!m_hStatusBar || !::IsWindow(m_hStatusBar)) {
		return;
	}

	RECT bar_rect{};
	::GetClientRect(m_hStatusBar, &bar_rect);
	if (bar_rect.right <= 0 || bar_rect.bottom <= 0) {
		return;
	}
	uint64_t sel_count = 0;
	if (m_hListView) {
		int sel_index = -1;
		while ((sel_index = static_cast<int>(::SendMessageW(m_hListView, LVM_GETNEXTITEM,
															static_cast<WPARAM>(sel_index),
															LVNI_SELECTED))) != -1)
		{
			++sel_count;
		}
	}
	std::wstring text;
	if (sel_count == 1 && m_hListView && m_pSource) {
		const int idx = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
		ResultRow row;
		if (idx >= 0 && m_pSource->GetRow(static_cast<uint64_t>(idx), row)) {
			std::wstring wstrSizeText;
			if (!row.is_folder) {
				wchar_t wszArySizeBuffer[64] = {};
				std::swprintf(wszArySizeBuffer, std::size(wszArySizeBuffer), L"%.1f KB",
							  static_cast<double>(row.size) / 1024.0);
				wstrSizeText = wszArySizeBuffer;
			}
			text = std::wstring(L"Size: ") + wstrSizeText + L", Date Modified: " +
				   DisplayTextForColumn(row, Column::DateModified) + L", Path: " +
				   DisplayTextForColumn(row, Column::Path);
		}
	}
	if (text.empty()) {
		text = FormatSelectionStatus(sel_count, m_ullItemCount);
	}

	const std::wstring wstrBuildStatus = ev::index::GetBuildStatusText();
	if (!wstrBuildStatus.empty()) {
		text = wstrBuildStatus;
	} else if (!m_wstrIndexStatus.empty()) {
		text += L"  \u00b7  ";
		text += m_wstrIndexStatus;
	}

	m_wstrStatusPart2.clear();
	if (sel_count > 0 && m_hListView && m_pSource) {
		std::wstring wstrSelected;
		if (m_Settings.show_selected_item_in_statusbar) {
			std::wstring base;
			if (sel_count == 1) {
				ResultRow row;
				const int idx = static_cast<int>(::SendMessageW(
					m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
				if (idx >= 0 && m_pSource->GetRow(static_cast<uint64_t>(idx), row)) {
					base = DisplayTextForColumn(row, Column::Name);
				}
				if (base.empty()) {
					base = L"1 object";
				}
				base += L" selected";
			} else {
				base = std::to_wstring(sel_count) + L" objects selected";
			}
			if (!m_Settings.statusbar_selected_item_format.empty()
				&& m_Settings.statusbar_selected_item_format.find(L"%s") != std::wstring::npos)
			{
				std::wstring fmt = m_Settings.statusbar_selected_item_format;
				fmt.replace(fmt.find(L"%s"), 2, base);
				base = fmt;
			}
			wstrSelected = base;
		}
		if (m_Settings.show_size_in_statusbar) {
			uint64_t ullSize = 0;
			int sel_index = -1;
			while ((sel_index = static_cast<int>(::SendMessageW(m_hListView, LVM_GETNEXTITEM,
																static_cast<WPARAM>(sel_index),
																LVNI_SELECTED))) != -1)
			{
				ResultRow row;
				if (m_pSource->GetRow(static_cast<uint64_t>(sel_index), row) && !row.is_folder) {
					ullSize += row.size;
				}
			}
			wchar_t wszArySize[64] = {};
			std::swprintf(wszArySize, std::size(wszArySize), L"%.1f KB",
						  static_cast<double>(ullSize) / 1024.0);
			std::wstring size_text = wszArySize;
			if (!m_Settings.statusbar_size_format.empty()
				&& m_Settings.statusbar_size_format.find(L"%s") != std::wstring::npos)
			{
				std::wstring fmt = m_Settings.statusbar_size_format;
				fmt.replace(fmt.find(L"%s"), 2, size_text);
				size_text = fmt;
			}
			if (!wstrSelected.empty()) {
				wstrSelected += L"  \u00b7  ";
			}
			wstrSelected += size_text;
		}
		m_wstrStatusPart2 = wstrSelected;
	}
	UpdateStatusBarLayout();
	SetStatusBarText(0, text.c_str());
	if (m_nStatusPart2Part >= 0) {
		SetStatusBarText(m_nStatusPart2Part, m_wstrStatusPart2.c_str());
	}
}

void MainWindow::SetIndexStatus(const std::wstring& text)
{
	m_wstrIndexStatus = text;
	UpdateStatusBar();
}

void MainWindow::RefreshStatusNow()
{
	UpdateStatusBar();
	if (m_hStatusBar && ::IsWindow(m_hStatusBar)) {
		::UpdateWindow(m_hStatusBar);
	}
}

void MainWindow::SetOpenFileListPath(const std::wstring& path)
{
	m_wstrOpenFileListPath = path;
	UpdateStatusBarLayout();
	UpdateStatusBar();
}

void MainWindow::ExecuteSearch()
{
	::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
	m_bSearchPending = false;
	if (m_hSearchEdit) {
		wchar_t buffer[1024] = {};
		::GetWindowTextW(m_hSearchEdit, buffer, static_cast<int>(std::size(buffer)));
		m_wstrCurrentSearch = buffer;
	}
	if (m_Settings.search_history_add
		&& !m_bNavRestoring
		&& !m_wstrCurrentSearch.empty()
		&& (m_Settings.search_history.empty()
		|| !IEquals(m_Settings.search_history.front(), m_wstrCurrentSearch)))
	{
		m_Settings.AddSearchHistory(m_wstrCurrentSearch);
	}
	NavPush(m_wstrCurrentSearch);
	UpdateWindowTitle();
	Requery();
}

void MainWindow::NavPush(const std::wstring& wstrText)
{
	if (m_bNavRestoring) {
		return;
	}
	if (!m_vecNavHistory.empty() && m_vecNavHistory[m_nNavIndex] == wstrText) {
		return;
	}
	if (m_nNavIndex + 1 < m_vecNavHistory.size()) {
		m_vecNavHistory.resize(m_nNavIndex + 1);
	}
	m_vecNavHistory.push_back(wstrText);
	m_nNavIndex = m_vecNavHistory.size() - 1;
}

void MainWindow::NavRestore()
{
	if (m_vecNavHistory.empty() || m_nNavIndex >= m_vecNavHistory.size()) {
		return;
	}
	const std::wstring text = m_vecNavHistory[m_nNavIndex];
	m_bNavRestoring = true;
	SetSearchText(text.c_str(), true);
	m_bNavRestoring = false;
}

void MainWindow::NavGo(int nDelta)
{
	if (nDelta < 0) {
		if (m_nNavIndex == 0) {
			return;
		}
		--m_nNavIndex;
	} else {
		if (m_nNavIndex + 1 >= m_vecNavHistory.size()) {
			return;
		}
		++m_nNavIndex;
	}
	NavRestore();
}

void MainWindow::NavToggleLayoutDirection()
{
	if (!m_hWnd) {
		return;
	}
	const LONG_PTR ex = ::GetWindowLongPtrW(m_hWnd, GWL_EXSTYLE);
	const bool bRtl = (ex & WS_EX_LAYOUTRTL) != 0;
	::SetWindowLongPtrW(m_hWnd, GWL_EXSTYLE,
						bRtl ? (ex & ~static_cast<LONG_PTR>(WS_EX_LAYOUTRTL))
							 : (ex | static_cast<LONG_PTR>(WS_EX_LAYOUTRTL)));
	if (m_hListView) {
		const LONG_PTR lv = ::GetWindowLongPtrW(m_hListView, GWL_EXSTYLE);
		::SetWindowLongPtrW(m_hListView, GWL_EXSTYLE,
							bRtl ? (lv & ~static_cast<LONG_PTR>(WS_EX_LAYOUTRTL))
								 : (lv | static_cast<LONG_PTR>(WS_EX_LAYOUTRTL)));
	}
	::InvalidateRect(m_hWnd, nullptr, TRUE);
	SetIndexStatus(bRtl ? L"LTR" : L"RTL");
}

static void UiTrace(const char* msg)
{
	static const bool enabled =
		(::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES);
	if (!enabled) {
		return;
	}

	static int trace_tokens = 25;
	static long long trace_window = 0;
	const long long now_ms = static_cast<long long>(::GetTickCount64());
	if (now_ms - trace_window >= 1000) {
		trace_window = now_ms;
		trace_tokens = 25;
	}
	if (trace_tokens-- <= 0) {
		return;
	}
	FILE* f = std::fopen("C:\\evtmp\\evtrace.log", "a");
	if (!f) {
		return;
	}
	std::fprintf(f, "[ui] %s tick=%llu\n", msg,
				 static_cast<unsigned long long>(::GetTickCount64()));
	std::fclose(f);
}

void MainWindow::Refresh()
{
	if (m_pIndexBuilt && !m_pIndexBuilt->load(std::memory_order_relaxed)) {
		return;
	}
	UiTrace("Refresh begin");

	const auto drain_pending_close = [this]() -> bool {
		if (!m_hWnd || !::IsWindow(m_hWnd)) {
			return false;
		}
		MSG msg{};
		if (::PeekMessageW(&msg, m_hWnd, WM_CLOSE, WM_CLOSE, PM_REMOVE)) {
			::DispatchMessageW(&msg);
			return true;
		}
		return false;
	};
	if (drain_pending_close()) {
		return;
	}
	if (m_pSource) {
		m_pSource->Refresh();
	}
	UiTrace("Refresh src-done");
	if (drain_pending_close()) {
		return;
	}
	ExecuteSearch();
	UiTrace("Refresh search-done");
	UiTrace("Refresh end");

	g_ullLastSourceRefreshMs = ::GetTickCount64();
}

void MainWindow::RefreshStatusBar()
{
	UpdateStatusBar();
}

void MainWindow::SetSearchText(const wchar_t* text, bool execute)
{
	if (!text) {
		return;
	}
	m_wstrCurrentSearch = text;

	if (m_hSearchEdit) {
		m_bSuppressChange = true;
		::SetWindowTextW(m_hSearchEdit, m_wstrCurrentSearch.c_str());
		m_bSuppressChange = false;
	}
	UpdateWindowTitle();
	if (execute) {
		ExecuteSearch();
	} else {
		::KillTimer(m_hWnd, IDT_SEARCH_DEBOUNCE);
		::SetTimer(m_hWnd, IDT_SEARCH_DEBOUNCE, kSearchDebounceMs, nullptr);
		m_bSearchPending = true;
	}
}

namespace {
std::wstring ExpandWindowTitleTemplate(const std::wstring& refTemplate,
									   const std::wstring& refSearch, const std::wstring& refTitle,
									   const std::wstring& refInstance)
{
	std::wstring out;
	size_t pos = 0;
	while (pos < refTemplate.size()) {
		const wchar_t ch = refTemplate[pos];
		if (ch != L'$' || pos + 1 >= refTemplate.size()) {
			out.push_back(ch);
			++pos;
			continue;
		}
		const wchar_t var = refTemplate[pos + 1];
		std::wstring value;
		bool bKnown = true;
		if (var == L's') {
			value = refSearch;
		} else if (var == L't') {
			value = refTitle;
		} else if (var == L'i') {
			value = refInstance;
		} else {
			bKnown = false;
		}
		if (!bKnown) {
			out.push_back(ch);
			++pos;
			continue;
		}
		size_t next = pos + 2;
		if (next < refTemplate.size() && refTemplate[next] == L'?') {
			++next;
			if (next < refTemplate.size() && refTemplate[next] == L'{') {
				size_t depth = 1;
				size_t block_begin = next + 1;
				size_t i = block_begin;
				while (i < refTemplate.size() && depth > 0) {
					if (refTemplate[i] == L'{') {
						++depth;
					} else if (refTemplate[i] == L'}') {
						--depth;
					}
					++i;
				}
				const size_t block_end = depth == 0 ? i - 1 : refTemplate.size();
				if (!value.empty()) {
					out += ExpandWindowTitleTemplate(
						refTemplate.substr(block_begin, block_end - block_begin), refSearch,
						refTitle, refInstance);
				}
				pos = depth == 0 ? i : refTemplate.size();
				continue;
			}
		}
		out += value;
		pos = next;
	}
	return out;
}
}

std::wstring FormatWindowTitle(const std::wstring& wstrFormat, const std::wstring& wstrSearch,
							   const std::wstring& wstrTitle, const std::wstring& wstrInstance)
{

	static const wchar_t kDefaultTitleFormat[] = L"$s?{$s - }$t$i?{ ($i)}";
	const std::wstring& refTemplate =
		wstrFormat.empty() ? std::wstring(kDefaultTitleFormat) : wstrFormat;
	return ExpandWindowTitleTemplate(refTemplate, wstrSearch, wstrTitle, wstrInstance);
}

void MainWindow::UpdateWindowTitle()
{
	if (!m_hWnd) {
		return;
	}

	const std::wstring title =
		FormatWindowTitle(m_Settings.window_title_format, m_wstrCurrentSearch, L"Everything",
						  InstanceNameFromCommandLine());
	::SetWindowTextW(m_hWnd, title.c_str());
}

void MainWindow::DoOpenSelection()
{
	if (!m_pSource || !m_hListView) {
		return;
	}
	std::vector<ResultRow> rows;
	int index = -1;
	while ((index = static_cast<int>(::SendMessageW(
				m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			continue;
		}
		rows.push_back(row);
	}
	if (rows.empty()) {
		return;
	}
	for (const ResultRow& row : rows) {
		const std::wstring path = ev::core::PathJoin(row.path, row.name);

		const std::wstring& wstrTemplate =
			row.is_folder ? m_Settings.open_folder_command : m_Settings.open_file_command;
		if (RunConfiguredCommand(wstrTemplate, path)) {
			RecordRunHistory(path);
			continue;
		}

		if (::ShellExecuteW(m_hWnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL) >
			reinterpret_cast<HINSTANCE>(32))
		{
			RecordRunHistory(path);
		}
	}
	if (m_Settings.search_history_add && !m_wstrCurrentSearch.empty()) {

		m_Settings.AddSearchHistory(m_wstrCurrentSearch);
	}
}

bool MainWindow::RunConfiguredCommand(const std::wstring& wstrTemplate,
									  const std::wstring& wstrTarget)
{
	std::wstring trimmed = wstrTemplate;
	auto is_space = [](wchar_t ch) {
		return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
	};
	while (!trimmed.empty() && is_space(trimmed.back())) {
		trimmed.pop_back();
	}
	size_t nBegin = 0;
	while (nBegin < trimmed.size() && is_space(trimmed[nBegin])) {
		++nBegin;
	}
	trimmed.erase(0, nBegin);
	if (trimmed.empty()) {
		return false;
	}
	std::vector<std::wstring> args(10);
	args[1] = wstrTarget;
	const std::wstring expanded = ExpandCommandTemplate(trimmed, args);
	if (expanded.empty()) {
		return false;
	}
	if (g_CommandHost.run_command) {
		g_CommandHost.run_command(expanded);
	} else {
		::ShellExecuteW(m_hWnd, L"open", expanded.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	return true;
}

void MainWindow::OpenResult(uint64_t index)
{
	if (!m_pSource) {
		return;
	}
	ResultRow row;
	if (!m_pSource->GetRow(index, row)) {
		return;
	}
	const std::wstring path = ev::core::PathJoin(row.path, row.name);
	if (::ShellExecuteW(m_hWnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL) >
		reinterpret_cast<HINSTANCE>(32))
	{
		RecordRunHistory(path);
	}
}

bool MainWindow::SelectResultByPath(const std::wstring& path)
{
	if (!m_pSource || !m_hListView || path.empty()) {
		return false;
	}
	const uint64_t total = m_pSource->Count();
	for (uint64_t i = 0; i < total; ++i) {
		ResultRow row;
		if (!m_pSource->GetRow(i, row)) {
			continue;
		}
		const std::wstring full = FullPathOfRow(row);
		if (::_wcsicmp(full.c_str(), path.c_str()) != 0) {
			continue;
		}
		LVITEMW item{};
		item.state = LVIS_SELECTED | LVIS_FOCUSED;
		item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
		::SendMessageW(m_hListView, LVM_SETITEMSTATE, static_cast<WPARAM>(i),
					   reinterpret_cast<LPARAM>(&item));
		::SendMessageW(m_hListView, LVM_ENSUREVISIBLE, static_cast<WPARAM>(i), FALSE);
		::SetFocus(m_hListView);
		return true;
	}
	return false;
}

void MainWindow::RecordRunHistory(const std::wstring& refPath)
{

	if (!m_Settings.run_history_enabled) {
		return;
	}

	std::wstring key = refPath;
	auto it = m_Settings.run_history.find(key);
	if (it == m_Settings.run_history.end()) {
		for (auto candidate = m_Settings.run_history.begin();
			 candidate != m_Settings.run_history.end(); ++candidate)
		{
			if (::_wcsicmp(candidate->first.c_str(), refPath.c_str()) == 0) {
				key = candidate->first;
				it = candidate;
				break;
			}
		}
	}
	FILETIME now{};
	::GetSystemTimeAsFileTime(&now);
	ULARGE_INTEGER ull{};
	ull.LowPart = now.dwLowDateTime;
	ull.HighPart = now.dwHighDateTime;
	auto& entry = m_Settings.run_history[key];
	entry.first += 1;
	entry.second = ull.QuadPart;
	m_Settings.run_history_dirty = true;
}

void MainWindow::DoDeleteSelection()
{
	if (!m_pSource || !m_hListView) {
		return;
	}
	std::vector<std::wstring> paths;
	int index = -1;
	while ((index = static_cast<int>(::SendMessageW(
				m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			continue;
		}
		paths.push_back(ev::core::PathJoin(row.path, row.name));
	}
	if (paths.empty()) {
		return;
	}
	if (DeleteToRecycleBin(m_hWnd, paths)) {
		SetIndexStatus(L"Deleted to Recycle Bin");
		Refresh();
	} else {
		SetIndexStatus(L"Delete failed");
	}
}

const wchar_t* ShellRenameVerb()
{
	return L"rename";
}

bool ShellRenameFile(HWND owner, const std::wstring& path)
{
	SHELLEXECUTEINFOW info{};
	info.cbSize = sizeof(info);
	info.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
	info.hwnd = owner;
	info.lpVerb = ShellRenameVerb();
	info.lpFile = path.c_str();
	info.nShow = SW_SHOWNORMAL;
	return ::ShellExecuteExW(&info) != FALSE;
}

void MainWindow::DoRenameSelection()
{
	if (!m_pSource) {
		return;
	}

	uint64_t index = static_cast<uint64_t>(-1);
	if (m_hListView) {
		const int fi_index = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_FOCUSED));
		if (fi_index >= 0) {
			index = static_cast<uint64_t>(fi_index);
		}
	}
	if (index == static_cast<uint64_t>(-1)) {
		return;
	}
	ResultRow row;
	if (!m_pSource->GetRow(index, row)) {
		return;
	}
	const std::wstring old_path = ev::core::PathJoin(row.path, row.name);
	if (ShellRenameFile(m_hWnd, old_path)) {
		SetIndexStatus(L"Rename requested");
	} else {
		SetIndexStatus(L"Rename failed: " + std::to_wstring(::GetLastError()));
	}
}

void MainWindow::DoCopySelection()
{
	DoCopyToClipboard(0);
}

namespace {
std::wstring CopiedItemName(const ResultRow& row)
{
	std::wstring name = row.name;
	if (row.path.empty() && name.size() == 2 && name[1] == L':') {
		name.push_back(L'\\');
	}
	return name;
}

std::wstring CopiedItemPath(const ResultRow& row)
{
	std::wstring path = row.path;
	if (path.size() == 2 && path[1] == L':') {
		path.push_back(L'\\');
	}
	return path;
}

void AppendQuotedWide(std::wstring& out, const std::wstring& text)
{
	out.push_back(L'"');
	for (wchar_t ch : text) {
		if (ch == L'"') {
			out.push_back(L'"');
		}
		out.push_back(ch);
	}
	out.push_back(L'"');
}

bool FormatCsvDate(const FILETIME& utc, std::wstring* text)
{
	SYSTEMTIME st{};
	FILETIME local_file_time{};
	if (!::FileTimeToLocalFileTime(&utc, &local_file_time)
		|| !::FileTimeToSystemTime(&local_file_time, &st))
	{
		return false;
	}
	wchar_t date_buffer[128] = {};
	wchar_t time_buffer[128] = {};
	if (::GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date_buffer,
						 static_cast<int>(std::size(date_buffer))) == 0
		|| ::GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time_buffer,
						 static_cast<int>(std::size(time_buffer))) == 0)
	{
		return false;
	}
	*text = std::wstring(date_buffer) + L" " + time_buffer;
	return true;
}

std::wstring CsvFieldForRow(const ResultRow& row, Column column)
{
	const int type = CsvColumnType(column);
	switch (type) {
	case 0:
		return row.name;
	case 1:
		return row.path;
	case 2:
		if (row.is_folder || IsUnknownSize(row)) {
			return L"";
		}
		return std::to_wstring(row.size);
	case 3:
		return row.extension;
	case 4:
		return row.type;
	case 5:
	case 6:
	case 7:
	case 9: {
		const FILETIME* date = type == 5   ? &row.date_modified
							   : type == 6 ? &row.date_created
							   : type == 7 ? &row.date_accessed
										   : &row.date_recently_changed;
		std::wstring text;
		if (IsUnknownFileTime(*date) || !FormatCsvDate(*date, &text)) {
			return L"";
		}
		return text;
	}
	case 8:
		return AttributeText(row.attributes);
	case 10:
		if (row.run_count == 0) {
			return L"";
		}
		return std::to_wstring(row.run_count);
	case 12:
		return row.file_list;
	default:
		return L"";
	}
}
}

void MainWindow::DoCopyToClipboard(int mode)
{
	if (!m_pSource || !m_hListView) {
		return;
	}
	if (mode == 0) {

		std::vector<std::wstring> paths;
		int sel_index = -1;
		while ((sel_index = static_cast<int>(::SendMessageW(m_hListView, LVM_GETNEXTITEM,
															static_cast<WPARAM>(sel_index),
															LVNI_SELECTED))) != -1)
		{
			ResultRow row;
			if (!m_pSource->GetRow(static_cast<uint64_t>(sel_index), row)) {
				continue;
			}
			const std::wstring name = CopiedItemName(row);
			paths.push_back(row.path.empty() ? name : row.path + L"\\" + name);
		}
		if (!paths.empty()) {
			PutClipboardFiles(m_hWnd, paths);
		}
		return;
	}
	if (mode == 4) {

		const std::vector<Column> columns = CurrentViewColumns(m_Settings);
		std::wstring text;
		for (size_t i = 0; i < columns.size(); ++i) {
			if (i) {
				text.push_back(L',');
			}
			const int type = CsvColumnType(columns[i]);
			AppendQuotedWide(text, kCsvColumnNames[type > 12 ? 0 : type]);
		}
		text += L"\r\n";
		int index = -1;
		while ((index = static_cast<int>(::SendMessageW(
					m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) !=
			   -1)
		{
			ResultRow row;
			if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
				continue;
			}
			for (size_t i = 0; i < columns.size(); ++i) {
				if (i) {
					text.push_back(L',');
				}
				AppendQuotedWide(text, CsvFieldForRow(row, columns[i]));
			}
			text += L"\r\n";
		}
		if (!text.empty()) {
			PutClipboardTextCsv(m_hWnd, text);
		}
		return;
	}
	std::wstring text;
	bool first_line = true;
	int index = -1;
	while ((index = static_cast<int>(::SendMessageW(
				m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			continue;
		}
		std::wstring line;
		switch (mode) {
		case 1:
			line = CopiedItemName(row);
			break;
		case 2:
			line = CopiedItemPath(row);
			break;
		case 3: {
			const std::wstring name = CopiedItemName(row);
			line = row.path.empty() ? name : row.path + L"\\" + name;
			break;
		}
		default:
			line = CopiedItemName(row);
			break;
		}
		if (!first_line) {
			text += L"\r\n";
		}
		first_line = false;
		text += line;
	}
	if (!text.empty()) {
		PutClipboardText(m_hWnd, text);
	}
}

void MainWindow::ShowSearchHistoryMenu()
{
	if (!m_hSearchEdit) {
		return;
	}
	HMENU menu = ::CreatePopupMenu();
	if (!menu) {
		return;
	}
	if (m_Settings.search_history.empty()) {
		::AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"(no history)");
	} else {
		const size_t count = std::min<size_t>(m_Settings.search_history.size(), 64);
		for (size_t i = 0; i < count; ++i) {
			::AppendMenuW(menu, MF_STRING,
						  static_cast<UINT_PTR>(kCmdSearchHistoryBase + static_cast<int>(i)),
						  m_Settings.search_history[i].c_str());
		}
		::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		::AppendMenuW(menu, MF_STRING, IDM_SEARCH_CLEAR_HISTORY, L"&Clear Now");
	}
	RECT rect{};
	::GetWindowRect(m_hToolbar ? m_hToolbar : m_hSearchEdit, &rect);
	rect.left = rect.right - 24;
	::SetForegroundWindow(m_hWnd);
	const UINT command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
										  rect.left, rect.bottom, 0, m_hWnd, nullptr);
	::PostMessageW(m_hWnd, WM_NULL, 0, 0);
	::DestroyMenu(menu);
	if (command) {
		OnCommand(static_cast<int>(command), 0, nullptr);
	}
}

void MainWindow::SyncMenuState()
{
	if (!m_hWnd) {
		return;
	}
	HMENU menu = ::GetMenu(m_hWnd);
	if (!menu) {
		return;
	}

	uint64_t sel_count = 0;
	if (m_hListView) {
		int sel_index = -1;
		while ((sel_index = static_cast<int>(::SendMessageW(m_hListView, LVM_GETNEXTITEM,
															static_cast<WPARAM>(sel_index),
															LVNI_SELECTED))) != -1)
		{
			++sel_count;
		}
	}
	SyncMainMenu(menu, &m_Settings, sel_count > 0, false);
	::EnableMenuItem(menu, IDM_FILE_CLOSE_FILE_LIST,
					 MF_BYCOMMAND | (m_wstrOpenFileListPath.empty() ? (MF_GRAYED | MF_DISABLED)
																	: MF_ENABLED));
}

void MainWindow::RebuildAccelerators()
{

	wchar_t wszAryLog[1024] = {};
	if (::GetEnvironmentVariableW(L"EV_SHORTCUT_TEST_LOG", wszAryLog,
								  static_cast<DWORD>(std::size(wszAryLog))) > 0)
	{
		const std::string line =
			"accel=0 command_keys=" + std::to_string(m_Settings.command_keys.size()) + "\r\n";
		HANDLE file = ::CreateFileW(wszAryLog, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
									nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			DWORD dwWritten = 0;
			::WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &dwWritten, nullptr);
			::CloseHandle(file);
		}
	}
}

int MainWindow::CurrentShortcutScope() const
{
	HWND focus = ::GetFocus();
	if (!focus) {
		return 0;
	}
	if (m_hSearchEdit && focus == m_hSearchEdit) {
		return 0x1000;
	}
	if (m_hListView && (focus == m_hListView || ::IsChild(m_hListView, focus))) {
		return 0x2000;
	}
	if (m_hPreviewPane
		&& ::IsWindow(m_hPreviewPane)
		&& (focus == m_hPreviewPane
		|| ::IsChild(m_hPreviewPane, focus)))
	{
		return 0x2000;
	}
	return 0;
}

bool MainWindow::TryHandleShortcutMessage(const MSG& msg)
{
	if (!m_hWnd) {
		return false;
	}
	if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) {
		return false;
	}
	if (msg.hwnd != m_hWnd && !::IsChild(m_hWnd, msg.hwnd)) {
		return false;
	}
	const int vk = static_cast<int>(msg.wParam);
	if (vk == VK_SHIFT
		|| vk == VK_CONTROL
		|| vk == VK_MENU
		|| vk == VK_LWIN
		|| vk == VK_RWIN
		|| vk == VK_CAPITAL
		|| vk == VK_NUMLOCK
		|| vk == VK_SCROLL)
	{
		return false;
	}
	UINT mods = 0;
	if (::GetKeyState(VK_CONTROL) & 0x8000) {
		mods |= 0x1;
	}
	if (::GetKeyState(VK_MENU) & 0x8000) {
		mods |= 0x2;
	}
	if (::GetKeyState(VK_SHIFT) & 0x8000) {
		mods |= 0x4;
	}
	const int encoded = static_cast<int>(((mods & 0xFFu) << 8) | (static_cast<UINT>(vk) & 0xFFu));
	if (vk == VK_F1 && mods == 0) {
		::PostMessageW(m_hWnd, WM_COMMAND, IDM_HELP_TOPICS, 0);
		return true;
	}
	const int focus_scope = CurrentShortcutScope();
	int command = 0;
	for (int pass = 0; pass < 2 && command == 0; ++pass) {
		for (const auto& entry : m_Settings.command_keys) {
			size_t value_start = 0;
			const std::wstring& value = entry.second;
			while (value_start <= value.size()) {
				size_t value_end = value.find(L',', value_start);
				if (value_end == std::wstring::npos) {
					value_end = value.size();
				}
				std::wstring part = value.substr(value_start, value_end - value_start);
				while (!part.empty() && iswspace(part.front())) {
					part.erase(part.begin());
				}
				while (!part.empty() && iswspace(part.back())) {
					part.pop_back();
				}
				if (!part.empty()) {
					const int raw = _wtoi(part.c_str());
					const int scope = raw & 0x3000;
					const bool scope_match =
						pass == 0 ? (scope != 0 && scope == focus_scope) : (scope == 0);
					if (scope_match && (raw & 0x0FFF) == encoded) {
						command = entry.first;
						break;
					}
				}
				if (value_end >= value.size()) {
					break;
				}
				value_start = value_end + 1;
			}
			if (command != 0) {
				break;
			}
		}
	}
	if (command == 0) {
		return false;
	}
	if (!HandleKeyboardCommand(command)) {
		::SendMessageW(m_hWnd, WM_COMMAND, static_cast<WPARAM>(command), 0);
	}
	return true;
}

void MainWindow::RebuildGlobalHotkeys()
{
	if (!m_hWnd || !::IsWindow(m_hWnd)) {
		return;
	}
	::UnregisterHotKey(m_hWnd, kHotkeyIdNewWindow);
	::UnregisterHotKey(m_hWnd, kHotkeyIdShowWindow);
	::UnregisterHotKey(m_hWnd, kHotkeyIdToggleWindow);
	const int values[3] = {m_Settings.new_window_key, m_Settings.show_window_key,
						   m_Settings.toggle_window_key};
	const int ids[3] = {kHotkeyIdNewWindow, kHotkeyIdShowWindow, kHotkeyIdToggleWindow};
	for (int i = 0; i < 3; ++i) {
		UINT mods = 0;
		UINT vk = 0;
		if (DecodeHotkeyValue(values[i], &mods, &vk)) {
			::RegisterHotKey(m_hWnd, ids[i], mods, vk);
		}
	}
}

void MainWindow::OnHotkey(int id)
{
	switch (id) {
	case kHotkeyIdNewWindow:
		Show(SW_SHOWNORMAL);
		SetSearchText(L"", false);
		FocusSearch();
		SetIndexStatus(L"New search window (hotkey)");
		break;
	case kHotkeyIdShowWindow:
		Show(SW_SHOWNORMAL);
		FocusSearch();
		break;
	case kHotkeyIdToggleWindow:
		ToggleVisible();
		break;
	default:
		break;
	}
}

void MainWindow::UpdatePreviewPane()
{
	if (!m_hPreviewPane || !m_pPreviewHost || !::IsWindow(m_hPreviewPane)) {
		return;
	}
	if (!m_Settings.show_preview) {
		return;
	}
	int nIndex = -1;
	if (m_hListView) {
		nIndex = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
	}
	if (nIndex < 0 || !m_pSource) {
		m_pPreviewHost->Clear();
		return;
	}
	ResultRow row{};
	if (!m_pSource->GetRow(static_cast<uint64_t>(nIndex), row)) {
		m_pPreviewHost->Clear();
		return;
	}
	m_pPreviewHost->ShowItem(&row);
}

void MainWindow::ConnectEtpServer(const ConnectEtpValues& values)
{
	auto* pEtpSource = new EtpResultSource();
	std::wstring wstrError;
	if (!pEtpSource->Connect(values, &wstrError)) {
		delete pEtpSource;
		SetIndexStatus(L"ETP connect failed: " + wstrError);
		return;
	}

	if (m_pEtpSource) {
		if (m_pSource == m_pEtpSource) {
			m_pSource = m_pLocalSource;
		}
		delete m_pEtpSource;
		m_pEtpSource = nullptr;
	}
	m_pLocalSource = m_pSource;
	m_pEtpSource = pEtpSource;
	m_pSource = pEtpSource;
	UpdateEtpMenuState();
	ExecuteSearch();
	SetIndexStatus(pEtpSource->StatusText());
}

void MainWindow::DisconnectEtpServer()
{
	if (!m_pEtpSource) {
		return;
	}
	if (m_pSource == m_pEtpSource) {
		m_pSource = m_pLocalSource;
	}
	delete m_pEtpSource;
	m_pEtpSource = nullptr;
	UpdateEtpMenuState();
	ExecuteSearch();
}

void MainWindow::UpdateEtpMenuState()
{
	HMENU menu = m_hWnd ? ::GetMenu(m_hWnd) : nullptr;
	if (!menu) {
		return;
	}
	const bool connected = m_pEtpSource != nullptr;

	::EnableMenuItem(menu, IDM_TOOLS_CONNECT_ETP,
					 MF_BYCOMMAND | (connected ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));
	::EnableMenuItem(menu, IDM_TOOLS_DISCONNECT_ETP,
					 MF_BYCOMMAND | (connected ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
}

void MainWindow::OnFileListChanged(const std::wstring& path)
{
	if (m_wstrOpenFileListPath.empty() || m_wstrOpenFileListPath != path) {
		return;
	}
	if (!m_pSource || !m_pSource->LoadFileList(path)) {
		return;
	}
	Refresh();
	SetIndexStatus(L"File list reloaded");
}

void NotifyFileListChanged(const std::wstring& path)
{
	for (MainWindow* pWindow : g_pMainWindows) {
		if (!pWindow) {
			continue;
		}
		pWindow->OnFileListChanged(path);
	}
}

bool MainWindow::HandleKeyboardCommand(int id)
{
	HWND list = m_hListView;
	const int item_count =
		list ? static_cast<int>(::SendMessageW(list, LVM_GETITEMCOUNT, 0, 0)) : 0;
	const int page = list ? static_cast<int>(::SendMessageW(list, LVM_GETCOUNTPERPAGE, 0, 0)) : 0;
	auto focused = [&]() -> int {
		if (!list) {
			return -1;
		}
		return static_cast<int>(
			::SendMessageW(list, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_FOCUSED));
	};
	auto clamp_index = [&](int index) {
		if (index < 0) {
			return 0;
		}
		if (item_count <= 0) {
			return -1;
		}
		return index >= item_count ? item_count - 1 : index;
	};

	auto move_to = [&](int index, int mode) {
		if (!list || item_count <= 0) {
			return;
		}
		index = clamp_index(index);
		if (index < 0) {
			return;
		}
		::SendMessageW(list, LVM_ENSUREVISIBLE, static_cast<WPARAM>(index), FALSE);
		if (mode == 2) {
			LVITEMW item{};
			item.mask = LVIF_STATE;
			item.state = LVIS_FOCUSED;
			item.stateMask = LVIS_FOCUSED;
			::SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(index),
						   reinterpret_cast<LPARAM>(&item));
			return;
		}
		if (mode == 0) {
			LVITEMW clear{};
			clear.mask = LVIF_STATE;
			clear.state = 0;
			clear.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
			::SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(-1),
						   reinterpret_cast<LPARAM>(&clear));
		}
		LVITEMW item{};
		item.mask = LVIF_STATE;
		item.state = mode == 0 ? (LVIS_SELECTED | LVIS_FOCUSED) : LVIS_SELECTED;
		item.stateMask = mode == 0 ? (LVIS_SELECTED | LVIS_FOCUSED) : LVIS_SELECTED;
		::SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(index),
					   reinterpret_cast<LPARAM>(&item));
	};
	auto step = [&](int delta, int mode) {
		const int current = focused();
		move_to((current < 0 ? 0 : current) + delta, mode);
	};

	switch (id) {
	case IDM_ITEM_DOWN:
		step(1, 0);
		return true;
	case IDM_ITEM_UP:
		step(-1, 0);
		return true;
	case IDM_PAGE_DOWN:
		step(page > 0 ? page : 10, 0);
		return true;
	case IDM_PAGE_UP:
		step(-(page > 0 ? page : 10), 0);
		return true;
	case IDM_START_OF_LIST:
		move_to(0, 0);
		return true;
	case IDM_END_OF_LIST:
		move_to(item_count - 1, 0);
		return true;
	case IDM_ITEM_DOWN_EXTEND:
		step(1, 1);
		return true;
	case IDM_ITEM_UP_EXTEND:
		step(-1, 1);
		return true;
	case IDM_PAGE_DOWN_EXTEND:
		step(page > 0 ? page : 10, 1);
		return true;
	case IDM_PAGE_UP_EXTEND:
		step(-(page > 0 ? page : 10), 1);
		return true;
	case IDM_START_OF_LIST_EXTEND:
		move_to(0, 1);
		return true;
	case IDM_END_OF_LIST_EXTEND:
		move_to(item_count - 1, 1);
		return true;
	case IDM_FOCUS_DOWN:
		step(1, 2);
		return true;
	case IDM_FOCUS_UP:
		step(-1, 2);
		return true;
	case IDM_FOCUS_PAGE_DOWN:
		step(page > 0 ? page : 10, 2);
		return true;
	case IDM_FOCUS_PAGE_UP:
		step(-(page > 0 ? page : 10), 2);
		return true;
	case IDM_FOCUS_START_OF_LIST:
		move_to(0, 2);
		return true;
	case IDM_FOCUS_END_OF_LIST:
		move_to(item_count - 1, 2);
		return true;
	case IDM_FOCUS_DOWN_EXTEND:
		step(1, 1);
		return true;
	case IDM_FOCUS_UP_EXTEND:
		step(-1, 1);
		return true;
	case IDM_FOCUS_PAGE_DOWN_EXTEND:
		step(page > 0 ? page : 10, 1);
		return true;
	case IDM_FOCUS_PAGE_UP_EXTEND:
		step(-(page > 0 ? page : 10), 1);
		return true;
	case IDM_FOCUS_START_OF_LIST_EXTEND:
		move_to(0, 1);
		return true;
	case IDM_FOCUS_END_OF_LIST_EXTEND:
		move_to(item_count - 1, 1);
		return true;
	case IDM_FOCUS_RESULT_LIST:
		if (list) {
			::SetFocus(list);
		}
		return true;
	case IDM_SELECT_FOCUS: {
		const int index = focused();
		if (index >= 0) {
			LVITEMW item{};
			item.mask = LVIF_STATE;
			item.state = LVIS_SELECTED;
			item.stateMask = LVIS_SELECTED;
			::SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(index),
						   reinterpret_cast<LPARAM>(&item));
		}
		return true;
	}
	case IDM_TOGGLE_FOCUS_SELECTION: {
		const int index = focused();
		if (index >= 0) {
			const auto state = static_cast<UINT>(
				::SendMessageW(list, LVM_GETITEMSTATE, static_cast<WPARAM>(index), LVIS_SELECTED));
			LVITEMW item{};
			item.mask = LVIF_STATE;
			item.state = (state & LVIS_SELECTED) ? 0 : LVIS_SELECTED;
			item.stateMask = LVIS_SELECTED;
			::SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(index),
						   reinterpret_cast<LPARAM>(&item));
		}
		return true;
	}
	case IDM_CONTEXT_MENU:
		ShowResultContextMenu(-1, -1);
		return true;
	case IDM_SCROLL_LEFT_OR_THUMBNAIL_LEFT:
		if (list) {
			::SendMessageW(list, LVM_SCROLL, -100, 0);
		}
		return true;
	case IDM_SCROLL_RIGHT_OR_THUMBNAIL_RIGHT:
		if (list) {
			::SendMessageW(list, LVM_SCROLL, 100, 0);
		}
		return true;
	case IDM_SCROLL_PAGE_LEFT_OR_THUMBNAIL_FOCUS_LEFT:
	case IDM_SCROLL_PAGE_RIGHT_OR_THUMBNAIL_FOCUS_RIGHT:
	case IDM_LEFT_EXTEND:
	case IDM_RIGHT_EXTEND:
	case IDM_FOCUS_LEFT_EXTEND:
	case IDM_FOCUS_RIGHT_EXTEND:

		SetIndexStatus(L"Column-direction selection is not available in details view");
		return true;
	case IDM_FOCUS_HIGHEST_RUN_COUNT_RESULT: {
		int best = -1;
		uint32_t best_count = 0;
		ResultRow row;
		const int limit = item_count < 1000 ? item_count : 1000;
		for (int i = 0; i < limit; ++i) {
			if (m_pSource
				&& m_pSource->GetRow(static_cast<uint64_t>(i), row)
				&& row.run_count > best_count)
			{
				best = i;
				best_count = row.run_count;
			}
		}
		if (best >= 0) {
			move_to(best, 0);
		}
		return true;
	}
	case IDM_FOCUS_LAST_RUN_RESULT:
		SetIndexStatus(L"Run history is not tracked in this build");
		return true;
	case IDM_SIZE_ALL_COLUMNS_TO_FIT:
		::SendMessageW(m_hWnd, WM_COMMAND, IDM_VIEW_AUTO_FIT, 0);
		return true;
	case IDM_SIZE_RESULT_LIST_TO_FIT: {
		if (!list) {
			return true;
		}
		int total = 0;
		HWND header = ListView_GetHeader(list);
		const int columns = header ? Header_GetItemCount(header) : 0;
		for (int column = 0; column < columns; ++column) {
			total += ListView_GetColumnWidth(list, column);
		}
		total += ::GetSystemMetrics(SM_CXVSCROLL) + 4;
		RECT window{};
		RECT client{};
		::GetWindowRect(m_hWnd, &window);
		::GetClientRect(m_hWnd, &client);
		const int non_client = (window.right - window.left) - client.right;
		::SetWindowPos(m_hWnd, nullptr, 0, 0, total + non_client, window.bottom - window.top,
					   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		SetIndexStatus(L"Result list sized to fit columns");
		return true;
	}
	case IDM_COPY_AS_CSV: {
		DoCopyToClipboard(4);
		SetIndexStatus(L"Copied as CSV");
		return true;
	}
	default:
		break;
	}

	if (id >= IDM_TOGGLE_PATH_COLUMN && id <= IDM_TOGGLE_DATE_RUN_COLUMN) {
		static const int kColumns[] = {1, 2, 6, 7, 3, 4, 5, 11, 8, 10, 9, -1};
		const int column = kColumns[id - IDM_TOGGLE_PATH_COLUMN];
		if (column < 0) {
			SetIndexStatus(L"Date Run column is not available in this build");
			return true;
		}
		ToggleColumnVisible(column);
		return true;
	}

	{
		static const struct {
			int m_nCommand;
			int m_nColumn;
		} kSortCommands[] = {
			{IDM_SORT_NAME, static_cast<int>(Column::Name)},
			{IDM_PATH, static_cast<int>(Column::Path)},
			{IDM_SIZE, static_cast<int>(Column::Size)},
			{IDM_EXTENSION, static_cast<int>(Column::Extension)},
			{IDM_TYPE, static_cast<int>(Column::Type)},
			{IDM_DATE_MODIFIED, static_cast<int>(Column::DateModified)},
			{IDM_DATE_CREATED, static_cast<int>(Column::DateCreated)},
			{IDM_ATTRIBUTES, static_cast<int>(Column::Attributes)},
			{IDM_FILE_LIST_FILENAME, static_cast<int>(Column::FileListFilename)},
			{IDM_RUN_COUNT, static_cast<int>(Column::RunCount)},
			{IDM_DATE_RECENTLY_CHANGED, static_cast<int>(Column::DateRecentlyChanged)},
			{IDM_DATE_ACCESSED, static_cast<int>(Column::DateAccessed)},
			{IDM_DATE_RUN, -1},
		};
		for (const auto& entry : kSortCommands) {
			if (entry.m_nCommand != id) {
				continue;
			}
			if (entry.m_nColumn < 0) {
				SetIndexStatus(L"Date Run sort is not available in this build");
				return true;
			}
			m_Sort.column = static_cast<Column>(entry.m_nColumn);
			m_Settings.sort_column = entry.m_nColumn;
			if (m_pSource) {
				m_pSource->SetSort(m_Sort);
			}
			Requery();
			SyncMenuState();
			return true;
		}
	}
	if (id == IDM_ASCENDING || id == IDM_DESCENDING) {
		m_Sort.ascending = (id == IDM_ASCENDING);
		m_Settings.sort_ascending = m_Sort.ascending;
		if (m_pSource) {
			m_pSource->SetSort(m_Sort);
		}
		Requery();
		SyncMenuState();
		return true;
	}

	if (id == IDM_FULLSCREEN) {
		ToggleFullscreen();
		return true;
	}
	if (id == IDM_WHILE_SEARCHING) {
		m_Settings.on_top_mode = 2;
		SyncMenuState();
		return true;
	}
	if (id == IDM_INCREASE_THUMBNAIL_SIZE || id == IDM_DECREASE_THUMBNAIL_SIZE) {
		SetIndexStatus(L"Thumbnail views are not implemented in this build");
		return true;
	}
	if (id == IDM_CONSOLE) {
		const bool bOpen = ev::core::EvConsoleToggle(0, 0);
		SetIndexStatus(bOpen ? L"debug console on" : L"debug console off");
		SyncMenuState();
		return true;
	}
	if (id == IDM_RESCAN_ALL_NOW) {
		SetIndexStatus(L"Rescan all requested (index control is outside UI module)");
		return true;
	}
	if (id == IDM_FORCE_REBUILD) {
		SetIndexStatus(L"Force rebuild requested (index control is outside UI module)");
		return true;
	}

	const struct {
		int m_nCommand;
		const wchar_t* m_pVerb;
		bool m_bCloseAfter;
		bool m_bDefaultVerb;
	} kFileVerbs[] = {
		{IDM_OPEN_WITH_DEFAULT_VERB, nullptr, false, true},
		{IDM_OPEN_NEW, nullptr, false, true},
		{IDM_OPEN_SELECTION_AND_DO_NOT_CLOSE_EVERYTHING, nullptr, false, true},
		{IDM_OPEN_SELECTION_AND_CLOSE_EVERYTHING, nullptr, true, true},
		{IDM_OPEN_MOST_RUN, nullptr, false, true},
		{IDM_OPEN_LAST_RUN, nullptr, false, true},
		{IDM_OPEN_WITH, L"openas", false, false},
		{IDM_RUN_AS, L"runas", false, false},
		{IDM_EDIT, L"edit", false, false},
		{IDM_PLAY, L"play", false, false},
		{IDM_PRINT, L"print", false, false},
		{IDM_PRINT_TO, L"printto", false, false},
		{IDM_PREVIEW, L"preview", false, false},
	};
	for (const auto& entry : kFileVerbs) {
		if (entry.m_nCommand != id) {
			continue;
		}
		if (entry.m_nCommand == IDM_OPEN_MOST_RUN || entry.m_nCommand == IDM_OPEN_LAST_RUN) {
			SetIndexStatus(L"Run history is not tracked; opening current selection");
		}
		ExecuteSelectionVerb(entry.m_bDefaultVerb ? nullptr : entry.m_pVerb, entry.m_bCloseAfter);
		return true;
	}
	if (id == IDM_DELETE) {
		if (!m_pSource || !list) {
			return true;
		}
		std::vector<std::wstring> paths;
		int index = -1;
		while ((index = static_cast<int>(::SendMessageW(
					list, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
		{
			ResultRow row;
			if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
				continue;
			}
			paths.push_back(ev::core::PathJoin(row.path, row.name));
		}
		if (DeletePermanently(m_hWnd, paths)) {
			SetIndexStatus(L"Deleted permanently");
			Refresh();
		}
		return true;
	}
	if (id >= IDM_FILTER_BASE && id <= IDM_FILTER_BASE + 11) {
		SetIndexStatus(L"Custom verbs are not configured in this build");
		return true;
	}

	if (id == IDM_FOCUS_SEARCH_EDIT) {
		FocusSearch();
		return true;
	}
	if (id == IDM_DELETE_PREVIOUS_WORD) {
		if (m_hSearchEdit) {
			DWORD dwStart = 0;
			DWORD dwEnd = 0;
			::SendMessageW(m_hSearchEdit, EM_GETSEL, reinterpret_cast<WPARAM>(&dwStart),
						   reinterpret_cast<LPARAM>(&dwEnd));
			if (dwStart == dwEnd && dwStart > 0) {
				while (dwStart > 0 && iswspace(static_cast<wint_t>(m_wstrCurrentSearch[dwStart - 1]))) {
					--dwStart;
				}
				while (dwStart > 0 && !iswspace(static_cast<wint_t>(m_wstrCurrentSearch[dwStart - 1]))) {
					--dwStart;
				}
				m_wstrCurrentSearch.erase(dwStart, dwEnd - dwStart);
				::SetWindowTextW(m_hSearchEdit, m_wstrCurrentSearch.c_str());
				::SendMessageW(m_hSearchEdit, EM_SETSEL, dwStart, dwStart);
			}
			SetIndexStatus(L"Deleted previous word");
		}
		return true;
	}
	if (id == IDM_AUTO_COMPLETE_SEARCH) {
		SetIndexStatus(L"Auto complete is not implemented in this build");
		return true;
	}
	if (id == IDM_SHOW_SEARCH_HISTORY || id == IDM_SHOW_ALL_SEARCH_HISTORY) {
		ShowSearchHistoryMenu();
		return true;
	}
	if (id == IDM_FOCUS_PREVIEW) {
		if (m_hPreviewPane && m_Settings.show_preview && ::IsWindow(m_hPreviewPane)) {
			::SetFocus(m_hPreviewPane);
		} else {
			SetIndexStatus(L"Preview pane is hidden (View>Preview)");
		}
		return true;
	}

	if (id >= kBuiltinFilterFirst && id <= kBuiltinFilterLast) {
		ApplyBuiltinFilter(id - kBuiltinFilterFirst);
		return true;
	}
	return false;
}

void MainWindow::ApplyBuiltinFilter(int filter_index)
{
	static const wchar_t* kFilterNames[] = {L"Everything", L"Audio",  L"Compressed", L"Document",
											L"Executable", L"Folder", L"Picture",	 L"Video"};
	if (filter_index < 0 || filter_index > 7) {
		filter_index = 0;
	}
	m_nBuiltinFilter = filter_index;

	m_wstrBuiltinFilterText = ev::search::BuiltinSearchFilterText(
		static_cast<ev::search::BuiltinSearchFilter>(filter_index));
	ExecuteSearch();
	HMENU menu = m_hWnd ? ::GetMenu(m_hWnd) : nullptr;
	if (menu) {
		::CheckMenuRadioItem(menu, kBuiltinFilterFirst, kBuiltinFilterLast,
							 kBuiltinFilterFirst + static_cast<UINT>(filter_index), MF_BYCOMMAND);
	}
	if (filter_index == 0) {
		SetIndexStatus(L"Filter: Everything");
	} else {
		SetIndexStatus(std::wstring(L"Filter: ") + kFilterNames[filter_index]);
	}
}

void MainWindow::ShowHeaderContextMenu(POINT pt)
{
	HMENU menu = ::CreatePopupMenu();
	if (!menu) {
		return;
	}
	const UINT kSizeColumn = 41600;
	const UINT kSizeAllColumns = 41012;
	::AppendMenuW(menu, MF_STRING, kSizeColumn, L"&Size Column to Fit");
	::AppendMenuW(menu, MF_STRING, kSizeAllColumns, L"Size &All Columns to Fit\tCtrl+Num +");
	::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

	struct HeaderColumnItem {
		Column m_Column;
		UINT m_nCommand;
		const wchar_t* m_pText;
	};
	static const HeaderColumnItem kItems[] = {
		{Column::Name, 41400, L"Name"},
		{Column::Path, 41401, L"Path"},
		{Column::Size, 41402, L"Size"},
		{Column::Extension, 41403, L"Extension"},
		{Column::Type, 41404, L"Type"},
		{Column::DateModified, 41405, L"Date Modified"},
		{Column::DateCreated, 41406, L"Date Created"},
		{Column::DateAccessed, 41411, L"Date Accessed"},
		{Column::Attributes, 41407, L"Attributes"},
		{Column::DateRecentlyChanged, 41410, L"Date Recently Changed"},
		{Column::RunCount, 41409, L"Run Count"},
		{Column::FileListFilename, 41408, L"File List Filename"},
	};
	for (const HeaderColumnItem& item : kItems) {
		if (item.m_Column == Column::FileListFilename) {
			::AppendMenuW(menu, MF_STRING | MF_UNCHECKED, 41412, L"Date Run");
		}
		const bool visible = m_Settings.column_visible[static_cast<int>(item.m_Column)];
		UINT flags = MF_STRING | (visible ? MF_CHECKED : MF_UNCHECKED);
		if (item.m_Column == Column::Name) {
			flags |= MF_GRAYED;
		}
		::AppendMenuW(menu, flags, item.m_nCommand, item.m_pText);
	}

	const UINT command = ::TrackPopupMenu(
		menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0,
		m_hWnd, nullptr);
	::DestroyMenu(menu);
	if (command == 0) {
		return;
	}
	if (command == kSizeColumn || command == kSizeAllColumns) {
		::SendMessageW(m_hWnd, WM_COMMAND, IDM_VIEW_SIZE_COLUMN_TO_FIT, 0);
		return;
	}
	for (const HeaderColumnItem& item : kItems) {
		if (item.m_nCommand != command) {
			continue;
		}
		if (item.m_Column == Column::Name) {
			return;
		}
		m_Settings.column_visible[static_cast<int>(item.m_Column)] =
			!m_Settings.column_visible[static_cast<int>(item.m_Column)];
		LoadColumnState();
		::InvalidateRect(m_hListView, nullptr, TRUE);
		return;
	}
}

void MainWindow::ToggleColumnVisible(int column)
{
	if (!m_hListView || column < 0 || column >= kColumnCount) {
		return;
	}
	const bool visible = !m_Settings.column_visible[column];
	m_Settings.column_visible[column] = visible;
	if (visible) {
		const int width =
			m_Settings.column_width[column] > 0 ? m_Settings.column_width[column] : 120;
		ListView_SetColumnWidth(m_hListView, column, width);
	} else {
		const int width = ListView_GetColumnWidth(m_hListView, column);
		if (width > 0) {
			m_Settings.column_width[column] = width;
		}
		ListView_SetColumnWidth(m_hListView, column, 0);
	}
	InvalidateRect(m_hListView, nullptr, TRUE);
}

bool MainWindow::ExecuteSelectionVerb(const wchar_t* verb, bool close_after)
{
	if (!m_pSource || !m_hListView) {
		return false;
	}
	std::vector<std::wstring> paths;
	int index = -1;
	while ((index = static_cast<int>(::SendMessageW(
				m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		ResultRow row;
		if (!m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			continue;
		}
		const std::wstring path = ev::core::PathJoin(row.path, row.name);
		paths.push_back(path);
		::ShellExecuteW(m_hWnd, verb, path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	if (!paths.empty()) {
		if (close_after) {
			SetQuitOnClose(true);
			::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
		} else {
			SetIndexStatus(L"Opened selection");
		}
	}
	return !paths.empty();
}

void MainWindow::ToggleFullscreen()
{
	if (!m_hWnd) {
		return;
	}
	if (!m_bFullscreen) {
		m_WindowedPlacement.length = sizeof(m_WindowedPlacement);
		::GetWindowPlacement(m_hWnd, &m_WindowedPlacement);
		m_dwWindowedStyle = ::GetWindowLongPtrW(m_hWnd, GWL_STYLE);
		MONITORINFO monitor{};
		monitor.cbSize = sizeof(monitor);
		::GetMonitorInfoW(::MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), &monitor);
		::SetWindowLongPtrW(m_hWnd, GWL_STYLE, m_dwWindowedStyle & ~(WS_CAPTION | WS_THICKFRAME));
		::SetWindowPos(m_hWnd, nullptr, monitor.rcMonitor.left, monitor.rcMonitor.top,
					   monitor.rcMonitor.right - monitor.rcMonitor.left,
					   monitor.rcMonitor.bottom - monitor.rcMonitor.top,
					   SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
		m_bFullscreen = true;
	} else {
		::SetWindowLongPtrW(m_hWnd, GWL_STYLE, m_dwWindowedStyle);
		::SetWindowPlacement(m_hWnd, &m_WindowedPlacement);
		::SetWindowPos(m_hWnd, nullptr, 0, 0, 0, 0,
					   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
		m_bFullscreen = false;
	}
	SetIndexStatus(m_bFullscreen ? L"Fullscreen" : L"Windowed");
}

void MainWindow::Show(int show_cmd)
{
	if (!m_hWnd) {
		return;
	}
	::ShowWindow(m_hWnd, show_cmd);

	::UpdateWindow(m_hWnd);
	::SetForegroundWindow(m_hWnd);
}

void MainWindow::FocusSearch()
{
	if (!m_hSearchEdit) {
		return;
	}
	::SetFocus(m_hSearchEdit);
	::SendMessageW(m_hSearchEdit, EM_SETSEL, 0, -1);
}

void MainWindow::ToggleVisible()
{
	if (!m_hWnd) {
		return;
	}
	if (::IsWindowVisible(m_hWnd) && !::IsIconic(m_hWnd)) {
		::ShowWindow(m_hWnd, SW_HIDE);
	} else {
		::ShowWindow(m_hWnd, ::IsIconic(m_hWnd) ? SW_RESTORE : SW_SHOW);
		::SetForegroundWindow(m_hWnd);
		FocusSearch();
	}
}

int MainWindow::RunMessageLoop()
{
	g_bMessageLoopRunning = true;
	MSG msg{};
	while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {

		MainWindow* shortcut_target = this;
		if (msg.hwnd != m_hWnd && !::IsChild(m_hWnd, msg.hwnd)) {
			for (MainWindow* candidate : g_pMainWindows) {
				if (candidate
					&& candidate != this
					&& candidate->m_hWnd
					&& (msg.hwnd == candidate->m_hWnd
					|| ::IsChild(candidate->m_hWnd, msg.hwnd)))
				{
					shortcut_target = candidate;
					break;
				}
			}
		}

		if (msg.message == WM_KEYDOWN
			&& msg.wParam == VK_RETURN
			&& shortcut_target->m_hSearchEdit
			&& msg.hwnd == shortcut_target->m_hSearchEdit)
		{
			if (!shortcut_target->TryExecuteCommandFromSearchBox()) {
				shortcut_target->ExecuteSearch();
			}
			continue;
		}
		if (shortcut_target->TryHandleShortcutMessage(msg)) {
			continue;
		}
		::TranslateMessage(&msg);
		::DispatchMessageW(&msg);
	}
	g_bMessageLoopRunning = false;
	return static_cast<int>(msg.wParam);
}

HMENU MainWindow::BuildResultContextMenu()
{
	HMENU menu = ::CreatePopupMenu();
	if (!menu) {
		return nullptr;
	}
	const int selected =
		m_hListView ? static_cast<int>(::SendMessageW(m_hListView, LVM_GETSELECTEDCOUNT, 0, 0)) : 0;
	const bool has_sel = selected > 0;
	const bool single = selected == 1;
	auto add = [&](bool enabled, UINT id, const wchar_t* text) {
		::AppendMenuW(menu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, text);
	};
	auto sep = [&]() { ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); };

	if (!has_sel) {
		auto checked = [](bool on) { return on ? MF_CHECKED : MF_UNCHECKED; };
		HMENU view_menu = ::CreatePopupMenu();
		HMENU sort_menu = ::CreatePopupMenu();
		if (view_menu) {
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.view_mode == 0),
						  IDM_VIEW_DETAILS, L"&Details");
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.view_mode == 1),
						  IDM_VIEW_MEDIUM_THUMBNAILS, L"&Medium Thumbnails");
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.view_mode == 2),
						  IDM_VIEW_LARGE_THUMBNAILS, L"&Large Thumbnails");
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.view_mode == 3),
						  IDM_VIEW_EXTRA_LARGE_THUMBNAILS, L"E&xtra Large Thumbnails");
			::AppendMenuW(view_menu, MF_SEPARATOR, 0, nullptr);
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.filters_visible),
						  IDM_VIEW_FILTERS, L"&Filters");
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.show_preview), IDM_VIEW_PREVIEW,
						  L"&Preview");
			::AppendMenuW(view_menu, MF_STRING | checked(m_Settings.show_status_bar),
						  IDM_VIEW_STATUS_BAR, L"Status &Bar");
		}
		if (sort_menu) {
			struct SortItem {
				int m_nId;
				int m_nColumn;
				const wchar_t* m_pText;
			};
			static const SortItem kSortItems[] = {
				{IDM_SORT_NAME, 0, L"&Name"},
				{IDM_SORT_PATH, 1, L"&Path"},
				{IDM_SORT_SIZE, 2, L"&Size"},
				{IDM_SORT_DATE_MODIFIED, 3, L"Date &Modified"},
				{IDM_SORT_DATE_CREATED, 4, L"Date &Created"},
				{IDM_SORT_ATTRIBUTES, 5, L"&Attributes"},
				{IDM_SORT_EXTENSION, 6, L"&Extension"},
				{IDM_SORT_TYPE, 7, L"&Type"},
				{IDM_SORT_RUN_COUNT, 8, L"&Run Count"},
			};
			for (const SortItem& item : kSortItems) {
				::AppendMenuW(sort_menu,
							  MF_STRING | checked(m_Settings.sort_column == item.m_nColumn),
							  item.m_nId, item.m_pText);
			}
			::AppendMenuW(sort_menu, MF_SEPARATOR, 0, nullptr);
			::AppendMenuW(sort_menu, MF_STRING | checked(m_Settings.sort_ascending),
						  IDM_SORT_ASCENDING, L"&Ascending");
			::AppendMenuW(sort_menu, MF_STRING | checked(!m_Settings.sort_ascending),
						  IDM_SORT_DESCENDING, L"&Descending");
		}
		if (view_menu) {
			::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view_menu), L"&View");
		}
		if (sort_menu) {
			::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sort_menu), L"&Sort by");
		}
		::AppendMenuW(menu, MF_STRING, IDM_VIEW_REFRESH, L"&Refresh\tF5");
		return menu;
	}

	add(has_sel, IDM_FILE_OPEN, L"&Open");
	add(has_sel, IDM_FILE_OPEN_PATH, L"Open Path");
	add(has_sel, IDM_EDIT_COPY_FULL_NAME, L"Copy &Full Name to Clipboard");
	sep();
	add(single, IDM_FILE_SET_RUN_COUNT, L"Set Run Count...");
	sep();

	bool bHasCustomVerb = false;
	for (int i = 0; i < 12; ++i) {
		if (m_Settings.custom_verb[i].empty()) {
			continue;
		}
		if (!bHasCustomVerb) {
			sep();
			bHasCustomVerb = true;
		}
		::AppendMenuW(menu, MF_STRING, CustomVerbCommandId(i), CustomVerbMenuLabel(i).c_str());
	}

	::SetMenuDefaultItem(menu, static_cast<UINT>(IDM_FILE_OPEN), FALSE);

	if (single && m_pSource && m_hListView) {
		const int index = static_cast<int>(
			::SendMessageW(m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
		ResultRow row;
		if (index >= 0 && m_pSource->GetRow(static_cast<uint64_t>(index), row)) {
			AppendShellContextMenu(m_hWnd, menu, ev::core::PathJoin(row.path, row.name));
		}
	}
	return menu;
}

void MainWindow::ShowResultContextMenu(int x, int y)
{
	HMENU menu = BuildResultContextMenu();
	if (!menu) {
		return;
	}
	if (x < 0 && y < 0) {
		RECT rc{};
		::GetWindowRect(m_hListView, &rc);
		x = rc.left + 10;
		y = rc.top + 10;
	}
	const UINT command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON, x,
										  y, 0, m_hWnd, nullptr);
	if (command >= kShellContextFirst && command < kShellContextFirst + kShellContextCount) {
		// The shell menu must be invoked before the context menu object is
		// released, otherwise the command has nothing left to execute.
		InvokeShellContextMenuCommand(command);
	} else if (command) {
		::PostMessageW(m_hWnd, WM_COMMAND, command, 0);
	}
	::DestroyMenu(menu);
	ReleaseShellContextMenu();
}

bool MainWindow::DumpResultContextMenuJson(const std::wstring& path)
{
	HMENU menu = BuildResultContextMenu();
	if (!menu) {
		return false;
	}
	const bool ok = ev::ui::DumpMenuJson(menu, path);
	::DestroyMenu(menu);
	ReleaseShellContextMenu();
	return ok;
}

namespace {

std::wstring CommandLower(std::wstring_view text)
{
	std::wstring out(text);
	for (wchar_t& ch : out) {
		ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
	}
	return out;
}

std::wstring CommandTrim(std::wstring_view text)
{
	size_t begin = 0;
	size_t end = text.size();
	while (begin < end
		&& (text[begin] == L' '
		|| text[begin] == L'\t'
		|| text[begin] == L'\r'
		|| text[begin] == L'\n'))
	{
		++begin;
	}
	while (end > begin
		&& (text[end - 1] == L' '
		|| text[end - 1] == L'\t'
		|| text[end - 1] == L'\r'
		|| text[end - 1] == L'\n'))
	{
		--end;
	}
	return std::wstring(text.substr(begin, end - begin));
}

bool CommandStartsWithNoCase(std::wstring_view text, std::wstring_view prefix)
{
	return text.size() >= prefix.size()
		&& ::_wcsnicmp(text.data(), prefix.data(), prefix.size()) == 0;
}

bool PickConfigFile(HWND owner, bool save, std::wstring* path)
{
	if (!path) {
		return false;
	}
	wchar_t file_name[2048] = {};
	const size_t n = std::min<size_t>(path->size(), std::size(file_name) - 1);
	std::memcpy(file_name, path->c_str(), n * sizeof(wchar_t));
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = owner;
	ofn.lpstrFilter = L"INI Files (*.ini)\0*.ini\0All Files (*.*)\0*.*\0";
	ofn.lpstrFile = file_name;
	ofn.nMaxFile = static_cast<DWORD>(std::size(file_name));
	ofn.lpstrDefExt = L"ini";
	ofn.Flags = OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
	const BOOL ok = save ? ::GetSaveFileNameW(&ofn) : ::GetOpenFileNameW(&ofn);
	if (!ok) {
		return false;
	}
	*path = file_name;
	return true;
}

bool TemplateStartsWithNoCase(std::wstring_view text, size_t pos, std::wstring_view name)
{
	return pos + name.size() <= text.size()
		&& ::_wcsnicmp(text.data() + pos, name.data(), name.size()) == 0;
}

std::wstring TemplateUpper(std::wstring text)
{
	for (wchar_t& ch : text) {
		ch = static_cast<wchar_t>(::towupper(static_cast<wint_t>(ch)));
	}
	return text;
}

std::wstring TemplateLower(std::wstring text)
{
	for (wchar_t& ch : text) {
		ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
	}
	return text;
}

std::wstring TemplateTitle(std::wstring text)
{
	bool upper_next = true;
	for (wchar_t& ch : text) {
		const wchar_t value = upper_next
								  ? static_cast<wchar_t>(::towupper(static_cast<wint_t>(ch)))
								  : static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
		ch = value;
		if (value != L'\'') {
			const bool alnum =
				(value >= L'0'
				&& value <= L'9')
				|| (value >= L'a'
				&& value <= L'z')
				|| (value >= L'A'
				&& value <= L'Z')
				|| (static_cast<unsigned>(value) >= 0x80);
			upper_next = value != L'_' && !alnum;
		}
	}
	return text;
}

size_t TemplateRootLength(std::wstring_view text)
{
	if (text.size() >= 2
		&& text[1] == L':'
		&& ((text[0] >= L'A'
		&& text[0] <= L'Z')
		|| (text[0] >= L'a'
		&& text[0] <= L'z')))
	{
		return 2;
	}
	if (text.size() >= 2 && text[0] == L'\\' && text[1] == L'\\') {
		size_t pos = 2;
		int components = 0;
		while (pos < text.size() && components < 2) {
			if (text[pos] == L'\\') {
				++components;
			}
			++pos;
		}
		return pos;
	}
	return 0;
}

std::wstring ExpandTemplateImpl(std::wstring_view text, const std::vector<std::wstring>& args,
								size_t& pos, int depth)
{
	std::wstring out;
	while (pos < text.size()) {
		const wchar_t ch = text[pos];
		if (ch == L')' && depth > 0) {
			++pos;
			return out;
		}
		if (ch == L'$') {
			if (pos + 1 >= text.size()) {
				++pos;
				return out;
			}
			const wchar_t next = text[pos + 1];
			if (next == L'(') {
				out.push_back(L'(');
				pos += 2;
				continue;
			}
			if (next == L')') {
				out.push_back(L')');
				pos += 2;
				continue;
			}
			if (next == L'$') {
				out.push_back(L'$');
				pos += 2;
				continue;
			}
			if (depth >= 16) {
				out.push_back(L'$');
				++pos;
				continue;
			}
			struct Function {
				const wchar_t* m_pName;
				int m_nKind;
			};

			static constexpr Function kFunctions[] = {
				{L"$pathpart(", 1},		{L"$parent(", 1},	 {L"$strippath(", 2},
				{L"$filenamepart(", 2}, {L"$namepart(", 2},	 {L"$striproot(", 3},
				{L"$uppercase(", 4},	{L"$lowercase(", 5}, {L"$titlecase(", 6},
			};
			int kind = 0;
			for (const Function& function : kFunctions) {
				if (TemplateStartsWithNoCase(text, pos, function.m_pName)) {
					kind = function.m_nKind;
					pos += std::wcslen(function.m_pName);
					break;
				}
			}

			if (kind == 0) {
				++pos;
				continue;
			}
			const std::wstring inner = ExpandTemplateImpl(text, args, pos, depth + 1);
			switch (kind) {
			case 1: {
				size_t cut = inner.size();
				for (size_t i = 0; i < inner.size(); ++i) {
					if (inner[i] == L'\\' || inner[i] == L'/') {
						cut = i;
					}
				}
				out += inner.substr(0, cut);
				break;
			}
			case 2: {
				size_t begin = 0;
				for (size_t i = 0; i < inner.size(); ++i) {
					if (inner[i] == L'\\' || inner[i] == L'/') {
						begin = i + 1;
					}
				}
				out += inner.substr(begin);
				break;
			}
			case 3: {
				size_t root = TemplateRootLength(inner);
				if (root > 0
					&& root < inner.size()
					&& (inner[root] == L'\\'
					|| inner[root] == L'/'))
				{
					++root;
				}
				if (root < inner.size()) {
					out += inner.substr(root);
				}
				break;
			}
			case 4:
				out += TemplateUpper(inner);
				break;
			case 5:
				out += TemplateLower(inner);
				break;
			case 6:
				out += TemplateTitle(inner);
				break;
			default:
				break;
			}
			continue;
		}
		if (ch == L'%') {
			if (pos + 1 < text.size() && text[pos + 1] == L'%') {
				out.push_back(L'%');
				pos += 2;
				continue;
			}
			if (pos + 1 < text.size() && text[pos + 1] >= L'0' && text[pos + 1] <= L'9') {
				const size_t index = static_cast<size_t>(text[pos + 1] - L'0');
				if (index < args.size()) {
					out += args[index];
				}
				pos += 2;
				continue;
			}
			++pos;
			continue;
		}
		out.push_back(ch);
		++pos;
	}
	return out;
}

}

std::wstring ExpandCommandTemplate(const std::wstring& text, const std::vector<std::wstring>& args)
{
	size_t pos = 0;
	return ExpandTemplateImpl(text, args, pos, 0);
}

std::wstring CustomVerbMenuLabel(int nIndex)
{
	if (nIndex < 0 || nIndex >= 12) {
		return std::wstring();
	}
	wchar_t text[32] = {};
	std::swprintf(text, std::size(text), L"Custom Verb %d", nIndex + 1);
	return text;
}

UINT CustomVerbCommandId(int nIndex)
{
	if (nIndex < 0 || nIndex >= 12) {
		return 0;
	}
	return static_cast<UINT>(IDM_CUSTOM_VERB_1 + nIndex);
}

int CustomVerbIndexFromCommand(UINT uCommand)
{
	if (uCommand < static_cast<UINT>(IDM_CUSTOM_VERB_1)
		|| uCommand > static_cast<UINT>(IDM_CUSTOM_VERB_12))
	{
		return -1;
	}
	return static_cast<int>(uCommand - static_cast<UINT>(IDM_CUSTOM_VERB_1));
}

void SetCommandHost(CommandHost host)
{
	g_CommandHost = std::move(host);
}

void RestartApplication()
{
	if (g_CommandHost.restart_app) {
		g_CommandHost.restart_app();
	}
}

ParsedSearchCommand ParseSearchBoxCommand(const std::wstring& text, const std::wstring& prefix)
{
	ParsedSearchCommand out;
	const std::wstring trimmed = CommandTrim(text);
	if (trimmed.empty()) {
		return out;
	}

	static constexpr wchar_t kAbout[] = L"about:";
	if (CommandStartsWithNoCase(trimmed, kAbout)) {
		const std::wstring page =
			CommandLower(CommandTrim(std::wstring_view(trimmed).substr(std::size(kAbout) - 1)));
		out.m_First = page;
		if (page.empty() || page == L"home") {
			out.m_Id = SearchCommandId::kAboutHome;
		} else if (page == L"config") {
			out.m_Id = SearchCommandId::kAboutConfig;
		} else if (page == L"credits") {
			out.m_Id = SearchCommandId::kAboutCredits;
		} else if (page == L"license" || page == L"licence") {
			out.m_Id = SearchCommandId::kAboutLicense;
		} else if (page == L"preferences") {
			out.m_Id = SearchCommandId::kAboutPreferences;
		} else if (page == L"options") {
			out.m_Id = SearchCommandId::kAboutOptions;
		}
		return out;
	}

	const std::wstring command_prefix = prefix.empty() ? std::wstring(L"/") : prefix;
	if (trimmed.size() < command_prefix.size()
		|| trimmed.compare(0, command_prefix.size(), command_prefix) != 0)
	{
		return out;
	}
	size_t pos = command_prefix.size();
	while (pos < trimmed.size() && (trimmed[pos] == L' ' || trimmed[pos] == L'\t')) {
		++pos;
	}
	size_t end = pos;
	while (end < trimmed.size() && trimmed[end] != L' ' && trimmed[end] != L'\t') {
		++end;
	}
	const std::wstring token = CommandLower(trimmed.substr(pos, end - pos));
	out.m_First = token;
	if (end < trimmed.size()) {
		out.m_Arg = CommandTrim(std::wstring_view(trimmed).substr(end));
	}
	if (token.empty()) {
		return out;
	}

	const size_t eq = token.find(L'=');
	if (eq != std::wstring::npos && eq > 0) {
		out.m_Id = SearchCommandId::kSetConfig;
		out.m_Key = token.substr(0, eq);
		out.m_Value = token.substr(eq + 1);
		if (out.m_Value.empty() && !out.m_Arg.empty()) {
			out.m_Value = out.m_Arg;
		}
		return out;
	}
	struct Entry {
		const wchar_t* m_pName;
		SearchCommandId m_Id;
	};
	static constexpr Entry kEntries[] = {
		{L"verbose", SearchCommandId::kVerbose},
		{L"debug", SearchCommandId::kDebug},
		{L"console", SearchCommandId::kConsole},
		{L"debug_log", SearchCommandId::kDebugLog},
		{L"debuglog", SearchCommandId::kDebugLog},
		{L"rebuild", SearchCommandId::kRebuild},
		{L"reindex", SearchCommandId::kRebuild},
		{L"update", SearchCommandId::kUpdate},
		{L"quit", SearchCommandId::kQuit},
		{L"exit", SearchCommandId::kQuit},
		{L"restart", SearchCommandId::kRestart},
		{L"close", SearchCommandId::kClose},
		{L"closeall", SearchCommandId::kCloseAll},
		{L"help", SearchCommandId::kHelp},
		{L"command", SearchCommandId::kCommand},
		{L"monitor_pause", SearchCommandId::kMonitorPause},
		{L"monitor_resume", SearchCommandId::kMonitorResume},
		{L"config_save", SearchCommandId::kConfigSave},
		{L"config_load", SearchCommandId::kConfigLoad},
	};
	for (const Entry& entry : kEntries) {
		if (token == entry.m_pName) {
			out.m_Id = entry.m_Id;
			return out;
		}
	}
	return out;
}

bool MainWindow::ExecuteCommandTemplate(const std::wstring& wstrTemplate)
{
	const std::wstring template_text = CommandTrim(wstrTemplate);
	if (template_text.empty()) {
		return false;
	}

	std::vector<std::wstring> args(10);
	if (m_hListView && m_pSource) {
		int item = -1;
		size_t slot = 1;
		while (slot < args.size() && (item = static_cast<int>(::SendMessageW(
										  m_hListView, LVM_GETNEXTITEM, static_cast<WPARAM>(item),
										  LVNI_SELECTED))) >= 0)
		{
			ResultRow row;
			if (m_pSource->GetRow(static_cast<uint64_t>(item), row)) {
				args[slot] = FullPathOfRow(row);
			}
			++slot;
		}
	}
	auto inner_of = [&](std::wstring_view prefix) -> std::wstring {
		if (!CommandStartsWithNoCase(template_text, prefix)) {
			return std::wstring();
		}
		if (template_text.size() <= prefix.size() || template_text.back() != L')') {
			return std::wstring();
		}
		return template_text.substr(prefix.size(), template_text.size() - prefix.size() - 1);
	};

	static const wchar_t* const kCommandVerbs[] = {L"exec", L"namepart", L"openpath", L"pathpart"};
	auto inner_of_verb = [&](const wchar_t* lpcwszVerb) -> std::wstring {
		std::wstring prefix = L"$";
		prefix += lpcwszVerb;
		prefix += L"(";
		return inner_of(prefix);
	};
	const std::wstring exec_inner = inner_of_verb(kCommandVerbs[0]);
	const std::wstring openpath_inner = inner_of_verb(kCommandVerbs[2]);
	const std::wstring opennew_inner = inner_of(L"$opennew(");
	if (!exec_inner.empty() && g_CommandHost.exec_custom) {
		g_CommandHost.exec_custom(ExpandCommandTemplate(exec_inner, args));
	} else if (!openpath_inner.empty() && g_CommandHost.open_path) {
		g_CommandHost.open_path(ExpandCommandTemplate(openpath_inner, args));
	} else if (!opennew_inner.empty() && g_CommandHost.exec_custom) {
		g_CommandHost.exec_custom(ExpandCommandTemplate(opennew_inner, args));
	} else if (g_CommandHost.run_command) {
		g_CommandHost.run_command(ExpandCommandTemplate(template_text, args));
	} else {
		return false;
	}
	return true;
}

void MainWindow::ExecuteCustomVerb(int nIndex)
{
	if (nIndex < 0 || nIndex >= 12) {
		return;
	}
	const std::wstring wstrTemplate = CommandTrim(m_Settings.custom_verb[nIndex]);
	if (wstrTemplate.empty()) {
		return;
	}
	ExecuteCommandTemplate(wstrTemplate);
}

bool MainWindow::TryExecuteCommandFromSearchBox()
{
	if (!m_hSearchEdit || !::IsWindow(m_hSearchEdit)) {
		return false;
	}
	wchar_t buffer[4096] = {};
	::GetWindowTextW(m_hSearchEdit, buffer, static_cast<int>(std::size(buffer)));
	const ParsedSearchCommand command =
		ParseSearchBoxCommand(buffer, m_Settings.search_command_prefix);
	if (command.m_Id == SearchCommandId::kNone) {
		return false;
	}
	const auto clear_search = [this]() { SetSearchText(L"", false); };
	auto error_text = [](const wchar_t* lpcwszFormat, const std::wstring& path) {
		wchar_t message[512] = {};
		::swprintf_s(message, lpcwszFormat, ::GetLastError(), path.c_str());
		return std::wstring(message);
	};
	switch (command.m_Id) {
	case SearchCommandId::kAboutHome:
		SetSearchText(L"", true);
		FocusSearch();
		return true;
	case SearchCommandId::kAboutConfig:
		if (g_CommandHost.open_config) {
			g_CommandHost.open_config();
		}
		clear_search();
		return true;
	case SearchCommandId::kAboutCredits:
		ShowAbout(m_hWnd);
		clear_search();
		return true;
	case SearchCommandId::kAboutLicense:
		ShowLicence(m_hWnd);
		clear_search();
		return true;
	case SearchCommandId::kAboutPreferences:
	case SearchCommandId::kAboutOptions: {
		ShowOptions(m_hWnd, &m_Settings, 0, m_wstrIniPath,
					[this]() { ApplyOptionsChanges(); });
		if (OptionsLanguageRestartPending()) {
			OptionsLanguageRestartClear();
			RestartApplication();
			return true;
		}
		clear_search();
		return true;
	}
	case SearchCommandId::kVerbose: {
		const bool bVerbose = !ev::core::EvLogGetVerbose();
		ev::core::EvLogSetVerbose(bVerbose);
		SetIndexStatus(bVerbose ? L"verbose on" : L"verbose off");
		clear_search();
		return true;
	}
	case SearchCommandId::kDebug:
	case SearchCommandId::kConsole: {
		const bool bOpen = ev::core::EvConsoleToggle(0, 0);
		SetIndexStatus(bOpen ? L"debug console on" : L"debug console off");
		SyncMenuState();
		clear_search();
		return true;
	}
	case SearchCommandId::kDebugLog: {
		bool opened = false;
		if (g_CommandHost.toggle_debug_log) {
			opened = g_CommandHost.toggle_debug_log();
		}
		SetIndexStatus(opened ? L"debug log on" : L"debug log off");
		clear_search();
		return true;
	}
	case SearchCommandId::kRebuild:
		if (g_CommandHost.rebuild_index) {
			g_CommandHost.rebuild_index();
		}
		SetIndexStatus(command.m_Arg.empty() ? L"rebuild requested"
											 : (L"rebuild requested: " + command.m_Arg));
		clear_search();
		return true;
	case SearchCommandId::kUpdate:
		if (g_CommandHost.check_update) {
			g_CommandHost.check_update();
		}
		clear_search();
		return true;
	case SearchCommandId::kQuit:
		if (g_CommandHost.quit_app) {
			g_CommandHost.quit_app();
		}
		return true;
	case SearchCommandId::kRestart:
		if (g_CommandHost.restart_app) {
			g_CommandHost.restart_app();
		}
		return true;
	case SearchCommandId::kClose:
		::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
		return true;
	case SearchCommandId::kCloseAll: {
		std::vector<HWND> windows;
		for (MainWindow* pWindow : g_pMainWindows) {
			if (pWindow && pWindow->m_hWnd) {
				windows.push_back(pWindow->m_hWnd);
			}
		}
		for (HWND hwnd : windows) {
			::PostMessageW(hwnd, WM_CLOSE, 0, 0);
		}
		return true;
	}
	case SearchCommandId::kHelp:
		if (g_CommandHost.open_help) {
			g_CommandHost.open_help();
		}
		clear_search();
		return true;
	case SearchCommandId::kCommand:

		ExecuteCommandTemplate(CommandTrim(command.m_Arg));
		clear_search();
		return true;
	case SearchCommandId::kMonitorPause:
		if (g_CommandHost.set_monitors_paused) {
			g_CommandHost.set_monitors_paused(true);
		}
		SetIndexStatus(L"monitors paused.");
		clear_search();
		return true;
	case SearchCommandId::kMonitorResume:
		if (g_CommandHost.set_monitors_paused) {
			g_CommandHost.set_monitors_paused(false);
		}
		SetIndexStatus(L"monitors resumed.");
		clear_search();
		return true;
	case SearchCommandId::kConfigSave:
	case SearchCommandId::kConfigLoad: {
		const bool save = command.m_Id == SearchCommandId::kConfigSave;
		std::wstring path = command.m_Arg;
		if (path.empty() && !PickConfigFile(m_hWnd, save, &path)) {
			clear_search();
			return true;
		}
		bool ok = false;
		if (g_CommandHost.config_transfer) {
			ok = g_CommandHost.config_transfer(path, save);
		}
		if (ok) {
			SetIndexStatus(save ? L"Config saved" : L"Config loaded");
		} else if (save) {
			SetIndexStatus(error_text(L"Error %u: Failed to save config", path));
		} else {
			SetIndexStatus(error_text(L"Error %u: Failed to load config %s", path));
		}
		clear_search();
		return true;
	}
	case SearchCommandId::kSetConfig: {
		const bool ok = g_CommandHost.set_config
							? g_CommandHost.set_config(command.m_Key, command.m_Value)
							: false;
		if (ok) {
			wchar_t message[512] = {};
			::swprintf_s(message, L"%s=%s", command.m_Key.c_str(), command.m_Value.c_str());
			SetIndexStatus(message);
		} else {
			SetIndexStatus(L"invalid config value");
		}
		clear_search();
		return true;
	}
	default:
		break;
	}
	return false;
}

}
