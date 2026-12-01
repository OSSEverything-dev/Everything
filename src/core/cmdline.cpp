#include "ev/cmdline.h"

#include "ev/util.h"

#include <shellapi.h>

#include <cwchar>

namespace ev::core {
namespace {

wstring AnsiToWide(const std::string& refRaw)
{
	if (refRaw.empty()) {
		return {};
	}
	int n = ::MultiByteToWideChar(CP_ACP, 0, refRaw.data(), static_cast<int>(refRaw.size()),
								  nullptr, 0);
	if (n <= 0) {
		return Utf8ToWide(refRaw);
	}
	wstring wstrOut(static_cast<size_t>(n), L'\0');
	::MultiByteToWideChar(CP_ACP, 0, refRaw.data(), static_cast<int>(refRaw.size()), wstrOut.data(),
						  n);
	return wstrOut;
}

std::string WideToAnsiPrefix(wstring_view wstrViewText)
{
	if (wstrViewText.empty()) {
		return {};
	}
	int n =
		::WideCharToMultiByte(CP_ACP, 0, wstrViewText.data(), static_cast<int>(wstrViewText.size()),
							  nullptr, 0, nullptr, nullptr);
	if (n <= 0) {
		return WideToUtf8(wstrViewText);
	}
	std::string strOut(static_cast<size_t>(n), '\0');
	::WideCharToMultiByte(CP_ACP, 0, wstrViewText.data(), static_cast<int>(wstrViewText.size()),
						  strOut.data(), n, nullptr, nullptr);
	return strOut;
}

void AppendWideBytewise(std::string* pBytes, wchar_t c)
{
	if (static_cast<unsigned int>(c) < 0x100) {
		pBytes->push_back(static_cast<char>(static_cast<unsigned char>(c)));
	} else {
		pBytes->append(WideToAnsiPrefix(wstring(1, c)));
	}
}

struct SwitchTableEntry {
	SwitchId m_Id;
	const wchar_t* m_pName;
	unsigned char m_Type;
	uint32_t m_ulData;
	SwitchPrefix m_Prefix = SwitchPrefix::kNone;
};

constexpr SwitchTableEntry kSwitchTable[] = {
	{SwitchId::Help, L"?", 0, 0x00000800},
	{SwitchId::Admin, L"admin", 0, 0x00004000},
	{SwitchId::AdminServerShareLinks, L"admin-server-share-links", 8, 0x00000002},
	{SwitchId::AllUsersStartMenuShortcuts, L"all-users-start-menu-shortcuts", 2, 0x00000002},
	{SwitchId::AllUsersDesktopShortcut, L"all-users-desktop-shortcut", 2, 0x00000008},
	{SwitchId::AppData, L"app-data", 1, 0x00080000},
	{SwitchId::Bookmark, L"bookmark", 5, 0x0000000C},
	{SwitchId::Case, L"case", 1, 0x00002000},
	{SwitchId::ChooseLanguage, L"choose-language", 0, 0x00000100},
	{SwitchId::ChooseVolumes, L"choose-volumes", 1, 0x00100000},
	{SwitchId::ClientSvc, L"client-svc", 0, 0x00020000},
	{SwitchId::Close, L"close", 0, 0x00200000},
	{SwitchId::Config, L"config", 5, 0x0000000A},
	{SwitchId::Connect, L"connect", 5, 0x00000014},
	{SwitchId::Console, L"console", 0, 0x00000008},
	{SwitchId::CopyTo, L"copyto", 4, 0x00000004},
	{SwitchId::CreateFileList, L"create-file-list", 9, 0x00000000},
	{SwitchId::CreateFileListExcludeFiles, L"create-file-list-exclude-files", 5, 0x00000023},
	{SwitchId::CreateFileListExcludeFolders, L"create-file-list-exclude-folders", 5, 0x00000021},
	{SwitchId::CreateFileListIncludeOnlyFiles, L"create-file-list-include-only-files", 5,
	 0x00000022},
	{SwitchId::CreateUsnJournal, L"create-usn-journal", 13, 0x00000000},
	{SwitchId::Db, L"db", 5, 0x00000008},
	{SwitchId::Debug, L"debug", 0, 0x00000008},
	{SwitchId::DebugLog, L"debug-log", 0, 0x01000000},
	{SwitchId::DesktopShortcut, L"desktop-shortcut", 2, 0x00000008},
	{SwitchId::DeleteUsnJournal, L"delete-usn-journal", 5, 0x0000001A},
	{SwitchId::Details, L"details", 4, 0x00000001},
	{SwitchId::Diacritics, L"diacritics", 1, 0x00010000},
	{SwitchId::DriveLinks, L"drive-links", 8, 0x00000000},
	{SwitchId::Edit, L"edit", 5, 0x0000000B},
	{SwitchId::EfuAssociation, L"efu-association", 2, 0x00020000},
	{SwitchId::Exit, L"exit", 0, 0x00000004},
	{SwitchId::Search, L"f", 5, 0x00000000},
	{SwitchId::FileList, L"filelist", 5, 0x00000000},
	{SwitchId::FileList, L"file-list", 5, 0x00000000},
	{SwitchId::Filename, L"filename", 5, 0x00000005},
	{SwitchId::Filter, L"filter", 5, 0x0000000D},
	{SwitchId::FirstInstance, L"first-instance", 1, 0x00800000},
	{SwitchId::FocusBottomResult, L"focus-bottom-result", 4, 0x0000000B},
	{SwitchId::FocusLastRunResult, L"focus-last-run-result", 4, 0x00000008},
	{SwitchId::FocusMostRunResult, L"focus-most-run-result", 4, 0x00000009},
	{SwitchId::FocusResults, L"focus-results", 4, 0x0000000C},
	{SwitchId::FocusTopResult, L"focus-top-result", 4, 0x0000000A},
	{SwitchId::FolderContextMenu, L"folder-context-menu", 2, 0x00000010},
	{SwitchId::FtpLinks, L"ftp-links", 8, 0x00000003},
	{SwitchId::Fullscreen, L"fullscreen", 1, 0x00000800},
	{SwitchId::Help, L"h", 0, 0x00000800},
	{SwitchId::Help, L"help", 0, 0x00000800},
	{SwitchId::Home, L"home", 0, 0x00400000},
	{SwitchId::Install, L"install", 5, 0x0000000F},
	{SwitchId::InstallClientService, L"install-client-service", 10, 0x00000001},
	{SwitchId::InstallConfig, L"install-config", 5, 0x00000018},
	{SwitchId::InstallLanguage, L"install-language", 5, 0x00000024},
	{SwitchId::InstallOptions, L"install-options", 5, 0x00000010},
	{SwitchId::InstallService, L"install-service", 7, 0x00000001},
	{SwitchId::InstallServicePipeName, L"install-service-pipe-name", 5, 0x00000012},
	{SwitchId::InstallServicePort, L"install-service-port", 5, 0x00000026},
	{SwitchId::InstallServiceSecurityDescriptor, L"install-service-security-descriptor", 5,
	 0x0000001C},
	{SwitchId::Instance, L"instance", 5, 0x00000001},
	{SwitchId::IsRunAs, L"is-run-as", 0, 0x00040000},
	{SwitchId::Local, L"l", 4, 0x00000000},
	{SwitchId::Language, L"language", 5, 0x00000017},
	{SwitchId::LinkType, L"link-type", 5, 0x00000015},
	{SwitchId::LoadDelay, L"load-delay", 5, 0x00000004},
	{SwitchId::Local, L"local", 4, 0x00000000},
	{SwitchId::MatchPath, L"match-path", 1, 0x00008000},
	{SwitchId::Maximized, L"maximized", 1, 0x00000200},
	{SwitchId::Minimized, L"minimized", 1, 0x00000400},
	{SwitchId::MonitorPause, L"monitor-pause", 4, 0x0000000D},
	{SwitchId::MonitorResume, L"monitor-resume", 4, 0x0000000E},
	{SwitchId::MoveTo, L"moveto", 4, 0x00000005},
	{SwitchId::NewWindow, L"n", 6, 0x00000100},
	{SwitchId::NamePart, L"name-part", 5, 0x0000001F},
	{SwitchId::NewWindow, L"new-window", 1, 0x00000100},
	{SwitchId::NoDb, L"no-db", 0, 0x00000010},
	{SwitchId::Ontop, L"ontop", 1, 0x00200000},
	{SwitchId::Path, L"p", 5, 0x00000006},
	{SwitchId::Parent, L"parent", 5, 0x0000001D},
	{SwitchId::ParentPath, L"parent-path", 5, 0x00000007},
	{SwitchId::Path, L"path", 5, 0x00000006},
	{SwitchId::PathInstance, L"path-instance", 4, 0x00000006},
	{SwitchId::QuickLaunchShortcut, L"quick-launch-shortcut", 2, 0x00000004},
	{SwitchId::Quit, L"quit", 0, 0x00000004},
	{SwitchId::ReadOnly, L"read-only", 0, 0x00001000},
	{SwitchId::Regex, L"regex", 1, 0x00001000},
	{SwitchId::Reindex, L"reindex", 0, 0x00010000},
	{SwitchId::Rename, L"rename", 4, 0x00000003},
	{SwitchId::RescanAll, L"rescan-all", 0, 0x08000000},
	{SwitchId::RunAsAdmin, L"run-as-admin", 3, 0x00400000},
	{SwitchId::RunOnSystemStartup, L"run-on-system-startup", 2, 0x00000040},
	{SwitchId::Search, L"s", 5, 0x00000002},
	{SwitchId::SaveInstallOptions, L"save-install-options", 5, 0x00000025},
	{SwitchId::Search, L"search", 5, 0x00000002},
	{SwitchId::SearchFileList, L"search-file-list", 5, 0x0000001E},
	{SwitchId::Select, L"select", 5, 0x00000020},
	{SwitchId::ServerShareLinks, L"server-share-links", 8, 0x00000001},
	{SwitchId::ServicePipeName, L"service-pipe-name", 5, 0x0000000E},
	{SwitchId::ServicePort, L"service-port", 5, 0x00000027},
	{SwitchId::Sort, L"sort", 5, 0x00000016},
	{SwitchId::SortAscending, L"sort-ascending", 11, 0x00000000},
	{SwitchId::SortDescending, L"sort-descending", 12, 0x00000000},
	{SwitchId::StartClientService, L"start-client-service", 10, 0x00000003},
	{SwitchId::StartMenuShortcuts, L"start-menu-shortcuts", 2, 0x00000002},
	{SwitchId::StartService, L"start-service", 7, 0x00000003},
	{SwitchId::Startup, L"startup", 0, 0x00000002},
	{SwitchId::StopClientService, L"stop-client-service", 10, 0x00000004},
	{SwitchId::StopService, L"stop-service", 7, 0x00000004},
	{SwitchId::Svc, L"svc", 0, 0x00002000},
	{SwitchId::SvcPipeName, L"svc-pipe-name", 5, 0x00000013},
	{SwitchId::SvcPort, L"svc-port", 5, 0x00000028},
	{SwitchId::SvcSecurityDescriptor, L"svc-security-descriptor", 5, 0x0000001B},
	{SwitchId::ThumbnailSize, L"thumbnail-size", 5, 0x00000019},
	{SwitchId::Thumbnails, L"thumbnails", 4, 0x00000002},
	{SwitchId::ToggleWindow, L"toggle-window", 0, 0x00800000},
	{SwitchId::Uninstall, L"uninstall", 5, 0x00000011},
	{SwitchId::UninstallClientService, L"uninstall-client-service", 10, 0x00000002},
	{SwitchId::UninstallService, L"uninstall-service", 7, 0x00000002},
	{SwitchId::UninstallUser, L"uninstall-user", 0, 0x00008000},
	{SwitchId::Update, L"update", 0, 0x00000040},
	{SwitchId::UpdateNotification, L"update-notification", 3, 0x00000080},
	{SwitchId::Url, L"url", 5, 0x00000003},
	{SwitchId::UrlProtocol, L"url-protocol", 2, 0x00000020},
	{SwitchId::Verbose, L"verbose", 1, 0x00040000},
	{SwitchId::VersionInstance, L"version-instance", 4, 0x00000007},
	{SwitchId::WholeWord, L"whole-word", 1, 0x00004000},
	{SwitchId::WholeWord, L"ww", 1, 0x00004000},
};

constexpr SwitchTableEntry kDoubleDashSwitchTable[] = {
	{SwitchId::SortDescending, L"-descending", 0, 0x00000001, SwitchPrefix::kNone},
	{SwitchId::SortAscending, L"-ascending", 0, 0x00000001, SwitchPrefix::kNone},
	{SwitchId::RunAsAdmin, L"-disable-run-as-admin", 3, 0x00400000, SwitchPrefix::kDisable},
	{SwitchId::RunAsAdmin, L"-enable-run-as-admin", 3, 0x00400000, SwitchPrefix::kEnable},
	{SwitchId::StopClientService, L"-stop-client-service", 10, 0x00000004, SwitchPrefix::kNone},
	{SwitchId::StartClientService, L"-start-client-service", 10, 0x00000003, SwitchPrefix::kNone},
	{SwitchId::UninstallClientService, L"-uninstall-client-service", 10, 0x00000002,
	 SwitchPrefix::kNone},
	{SwitchId::InstallClientService, L"-install-client-service", 10, 0x00000001,
	 SwitchPrefix::kNone},
	{SwitchId::StopService, L"-stop-service", 7, 0x00000004, SwitchPrefix::kNone},
	{SwitchId::StartService, L"-start-service", 7, 0x00000003, SwitchPrefix::kNone},
	{SwitchId::UninstallService, L"-uninstall-service", 7, 0x00000002, SwitchPrefix::kNone},
	{SwitchId::InstallService, L"-install-service", 7, 0x00000001, SwitchPrefix::kNone},
	{SwitchId::EfuAssociation, L"-uninstall-efu-association", 2, 0x00020000,
	 SwitchPrefix::kUninstall},
	{SwitchId::EfuAssociation, L"-install-efu-association", 2, 0x00020000, SwitchPrefix::kInstall},
	{SwitchId::UrlProtocol, L"-uninstall-url-protocol", 2, 0x00000020, SwitchPrefix::kUninstall},
	{SwitchId::UrlProtocol, L"-install-url-protocol", 2, 0x00000020, SwitchPrefix::kInstall},
	{SwitchId::DesktopShortcut, L"-uninstall-desktop-shortcut", 2, 0x00000008,
	 SwitchPrefix::kUninstall},
	{SwitchId::DesktopShortcut, L"-install-desktop-shortcut", 2, 0x00000008,
	 SwitchPrefix::kInstall},
	{SwitchId::StartMenuShortcuts, L"-uninstall-start-menu-shortcuts", 2, 0x00000002,
	 SwitchPrefix::kUninstall},
	{SwitchId::StartMenuShortcuts, L"-install-start-menu-shortcuts", 2, 0x00000002,
	 SwitchPrefix::kInstall},
	{SwitchId::FolderContextMenu, L"-uninstall-folder-context-menu", 2, 0x00000010,
	 SwitchPrefix::kUninstall},
	{SwitchId::FolderContextMenu, L"-install-folder-context-menu", 2, 0x00000010,
	 SwitchPrefix::kInstall},
	{SwitchId::RunOnSystemStartup, L"-uninstall-run-on-system-startup", 2, 0x00000040,
	 SwitchPrefix::kUninstall},
	{SwitchId::RunOnSystemStartup, L"-install-run-on-system-startup", 2, 0x00000040,
	 SwitchPrefix::kInstall},
	{SwitchId::AppData, L"-no-app-data", 2, 0x00080000, SwitchPrefix::kNo},
	{SwitchId::AppData, L"-app-data", 1, 0x00080000, SwitchPrefix::kNone},
};
constexpr size_t kDoubleDashSwitchTableSize =
	sizeof(kDoubleDashSwitchTable) / sizeof(kDoubleDashSwitchTable[0]);
static_assert(kDoubleDashSwitchTableSize == 26, "SETTINGS_AND_CLI 5.1 double-dash spelling must have 26 entries");

struct SwitchHelpEntry {
	const wchar_t* m_pName;
	const wchar_t* m_pHelp;
};
constexpr SwitchHelpEntry kDoubleDashHelp[] = {
	{L"-descending", L"(not listed separately in the section 5.2 help; category: other)"},
	{L"-ascending", L"(not listed separately in the section 5.2 help; category: other)"},
	{L"-disable-run-as-admin", L"Disable run as administrator."},
	{L"-enable-run-as-admin", L"Enable run as administrator."},
	{L"-stop-client-service", L"Stop the \"Everything\" client service."},
	{L"-start-client-service", L"Start the \"Everything\" client service."},
	{L"-uninstall-client-service", L"Uninstall the \"Everything\" client service."},
	{L"-install-client-service", L"Install the \"Everything\" client as a service."},
	{L"-stop-service", L"Stop the \"Everything\" service."},
	{L"-start-service", L"Start the \"Everything\" service."},
	{L"-uninstall-service", L"Uninstall the \"Everything\" service."},
	{L"-install-service", L"Install and start the \"Everything\" service."},
	{L"-uninstall-efu-association", L"Uninstall EFU file association."},
	{L"-install-efu-association", L"Install EFU file association."},
	{L"-uninstall-url-protocol", L"Uninstall URL Protocol."},
	{L"-install-url-protocol", L"Install URL Protocol."},
	{L"-uninstall-desktop-shortcut", L"Uninstall desktop shortcut."},
	{L"-install-desktop-shortcut", L"Install desktop shortcut."},
	{L"-uninstall-start-menu-shortcuts",
	 L"Uninstall \"Everything\" shortcuts from the Start menu."},
	{L"-install-start-menu-shortcuts", L"Install \"Everything\" shortcuts from the Start menu."},
	{L"-uninstall-folder-context-menu", L"Uninstall folder context menus."},
	{L"-install-folder-context-menu", L"Install folder context menus."},
	{L"-uninstall-run-on-system-startup", L"Remove \"Everything\" from the system startup."},
	{L"-install-run-on-system-startup", L"Install \"Everything\" from the system startup."},
	{L"-no-app-data", L"(not listed separately in the section 5.2 help; category: other)"},
	{L"-app-data", L"Store data in application data."},
};
constexpr size_t kDoubleDashHelpSize = sizeof(kDoubleDashHelp) / sizeof(kDoubleDashHelp[0]);
static_assert(kDoubleDashHelpSize == kDoubleDashSwitchTableSize, "double-dash switch help text must match each switch");

constexpr const wchar_t* kSecondInstanceFormatStrings[] = {
	L"------------",
	L"--app-data",
	L"--install-service",
	L"--enable-run-as-admin",
	L"--uninstall-efu-association",
	L"--install-efu-association",
	L"--uninstall-url-protocol",
	L"--install-url-protocol",
	L"--uninstall-service",
	L"--uninstall-folder-context-menu",
	L"--install-folder-context-menu",
	L"--disable-run-as-admin",
	L"--uninstall-desktop-shortcut",
	L"--install-desktop-shortcut",
	L"--uninstall-start-menu-shortcuts",
	L"--install-start-menu-shortcuts",
	L"--uninstall-run-on-system-startup",
	L"--install-run-on-system-startup",
	L"--no-app-data",
};
constexpr size_t kSecondInstanceFormatStringsSize =
	sizeof(kSecondInstanceFormatStrings) / sizeof(kSecondInstanceFormatStrings[0]);
static_assert(kSecondInstanceFormatStringsSize == 19, "5.1 hand-off format strings must have 18+1 entries");

constexpr size_t kSwitchTableSize = sizeof(kSwitchTable) / sizeof(kSwitchTable[0]);

constexpr SwitchTableEntry kCompatSwitchTable[] = {
	{SwitchId::NoElevate, L"no-elevate", 0, 0},
	{SwitchId::NoIpc, L"no-ipc", 0, 0},
	{SwitchId::DemoIndex, L"demo-index", 0, 0},
	{SwitchId::FolderIndex, L"folder-index", 5, 0},
};
constexpr size_t kCompatSwitchTableSize =
	sizeof(kCompatSwitchTable) / sizeof(kCompatSwitchTable[0]);

struct PrefixTableEntry {
	SwitchPrefix m_Prefix;
	const wchar_t* m_pText;
	unsigned char m_RequiredType;
};

constexpr PrefixTableEntry kPrefixes[] = {
	{SwitchPrefix::kNo, L"no-", 1},
	{SwitchPrefix::kInstall, L"install-", 2},
	{SwitchPrefix::kUninstall, L"uninstall-", 2},
	{SwitchPrefix::kEnable, L"enable-", 3},
	{SwitchPrefix::kDisable, L"disable-", 3},
};

bool NameMatches(const wchar_t* lpcwszTableName, wstring_view wstrViewName)
{
	size_t j = 0;
	for (;;) {
		if (*lpcwszTableName == 0) {
			return j == wstrViewName.size();
		}
		if (j >= wstrViewName.size()) {
			return false;
		}
		if (*lpcwszTableName == wstrViewName[j]) {
			++lpcwszTableName;
			++j;
			continue;
		}
		if (*lpcwszTableName == L'-') {
			++lpcwszTableName;
			continue;
		}
		return false;
	}
}

template <size_t N>
const SwitchTableEntry* FindInTable(const SwitchTableEntry (&refTable)[N],
									wstring_view wstrViewName)
{
	for (size_t i = 0; i < N; ++i) {
		if (NameMatches(refTable[i].m_pName, wstrViewName)) {
			return &refTable[i];
		}
	}
	return nullptr;
}

const SwitchTableEntry* FindExact(wstring_view wstrViewName)
{
	return FindInTable(kSwitchTable, wstrViewName);
}

const SwitchTableEntry* FindCompatExact(wstring_view wstrViewName)
{
	return FindInTable(kCompatSwitchTable, wstrViewName);
}

bool MatchPrefix(wstring_view wstrViewName, wstring_view wstrViewPrefix, size_t* pConsumed)
{
	size_t nNi = 0;
	size_t nPi = 0;
	while (nPi < wstrViewPrefix.size()) {
		if (nNi >= wstrViewName.size()) {
			return false;
		}
		const wchar_t tagPc = wstrViewPrefix[nPi];
		const wchar_t tagNc = wstrViewName[nNi];
		if (tagPc == tagNc) {
			++nPi;
			++nNi;
			continue;
		}
		if (tagPc == L'-') {
			++nPi;
			continue;
		}
		return false;
	}
	if (pConsumed) {
		*pConsumed = nNi;
	}
	return true;
}

bool TypeConsumesOneArg(unsigned char nType, uint32_t ulData)
{
	if (nType == 5) {
		return true;
	}
	(void)ulData;
	return false;
}

size_t TypeCollectsAllArgs(unsigned char nType, uint32_t ulData)
{
	if (nType == 9) {
		return 1;
	}
	if (nType == 4 && (ulData == 3 || ulData == 4 || ulData == 5)) {
		return 1;
	}
	return 0;
}

wstring UrlEncode(wstring_view wstrViewIn)
{
	const std::string strBytes = WideToAnsiPrefix(wstrViewIn);
	static const wchar_t wszAryKHex[] = L"0123456789ABCDEF";
	wstring wstrOut;
	wstrOut.reserve(strBytes.size() * 3);
	for (size_t i = 0; i < strBytes.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(strBytes[i]);
		const bool bAlnum =
			(c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
		bool bSafe = bAlnum || c >= 0x80;
		if (!bSafe) {
			switch (c) {
			case '!':
			case '\'':
			case '(':
			case ')':
			case '*':
			case '-':
			case '.':
			case '_':
			case '~':
				bSafe = true;
				break;
			default:
				break;
			}
		}
		if (bSafe) {
			wstrOut.push_back(static_cast<wchar_t>(c));
		} else {
			wstrOut.push_back(L'%');
			wstrOut.push_back(wszAryKHex[c >> 4]);
			wstrOut.push_back(wszAryKHex[c & 0x0F]);
		}
	}
	return wstrOut;
}

wstring DecodeEsUrlText(wstring_view wstrViewText)
{
	wstring_view wstrViewRest = wstrViewText;
	bool bEsMode = false;
	if (wstrViewRest.size() >= 5
		&& (wstrViewRest[0] == L'E'
		|| wstrViewRest[0] == L'e')
		&& (wstrViewRest[1] == L'S'
		|| wstrViewRest[1] == L's')
		&& wstrViewRest[2] == L':'
		&& wstrViewRest[3] == L'/'
		&& wstrViewRest[4] == L'/')
	{
		wstrViewRest.remove_prefix(5);
		bEsMode = true;
	}
	std::string strBytes;
	strBytes.reserve(wstrViewRest.size());
	bool bSlashSpecial = bEsMode;
	for (size_t i = 0; i < wstrViewRest.size(); ++i) {
		const wchar_t c = wstrViewRest[i];
		if (bSlashSpecial && c == L'/') {
			bSlashSpecial = false;
			if (i + 1 >= wstrViewRest.size()) {
				continue;
			}
			const wchar_t n = wstrViewRest[i + 1];
			if (n == L'#' || n == L'?') {
				continue;
			}
		}
		if (c == L'%' && i + 2 < wstrViewRest.size()) {
			const int nHi =
				((wstrViewRest[i + 1] >= L'0' && wstrViewRest[i + 1] <= L'9')
					 ? wstrViewRest[i + 1] - L'0'
					 : ((wstrViewRest[i + 1] >= L'a' && wstrViewRest[i + 1] <= L'f')
							? wstrViewRest[i + 1] - L'a' + 10
							: ((wstrViewRest[i + 1] >= L'A' && wstrViewRest[i + 1] <= L'F')
								   ? wstrViewRest[i + 1] - L'A' + 10
								   : -1)));
			const int nLo =
				((wstrViewRest[i + 2] >= L'0' && wstrViewRest[i + 2] <= L'9')
					 ? wstrViewRest[i + 2] - L'0'
					 : ((wstrViewRest[i + 2] >= L'a' && wstrViewRest[i + 2] <= L'f')
							? wstrViewRest[i + 2] - L'a' + 10
							: ((wstrViewRest[i + 2] >= L'A' && wstrViewRest[i + 2] <= L'F')
								   ? wstrViewRest[i + 2] - L'A' + 10
								   : -1)));
			if (nHi >= 0 && nLo >= 0) {
				strBytes.push_back(static_cast<char>(nHi * 16 + nLo));
				i += 2;
				continue;
			}
		}
		AppendWideBytewise(&strBytes, c);
	}
	return AnsiToWide(strBytes);
}

}

wstring NormalizeSwitchName(wstring_view wstrViewRaw)
{
	size_t i = 0;
	if (!wstrViewRaw.empty() && (wstrViewRaw[0] == L'-' || wstrViewRaw[0] == L'/')) {
		++i;
		if (i < wstrViewRaw.size() && wstrViewRaw[i] == L'-') {
			++i;
		}
	}
	wstring wstrOut;
	wstrOut.reserve(wstrViewRaw.size() - i);
	for (; i < wstrViewRaw.size(); ++i) {
		wstrOut.push_back(wstrViewRaw[i] == L'_' ? L'-' : wstrViewRaw[i]);
	}
	return wstrOut;
}

bool CommandLine::SplitArgs(wstring_view wstrViewCmdLine, vector<wstring>* pOut)
{
	if (!pOut) {
		return false;
	}
	pOut->clear();
	wstring wstrCurrent;
	bool bInQuotes = false;
	bool bHaveToken = false;
	for (size_t i = 0; i < wstrViewCmdLine.size(); ++i) {
		const wchar_t c = wstrViewCmdLine[i];
		if (!bInQuotes && (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n')) {
			if (bHaveToken) {
				pOut->push_back(wstrCurrent);
				wstrCurrent.clear();
				bHaveToken = false;
			}
			continue;
		}
		if (c == L'"') {
			if (i + 2 < wstrViewCmdLine.size()
				&& wstrViewCmdLine[i + 1] == L'"'
				&& wstrViewCmdLine[i + 2] == L'"')
			{
				wstrCurrent.push_back(L'"');
				bHaveToken = true;
				i += 2;
				continue;
			}
			bInQuotes = !bInQuotes;
			bHaveToken = true;
			continue;
		}
		wstrCurrent.push_back(c);
		bHaveToken = true;
	}
	if (bHaveToken) {
		pOut->push_back(wstrCurrent);
	}
	return true;
}

CommandLine CommandLine::Parse(wstring_view wstrViewCmdLine)
{
	CommandLine tagResult;
	vector<wstring> wstrTokens;
	SplitArgs(wstrViewCmdLine, &wstrTokens);

	size_t i = 0;
	bool bStopped = false;
	while (i < wstrTokens.size() && !bStopped) {
		const wstring wstrToken = wstrTokens[i];

		if (wstrToken.empty()) {
			++i;
			continue;
		}
		const wchar_t tagFirst = wstrToken[0];
		if (tagFirst != L'-' && tagFirst != L'/') {
			tagResult.m_vecFiles.push_back(wstrToken);
			++i;
			continue;
		}

		const wstring wstrNormalized = NormalizeSwitchName(wstrToken);

		const SwitchTableEntry* pEntry = nullptr;
		SwitchPrefix tagPrefix = SwitchPrefix::kNone;
		if (wstrToken.size() > 2 && wstrToken[0] == L'-' && wstrToken[1] == L'-') {
			pEntry = FindInTable(kDoubleDashSwitchTable, wstring_view(wstrToken).substr(1));
			if (pEntry) {
				tagPrefix = pEntry->m_Prefix;
			}
		}
		if (!pEntry) {
			pEntry = FindExact(wstrNormalized);
		}
		bool bCompatSwitch = false;
		if (!pEntry) {

			pEntry = FindCompatExact(wstrNormalized);
			bCompatSwitch = (pEntry != nullptr);
		}

		if (pEntry
			&& !bCompatSwitch
			&& pEntry->m_Prefix == SwitchPrefix::kNone
			&& (pEntry->m_Type == 2
			|| pEntry->m_Type == 3))
		{
			pEntry = nullptr;
		}
		if (!pEntry) {
			for (const PrefixTableEntry& refP : kPrefixes) {
				size_t nConsumed = 0;
				if (!MatchPrefix(wstrNormalized, refP.m_pText, &nConsumed)) {
					continue;
				}
				const SwitchTableEntry* pBase =
					FindExact(wstring_view(wstrNormalized).substr(nConsumed));
				if (pBase && pBase->m_Type == refP.m_RequiredType) {
					pEntry = pBase;
					tagPrefix = refP.m_Prefix;
					break;
				}
			}
		}

		if (!pEntry) {

			EV_LOG_INFO(L"unknown command line switch %s ", wstrToken.c_str());
			tagResult.m_vecUnknown.push_back(wstrToken);
			tagResult.m_vecErrors.push_back(
				Format(L"unknown command line switch %s ", wstrToken.c_str()));
			tagResult.m_bError = true;
			break;
		}

		++i;
		CommandLineArg tagArg;
		tagArg.id = pEntry->m_Id;
		tagArg.prefix = tagPrefix;
		tagArg.original = wstrToken;

		if (pEntry->m_Type == 13) {
			static const wchar_t* wszAryKUsnErrors[3] = {L"expected volume ", L"expected max-size ",
														 L"expected allocation-delta "};
			for (int k = 0; k < 3; ++k) {
				if (i >= wstrTokens.size()) {
					EV_LOG_INFO(L"%s", wszAryKUsnErrors[k]);
					tagResult.m_vecErrors.push_back(wszAryKUsnErrors[k]);
					tagResult.m_bError = true;
					bStopped = true;
					break;
				}
				CommandLineArg tagUsn = tagArg;
				tagUsn.value = wstrTokens[i++];
				tagResult.m_vecArgs.push_back(std::move(tagUsn));
			}
			continue;
		}

		if (TypeCollectsAllArgs(pEntry->m_Type, pEntry->m_ulData)) {
			while (i < wstrTokens.size()) {
				CommandLineArg tagCollected = tagArg;
				tagCollected.value = wstrTokens[i++];
				tagResult.m_vecArgs.push_back(std::move(tagCollected));
			}
			continue;
		}

		const bool bTakesArg = TypeConsumesOneArg(pEntry->m_Type, pEntry->m_ulData);
		const bool bOptionalArg = (pEntry->m_Type == 5 && pEntry->m_ulData == 0x11);
		if (bTakesArg) {
			if (i < wstrTokens.size()) {
				tagArg.value = wstrTokens[i++];
			} else if (!bOptionalArg) {

				EV_LOG_INFO(L"expected argument for switch ");
				tagResult.m_vecErrors.push_back(L"expected argument for switch ");
				tagResult.m_bError = true;
				break;
			}
		}

		if (pEntry->m_Id == SwitchId::Url) {
			tagArg.value = DecodeEsUrlText(tagArg.value);
			tagResult.m_vecArgs.push_back(tagArg);
			CommandLineArg tagSearchArg = tagArg;
			tagSearchArg.id = SwitchId::Search;
			tagResult.m_vecArgs.push_back(std::move(tagSearchArg));
			continue;
		}

		tagResult.m_vecArgs.push_back(std::move(tagArg));
	}
	return tagResult;
}

bool CommandLine::Has(SwitchId tagId, SwitchPrefix tagPrefix) const
{
	for (const CommandLineArg& refA : m_vecArgs) {
		if (refA.id == tagId && refA.prefix == tagPrefix) {
			return true;
		}
	}
	return false;
}

wstring CommandLine::Value(SwitchId tagId) const
{
	for (auto tagIt = m_vecArgs.rbegin(); tagIt != m_vecArgs.rend(); ++tagIt) {
		if (tagIt->id == tagId) {
			return tagIt->value;
		}
	}
	return {};
}

bool ParseEsUrl(wstring_view wstrViewUrl, EsUrl* pOut)
{
	if (!pOut) {
		return false;
	}
	*pOut = EsUrl();
	pOut->search = DecodeEsUrlText(wstrViewUrl);
	return true;
}

wstring BuildEsUrl(const EsUrl& refUrl)
{
	wstring wstrOut = L"?search=";
	wstrOut.append(UrlEncode(refUrl.search));

	const wstring wstrSort = ToLower(wstring(refUrl.sort));
	int nSortId = 0;
	if (wstrSort == L"path") {
		nSortId = 1;
	} else if (wstrSort == L"size") {
		nSortId = 2;
	} else if (wstrSort == L"date_modified"
		|| wstrSort == L"date modified"
		|| wstrSort == L"datemodified")
	{
		nSortId = 3;
	}
	if (nSortId != 0 || refUrl.has_sort) {
		const wchar_t* lpcwszName = L"name";
		if (nSortId == 1) {
			lpcwszName = L"path";
		} else if (nSortId == 2) {
			lpcwszName = L"size";
		} else if (nSortId == 3) {
			lpcwszName = L"date_modified";
		}
		wstrOut.append(L"&sort=").append(lpcwszName);
		wstrOut.append(L"&ascending=").append(refUrl.ascending ? L"1" : L"0");
	}
	if (refUrl.offset != 0) {
		wstrOut.append(L"&offset=")
			.append(Format(L"%llu",
						   static_cast<unsigned long long>(static_cast<uint32_t>(refUrl.offset))));
	}

	if (refUrl.max_results != 0 && refUrl.max_results != 32) {
		wstrOut.append(L"&count=")
			.append(Format(L"%llu", static_cast<unsigned long long>(
										static_cast<uint32_t>(refUrl.max_results))));
	}
	if (refUrl.match_case) {
		wstrOut.append(L"&case=1");
	}
	if (refUrl.match_whole_word) {
		wstrOut.append(L"&wholeword=1");
	}
	if (refUrl.match_path) {
		wstrOut.append(L"&path=1");
	}
	if (refUrl.regex) {
		wstrOut.append(L"&regex=1");
	}
	if (refUrl.match_diacritics) {
		wstrOut.append(L"&diacritics=1");
	}
	return wstrOut;
}

constexpr const wchar_t* kSortColumnNames[] = {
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
constexpr int kSortColumnCount =
	static_cast<int>(sizeof(kSortColumnNames) / sizeof(kSortColumnNames[0]));

wstring NormalizeSortName(wstring_view wstrViewName)
{

	return wstring(wstrViewName);
}

int SortNameToType(wstring_view wstrViewName, bool bAscending)
{
	(void)bAscending;
	for (int i = 0; i < kSortColumnCount; ++i) {
		if (IEquals(wstrViewName, kSortColumnNames[i])) {
			return i;
		}
	}
	return -1;
}

wstring SortTypeToName(int nSortType)
{
	static const wchar_t* const wszAryKNames[22] = {
		L"NAME_ASCENDING",
		L"NAME_DESCENDING",
		L"PATH_ASCENDING",
		L"PATH_DESCENDING",
		L"SIZE_ASCENDING",
		L"SIZE_DESCENDING",
		L"EXTENSION_ASCENDING",
		L"EXTENSION_DESCENDING",
		L"NAME_ASCENDING",
		L"NAME_ASCENDING",
		L"DATE_CREATED_ASCENDING",
		L"DATE_CREATED_DESCENDING",
		L"DATE_MODIFIED_ASCENDING",
		L"DATE_MODIFIED_DESCENDING",
		L"ATTRIBUTES_ASCENDING",
		L"ATTRIBUTES_DESCENDING",
		L"FILE_LIST_FILENAME_ASCENDING",
		L"FILE_LIST_FILENAME_DESCENDING",
		L"NAME_ASCENDING",
		L"NAME_ASCENDING",
		L"DATE_RECENTLY_CHANGED_ASCENDING",
		L"DATE_RECENTLY_CHANGED_DESCENDING",
	};
	if (nSortType < 0 || nSortType > 21) {
		return L"NAME_ASCENDING";
	}
	return wszAryKNames[nSortType];
}

namespace {
const wchar_t kHelpText[] =
	L"\r\n"
	L"Everything.exe [filename] [-options]\r\n"
	L"\r\n"
	L"filename\tOpen the specified file list.\r\n"
	L"\r\n"
	L"-?\tShow this help.\r\n"
	L"-admin\tRun \"Everything\" as Administrator.\r\n"
	L"-admin-server-share-links\tUse \\\\Server\\C$ links for ETP connections.\r\n"
	L"-app-data\tStore data in application data.\r\n"
	L"-bookmark <name>\tOpen a bookmark.\r\n"
	L"-case\tEnable case matching.\r\n"
	L"-choose-language\tShow the language selection page.\r\n"
	L"-choose-volumes\tDo not automatically index volumes.\r\n"
	L"-close\tClose the current search window.\r\n"
	L"-config <filename>\tThe filename of the ini file.\r\n"
	L"-connect <user:pass@host:port>\tConnect to an ETP server.\r\n"
	L"-console\tShow the debugging console.\r\n"
	L"-copyto <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n"
	L"-create-file-list <filename> <path>\tCreate a file list of a path.\r\n"
	L"-create-file-list-exclude-files <list>\texclude the semicolon delimited wildcard filter for files.\r\n"
	L"-create-file-list-exclude-folders <list>\texclude the semicolon delimited wildcard filter for folders.\r\n"
	L"-create-file-list-include-only-files <list>\tinclude only the semicolon delimited wildcard filter for files.\r\n"
	L"-create-usn-journal <volume> <max-size-bytes> <allocation-delta-bytes>\r\n"
	L"-db <filename>\tThe filename of the database.\r\n"
	L"-debug\tShow the debugging console.\r\n"
	L"-debug-log\tLog debugging information to disk\r\n"
	L"-delete-usn-journal <volume>\tDelete a USN Journal.\r\n"
	L"-details\tShow results in detail view.\r\n"
	L"-diacritics\tEnable diacritics matching.\r\n"
	L"-disable-run-as-admin\tDisable run as administrator.\r\n"
	L"-disable-update-notification\tDisable update notification on startup.\r\n"
	L"-drive-links\tUse C: links for ETP connections.\r\n"
	L"-edit <filename>\tOpen a file list with the file list editor.\r\n"
	L"-enable-run-as-admin\tEnable run as administrator.\r\n"
	L"-enable-update-notification\tEnable update notification on startup.\r\n"
	L"-exit\tExit \"Everything\".\r\n"
	L"-first-instance\tOnly run if this is the first instance of \"Everything\".\r\n"
	L"-filelist <filename>\tOpen a file list.\r\n"
	L"-filename <filename>\tSearch for a file or folder by filename.\r\n"
	L"-filter <name>\tSelect a search filter.\r\n"
	L"-focus-bottom-result\tFocus the bottom result.\r\n"
	L"-focus-last-run-result\tFocus the last run result.\r\n"
	L"-focus-most-run-result\tFocus the most run result.\r\n"
	L"-focus-results\tFocus the result list.\r\n"
	L"-focus-top-result\tFocus the top result.\r\n"
	L"-ftp-links\tUse ftp://host/C: links for ETP connections.\r\n"
	L"-fullscreen\tShow the search window fullscreen.\r\n"
	L"-h\tShow this help.\r\n"
	L"-help\tShow this help.\r\n"
	L"-home\tOpen the home search.\r\n"
	L"-install <location>\tInstall \"Everything\" to a new location.\r\n"
	L"-install-client-service\tInstall the \"Everything\" client as a service.\r\n"
	L"-install-config <filename>\tInstall the specified ini file.\r\n"
	L"-install-desktop-shortcut\tInstall desktop shortcut.\r\n"
	L"-install-efu-association\tInstall EFU file association.\r\n"
	L"-install-folder-context-menu\tInstall folder context menus.\r\n"
	L"-install-quick-launch-shortcut\tInstall Quick Launch shortcut.\r\n"
	L"-install-run-on-system-startup\tInstall \"Everything\" from the system startup.\r\n"
	L"-install-service\tInstall and start the \"Everything\" service.\r\n"
	L"-install-service-pipe-name <name>\tUse the specified name for the \"Everything\" service pipe name.\r\n"
	L"-install-service-security-descriptor\tSpecify the pipe security descriptor.\r\n"
	L"-install-start-menu-shortcuts\tInstall \"Everything\" shortcuts from the Start menu.\r\n"
	L"-install-url-protocol\tInstall URL Protocol.\r\n"
	L"-instance <name>\tThe name of the \"Everything\" instance.\r\n"
	L"-l\tLoad the local database.\r\n"
	L"-language <langID>\tSet the language to the specified language ID.\r\n"
	L"-load-delay <milliseconds>\tThe delay in milliseconds before loading the database.\r\n"
	L"-local\tLoad the local database.\r\n"
	L"-matchpath\tEnable full path matching.\r\n"
	L"-maximized\tMaximize the search window.\r\n"
	L"-minimized\tMinimize the search window.\r\n"
	L"-moveto <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n"
	L"-name-part <filename>\tSearch for the name part of a filename.\r\n"
	L"-newwindow\tCreate a new search window.\r\n"
	L"-noapp-data\tStore data in executable location.\r\n"
	L"-nocase\tDisable case matching.\r\n"
	L"-nodb\tDo not save to or load from the \"Everything\" database file.\r\n"
	L"-nodiacritics\tDisable diacritics matching.\r\n"
	L"-nofullscreen\tShow the search window in a window.\r\n"
	L"-nomatchpath\tDisable full path matching.\r\n"
	L"-nomaximized\tUnmaximize the search window.\r\n"
	L"-nominimized\tUnminimize the search window.\r\n"
	L"-nonewwindow\tShow an existing search window.\r\n"
	L"-noontop\tDisable always on top.\r\n"
	L"-noregex\tDisable Regex.\r\n"
	L"-noverbose\tDisplay only basic debug messages.\r\n"
	L"-nowholeword\tDisable match whole word.\r\n"
	L"-noww\tDisable match whole word.\r\n"
	L"-ontop\tEnable always on top.\r\n"
	L"-p <path>\tSearch for a path.\r\n"
	L"-parent <path>\tSearch for files and folders in the specified folder.\r\n"
	L"-parentpath <path>\tSearch for the parent of a path.\r\n"
	L"-path <path>\tSearch for a path.\r\n"
	L"-quit\tExit \"Everything\".\r\n"
	L"-read-only\tLoads the database in read-only mode.\r\n"
	L"-regex\tEnable Regex.\r\n"
	L"-reindex\tForce database rebuild.\r\n"
	L"-rename <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n"
	L"-rescan-all\tRescan all folder indexes.\r\n"
	L"-s <text>\tSet the search.\r\n"
	L"-search <text>\tSet the search.\r\n"
	L"-search-file-list <filename>\tSearch the specified text file for a list of file names.\r\n"
	L"-select <filename>\tFocus and select the specified result.\r\n"
	L"-server-share-links\tUse \\\\Server\\C: links for ETP connections.\r\n"
	L"-service-pipe-name <name>\tconnect to the service pipe with the specified name.\r\n"
	L"-sort <name>\tSet the sort to the specified name.\r\n"
	L"-sort-ascending\tSort ascending.\r\n"
	L"-sort-descending\tSort descending.\r\n"
	L"-start-client-service\tStart the \"Everything\" client service.\r\n"
	L"-start-service\tStart the \"Everything\" service.\r\n"
	L"-startup\tRun \"Everything\" in the background.\r\n"
	L"-stop-client-service\tStop the \"Everything\" client service.\r\n"
	L"-stop-service\tStop the \"Everything\" service.\r\n"
	L"-svc\tRun \"Everything\" as a service.\r\n"
	L"-svc-pipe-name <name>\tHost the pipe server with the specified name.\r\n"
	L"-svc-security-descriptor <sd>\tHost the pipe server with the security descriptor.\r\n"
	L"-thumbnail-size <size>\tSpecify the size of thumbnails in pixels.\r\n"
	L"-thumbnails\tShow results in thumbnail view.\r\n"
	L"-toggle-window\tHides the current foreground search window or shows the search window.\r\n"
	L"-uninstall [path]\tUninstall \"Everything\" from the specified path.\r\n"
	L"-uninstall-client-service\tUninstall the \"Everything\" client service.\r\n"
	L"-uninstall-desktop-shortcut\tUninstall desktop shortcut.\r\n"
	L"-uninstall-efu-association\tUninstall EFU file association.\r\n"
	L"-uninstall-folder-context-menu\tUninstall folder context menus.\r\n"
	L"-uninstall-quick-launch-shortcut\tUninstall Quick Launch shortcut.\r\n"
	L"-uninstall-run-on-system-startup\tRemove \"Everything\" from the system startup.\r\n"
	L"-uninstall-service\tUninstall the \"Everything\" service.\r\n"
	L"-uninstall-start-menu-shortcuts\tUninstall \"Everything\" shortcuts from the Start menu.\r\n"
	L"-uninstall-url-protocol\tUninstall URL Protocol.\r\n"
	L"-uninstall-user\tUninstall user files.\r\n"
	L"-update\tSave the database to disk.\r\n"
	L"-url <[es:]search>\tSet the search from an ES: URL.\r\n"
	L"-verbose\tDisplay all debug messages.\r\n"
	L"-wholeword\tEnable match whole word.\r\n"
	L"-ww\tEnable match whole word.";
}

const wchar_t* CommandLineHelpText()
{
	return kHelpText;
}
size_t CommandLineHelpEntryCount()
{
	size_t n = 0;
	for (const wchar_t* p = kHelpText; *p; ++p) {
		if (*p == L'\t') {
			++n;
		}
	}
	return n;
}

}
