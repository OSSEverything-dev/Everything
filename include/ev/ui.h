#pragma once
#ifndef UI_HE010FEF6902C90D4C99C76B4E1611378
#define UI_HE010FEF6902C90D4C99C76B4E1611378

#include "ev/common.h"

#include <commctrl.h>
#include <functional>
#include <shellapi.h>

#include <atomic>
#include <map>
#include <unordered_map>

namespace ev::search {
struct FileEntry;
}
namespace ev::ipc {
class ICopyDataHost;
}

namespace ev::ui {

bool InitializeCommonControls();

void InstallDialogChrome();

enum ControlId : int {
	IDC_TOOLBAR = 10006,
	IDC_SEARCH_EDIT = 10007,
	IDC_RESULTS_LIST = 10020,
	IDC_HEADER = 10009,
	IDC_STATUS_BAR = 10010,
	IDC_SEARCH_HISTORY_BTN = 1001,
	IDC_FILTER_BAR = 10008,
	IDC_PREVIEW = 1005,
	IDC_BOOKMARKS_BAR = 1006,
};

enum CommandId : int {

	IDM_FILE_NEW_SEARCH_WINDOW = 40010,
	IDM_FILE_OPEN_FILE_LIST = 40014,
	IDM_FILE_CLOSE_FILE_LIST = 40015,
	IDM_FILE_CLOSE = 40011,
	IDM_FILE_EXPORT = 40012,
	IDM_FILE_OPEN = 41000,
	IDM_FILE_OPEN_PATH = 41003,
	IDM_FILE_EXPLORE = 41001,
	IDM_FILE_EXPLORE_PATH = 41002,
	IDM_EDIT_COPY_NAME = 41011,
	IDM_EDIT_COPY_PATH = 41008,
	IDM_EDIT_COPY_FULL_NAME = 41007,
	IDM_FILE_SET_RUN_COUNT = 41068,
	IDM_FILE_CREATE_SHORTCUT = 41065,
	IDM_EDIT_DELETE = 41004,
	IDM_EDIT_RENAME = 41006,
	IDM_EDIT_PROPERTIES = 41009,
	IDM_FILE_READ_EXTENDED_INFO = 41064,
	IDM_FILE_EXIT = 40013,

	IDM_EDIT_CUT = 40020,
	IDM_EDIT_COPY = 40021,
	IDM_EDIT_PASTE = 40022,
	IDM_EDIT_COPY_TO_FOLDER = 40092,
	IDM_EDIT_MOVE_TO_FOLDER = 40093,
	IDM_EDIT_SELECT_ALL = 40023,
	IDM_EDIT_INVERT_SELECTION = 40029,
	IDM_EDIT_ADV_COPY_TO_FOLDER = 40094,
	IDM_EDIT_ADV_MOVE_TO_FOLDER = 40095,

	IDM_VIEW_FILTERS = 40035,
	IDM_VIEW_PREVIEW = 40055,
	IDM_VIEW_STATUS_BAR = 40039,
	IDM_VIEW_EXTRA_LARGE_THUMBNAILS = 40054,
	IDM_VIEW_LARGE_THUMBNAILS = 40053,
	IDM_VIEW_MEDIUM_THUMBNAILS = 40052,
	IDM_VIEW_DETAILS = 40051,
	IDM_VIEW_SMALL = 40045,
	IDM_VIEW_MEDIUM = 40046,
	IDM_VIEW_LARGE = 40047,
	IDM_VIEW_AUTO_FIT = 40044,
	IDM_VIEW_ZOOM_IN = 40030,
	IDM_VIEW_ZOOM_OUT = 40031,
	IDM_VIEW_ZOOM_RESET = 40032,
	IDM_VIEW_BACK = 40040,
	IDM_VIEW_FORWARD = 40041,
	IDM_VIEW_HOME = 40049,
	IDM_VIEW_SHOW_ALL_HISTORY = 40056,
	IDM_VIEW_LTR_RTL = 40050,
	IDM_VIEW_REFRESH = 40036,
	IDM_VIEW_ON_TOP_NEVER = 40042,
	IDM_VIEW_ON_TOP_ALWAYS = 40043,
	IDM_VIEW_ON_TOP_SEARCHING = 40048,

	IDM_SORT_NAME = 41300,
	IDM_SORT_PATH = 41301,
	IDM_SORT_SIZE = 41302,
	IDM_SORT_EXTENSION = 41303,
	IDM_SORT_TYPE = 41304,
	IDM_SORT_DATE_MODIFIED = 41305,
	IDM_SORT_DATE_CREATED = 41306,
	IDM_SORT_DATE_ACCESSED = 41311,
	IDM_SORT_ATTRIBUTES = 41307,
	IDM_SORT_DATE_RECENTLY_CHANGED = 41310,
	IDM_SORT_RUN_COUNT = 41309,
	IDM_SORT_DATE_RUN = 41312,
	IDM_SORT_FILE_LIST_FILENAME = 41308,
	IDM_SORT_ASCENDING = 40037,
	IDM_SORT_DESCENDING = 40038,

	IDM_SEARCH_MATCH_CASE = 40060,
	IDM_SEARCH_MATCH_WHOLE_WORD = 40061,
	IDM_SEARCH_MATCH_PATH = 40062,
	IDM_SEARCH_MATCH_DIACRITICS = 40066,
	IDM_SEARCH_MATCH_REGEX = 40063,
	IDM_SEARCH_ADVANCED = 40069,
	IDM_SEARCH_ADD_FILTER = 40067,
	IDM_SEARCH_ORGANIZE_FILTERS = 40068,

	IDM_SEARCH_ADD_BOOKMARK = 40090,
	IDM_SEARCH_ORGANIZE_BOOKMARKS = 40091,

	IDM_TOOLS_CONNECT_ETP = 40072,
	IDM_TOOLS_DISCONNECT_ETP = 40073,
	IDM_TOOLS_FILE_LIST_EDITOR = 40076,
	IDM_TOOLS_OPTIONS = 40074,

