#include "ev/ui.h"
#include "ev/ui_debug.h"
#include "ev/util.h"
#include <algorithm>
#include <map>
#include <string>

#include <functional>

namespace ev::ui {
namespace {
constexpr UINT kCmdCloseFileList = 40500;
constexpr UINT kCmdCloseWindow = 40501;
constexpr UINT kCmdCut = 40502;
constexpr UINT kCmdCopyToFolder = 40503;
constexpr UINT kCmdMoveToFolder = 40504;
constexpr UINT kCmdAdvancedCopyToFolder = 40505;
constexpr UINT kCmdAdvancedMoveToFolder = 40506;
constexpr UINT kCmdStatusBar = 40507;
constexpr UINT kCmdExtraLargeThumbnails = 40508;
constexpr UINT kCmdSortDateAccessed = 40509;
constexpr UINT kCmdSortDateRecentlyChanged = 40510;
constexpr UINT kCmdSortDateRun = 40511;
constexpr UINT kCmdSortFileListFilename = 40512;
constexpr UINT kCmdGoHome = 40513;
constexpr UINT kCmdOnTopNever = 40514;
constexpr UINT kCmdOnTopAlways = 40515;
constexpr UINT kCmdOnTopSearching = 40516;

constexpr UINT kCmdFilterMacroBase = 45000;
}

namespace {

constexpr UINT kMenuCommandFlags = MF_STRING | MF_BYCOMMAND;

std::wstring MenuLabel(const wchar_t* text)
{
	if (text == nullptr) {
		return std::wstring();
	}
	const wchar_t* tab = std::wcschr(text, L'\t');
	if (tab == nullptr) {
		return LanguageTranslate(text);
	}
	std::wstring label(text, static_cast<size_t>(tab - text));
	std::wstring out = LanguageTranslate(label.c_str());
	out.append(tab);
	return out;
}

void AppendCommand(HMENU hMenu, UINT ulId, const wchar_t* lpcwszText)
{
	const std::wstring text = MenuLabel(lpcwszText);
	::AppendMenuW(hMenu, MF_STRING, ulId, text.c_str());
}

void AppendSeparator(HMENU hMenu)
{
	::AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
}

void ForEachCommandItem(HMENU hMenu, const std::function<void(int)>& refVisit)
{
	const int nCount = ::GetMenuItemCount(hMenu);
	for (int i = 0; i < nCount; ++i) {
		const UINT ulId = ::GetMenuItemID(hMenu, i);
		if (ulId == static_cast<UINT>(-1)) {
			if (HMENU hSub = ::GetSubMenu(hMenu, i)) {
				ForEachCommandItem(hSub, refVisit);
			}
			continue;
		}
		if (ulId != 0) {
			refVisit(static_cast<int>(ulId));
		}
	}
}

HMENU FindMenuContainingCommand(HMENU hMenu, UINT ulId)
{
	const int nCount = ::GetMenuItemCount(hMenu);
	for (int i = 0; i < nCount; ++i) {
		const UINT ulItem = ::GetMenuItemID(hMenu, i);
		if (ulItem == ulId) {
			return hMenu;
		}
	}
	for (int i = 0; i < nCount; ++i) {
		const UINT ulItem = ::GetMenuItemID(hMenu, i);
		if (ulItem != static_cast<UINT>(-1)) {
			continue;
		}
		if (HMENU hSub = ::GetSubMenu(hMenu, i)) {
			if (HMENU found = FindMenuContainingCommand(hSub, ulId)) {
				return found;
			}
		}
	}
	return nullptr;
}

bool SetMenuCommandChecked(HMENU hMenu, UINT ulId, bool bChecked)
{
	HMENU hOwner = FindMenuContainingCommand(hMenu, ulId);
	if (!hOwner) {
		return false;
	}
	::CheckMenuItem(hOwner, ulId, MF_BYCOMMAND | (bChecked ? MF_CHECKED : MF_UNCHECKED));
	return true;
}

bool SetMenuCommandEnabled(HMENU hMenu, UINT ulId, bool bEnabled)
{
	HMENU hOwner = FindMenuContainingCommand(hMenu, ulId);
	if (!hOwner) {
		return false;
	}
	::EnableMenuItem(hOwner, ulId,
					 MF_BYCOMMAND | (bEnabled ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
	return true;
}

}

struct PopupHelpByLabel {
	const wchar_t* m_label;
	const wchar_t* m_help;
};
const PopupHelpByLabel kPopupHelpByLabel[] = {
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
	{L"Go To", L"Contains commands for browsing search history."},
	{L"Go to", L"Contains commands for browsing search history."},
	{L"On Top", L"Contains commands for keeping this window on top of other windows."},
};

std::map<HMENU, std::wstring>& PopupHelpRegistry()
{
	static std::map<HMENU, std::wstring> g_MapPopupHelp;
	return g_MapPopupHelp;
}

std::wstring StripAmpersands(const wchar_t* lpcwszText)
{
	std::wstring wstrOut;
	if (!lpcwszText) {
		return wstrOut;
	}
	for (size_t i = 0; lpcwszText[i]; ++i) {
		if (lpcwszText[i] == L'&') {
			if (lpcwszText[i + 1] == L'&') {
				wstrOut.push_back(L'&');
				++i;
			}
			continue;
		}
		wstrOut.push_back(lpcwszText[i]);
	}
	return wstrOut;
}

const wchar_t* HelpForPopupLabel(const std::wstring& refLabel)
{
	for (const PopupHelpByLabel& e : kPopupHelpByLabel) {
		if (refLabel == e.m_label) {
			return e.m_help;
		}
	}
	return nullptr;
}

void RegisterPopupMenuHelp(HMENU hSubmenu, const wchar_t* lpcwszText)
{
	if (!hSubmenu || !lpcwszText) {
		return;
	}
	const wchar_t* lpcwszHelp = HelpForPopupLabel(StripAmpersands(lpcwszText));
	if (lpcwszHelp) {
		PopupHelpRegistry()[hSubmenu] = lpcwszHelp;
	}
	FILE* pFile = nullptr;
	if (::_wfopen_s(&pFile, L"C:\\evout\\popup_registry.log", L"a") == 0 && pFile) {
		std::fprintf(pFile, "register %p label=%S help=%s\n", (void*)hSubmenu, lpcwszText,
					 lpcwszHelp ? "yes" : "no");
		std::fclose(pFile);
	}
}

void RegisterPopupHelp(HMENU hSubmenu, const wchar_t* lpcwszHelp)
{
	if (hSubmenu && lpcwszHelp) {
		PopupHelpRegistry()[hSubmenu] = lpcwszHelp;
	}
}

void LogRegisteredPopups()
{
	FILE* pFile = nullptr;
	if (::_wfopen_s(&pFile, L"C:\\evout\\popup_registry.log", L"a") == 0 && pFile) {
		for (auto& kv : PopupHelpRegistry()) {
			std::fprintf(pFile, "registered %p\n", (void*)kv.first);
		}
		std::fclose(pFile);
	}
}

const wchar_t* PopupHelpForSubmenu(HMENU hSubmenu)
{
	auto itMap = PopupHelpRegistry().find(hSubmenu);
	FILE* pFile = nullptr;
	if (::_wfopen_s(&pFile, L"C:\\evout\\popup_registry.log", L"a") == 0 && pFile) {
		std::fprintf(pFile, "lookup %p -> %s (registry %d)\n", (void*)hSubmenu,
					 itMap == PopupHelpRegistry().end() ? "MISS" : "HIT",
					 (int)PopupHelpRegistry().size());
		std::fclose(pFile);
	}
	return itMap == PopupHelpRegistry().end() ? nullptr : itMap->second.c_str();
}

HMENU CreateMainMenu()
{

	HMENU hRoot = ::CreateMenu();
	if (!hRoot) {
		return nullptr;
	}

	const auto popup = [](HMENU parent, HMENU child, const wchar_t* text, UINT id) {
		MENUITEMINFOW item{};
		item.cbSize = sizeof(item);
		item.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_STRING | MIIM_FTYPE;
		item.fType = MFT_STRING;
		item.wID = id;
		item.hSubMenu = child;
		const std::wstring label = MenuLabel(text);
		item.dwTypeData = const_cast<LPWSTR>(label.c_str());
		const UINT uPos = static_cast<UINT>(::GetMenuItemCount(parent));
		::InsertMenuItemW(parent, uPos, TRUE, &item);

		MENUITEMINFOW setItem{};
		setItem.cbSize = sizeof(setItem);
		setItem.fMask = MIIM_ID;
		setItem.wID = id;
		::SetMenuItemInfoW(parent, uPos, TRUE, &setItem);
		RegisterPopupMenuHelp(child, text);
	};
	const auto cmd = [](HMENU menu, UINT id, const wchar_t* text, bool enabled = true) {
		const std::wstring label = MenuLabel(text);
		::AppendMenuW(menu, MF_STRING | (enabled ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)), id,
					  label.c_str());
	};

	const auto cmd_radio = [](HMENU menu, UINT id, const wchar_t* text, bool enabled = true) {
		const std::wstring label = MenuLabel(text);
		::AppendMenuW(
			menu, MF_STRING | MFT_RADIOCHECK | (enabled ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)),
			id, label.c_str());
	};
	const auto sep = [](HMENU menu) { ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); };

