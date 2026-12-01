#pragma once
#ifndef CMDLINE_H9C12B8CE210C388DD5F9F9E037F28AC4
#define CMDLINE_H9C12B8CE210C388DD5F9F9E037F28AC4

#include "ev/common.h"

#include <cstdint>
#include <utility>

namespace ev::core {

#define EV_SWITCHES(X)                                                                             \
	X(Admin, "admin", false)                                                                       \
	X(AdminServerShareLinks, "admin-server-share-links", false)                                    \
	X(AppData, "app-data", false)                                                                  \
	X(Bookmark, "bookmark", true)                                                                  \
	X(Case, "case", false)                                                                         \
	X(ChooseLanguage, "choose-language", false)                                                    \
	X(ChooseVolumes, "choose-volumes", false)                                                      \
	X(ClientSvc, "client-svc", false)                                                              \
	X(Close, "close", false)                                                                       \
	X(Config, "config", true)                                                                      \
	X(Connect, "connect", true)                                                                    \
	X(Console, "console", false)                                                                   \
	X(CopyTo, "copyto", true)                                                                      \
	X(CreateFileList, "create-file-list", false)                                                   \
	X(CreateFileListExcludeFiles, "create-file-list-exclude-files", true)                          \
	X(CreateFileListExcludeFolders, "create-file-list-exclude-folders", true)                      \
	X(CreateFileListIncludeOnlyFiles, "create-file-list-include-only-files", true)                 \
	X(CreateUsnJournal, "create-usn-journal", false)                                               \
	X(Debug, "debug", false)                                                                       \
	X(DebugLog, "debug-log", false)                                                                \
	X(DeleteUsnJournal, "delete-usn-journal", false)                                               \
	X(DesktopShortcut, "desktop-shortcut", false)                                                  \
	X(Details, "details", false)                                                                   \
	X(Diacritics, "diacritics", false)                                                             \
	X(DisableRunAsAdmin, "disable-run-as-admin", false)                                            \
	X(DisableUpdateNotification, "disable-update-notification", false)                             \
	X(DriveLinks, "drive-links", false)                                                            \
	X(Edit, "edit", false)                                                                         \
	X(EfuAssociation, "efu-association", false)                                                    \
	X(EnableRunAsAdmin, "enable-run-as-admin", false)                                              \
	X(EnableUpdateNotification, "enable-update-notification", false)                               \
	X(Exit, "exit", false)                                                                         \
	X(FileList, "file-list", true)                                                                 \
	X(Filename, "filename", true)                                                                  \
	X(Filter, "filter", true)                                                                      \
	X(FirstInstance, "first-instance", false)                                                      \
	X(FocusBottomResult, "focus-bottom-result", false)                                             \
	X(FocusLastRunResult, "focus-last-run-result", false)                                          \
	X(FocusMostRunResult, "focus-most-run-result", false)                                          \
	X(FocusResults, "focus-results", false)                                                        \
	X(FocusTopResult, "focus-top-result", false)                                                   \
	X(FolderContextMenu, "folder-context-menu", false)                                             \
	X(FtpLinks, "ftp-links", false)                                                                \
	X(Fullscreen, "fullscreen", false)                                                             \
	X(Help, "help", false)                                                                         \
	X(Home, "home", false)                                                                         \
	X(Install, "install", true)                                                                    \
	X(InstallClientService, "install-client-service", false)                                       \
	X(InstallConfig, "install-config", true)                                                       \
	X(InstallEfuAssociation, "install-efu-association", false)                                     \
	X(InstallFolderContextMenu, "install-folder-context-menu", false)                              \
	X(InstallLanguage, "install-language", true)                                                   \
	X(InstallOptions, "install-options", true)                                                     \
	X(InstallQuickLaunchShortcut, "install-quick-launch-shortcut", false)                          \
	X(InstallRunOnSystemStartup, "install-run-on-system-startup", false)                           \
	X(InstallService, "install-service", false)                                                    \
	X(InstallServicePipeName, "install-service-pipe-name", true)                                   \
	X(InstallServicePort, "install-service-port", true)                                            \
	X(InstallServiceSecurityDescriptor, "install-service-security-descriptor", true)               \
	X(InstallStartMenuShortcuts, "install-start-menu-shortcuts", false)                            \
	X(InstallUrlProtocol, "install-url-protocol", false)                                           \
	X(Instance, "instance", true)                                                                  \
	X(IsRunAs, "is-run-as", true)                                                                  \
	X(Language, "language", true)                                                                  \
	X(LinkType, "link-type", true)                                                                 \
	X(LoadDelay, "load-delay", true)                                                               \
	X(Local, "local", false)                                                                       \
	X(MatchPath, "match-path", false)                                                              \
	X(Maximized, "maximized", false)                                                               \
	X(Minimized, "minimized", false)                                                               \
	X(MonitorPause, "monitor-pause", false)                                                        \
	X(MonitorResume, "monitor-resume", false)                                                      \
	X(MoveTo, "moveto", true)                                                                      \
	X(NamePart, "name-part", true)                                                                 \
	X(NewWindow, "new-window", false)                                                              \
	X(NoDb, "no-db", false)                                                                        \
	X(Ontop, "ontop", false)                                                                       \
	X(Parent, "parent", true)                                                                      \
	X(ParentPath, "parent-path", true)                                                             \
	X(Path, "path", true)                                                                          \
	X(PathInstance, "path-instance", true)                                                         \
	X(Quit, "quit", false)                                                                         \
	X(QuickLaunchShortcut, "quick-launch-shortcut", false)                                         \
	X(ReadOnly, "read-only", false)                                                                \
	X(Regex, "regex", false)                                                                       \
	X(Reindex, "reindex", false)                                                                   \
	X(Rename, "rename", true)                                                                      \
	X(RescanAll, "rescan-all", false)                                                              \
	X(RunAsAdmin, "run-as-admin", false)                                                           \
	X(RunOnSystemStartup, "run-on-system-startup", false)                                          \
	X(SaveInstallOptions, "save-install-options", true)                                            \
	X(Search, "search", true)                                                                      \
	X(SearchFileList, "search-file-list", true)                                                    \
	X(Select, "select", true)                                                                      \
	X(ServerShareLinks, "server-share-links", false)                                               \
	X(ServicePipeName, "service-pipe-name", true)                                                  \
	X(ServicePort, "service-port", true)                                                           \
	X(Sort, "sort", true)                                                                          \
	X(SortAscending, "sort-ascending", false)                                                      \
	X(SortDescending, "sort-descending", false)                                                    \
	X(StartClientService, "start-client-service", false)                                           \
	X(StartMenuShortcuts, "start-menu-shortcuts", false)                                           \
	X(StartService, "start-service", false)                                                        \
	X(Startup, "startup", false)                                                                   \
	X(StopClientService, "stop-client-service", false)                                             \
	X(StopService, "stop-service", false)                                                          \
	X(Svc, "svc", false)                                                                           \
	X(SvcPipeName, "svc-pipe-name", true)                                                          \
	X(SvcPort, "svc-port", true)                                                                   \
	X(SvcSecurityDescriptor, "svc-security-descriptor", true)                                      \
	X(ThumbnailSize, "thumbnail-size", true)                                                       \
	X(Thumbnails, "thumbnails", false)                                                             \
	X(ToggleWindow, "toggle-window", false)                                                        \
	X(Uninstall, "uninstall", true)                                                                \
	X(UninstallClientService, "uninstall-client-service", false)                                   \
	X(UninstallDesktopShortcut, "uninstall-desktop-shortcut", false)                               \
	X(UninstallEfuAssociation, "uninstall-efu-association", false)                                 \
	X(UninstallFolderContextMenu, "uninstall-folder-context-menu", false)                          \
	X(UninstallQuickLaunchShortcut, "uninstall-quick-launch-shortcut", false)                      \
	X(UninstallRunOnSystemStartup, "uninstall-run-on-system-startup", false)                       \
	X(UninstallService, "uninstall-service", false)                                                \
	X(UninstallStartMenuShortcuts, "uninstall-start-menu-shortcuts", false)                        \
	X(UninstallUrlProtocol, "uninstall-url-protocol", false)                                       \
	X(UninstallUser, "uninstall-user", false)                                                      \
	X(Update, "update", false)                                                                     \
	X(UpdateNotification, "update-notification", false)                                            \
	X(Url, "url", true)                                                                            \
	X(UrlProtocol, "url-protocol", false)                                                          \
	X(Verbose, "verbose", false)                                                                   \
	X(VersionInstance, "version-instance", true)                                                   \
	X(WholeWord, "whole-word", false)

// clang-format off
// The X-macro expansion below must keep its enumerator indentation.
enum class SwitchId : uint16_t {
#define EV_SW_ENUM(id, name, arg) id,
	EV_SWITCHES(EV_SW_ENUM)