	IDM_HELP_TOPICS = 40080,
	IDM_HELP_SEARCH_SYNTAX = 40084,
	IDM_HELP_REGEX_SYNTAX = 40086,
	IDM_HELP_COMMAND_LINE = 40085,
	IDM_HELP_WEBSITE = 40081,
	IDM_HELP_CHECK_UPDATES = 40082,
	IDM_HELP_DONATE = 40087,
	IDM_HELP_ABOUT = 40083,

	IDM_FILE_NEW_WINDOW = 40700,
	IDM_EDIT_COPY_CSV = 40702,
	IDM_EDIT_OPEN = 40703,
	IDM_VIEW_BOOKMARKS = 40704,
	IDM_VIEW_FULL_ROW_SELECT = 40705,
	IDM_VIEW_ALTERNATE_ROW = 40706,
	IDM_VIEW_DOUBLE_BUFFER = 40707,
	IDM_VIEW_SIZE_COLUMN_TO_FIT = 40708,
	IDM_VIEW_WINDOW_SIZE = 40709,
	IDM_VIEW_GO_TO = 40710,
	IDM_TOOLS_HTTP_SERVER = 40711,
	IDM_TOOLS_ETP_SERVER = 40712,
	IDM_TOOLS_INSTALL_SERVICE = 40713,
	IDM_TOOLS_UNINSTALL_SERVICE = 40714,
	IDM_TOOLS_START_SERVICE = 40715,
	IDM_TOOLS_STOP_SERVICE = 40716,
	IDM_TOOLS_ADMIN = 40717,
	IDM_TOOLS_IMPORT = 40718,
	IDM_SEARCH_ENABLE_HISTORY = 40720,
	IDM_SEARCH_CLEAR_HISTORY = 40721,
	IDM_SEARCH_AS_YOU_TYPE = 40722,
	IDM_HELP_LICENSE = 40723,
	IDM_HELP_CREDITS = 40724,

	IDM_HELP_DEBUG_API = 40740,
	IDM_HELP_DEBUG_API_PORT = 40741,

	IDM_EDITOR_FILE_NEW = 40800,
	IDM_EDITOR_FILE_OPEN = 40801,
	IDM_EDITOR_FILE_SAVE = 40802,
	IDM_EDITOR_FILE_SAVE_AS = 40803,
	IDM_EDITOR_FILE_CLOSE = 40804,
	IDM_EDITOR_EDIT_REMOVE = 40810,
	IDM_EDITOR_EDIT_ADD_FOLDER = 40811,
	IDM_EDITOR_EDIT_ADD_FILE = 40812,
	IDM_EDITOR_EDIT_READ_EXTENDED = 40813,
	IDM_EDITOR_EDIT_SELECT_ALL = 40814,
	IDM_EDITOR_HELP_TOPICS = 40820,
	IDM_EDITOR_HELP_ABOUT = 40821,

	IDM_TRAY_NEW_WINDOW = 40001,
	IDM_TRAY_SHOW = 40007,
	IDM_TRAY_CONNECT_ETP = 40004,
	IDM_TRAY_OPEN_FILE_LIST = 41701,
	IDM_TRAY_FILE_LIST_EDITOR = 41700,
	IDM_TRAY_OPTIONS = 40005,
	IDM_TRAY_EXIT = 40006,

	IDM_HISTORY_BASE = 41600,
	IDM_HISTORY_MAX = 41663,
	IDM_BOOKMARK_BASE = 41400,
	IDM_BOOKMARK_MAX = 41463,
	IDM_FILTER_BASE = 41500,
	IDM_FILTER_MAX = 41563,

	IDM_DELETE = 41005,
	IDM_EDIT = 41050,
	IDM_OPEN_SELECTION_AND_CLOSE_EVERYTHING = 41057,
	IDM_OPEN_NEW = 41048,
	IDM_OPEN_WITH = 41049,
	IDM_OPEN_WITH_DEFAULT_VERB = 41056,
	IDM_PLAY = 41051,
	IDM_PREVIEW = 41053,
	IDM_PRINT = 41052,
	IDM_PRINT_TO = 41054,
	IDM_RUN_AS = 41055,
	IDM_OPEN_SELECTION_AND_DO_NOT_CLOSE_EVERYTHING = 41076,
	IDM_OPEN_MOST_RUN = 41077,
	IDM_OPEN_LAST_RUN = 41078,
	IDM_CUSTOM_VERB_1 = 41500,
	IDM_CUSTOM_VERB_2 = 41501,
	IDM_CUSTOM_VERB_3 = 41502,
	IDM_CUSTOM_VERB_4 = 41503,
	IDM_CUSTOM_VERB_5 = 41504,
	IDM_CUSTOM_VERB_6 = 41505,
	IDM_CUSTOM_VERB_7 = 41506,
	IDM_CUSTOM_VERB_8 = 41507,
	IDM_CUSTOM_VERB_9 = 41508,
	IDM_CUSTOM_VERB_10 = 41509,
	IDM_CUSTOM_VERB_11 = 41510,
	IDM_CUSTOM_VERB_12 = 41511,
	IDM_RESCAN_ALL_NOW = 41800,
	IDM_FORCE_REBUILD = 41801,
	IDM_INCREASE_THUMBNAIL_SIZE = 40057,
	IDM_DECREASE_THUMBNAIL_SIZE = 40058,
	IDM_PATH = 41301,
	IDM_SIZE = 41302,
	IDM_EXTENSION = 41303,
	IDM_TYPE = 41304,
	IDM_DATE_MODIFIED = 41305,
	IDM_DATE_CREATED = 41306,
	IDM_ATTRIBUTES = 41307,
	IDM_FILE_LIST_FILENAME = 41308,
	IDM_RUN_COUNT = 41309,
	IDM_DATE_RUN = 41312,
	IDM_DATE_RECENTLY_CHANGED = 41310,
	IDM_DATE_ACCESSED = 41311,
	IDM_ASCENDING = 40037,
	IDM_DESCENDING = 40038,
	IDM_FULLSCREEN = 40034,
	IDM_WHILE_SEARCHING = 40048,
	IDM_CONSOLE = 40075,
	IDM_FOCUS_SEARCH_EDIT = 42000,
	IDM_DELETE_PREVIOUS_WORD = 42019,
	IDM_AUTO_COMPLETE_SEARCH = 42020,
	IDM_SHOW_SEARCH_HISTORY = 42021,
	IDM_SHOW_ALL_SEARCH_HISTORY = 42022,
	IDM_ITEM_UP = 41019,
	IDM_ITEM_DOWN = 41018,
	IDM_PAGE_UP = 41020,
	IDM_PAGE_DOWN = 41021,
	IDM_START_OF_LIST = 41022,
	IDM_END_OF_LIST = 41023,
	IDM_ITEM_UP_EXTEND = 41025,
	IDM_ITEM_DOWN_EXTEND = 41024,
	IDM_PAGE_UP_EXTEND = 41026,
	IDM_PAGE_DOWN_EXTEND = 41027,
	IDM_START_OF_LIST_EXTEND = 41028,
	IDM_END_OF_LIST_EXTEND = 41029,
	IDM_FOCUS_UP = 41031,
	IDM_FOCUS_DOWN = 41030,
	IDM_FOCUS_PAGE_UP = 41032,
	IDM_FOCUS_PAGE_DOWN = 41033,
	IDM_FOCUS_START_OF_LIST = 41034,
	IDM_FOCUS_END_OF_LIST = 41035,
	IDM_FOCUS_UP_EXTEND = 41059,
	IDM_FOCUS_DOWN_EXTEND = 41058,
	IDM_FOCUS_PAGE_UP_EXTEND = 41060,
	IDM_FOCUS_PAGE_DOWN_EXTEND = 41061,
	IDM_FOCUS_START_OF_LIST_EXTEND = 41062,
	IDM_FOCUS_END_OF_LIST_EXTEND = 41063,
	IDM_FOCUS_RESULT_LIST = 41010,
	IDM_FOCUS_HIGHEST_RUN_COUNT_RESULT = 41074,
	IDM_FOCUS_LAST_RUN_RESULT = 41075,