	{
		HMENU hFile = ::CreatePopupMenu();
		cmd(hFile, IDM_FILE_NEW_SEARCH_WINDOW, L"&New Search Window\tCtrl+N");
		cmd(hFile, IDM_FILE_OPEN_FILE_LIST, L"&Open File List...\tCtrl+O");
		cmd(hFile, IDM_FILE_CLOSE_FILE_LIST, L"Close File List", false);
		cmd(hFile, IDM_FILE_CLOSE, L"&Close\tCtrl+W");
		sep(hFile);
		cmd(hFile, IDM_FILE_EXPORT, L"&Export...\tCtrl+S");
		sep(hFile);
		cmd(hFile, IDM_FILE_OPEN, L"&Open\tEnter", false);
		cmd(hFile, IDM_FILE_OPEN_PATH, L"Open Path\tCtrl+Enter", false);
		sep(hFile);
		cmd(hFile, IDM_EDIT_COPY_FULL_NAME, L"Copy &Full Name to Clipboard\tCtrl+Shift+C", false);
		cmd(hFile, IDM_FILE_SET_RUN_COUNT, L"Set Run Count...", false);
		cmd(hFile, IDM_FILE_CREATE_SHORTCUT, L"Create &Shortcut", false);
		sep(hFile);
		cmd(hFile, IDM_EDIT_DELETE, L"&Delete\tDelete", false);
		cmd(hFile, IDM_EDIT_RENAME, L"Rena&me\tF2", false);
		cmd(hFile, IDM_EDIT_PROPERTIES, L"P&roperties\tAlt+Enter", false);
		sep(hFile);
		cmd(hFile, IDM_FILE_READ_EXTENDED_INFO, L"Read Extended &Information\tCtrl+E", false);
		sep(hFile);
		cmd(hFile, IDM_FILE_EXIT, L"E&xit\tCtrl+Q");
		popup(hRoot, hFile, L"&File", 10001);
	}