	CreateService,
	MaxResults,
	Offset,
	Csv,
	Txt,
	Efu,

	Db,
	AllUsersDesktopShortcut,
	AllUsersStartMenuShortcuts,

	NoElevate,
	NoIpc,
	DemoIndex,
	FolderIndex,
	Count
#undef EV_SW_ENUM
};
// clang-format on

wstring NormalizeSwitchName(wstring_view raw);

enum class SwitchPrefix { kNone = 0, kNo, kInstall, kUninstall, kEnable, kDisable };

struct CommandLineArg {
	SwitchId id = SwitchId::Count;
	SwitchPrefix prefix = SwitchPrefix::kNone;
	wstring value;
	wstring original;
};

class CommandLine {
	public:
	static CommandLine Parse(wstring_view cmd_line);

	const vector<CommandLineArg>& Args() const { return m_vecArgs; }

	const vector<wstring>& Files() const { return m_vecFiles; }

	const vector<wstring>& UnknownSwitches() const { return m_vecUnknown; }

	const vector<wstring>& Errors() const { return m_vecErrors; }

	bool HasError() const { return m_bError; }

	bool Has(SwitchId id, SwitchPrefix prefix = SwitchPrefix::kNone) const;

	wstring Value(SwitchId id) const;
	int IntValue(SwitchId id, int def) const;

	static bool SplitArgs(wstring_view cmd_line, vector<wstring>* out);

	private:
	bool m_bError = false;
	vector<CommandLineArg> m_vecArgs;
	vector<wstring> m_vecFiles;
	vector<wstring> m_vecUnknown;
	vector<wstring> m_vecErrors;
};

struct EsUrl {
	wstring search;
	wstring filter;
	wstring path;
	wstring parent;
	wstring sort;
	bool match_case = false;
	bool match_whole_word = false;
	bool match_path = false;
	bool regex = false;
	bool match_diacritics = false;
	bool ascending = false;
	bool has_sort = false;
	int offset = 0;
	int max_results = 0;
	wstring select;
};

bool ParseEsUrl(wstring_view url, EsUrl* out);
wstring BuildEsUrl(const EsUrl& url);

int SortNameToType(wstring_view name, bool ascending);

wstring SortTypeToName(int sort_type);

const wchar_t* CommandLineHelpText();
size_t CommandLineHelpEntryCount();

}

#endif CMDLINE_H9C12B8CE210C388DD5F9F9E037F28AC4