	IDM_RESERVED_41047 = 41047,
	IDM_RESERVED_41069 = 41069,
	IDM_RESERVED_42001 = 42001,
	IDM_RESERVED_42002 = 42002,

	IDM_TOGGLE_PATH_COLUMN = 41401,
	IDM_TOGGLE_SIZE_COLUMN = 41402,
	IDM_TOGGLE_EXTENSION_COLUMN = 41403,
	IDM_TOGGLE_TYPE_COLUMN = 41404,
	IDM_TOGGLE_DATE_MODIFIED_COLUMN = 41405,
	IDM_TOGGLE_DATE_CREATED_COLUMN = 41406,
	IDM_TOGGLE_ATTRIBUTES_COLUMN = 41407,
	IDM_TOGGLE_FILE_LIST_FILENAME_COLUMN = 41408,
	IDM_TOGGLE_RUN_COUNT_COLUMN = 41409,
	IDM_TOGGLE_DATE_RECENTLY_CHANGED_COLUMN = 41410,
	IDM_TOGGLE_DATE_ACCESSED_COLUMN = 41411,
	IDM_TOGGLE_DATE_RUN_COLUMN = 41412,
	IDM_SIZE_ALL_COLUMNS_TO_FIT = 41012,
	IDM_SIZE_RESULT_LIST_TO_FIT = 41066,
	IDM_CONTEXT_MENU = 41046,
	IDM_SCROLL_LEFT_OR_THUMBNAIL_LEFT = 41036,
	IDM_SCROLL_RIGHT_OR_THUMBNAIL_RIGHT = 41037,
	IDM_SCROLL_PAGE_LEFT_OR_THUMBNAIL_FOCUS_LEFT = 41038,
	IDM_SCROLL_PAGE_RIGHT_OR_THUMBNAIL_FOCUS_RIGHT = 41039,
	IDM_LEFT_EXTEND = 41070,
	IDM_RIGHT_EXTEND = 41071,
	IDM_FOCUS_LEFT_EXTEND = 41072,
	IDM_FOCUS_RIGHT_EXTEND = 41073,
	IDM_SELECT_FOCUS = 41040,
	IDM_TOGGLE_FOCUS_SELECTION = 41041,
	IDM_COPY_AS_CSV = 41067,
	IDM_FOCUS_PREVIEW = 42030,
};

enum class BuiltinFilterCommand : int {
	SearchEverything = 45000,
	SearchAudio = 45001,
	SearchCompressed = 45002,
	SearchDocument = 45003,
	SearchExecutable = 45004,
	SearchFolder = 45005,
	SearchPicture = 45006,
	SearchVideo = 45007,
};

enum TimerId : int {

	IDT_SEARCH_DEBOUNCE = 3,
	IDT_TRAY_HOVER = 2,
	IDT_STATUS_REFRESH = 4,
};

constexpr UINT kSearchDebounceMs = 250;

constexpr UINT kMsgSourceChanged = WM_APP + 1;

constexpr UINT kMsgRefreshStatus = WM_APP + 3;

enum class Column : int {
	Name = 0,
	Path,
	Size,
	DateModified,
	DateCreated,
	Attributes,
	Extension,
	Type,
	RunCount,
	DateAccessed,
	DateRecentlyChanged,
	FileListFilename,
	Count
};

constexpr int kColumnCount = static_cast<int>(Column::Count);

constexpr int kDefaultVisibleColumns = 4;

const wchar_t* ColumnTitle(Column column);
int ColumnDefaultWidth(Column column, int dpi);
int ColumnIndexToSortCommand(int column);

struct QueryOptions {
	bool match_case = false;
	bool match_whole_word = false;
	bool match_path = false;
	bool match_regex = false;
	bool match_diacritics = false;
};

struct ResultRow {
	std::wstring name;
	std::wstring path;
	std::wstring extension;
	std::wstring type;
	uint64_t size = 0;
	uint32_t attributes = 0;
	uint32_t run_count = 0;
	FILETIME date_modified{};
	FILETIME date_created{};
	FILETIME date_accessed{};
	FILETIME date_recently_changed{};
	const wchar_t* file_list = L"";
	bool is_folder = false;
};

struct SortKey {
	Column column = Column::Name;
	bool ascending = true;
};

class ResultSource {
	public:
	virtual ~ResultSource() = default;

	virtual uint64_t Count() const = 0;