	{
		HMENU hEdit = ::CreatePopupMenu();
		cmd(hEdit, IDM_EDIT_CUT, L"Cu&t\tCtrl+X", false);
		cmd(hEdit, IDM_EDIT_COPY, L"&Copy\tCtrl+C");
		cmd(hEdit, IDM_EDIT_PASTE, L"&Paste\tCtrl+V", false);
		sep(hEdit);
		cmd(hEdit, IDM_EDIT_COPY_TO_FOLDER, L"Copy to &Folder...", false);
		cmd(hEdit, IDM_EDIT_MOVE_TO_FOLDER, L"Mo&ve to Folder...", false);
		sep(hEdit);
		cmd(hEdit, IDM_EDIT_SELECT_ALL, L"Select &All\tCtrl+A");
		cmd(hEdit, IDM_EDIT_INVERT_SELECTION, L"&Invert Selection");
		sep(hEdit);
		HMENU hAdvanced = ::CreatePopupMenu();
		cmd(hAdvanced, IDM_EDIT_ADV_COPY_TO_FOLDER, L"Advanced Copy to &Folder...", false);
		cmd(hAdvanced, IDM_EDIT_ADV_MOVE_TO_FOLDER, L"Advanced Mo&ve to Folder...", false);
		popup(hEdit, hAdvanced, L"Advanc&ed", 10027);
		popup(hRoot, hEdit, L"&Edit", 10002);
	}