	virtual bool GetRow(uint64_t index, ResultRow& row) const = 0;
	virtual void SetQuery(const std::wstring& text, const QueryOptions& options) = 0;
	virtual void SetSort(const SortKey& key) = 0;
	virtual void Refresh() = 0;

	virtual bool LoadFileList(const std::wstring& path)
	{
		(void)path;
		return false;
	}

	virtual const ev::search::FileEntry* EntryAt(uint64_t index) const { return nullptr; }

	virtual std::wstring StatusText() const { return {}; }
};

struct SearchEntry {
	std::wstring name;
	std::wstring search;
	std::wstring macro;

	bool case_sensitive = false;
	bool whole_word = false;
	bool path_match = false;
	bool diacritics = false;
	bool regex = false;
	std::wstring sort;
	bool descending = false;
	std::wstring filter;
	int index = 0;
	std::wstring file_list;
	std::wstring host;
	int link_type = 0;
	std::wstring key_text;
	int view = 0;
};

using Bookmark = SearchEntry;
using FilterEntry = SearchEntry;

// Result list item states, in the order Everything lists them in
// Options > Fonts and Colors > Item states.
enum ItemStateId : int {
	kItemStateNormal = 0,
	kItemStateHighlighted,
	kItemStateCurrentSort,
	kItemStateCurrentSortHighlighted,
	kItemStateSelected,
	kItemStateSelectedHighlighted,
	kItemStateSelectedInactive,
	kItemStateSelectedInactiveHighlighted,
	kItemStateDropTarget,
	kItemStateDropTargetHighlighted,
	kItemStateMouseover,
	kItemStateMouseoverHighlighted,
	kItemStateCurrentSortMouseover,
	kItemStateCurrentSortMouseoverHighlighted,
	kItemStateAlternateRow,
	kItemStateAlternateRowHighlighted,
	kItemStateCurrentSortAlternateRow,
	kItemStateCurrentSortAlternateRowHighlighted,
	kItemStateHot,
	kItemStateHotHighlighted,
	kItemStateHotSelected,
	kItemStateHotSelectedHighlighted,
	kItemStateHotInactiveSelected,
	kItemStateHotInactiveSelectedHighlighted,
	kItemStateThumbnailMouseover,
	kItemStateThumbnailMouseoverHighlighted,
	kItemStateCount
};

struct ItemStateStyle {
	std::wstring foreground; // "#rrggbb", empty = default
	std::wstring background; // "#rrggbb", empty = default
	bool bold = false;
	bool bold_custom = false;
};

// Labels and ini key prefixes for ItemStateId, used by the options page and
// the settings file (same names as Everything's Everything.ini).
extern const wchar_t* const kItemStateNames[kItemStateCount];
extern const wchar_t* const kItemStatePrefixes[kItemStateCount];

// Parses a "#rrggbb" or "#rgb" color value from the settings file.
bool ParseColorValue(const std::wstring& refText, COLORREF* pColor);

struct Settings {

	int window_x = CW_USEDEFAULT;
	int window_y = CW_USEDEFAULT;
	int window_wide = 990;
	int window_high = 828;
	bool maximized = false;

	int sort_column = static_cast<int>(Column::RunCount);
	bool sort_ascending = false;

	int column_width[kColumnCount] = {};
	// Same defaults as Everything: the four visible columns occupy 0..3 and
	// the hidden ones keep their stored slots (extension shares 3 with the
	// modified date because it starts hidden).
	int column_pos[kColumnCount] = {0, 1, 2, 3, 6, 8, 3, 4, 10, 7, 9, 12};
	bool column_visible[kColumnCount] = {};
	bool auto_column_widths = false;

	QueryOptions query;
	bool search_as_you_type = true;
	bool fast_ascii_search = true;
	bool match_path_when_search_contains_path_separator = true;
	bool match_whole_filename_when_using_wildcards = true;
	bool allow_literal_operators = false;
	bool allow_round_bracket_parenthesis = false;
	bool expand_environment_variables = false;
	bool convert_forward_slash_to_backslash = false;
	int operator_precedence = 0;
	bool search_history_add = false;
	bool search_history_always_suggest = false;
	int search_history_sort = 0;

	int new_window_key = 0;
	int show_window_key = 0;
	int toggle_window_key = 0;

	bool show_tray_icon = true;
	bool single_click_tray = false;
	bool minimize_to_tray = false;
	bool allow_multiple_windows_from_tray = false;
	// Off by default so closing the search window exits the process; enabling
	// this keeps Everything running (hiding the window to the tray on close).
	bool run_in_background = false;
	bool allow_multiple_windows = false;
	bool select_search_on_mouse_click = true;
	bool focus_search_on_activate = false;
	int single_click_open = 0;
	int underline_icon_titles = 0;

	bool run_as_admin = false;
	bool check_for_updates_on_startup = false;

	int language = 0;
	std::wstring window_title_format;

	bool full_row_select = true;
	bool alternate_row = false;
	bool double_buffer = true;
	bool show_mouseover = false;
	bool show_highlighted_search_terms = true;
	bool show_number_of_results_with_selection = false;
	bool tooltips = true;
	bool update_display_after_scroll = false;
	int size_format = 2;
	int alpha_select = 0;
	// Result list font. 0 / empty mean "(Default)" like Everything.
	int font_point_size = 0;
	std::wstring font_face;
	// Per state colors and bold, keyed like Everything's ini keys.
	ItemStateStyle item_state[kItemStateCount];
	bool filters_visible = false;

	bool show_selected_item_in_statusbar = true;
	std::wstring statusbar_selected_item_format;
	bool show_size_in_statusbar = false;
	std::wstring statusbar_size_format = L"0";

	bool show_preview = false;
	bool show_status_bar = true;
	int view_mode = 0;
	int view = 0;
	int index = 0;
	int thumbnail_size = 64;
	std::wstring filter;
	int on_top_mode = 0;
	int filters_wide = 128;

	int last_options_page = 0;

	std::wstring db_location;
	bool index_size = true;
	bool index_folder_size = false;
	bool index_date_created = false;
	bool index_date_modified = true;
	bool index_date_accessed = false;
	bool index_attributes = false;
	bool index_recent_changes = true;

	bool fast_size_sort = true;
	bool fast_date_created_sort = false;
	bool fast_date_modified_sort = true;
	bool fast_date_accessed_sort = false;
	bool fast_attributes_sort = false;
	bool fast_path_sort = true;
	bool fast_extension_sort = false;

	bool http_server_enabled = false;
	int http_server_port = 80;
	std::wstring http_server_username;
	std::wstring http_server_password;
	bool http_server_allow_file_download = true;
	std::wstring http_server_home;

	bool debug_api_enabled = false;
	int debug_api_port = 17891;

	bool etp_server_enabled = false;
	int etp_server_port = 21;
	std::wstring etp_server_username;
	std::wstring etp_server_password;
	bool etp_server_allow_file_download = true;
	std::wstring etp_server_welcome_message;

	std::vector<std::wstring> folders;
	std::vector<std::wstring> exclude_files;
	std::vector<std::wstring> exclude_folders;
	bool exclude_list_enabled = true;
	bool exclude_hidden_files_and_folders = false;
	bool exclude_system_files_and_folders = false;

	bool auto_include_fixed_volumes = false;
	bool auto_include_removable_volumes = false;
	bool auto_remove_offline_ntfs_volumes = true;
	bool auto_remove_moved_ntfs_volumes = true;
	bool auto_include_fixed_refs_volumes = false;
	bool auto_include_removable_refs_volumes = false;
	bool auto_remove_offline_refs_volumes = true;
	bool auto_remove_moved_refs_volumes = true;
	std::vector<std::wstring> ntfs_volume_guids;
	std::vector<std::wstring> ntfs_volume_paths;
	std::vector<std::wstring> ntfs_volume_roots;
	std::vector<std::wstring> ntfs_volume_include_onlys;
	std::vector<int> ntfs_volume_includes;
	std::vector<int> ntfs_volume_monitors;
	std::vector<int> ntfs_volume_load_recent_changes;
	std::vector<std::wstring> refs_volume_guids;
	std::vector<std::wstring> refs_volume_paths;
	std::vector<std::wstring> refs_volume_roots;
	std::vector<std::wstring> refs_volume_include_onlys;
	std::vector<int> refs_volume_includes;
	std::vector<int> refs_volume_monitors;
	std::vector<int> refs_volume_load_recent_changes;
	std::vector<std::wstring> filelists;
	std::vector<int> filelist_monitor_changes;

	std::wstring service_pipe_name = kIpcPipeName;
	bool service_allow_untrusted_connections = false;

	std::vector<Bookmark> bookmarks;

	std::map<int, std::wstring> command_keys;
	std::vector<FilterEntry> filters;

	std::wstring instance_name;

	bool bookmarks_dirty = false;
	bool filters_dirty = false;
	bool run_history_dirty = false;

	bool run_history_enabled = true;
	bool run_history_keep_forever = true;
	int run_history_days_to_keep = 90;
	std::map<std::wstring, std::pair<uint32_t, uint64_t>> run_history;
	bool SaveBookmarksCsv(const std::wstring& ini_path) const;
	bool SaveFiltersCsv(const std::wstring& ini_path) const;
	bool SaveRunHistoryCsv(const std::wstring& ini_path);
	// Creates the data files referenced next to the ini (Bookmarks, Filters,
	// Search History, Run History) when they do not exist yet.
	bool EnsureDataFiles(const std::wstring& ini_path);
	std::vector<std::wstring> search_history;

	std::unordered_map<std::wstring, std::pair<uint32_t, uint64_t>> search_history_meta;

	int home_match_case = 0;
	int home_match_whole_word = 0;
	int home_match_path = 0;
	int home_match_diacritics = 0;
	int home_regex = 0;
	int home_custom = 1;
	int home_filter = 0;
	int home_sort = 0;
	int home_view = 0;
	int home_index = 1;
	std::wstring index_file_list;
	std::wstring index_etp_server;
	int index_link_type = 1;

	bool hide_results_when_search_is_empty = false;
	bool clear_selection_on_search = true;
	bool close_window_on_execute = false;
	bool open_path_with_double_click = false;
	bool auto_scroll_view = false;
	bool double_quote_copy_as_path = false;
	bool do_not_select_extension_when_renaming = true;
	bool sort_date_descending_first = true;
	bool sort_size_descending_first = true;
	int wrap_focus = 0;
	int load_icon_priority = 0;
	int load_thumbnail_priority = 0;
	int load_fileinfo_priority = 0;

	int context_menu_type = 0;
	int context_menu_shell_extensions = 1;

	std::wstring custom_verb[12];

	std::wstring search_command_prefix = L"/";

	std::wstring open_file_command;
	std::wstring open_folder_command;
	std::wstring open_folder_path_command;
	std::wstring explore_command;
	std::wstring explore_path_command;

	static std::wstring DefaultIniPath();
	static std::wstring DefaultDataDirectory();

	bool Load(const std::wstring& ini_path);
	bool Save(const std::wstring& ini_path) const;

	void ApplyDefaults();
	void AddSearchHistory(const std::wstring& text);
	void Sanitize();
};

void IniSetString(const std::wstring& path, const wchar_t* key, const std::wstring& value);

std::wstring FormatSelectionStatus(uint64_t selected, uint64_t total);

std::wstring FormatNumber(uint64_t value);

std::wstring KeyboardCommandIniKey(int command_id);

std::wstring KeyboardCommandDefaultKeys(int command_id);

std::vector<int> KeyboardCommandIds();

struct ThemeState {
	int dpi = 96;
	HFONT font = nullptr;
	bool dark = false;
};

void ThemeInit(ThemeState& state, HWND reference);
void ThemeDestroy(ThemeState& state);

bool ThemeIsStockFont(HFONT font);
void ThemeApplyFont(HWND parent, HFONT font);
HFONT ThemeCreateFont(const std::wstring& face, int point_size, int dpi);
int ThemeGetDpi(HWND hwnd);

constexpr int kHotkeyIdNewWindow = 0xE001;
constexpr int kHotkeyIdShowWindow = 0xE002;
constexpr int kHotkeyIdToggleWindow = 0xE003;

class PreviewHost {
	public:
	virtual ~PreviewHost() = default;

	virtual bool Attach(HWND pane) = 0;