	{
		HMENU hView = ::CreatePopupMenu();
		cmd(hView, IDM_VIEW_FILTERS, L"&Filters");
		cmd(hView, IDM_VIEW_PREVIEW, L"&Preview\tAlt+P");
		cmd(hView, IDM_VIEW_STATUS_BAR, L"Status &Bar");
		sep(hView);
		cmd_radio(hView, IDM_VIEW_EXTRA_LARGE_THUMBNAILS, L"E&xtra Large Thumbnails\tCtrl+Shift+1");
		cmd_radio(hView, IDM_VIEW_LARGE_THUMBNAILS, L"&Large Thumbnails\tCtrl+Shift+2");
		cmd_radio(hView, IDM_VIEW_MEDIUM_THUMBNAILS, L"&Medium Thumbnails\tCtrl+Shift+3");
		cmd_radio(hView, IDM_VIEW_DETAILS, L"&Details\tCtrl+Shift+6");
		sep(hView);

		HMENU hWindowSize = ::CreatePopupMenu();
		cmd(hWindowSize, IDM_VIEW_SMALL, L"&Small\tAlt+1");
		cmd(hWindowSize, IDM_VIEW_MEDIUM, L"&Medium\tAlt+2");
		cmd(hWindowSize, IDM_VIEW_LARGE, L"&Large\tAlt+3");
		cmd(hWindowSize, IDM_VIEW_AUTO_FIT, L"&Auto Fit\tAlt+4");
		popup(hView, hWindowSize, L"&Window Size", 10019);

		HMENU hZoom = ::CreatePopupMenu();
		cmd(hZoom, IDM_VIEW_ZOOM_IN, L"&Zoom &In\tCtrl+=");
		cmd(hZoom, IDM_VIEW_ZOOM_OUT, L"&Zoom &Out\tCtrl+-");
		sep(hZoom);
		cmd(hZoom, IDM_VIEW_ZOOM_RESET, L"&Reset\tCtrl+0");
		popup(hView, hZoom, L"&Zoom", 10012);
		sep(hView);

		HMENU hSort = ::CreatePopupMenu();
		cmd(hSort, IDM_SORT_NAME, L"Name\tCtrl+1");
		cmd(hSort, IDM_SORT_PATH, L"Path\tCtrl+2");
		cmd(hSort, IDM_SORT_SIZE, L"Size\tCtrl+3");
		cmd(hSort, IDM_SORT_EXTENSION, L"Extension\tCtrl+4");
		cmd(hSort, IDM_SORT_TYPE, L"Type\tCtrl+5");
		cmd(hSort, IDM_SORT_DATE_MODIFIED, L"Date Modified\tCtrl+6");
		cmd(hSort, IDM_SORT_DATE_CREATED, L"Date Created\tCtrl+7");
		cmd(hSort, IDM_SORT_DATE_ACCESSED, L"Date Accessed");
		cmd(hSort, IDM_SORT_ATTRIBUTES, L"Attributes\tCtrl+8");
		cmd(hSort, IDM_SORT_DATE_RECENTLY_CHANGED, L"Date Recently Changed\tCtrl+9");
		cmd(hSort, IDM_SORT_RUN_COUNT, L"Run Count");
		cmd(hSort, IDM_SORT_DATE_RUN, L"Date Run");
		cmd(hSort, IDM_SORT_FILE_LIST_FILENAME, L"File List Filename");
		sep(hSort);
		cmd_radio(hSort, IDM_SORT_ASCENDING, L"&Ascending");
		cmd_radio(hSort, IDM_SORT_DESCENDING, L"&Descending");
		popup(hView, hSort, L"S&ort by", 10022);

		HMENU hGoTo = ::CreatePopupMenu();
		cmd(hGoTo, IDM_VIEW_HOME, L"&Home\tAlt+Home");
		popup(hView, hGoTo, L"&Go To", 10024);

		cmd(hView, IDM_VIEW_REFRESH, L"&Refresh\tF5");
		sep(hView);

		HMENU hOnTop = ::CreatePopupMenu();
		cmd_radio(hOnTop, IDM_VIEW_ON_TOP_NEVER, L"&Never");
		cmd_radio(hOnTop, IDM_VIEW_ON_TOP_ALWAYS, L"&Always");
		cmd_radio(hOnTop, IDM_VIEW_ON_TOP_SEARCHING, L"While &Searching");
		popup(hView, hOnTop, L"On &Top", 10025);

		popup(hRoot, hView, L"&View", 10013);
	}