	virtual void ShowItem(const ResultRow* row) = 0;
	virtual void Clear() = 0;
};

PreviewHost* CreateTextPreviewHost();
void DestroyPreviewHost(PreviewHost* pHost);

bool RegisterPreviewWindowClass(HINSTANCE instance);
HWND CreatePreviewPane(HWND parent, int control_id);
void SetPreviewPaneRow(HWND pane, const ResultRow* row);
std::wstring PreviewPaneText(HWND pane);

struct ConnectEtpValues;

using NewWindowCallback = std::function<void()>;
void SetNewWindowCallback(NewWindowCallback callback);
void RequestNewWindow();

struct CommandHost {
	std::function<void()> quit_app;
	std::function<void()> restart_app;
	std::function<void()> check_update;
	std::function<void()> rebuild_index;
	std::function<void(bool paused)> set_monitors_paused;
	std::function<void()> open_help;
	std::function<void()> open_config;
	std::function<bool(const std::wstring& path, bool save)> config_transfer;
	std::function<bool(const std::wstring& key, const std::wstring& value)> set_config;
	std::function<void(const std::wstring& command)> run_command;
	std::function<void(const std::wstring& command)> exec_custom;
	std::function<void(const std::wstring& path)> open_path;
	std::function<bool()> toggle_debug_log;
	std::function<bool(bool enable, std::wstring* error)> set_http_server;
	std::function<bool(bool enable, std::wstring* error)> set_etp_server;
};
void SetCommandHost(CommandHost host);

enum class SearchCommandId {
	kNone = 0,
	kAboutHome,
	kAboutConfig,
	kAboutCredits,
	kAboutLicense,
	kAboutPreferences,
	kAboutOptions,
	kVerbose,
	kDebug,
	kConsole,
	kDebugLog,
	kRebuild,
	kUpdate,
	kQuit,
	kRestart,
	kClose,
	kCloseAll,
	kHelp,
	kCommand,
	kMonitorPause,
	kMonitorResume,
	kConfigSave,
	kConfigLoad,
	kSetConfig,
};

struct ParsedSearchCommand {
	SearchCommandId m_Id = SearchCommandId::kNone;
	std::wstring m_First;
	std::wstring m_Arg;
	std::wstring m_Key;
	std::wstring m_Value;
};

ParsedSearchCommand ParseSearchBoxCommand(const std::wstring& text,
										  const std::wstring& prefix = L"/");

std::wstring FormatWindowTitle(const std::wstring& wstrFormat, const std::wstring& wstrSearch,
							   const std::wstring& wstrTitle, const std::wstring& wstrInstance);

std::wstring MakeColumnIniKey(const std::wstring& wstrStem, const std::wstring& wstrSuffix);

std::wstring ExpandCommandTemplate(const std::wstring& text, const std::vector<std::wstring>& args);

std::wstring CustomVerbMenuLabel(int nIndex);
UINT CustomVerbCommandId(int nIndex);
int CustomVerbIndexFromCommand(UINT uCommand);

class MainWindow {
	public:
	HMENU BuildResultContextMenu();
	void ShowResultContextMenu(int x, int y);
	bool DumpResultContextMenuJson(const std::wstring& path);
	MainWindow();
	~MainWindow();

	MainWindow(const MainWindow&) = delete;
	MainWindow& operator=(const MainWindow&) = delete;

	static ATOM RegisterWindowClass(HINSTANCE instance);

	bool Create(HINSTANCE instance, ResultSource* source, const wchar_t* initial_search,
				const Settings* initial_settings);

	int RunMessageLoop();

	HWND Hwnd() const { return m_hWnd; }

	HWND ListView() const { return m_hListView; }

	HWND SearchEdit() const { return m_hSearchEdit; }

	Settings& GetSettings() { return m_Settings; }

	const Settings& GetSettings() const { return m_Settings; }

	void Show(int show_cmd);
	void FocusSearch();
	void SetStartupOptionsPage(int page) { m_nStartupOptionsPage = page; }
	void SetSearchText(const wchar_t* text, bool execute);
	void Refresh();

	void RefreshStatusBar();

	void SetPersistEnabled(bool enabled) { m_bPersistEnabled = enabled; }

	void RecreateFont();

	void ApplyOptionsChanges();

	void ExecuteSearch();

	bool TryExecuteCommandFromSearchBox();

	bool ExecuteCommandTemplate(const std::wstring& wstrTemplate);

	void ExecuteCustomVerb(int nIndex);
	void SetIndexStatus(const std::wstring& text);

	void SetOpenFileListPath(const std::wstring& path);
	void UpdateStatusBar();
	void UpdateStatusBarLayout();
	void SetStatusBarText(int part, const wchar_t* text);

	void OpenResult(uint64_t index);

	bool SelectResultByPath(const std::wstring& path);
	void RecordRunHistory(const std::wstring& refPath);

	void ToggleVisible();

	void SetQuitOnClose(bool quit) { m_bQuitOnClose = quit; }
	// True once the tray icon was created successfully: only then may a window
	// hide on close, otherwise it would be unrecoverable.
	void SetTrayIconAvailable(bool available) { m_bTrayIconAvailable = available; }

	void SetIndexBuiltFlag(std::atomic<bool>* flag) { m_pIndexBuilt = flag; }

	// Recompute the status bar and paint it immediately. Used before a long
	// synchronous startup step (database load) so the window does not sit on a
	// stale "0 objects" while the UI thread is blocked.
	void RefreshStatusNow();

	// Rows currently displayed (thread-safe mirror, for the monitor thread).
	uint64_t DisplayedItemCount() const { return m_ullItemCountShown.load(std::memory_order_relaxed); }

	void SetAutoDestroy(bool auto_destroy);
	void SetDestroyCallback(void (*callback)(MainWindow*));

	unsigned long long RefreshMinGapMs() const
	{
		return m_ullItemCount > 500000ull ? 3000ull : 1200ull;
	}

	private:
	friend class TrayIcon;
	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	static LRESULT CALLBACK ToolbarProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	static LRESULT CALLBACK ListSubclassProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
											 UINT_PTR id, DWORD_PTR ref_data);
	void SelectRowsInRect(const RECT& rect, bool add);
	bool m_bMarqueeActive = false;
	bool m_bMarqueeAdd = false;
	bool m_bMarqueeMoved = false;
	bool m_bMarqueeSelectionStarted = false;
	bool m_bBulkSelection = false;
	bool m_bToggleClick = false;
	int m_nToggleItem = -1;
	std::vector<int> m_vecMarqueeRows;
	POINT m_ptMarqueeStart{};
	POINT m_ptMarqueeCurrent{};
	LRESULT HandleMessage(UINT msg, WPARAM wparam, LPARAM lparam);
	bool HandleListContextMenu(WPARAM wparam, LPARAM lparam);

	bool OnCreate();
	void OnDestroy();
	void OnSize(int cx, int cy);
	void OnCommand(int id, int code, HWND control);
	bool OnNotify(NMHDR* header);
	LRESULT OnListCustomDraw(NMLVCUSTOMDRAW* custom);
	void OnTimer(UINT_PTR timer_id);
	void OnDropFiles(HDROP drop);
	void OnGetDispInfo(NMLVDISPINFOW* info);
	void OnColumnClick(int column);
	void OnItemChanged(NMLISTVIEW* item);

	int IconIndexFor(const ResultRow& row);
	void InitializeShellIcons();

	void BuildChildControls();
	void LayoutChildren(int cx, int cy);
	void ApplySettingsToUi();
	void PersistUiState();
	void LoadColumnState();
	void SaveColumnState();
	void ShowSearchHistoryMenu();
	void UpdateWindowTitle();

	std::wstring DisplayTextForColumn(const ResultRow& row, Column column);

	void FormatCellTextFast(const ev::search::FileEntry& entry, Column column, std::wstring& out);
	int IconIndexForEntry(const ev::search::FileEntry& entry);
	const std::wstring& CachedDateText(const FILETIME& ft);

	void DoOpenSelection();

	bool RunConfiguredCommand(const std::wstring& wstrTemplate, const std::wstring& wstrTarget);
	void DoDeleteSelection();
	void DoRenameSelection();
	void DoCopySelection();
	void DoCopyToClipboard(int mode);

	void Requery();
	void SyncMenuState();

	void NavPush(const std::wstring& wstrText);
	void NavGo(int nDelta);
	void NavRestore();
	void NavToggleLayoutDirection();

	std::vector<std::wstring> m_vecNavHistory;
	size_t m_nNavIndex = 0;
	bool m_bNavRestoring = false;

	void RebuildGlobalHotkeys();
	void OnHotkey(int id);

	void UpdatePreviewPane();

	void EnsureFilterCombo();
	void EnsurePreviewPane();

	HINSTANCE m_hInstance = nullptr;
	HWND m_hWnd = nullptr;
	HWND m_hSearchEdit = nullptr;
	HWND m_hHistoryButton = nullptr;
	HWND m_hFilterCombo = nullptr;
	HWND m_hToolbar = nullptr;
	HWND m_hListView = nullptr;
	HWND m_hStatusBar = nullptr;

	HFONT m_hStatusBarFont = nullptr;
	HFONT m_hBoldListFont = nullptr;

	std::wstring m_wstrStatusPart2;
	int m_nStatusPart2Part = -1;
	HIMAGELIST m_hShellImages = nullptr;
	std::unordered_map<std::wstring, int> m_IconCache;

	// Thumbnail views (View > Medium/Large/Extra Large Thumbnails).
	void ApplyViewMode();
	void EnsureThumbImageList(int pixels);
	int ThumbImageIndex(const ev::search::FileEntry& entry);
	HIMAGELIST m_hThumbImages = nullptr;
	int m_nThumbPixels = 0;
	std::unordered_map<std::wstring, int> m_ThumbCache;

	ResultSource* m_pSource = nullptr;
	Settings m_Settings{};
	std::wstring m_wstrIniPath;
	ThemeState m_Theme{};

	std::wstring m_wstrDispText;

	std::unordered_map<uint64_t, std::wstring> m_DateTextCache;
	std::wstring m_wstrIndexStatus;
	std::wstring m_wstrCurrentSearch;
	uint64_t m_ullItemCount = 0;
	// Mirror of m_ullItemCount for the monitor thread: it must not clear the
	// "Loading database..." status until the window actually has rows to show.
	std::atomic<uint64_t> m_ullItemCountShown{0};
	bool m_bSearchPending = false;
	bool m_bSuppressChange = false;
	bool m_bQuitOnClose = true;
	bool m_bTrayIconAvailable = false;
	std::atomic<bool>* m_pIndexBuilt = nullptr;
	bool m_bCreating = false;
	bool m_bPersistEnabled = true;
	bool m_bAutoDestroy = false;
	SortKey m_Sort{};
	// Visible columns in current display order; maps a list-view subitem
	// index to the logical Column, independent of the enum order.
	std::vector<Column> m_ViewColumns;

	HWND m_hPreviewPane = nullptr;
	PreviewHost* m_pPreviewHost = nullptr;

	ResultSource* m_pLocalSource = nullptr;
	ResultSource* m_pEtpSource = nullptr;
	void ConnectEtpServer(const ConnectEtpValues& values);
	void DisconnectEtpServer();
	void UpdateEtpMenuState();

	bool HandleKeyboardCommand(int id);

	void RebuildAccelerators();
	bool TryHandleShortcutMessage(const MSG& msg);
	int CurrentShortcutScope() const;
	bool ExecuteSelectionVerb(const wchar_t* verb, bool close_after);
	void ToggleColumnVisible(int column);
	void ShowHeaderContextMenu(POINT pt);
	static LRESULT CALLBACK HeaderSubclassProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
											   UINT_PTR id, DWORD_PTR ref);
	void ToggleFullscreen();
	void ApplyBuiltinFilter(int filter_index);

	void OnFileListChanged(const std::wstring& path);
	friend void NotifyFileListChanged(const std::wstring& path);

	int m_nBuiltinFilter = 0;

	std::wstring m_wstrBuiltinFilterText;

	std::wstring m_wstrOpenFileListPath;
	bool m_bFullscreen = false;
	int m_nStartupOptionsPage = -1;
	LONG_PTR m_dwWindowedStyle = 0;
	WINDOWPLACEMENT m_WindowedPlacement{};
};