	{
		HMENU hSearch = ::CreatePopupMenu();
		cmd(hSearch, IDM_SEARCH_MATCH_CASE, L"Match &Case\tCtrl+I");
		cmd(hSearch, IDM_SEARCH_MATCH_WHOLE_WORD, L"Match &Whole Word\tCtrl+B");
		cmd(hSearch, IDM_SEARCH_MATCH_PATH, L"Match &Path\tCtrl+U");
		cmd(hSearch, IDM_SEARCH_MATCH_DIACRITICS, L"Match &Diacritics\tCtrl+M");
		sep(hSearch);
		cmd(hSearch, IDM_SEARCH_MATCH_REGEX, L"Enable &Regex\tCtrl+R");
		cmd(hSearch, IDM_SEARCH_ADVANCED, L"&Advanced Search...");
		sep(hSearch);
		cmd(hSearch, IDM_SEARCH_ADD_FILTER, L"&Add to Filters...");
		cmd(hSearch, IDM_SEARCH_ORGANIZE_FILTERS, L"&Organize Filters...\tCtrl+Shift+F");
		sep(hSearch);

		const wchar_t* wszAryMacros[] = {L"Everything", L"Audio",  L"Compressed", L"Document",
										 L"Executable", L"Folder", L"Picture",	  L"Video"};
		for (int i = 0; i < 8; ++i) {
			::AppendMenuW(hSearch, MF_STRING | MFT_RADIOCHECK,
						  static_cast<UINT>(kCmdFilterMacroBase) + static_cast<UINT>(i),
						  wszAryMacros[i]);
		}
		::CheckMenuItem(hSearch, kCmdFilterMacroBase, MF_BYCOMMAND | MF_CHECKED);
		popup(hRoot, hSearch, L"&Search", 10003);
	}

	{
		HMENU hBookmarks = ::CreatePopupMenu();
		cmd(hBookmarks, IDM_SEARCH_ADD_BOOKMARK, L"&Add to Bookmarks...\tCtrl+D");
		cmd(hBookmarks, IDM_SEARCH_ORGANIZE_BOOKMARKS, L"&Organize Bookmarks...\tCtrl+Shift+B");
		popup(hRoot, hBookmarks, L"&Bookmarks", 10021);
	}

	{
		HMENU hTools = ::CreatePopupMenu();
		cmd(hTools, IDM_TOOLS_CONNECT_ETP, L"&Connect to ETP Server...");
		cmd(hTools, IDM_TOOLS_DISCONNECT_ETP, L"&Disconnect from ETP Server", false);
		cmd(hTools, IDM_TOOLS_FILE_LIST_EDITOR, L"File List &Editor...");
		sep(hTools);
		cmd(hTools, IDM_TOOLS_OPTIONS, L"&Options...\tCtrl+P");
		popup(hRoot, hTools, L"&Tools", 10004);
	}

	{
		HMENU hHelp = ::CreatePopupMenu();
		cmd(hHelp, IDM_HELP_TOPICS, L"Everything &Help\tF1");
		cmd(hHelp, IDM_HELP_SEARCH_SYNTAX, L"&Search Syntax");
		cmd(hHelp, IDM_HELP_REGEX_SYNTAX, L"&Regex Syntax");
		cmd(hHelp, IDM_HELP_COMMAND_LINE, L"&Command Line Options");
		sep(hHelp);
		cmd(hHelp, IDM_HELP_WEBSITE, L"Everything &Website");
		cmd(hHelp, IDM_HELP_CHECK_UPDATES, L"Check for &Updates...");
		cmd(hHelp, IDM_HELP_DONATE, L"&Donate");
		sep(hHelp);

		if (ev::ui::debug::IsRunning()) {
			cmd(hHelp, IDM_HELP_DEBUG_API, L"Debug API (&127.0.0.1)");
			cmd(hHelp, IDM_HELP_DEBUG_API_PORT, L"Debug API &Port...");
			sep(hHelp);
		}
		cmd(hHelp, IDM_HELP_ABOUT, L"&About Everything...\tCtrl+F1");
		popup(hRoot, hHelp, L"&Help", 10005);
	}

	return hRoot;
}

HMENU FindPopupByLabel(HMENU parent, const wchar_t* label)
{
	if (!parent) {
		return nullptr;
	}
	const std::wstring wanted = MenuLabel(label);
	const int count = ::GetMenuItemCount(parent);
	for (int i = 0; i < count; ++i) {
		HMENU sub = ::GetSubMenu(parent, i);
		if (!sub) {
			continue;
		}
		wchar_t text[256] = {};
		if (::GetMenuStringW(parent, static_cast<UINT>(i), text,
							 static_cast<int>(std::size(text)), MF_BYPOSITION) <= 0)
		{
			continue;
		}
		if (wanted == text) {
			return sub;
		}
	}
	return nullptr;
}

void SyncGoToMenu(HMENU root, const Settings* pSettings)
{
	HMENU view = FindPopupByLabel(root, L"&View");
	HMENU go_to = FindPopupByLabel(view, L"&Go To");
	if (!go_to) {
		return;
	}
	while (::GetMenuItemCount(go_to) > 0) {
		::DeleteMenu(go_to, 0, MF_BYPOSITION);
	}
	const std::wstring home = MenuLabel(L"&Home\tAlt+Home");
	::AppendMenuW(go_to, MF_STRING, IDM_VIEW_HOME, home.c_str());
	if (!pSettings || !pSettings->search_history_add) {
		return;
	}
	::AppendMenuW(go_to, MF_SEPARATOR, 0, nullptr);
	const std::wstring show_all = MenuLabel(L"Show &All History\tCtrl+Shift+H");
	::AppendMenuW(go_to, MF_STRING, IDM_SHOW_ALL_SEARCH_HISTORY, show_all.c_str());
	if (pSettings->search_history.empty()) {
		return;
	}
	::AppendMenuW(go_to, MF_SEPARATOR, 0, nullptr);
	const size_t limit = std::min<size_t>(pSettings->search_history.size(), 20);
	for (size_t i = 0; i < limit; ++i) {
		const std::wstring& text = pSettings->search_history[i];
		if (text.empty()) {
			continue;
		}
		::AppendMenuW(go_to, MF_STRING,
					  static_cast<UINT_PTR>(IDM_HISTORY_BASE + static_cast<int>(i)),
					  text.c_str());
	}
}