HMENU CreateMainMenu();

void RegisterPopupHelp(HMENU submenu, const wchar_t* help);
const wchar_t* PopupHelpForSubmenu(HMENU submenu);

void SyncMainMenu(HMENU menu, const Settings* settings, bool has_selection, bool service_installed);

std::wstring FormatMainWindowClassName(const std::wstring& instance_name);
std::wstring MainWindowClassName();

INT_PTR ShowOptions(HWND parent, Settings* settings, int initial_page,
					const std::wstring& ini_path = std::wstring(),
					std::function<void()> apply_live = {});

HWND CreateOptionsModeless(HWND parent, Settings* settings, int initial_page);
void DestroyOptionsModeless(HWND dialog);

INT_PTR ShowBookmarks(HWND parent, std::vector<Bookmark>* bookmarks);
INT_PTR ShowFilters(HWND parent, std::vector<FilterEntry>* filters);
bool ShowNewEntryDialog(HWND parent, bool is_filter, SearchEntry* entry);

enum class ExportFormat : int { Efu = 0, Csv = 1, Txt = 2 };

INT_PTR ShowAbout(HWND parent);

enum class AdminChoice {
	kCancel = 0,
	kRunAsAdministrator = 1,
	kInstallService = 2,
	kDoNotIndexNtfs = 3,
};
AdminChoice ShowAdminPrivilegesDialog(HWND owner);

void ShowHelpText(HWND owner, int kind);

INT_PTR ShowLicence(HWND parent);

bool ShowFileListEditor(HWND owner);

void NotifyFileListChanged(const std::wstring& path);

INT_PTR ShowAdvancedSearch(HWND parent, std::wstring* search,
						   const Settings* settings = nullptr);

struct ConnectEtpValues {
	std::wstring host;
	int port = 21;
	std::wstring username;
	std::wstring password;
	std::wstring link_type = L"\\\\Server\\C";

	int link_type_index = 0;
	std::vector<std::wstring> rewrite_patterns;
	std::vector<std::wstring> rewrite_substitutions;
};
INT_PTR ShowConnectEtp(HWND parent, ConnectEtpValues* values);

bool ShowInputBox(HWND parent, const wchar_t* title, const wchar_t* prompt, std::wstring* value);

UINT ShellDeleteFlags();
const wchar_t* ShellFileOperationClassName();
bool RegisterShellFileOperationClass(HINSTANCE instance);
const wchar_t* ShellRenameVerb();
bool ShellRenameFile(HWND owner, const std::wstring& path);

bool BrowseForFile(HWND parent, const wchar_t* filter, std::wstring* path);
bool BrowseForFolder(HWND parent, const wchar_t* title, std::wstring* path);

class DialogTemplateBuilder {
	public:
	DialogTemplateBuilder(DWORD dwStyle, DWORD dwExStyle, const wchar_t* title, short x, short y,
						  short cx, short cy, WORD point_size, const wchar_t* face);
	~DialogTemplateBuilder();
	DialogTemplateBuilder(const DialogTemplateBuilder&) = delete;
	DialogTemplateBuilder& operator=(const DialogTemplateBuilder&) = delete;

	void AddItem(DWORD dwStyle, DWORD dwExStyle, short x, short y, short cx, short cy, WORD id,
				 const wchar_t* window_class, const wchar_t* text);

	void DisableFontCompensation();

	const DLGTEMPLATE* GetTemplateData() const;

	size_t size() const { return m_vecBytes.size(); }

	struct Impl;

	private:
	std::vector<BYTE> m_vecBytes;
	std::unique_ptr<Impl> m_pImpl;
	bool m_bFontCompensation = true;
};

int SelfTest();
int SelfTestDialogTemplates();

// Language pack support: load the strings for a LANGID from Everything.lng and
// translate UI text by its English source string.
void LanguageApply(int language);
const wchar_t* LanguageTranslate(const wchar_t* text);
bool OptionsLanguageRestartPending();
void OptionsLanguageRestartClear();
// Restart the application with the same command line (used when Options is
// applied with a new language).
void RestartApplication();

class TrayIcon {
	public:
	TrayIcon();
	TrayIcon(const TrayIcon&) = delete;
	TrayIcon& operator=(const TrayIcon&) = delete;

	static ATOM RegisterWindowClass(HINSTANCE instance, const std::wstring& class_name);

	bool Create(HINSTANCE instance, MainWindow* owner,
				const std::wstring& instance_name = std::wstring());
	void Destroy();

	void SetCopyDataHost(ev::ipc::ICopyDataHost* host) { m_pCopyDataHost = host; }

	LRESULT HandleForwardedMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

	void SetTooltip(const std::wstring& text);
	void Show(bool visible);

	HWND Hwnd() const { return m_hWnd; }

	private:
	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	static LRESULT CALLBACK ToolbarProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
	LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

	bool AddIcon();
	bool ModifyIcon();
	void RemoveIcon();
	void ShowContextMenu();

	void OnCopyData(COPYDATASTRUCT* data);

	HINSTANCE m_hInstance = nullptr;
	std::wstring m_wstrClassName;
	HWND m_hWnd = nullptr;
	MainWindow* m_pOwner = nullptr;
	ev::ipc::ICopyDataHost* m_pCopyDataHost = nullptr;
	HICON m_hIcon = nullptr;
	NOTIFYICONDATAW m_Nid{};
	bool m_bVisible = false;
	UINT m_ulTaskbarCreated = 0;
	UINT m_ulWmEverythingIpc = 0;
};

bool DispatchTrayNotificationMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
									 LRESULT* result);

// Show or hide the tray icon at runtime (Options can toggle it without a
// restart). Does nothing when no tray icon was created.
void SetTrayIconVisible(bool visible);

bool DumpMenuJson(HMENU menu, const std::wstring& path);

bool DumpUiTree(const std::wstring& path, bool open_options,
				const std::vector<std::wstring>& actions);

}

namespace ev::app {
bool D4OpenHelpChm(const wchar_t* lpTopic, std::wstring* pErr);
}

#endif UI_HE010FEF6902C90D4C99C76B4E1611378