void SyncMainMenu(HMENU menu, const Settings* pSettings, bool bHasSelection, bool service_installed)
{
	if (!menu) {
		return;
	}

	const auto check = [menu](int id, bool checked) {
		SetMenuCommandChecked(menu, static_cast<UINT>(id), checked);
	};
	const auto enable = [menu](int id, bool enabled) {
		SetMenuCommandEnabled(menu, static_cast<UINT>(id), enabled);
	};

	if (pSettings) {
		check(IDM_VIEW_FILTERS, pSettings->filters_visible);
		check(IDM_VIEW_FULL_ROW_SELECT, pSettings->full_row_select);
		check(IDM_VIEW_ALTERNATE_ROW, pSettings->alternate_row);
		check(IDM_VIEW_DOUBLE_BUFFER, pSettings->double_buffer);

		check(IDM_VIEW_PREVIEW, pSettings->show_preview);
		check(IDM_VIEW_STATUS_BAR, pSettings->show_status_bar);

		check(IDM_VIEW_EXTRA_LARGE_THUMBNAILS, pSettings->view_mode == 3);
		check(IDM_VIEW_LARGE_THUMBNAILS, pSettings->view_mode == 2);
		check(IDM_VIEW_MEDIUM_THUMBNAILS, pSettings->view_mode == 1);
		check(IDM_VIEW_DETAILS, pSettings->view_mode == 0);
		check(IDM_VIEW_ON_TOP_NEVER, pSettings->on_top_mode == 0);
		check(IDM_VIEW_ON_TOP_ALWAYS, pSettings->on_top_mode == 1);
		check(IDM_VIEW_ON_TOP_SEARCHING, pSettings->on_top_mode == 2);

		check(IDM_SEARCH_MATCH_CASE, pSettings->query.match_case);
		check(IDM_SEARCH_MATCH_WHOLE_WORD, pSettings->query.match_whole_word);
		check(IDM_SEARCH_MATCH_PATH, pSettings->query.match_path);
		check(IDM_SEARCH_MATCH_REGEX, pSettings->query.match_regex);
		check(IDM_SEARCH_MATCH_DIACRITICS, pSettings->query.match_diacritics);

		const bool bRegexMode = pSettings->query.match_regex;
		enable(IDM_SEARCH_MATCH_WHOLE_WORD, !bRegexMode);
		enable(IDM_SEARCH_MATCH_DIACRITICS, !bRegexMode);
		check(IDM_SEARCH_AS_YOU_TYPE, pSettings->search_as_you_type);
		check(IDM_SEARCH_ENABLE_HISTORY, pSettings->search_history_add);

		check(IDM_TOOLS_HTTP_SERVER, pSettings->http_server_enabled);
		check(IDM_TOOLS_ETP_SERVER, pSettings->etp_server_enabled);
		check(IDM_TOOLS_ADMIN, pSettings->run_as_admin);
		check(IDM_HELP_DEBUG_API, ev::ui::debug::IsRunning());
		check(IDM_CONSOLE, ev::core::EvConsoleIsOpen());

		for (int column = 0; column < kColumnCount; ++column) {
			const int nSortId = ColumnIndexToSortCommand(column);
			if (nSortId) {
				check(nSortId, column == pSettings->sort_column);
			}
		}
		check(IDM_SORT_ASCENDING, pSettings->sort_ascending);
		check(IDM_SORT_DESCENDING, !pSettings->sort_ascending);
	}

	enable(IDM_EDIT_CUT, bHasSelection);
	enable(IDM_EDIT_COPY, bHasSelection);
	enable(IDM_EDIT_COPY_NAME, bHasSelection);
	enable(IDM_EDIT_COPY_PATH, bHasSelection);
	enable(IDM_EDIT_COPY_FULL_NAME, bHasSelection);
	enable(IDM_EDIT_COPY_CSV, bHasSelection);
	enable(IDM_EDIT_COPY_TO_FOLDER, bHasSelection);
	enable(IDM_EDIT_MOVE_TO_FOLDER, bHasSelection);
	enable(IDM_EDIT_ADV_COPY_TO_FOLDER, bHasSelection);
	enable(IDM_EDIT_ADV_MOVE_TO_FOLDER, bHasSelection);
	enable(IDM_EDIT_DELETE, bHasSelection);
	enable(IDM_EDIT_RENAME, bHasSelection);
	enable(IDM_EDIT_PROPERTIES, bHasSelection);
	enable(IDM_FILE_CREATE_SHORTCUT, bHasSelection);
	enable(IDM_FILE_SET_RUN_COUNT, bHasSelection);
	enable(IDM_FILE_READ_EXTENDED_INFO, bHasSelection);
	enable(IDM_FILE_OPEN, bHasSelection);
	enable(IDM_FILE_OPEN_PATH, bHasSelection);
	enable(IDM_FILE_EXPLORE, bHasSelection);
	enable(IDM_FILE_EXPLORE_PATH, bHasSelection);
	enable(IDM_EDIT_INVERT_SELECTION, true);
	enable(IDM_EDIT_OPEN, true);

	enable(IDM_EDIT_PASTE, ::IsClipboardFormatAvailable(CF_HDROP) != FALSE);
	enable(IDM_TOOLS_START_SERVICE, service_installed);
	enable(IDM_TOOLS_STOP_SERVICE, service_installed);
	enable(IDM_TOOLS_UNINSTALL_SERVICE, service_installed);

	SyncGoToMenu(menu, pSettings);

	::DrawMenuBar(::GetActiveWindow());
}

}
