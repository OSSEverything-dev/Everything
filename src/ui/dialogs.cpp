#include "ev/ui.h"
#include "ev/index.h"

#include <set>

#include "ev/resources.h"

#include <commdlg.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <winsvc.h>

#pragma comment(lib, "uxtheme.lib")

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <unordered_map>
#include <vector>

#include "ev/language_base.h"

namespace ev::ui {

bool BrowseForFile(HWND parent, const wchar_t* filter, std::wstring* path);

namespace {

bool BrowseForSaveFile(HWND parent, const wchar_t* filter, std::wstring* path);

// Everything restarts the application when Options is applied with a
// different effective language.  0 means the system default language.
bool g_OptionsLanguageRestart = false;

int EffectiveLanguageId(int language)
{
	return language == 0 ? static_cast<int>(::GetSystemDefaultLangID()) : language;
}

constexpr WORD kFontPointSize = 8;

constexpr WORD kPageFontPointSize = 8;
constexpr wchar_t kFontFace[] = L"MS Shell Dlg 2";

// Dialog-template control styles for the Options pages.  The 0x56000000 high
// bits are WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN; the low
// bits are the control-specific style (and WS_DISABLED shows up as 0x5E).
constexpr DWORD kStylePanel = 0x56000000u;
constexpr DWORD kStyleLabel = 0x5600000Cu;             // static label
constexpr DWORD kStyleLabelDisabled = 0x5E00000Cu;     // disabled static label
constexpr DWORD kStyleCheck = 0x56010003u;             // WS_TABSTOP | BS_AUTOCHECKBOX
constexpr DWORD kStyleCheckNoTab = 0x56000003u;        // BS_AUTOCHECKBOX
constexpr DWORD kStyleCheckDisabled = 0x5E010003u;     // disabled auto checkbox
constexpr DWORD kStyleCheckBox = 0x56010002u;          // WS_TABSTOP | BS_CHECKBOX
constexpr DWORD kStyleCheck3 = 0x56010006u;            // WS_TABSTOP | BS_AUTO3STATE
constexpr DWORD kStyleButton = 0x56010000u;            // WS_TABSTOP | BS_PUSHBUTTON
constexpr DWORD kStyleButtonDisabled = 0x5E010000u;    // disabled push button
constexpr DWORD kStyleButtonGroup = 0x56030000u;       // push button in a group
constexpr DWORD kStyleButtonOwnerDraw = 0x5601000Bu;   // BS_OWNERDRAW
constexpr DWORD kStyleGroupBox = 0x56000007u;          // BS_GROUPBOX
constexpr DWORD kStyleRadio = 0x56000009u;             // BS_AUTORADIOBUTTON
constexpr DWORD kStyleRadioGroup = 0x56030009u;        // radio button in a group
constexpr DWORD kStyleRadioDisabled = 0x5E000009u;     // disabled radio button
constexpr DWORD kStyleEdit = 0x56010080u;              // ES_AUTOHSCROLL
constexpr DWORD kStyleEditGroup = 0x56030080u;         // edit in a group
constexpr DWORD kStyleEditGroupDisabled = 0x5E030080u; // disabled edit in a group
constexpr DWORD kStyleEditNumber = 0x56012080u;        // ES_NUMBER | ES_AUTOHSCROLL
constexpr DWORD kStyleEditNumberDisabled = 0x5E012080u;// disabled numeric edit
constexpr DWORD kStyleEditMultiline = 0x56000404u;     // ES_MULTILINE | ES_OEMCONVERT
constexpr DWORD kStyleCombo = 0x56010203u;             // drop-down list combo box
constexpr DWORD kStyleComboDisabled = 0x5E010203u;     // disabled combo box
constexpr DWORD kStyleList = 0x56010101u;              // list box
constexpr DWORD kStyleListGroup = 0x56030101u;         // list box in a group
constexpr DWORD kStyleListMulti = 0x56230101u;         // scrolling list box

constexpr int kPageCount = 18;

// RAII wrappers for the GDI resources used by the dialog draw/measure code.
struct ScopedReleaseDc {
	HDC m_hDc;
	HWND m_hWnd;
	ScopedReleaseDc(HWND wnd, HDC dc) : m_hDc(dc), m_hWnd(wnd) {}
	~ScopedReleaseDc()
	{
		if (m_hDc) {
			::ReleaseDC(m_hWnd, m_hDc);
		}
	}
	ScopedReleaseDc(const ScopedReleaseDc&) = delete;
	ScopedReleaseDc& operator=(const ScopedReleaseDc&) = delete;
	HDC get() const { return m_hDc; }
	explicit operator bool() const
	{
		return m_hDc != nullptr;
	}
};

struct ScopedGdiObject {
	HGDIOBJ m_hObject;
	explicit ScopedGdiObject(HGDIOBJ object) : m_hObject(object) {}
	~ScopedGdiObject()
	{
		if (m_hObject) {
			::DeleteObject(m_hObject);
		}
	}
	ScopedGdiObject(const ScopedGdiObject&) = delete;
	ScopedGdiObject& operator=(const ScopedGdiObject&) = delete;
	HGDIOBJ get() const { return m_hObject; }
	explicit operator bool() const
	{
		return m_hObject != nullptr;
	}
};

struct ScopedSelectObject {
	HDC m_hDc;
	HGDIOBJ m_hOld;
	ScopedSelectObject(HDC dc, HGDIOBJ object)
		: m_hDc(dc), m_hOld((dc && object) ? ::SelectObject(dc, object) : nullptr)
	{
	}
	~ScopedSelectObject()
	{
		if (m_hDc && m_hOld) {
			::SelectObject(m_hDc, m_hOld);
		}
	}
	ScopedSelectObject(const ScopedSelectObject&) = delete;
	ScopedSelectObject& operator=(const ScopedSelectObject&) = delete;
};

void ForceDialogPixelSize(HWND dialog, int width_120dpi, int height_120dpi)
{
	const int dpi = ThemeGetDpi(dialog);
	::SetWindowPos(dialog, nullptr, 0, 0, ::MulDiv(width_120dpi, dpi, 120),
				   ::MulDiv(height_120dpi, dpi, 120), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

extern HHOOK g_msg_filter_hook;
LRESULT CALLBACK DialogMsgFilterProc(int code, WPARAM wparam, LPARAM lparam);

enum PageIndex : int {
	kPageGeneral = 0,
	kPageIndexes = 1,
	kPageHttp = 2,
	kPageEtp = 3,
	kPageFolders = 4,
	kPageExclude = 5,
	kPageView = 6,
	kPageKeyboard = 7,
	kPageHistory = 8,
	kPageUi = 9,
	kPageHome = 10,
	kPageSearch = 11,
	kPageResults = 12,
	kPageContextMenu = 13,
	kPageFonts = 14,
	kPageNtfs = 15,
	kPageRefs = 16,
	kPageFileLists = 17,
};

enum OptionsId : int {
	IDC_OPT_TREE = 1000,
	IDC_OPT_APPLY = 1001,
	IDC_OPT_TAB = 1012,
	IDC_OPT_PAGE_CONTAINER = 1020,
	IDC_OPT_DESCRIPTION = 3002,

	IDC_GEN_LANGUAGE_LABEL = 0,
	IDC_GEN_LANGUAGE = 1064,
	IDC_GEN_STORE_APPDATA = 1053,
	IDC_GEN_CHECK_UPDATES = 1060,
	IDC_GEN_START_WITH_WINDOWS = 1059,
	IDC_GEN_RUN_AS_ADMIN = 1054,
	IDC_GEN_SERVICE = 1055,
	IDC_GEN_CONTEXT_MENU = 1061,
	IDC_GEN_START_MENU = 1056,
	IDC_GEN_DESKTOP_SHORTCUT = 1058,
	IDC_GEN_QUICK_LAUNCH = 1057,
	IDC_GEN_URL_PROTOCOL = 1062,
	IDC_GEN_EFU_ASSOC = 1063,
	IDC_GEN_DOWNLOAD = 1052,
	IDC_GEN_RESTORE_DEFAULTS = 1065,

	IDC_IDX_INDEX_SIZE = 3201,
	IDC_IDX_INDEX_FOLDER_SIZE = 3202,
	IDC_IDX_DATE_CREATED = 3203,
	IDC_IDX_DATE_MODIFIED = 3204,
	IDC_IDX_DATE_ACCESSED = 3205,
	IDC_IDX_ATTRIBUTES = 3206,
	IDC_IDX_RECENT_CHANGES = 3207,
	IDC_IDX_FORCE_REBUILD = 3208,
	IDC_IDX_NOTE = 3209,

	IDC_HTTP_ENABLED = 3301,
	IDC_HTTP_PORT_LABEL = 3302,
	IDC_HTTP_PORT = 3303,
	IDC_HTTP_USERNAME_LABEL = 3304,
	IDC_HTTP_USERNAME = 3305,
	IDC_HTTP_PASSWORD_LABEL = 3306,
	IDC_HTTP_PASSWORD = 3307,
	IDC_HTTP_ALLOW_DOWNLOAD = 3308,
	IDC_HTTP_HOME_LABEL = 3309,
	IDC_HTTP_HOME = 3310,
	IDC_HTTP_BROWSE = 3311,

	IDC_ETP_ENABLED = 3401,
	IDC_ETP_PORT_LABEL = 3402,
	IDC_ETP_PORT = 3403,
	IDC_ETP_USERNAME_LABEL = 3404,
	IDC_ETP_USERNAME = 3405,
	IDC_ETP_PASSWORD_LABEL = 3406,
	IDC_ETP_PASSWORD = 3407,
	IDC_ETP_ALLOW_DOWNLOAD = 3408,
	IDC_ETP_WELCOME_LABEL = 3409,
	IDC_ETP_WELCOME = 3410,

	IDC_FOLDERS_LIST = 3501,
	IDC_FOLDERS_ADD = 3502,
	IDC_FOLDERS_REMOVE = 3503,
	IDC_FOLDERS_MONITOR = 3504,

	IDC_EXCLUDE_ENABLED = 3601,
	IDC_EXCLUDE_LIST = 3602,
	IDC_EXCLUDE_ADD = 3603,
	IDC_EXCLUDE_REMOVE = 3604,
	IDC_EXCLUDE_HIDDEN = 3605,
	IDC_EXCLUDE_SYSTEM = 3606,
	IDC_EXCLUDE_NOTE = 3607,

	IDC_VIEW_FULL_ROW = 3701,
	IDC_VIEW_ALTERNATE_ROW = 3702,
	IDC_VIEW_DOUBLE_BUFFER = 3703,
	IDC_VIEW_FONT = 3704,
	IDC_VIEW_FONT_LABEL = 3705,
	IDC_VIEW_ZOOM = 3706,
	IDC_VIEW_FILTERS = 3707,
	IDC_VIEW_ZOOM_LABEL = 3708,

	IDC_KEYS_LIST = 3801,
	IDC_KEYS_ADD = 3802,
	IDC_KEYS_REMOVE = 3803,
	IDC_KEYS_RESET = 3804,
	IDC_KEYS_NOTE = 3805,

	IDC_ORG_ITEM_LIST = 1009,
	IDC_ORG_ITEM_NEW = 1010,
	IDC_ORG_ITEM_EDIT = 1011,
	IDC_ORG_ITEM_DELETE = 1012,
	IDC_ORG_ITEM_MOVE_UP = 1013,
	IDC_ORG_ITEM_MOVE_DOWN = 1014,
	IDC_ORG_ITEM_IMPORT = 1015,
	IDC_ORG_ITEM_EXPORT = 1016,
	IDC_ORG_ITEM_RESET = 1018,
	IDC_ORG_LIST = 3950,
	IDC_ORG_ADD = 3951,
	IDC_ORG_EDIT = 3952,
	IDC_ORG_REMOVE = 3953,
	IDC_ORG_MOVE_UP = 3954,
	IDC_ORG_MOVE_DOWN = 3955,

	IDC_ENTRY_NAME_LABEL = 3960,
	IDC_ENTRY_NAME = 3961,
	IDC_ENTRY_SEARCH_LABEL = 3962,
	IDC_ENTRY_SEARCH = 3963,
	IDC_ENTRY_MACRO_LABEL = 3964,
	IDC_ENTRY_MACRO = 3965,

	IDC_INPUT_PROMPT = 3970,
	IDC_INPUT_EDIT = 3971,
	IDC_ADV_SEARCH = 3980,
	IDC_ADV_CASE = 3981,
	IDC_ADV_WHOLE_WORD = 3982,
	IDC_ADV_PATH = 3983,
	IDC_ADV_REGEX = 3984,
	IDC_ADV_DIACRITICS = 3985,
	IDC_ADV_NOTE = 3986,
};

constexpr UINT kMsgPageCommit = WM_APP + 40;
constexpr UINT kMsgPageChanged = WM_APP + 41;

constexpr DWORD kChildStyle = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_GROUP;
constexpr DWORD kStaticStyle = WS_CHILD | WS_VISIBLE | SS_LEFT;

void AddStatic(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
			   const wchar_t* text)
{
	builder.AddItem(kStaticStyle, 0, x, y, cx, cy, id, L"Static", text);
}

void AddCheck(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
			  const wchar_t* text)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, x, y, cx, cy, id,
					L"Button", text);
}

void AddButton(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
			   const wchar_t* text, bool default_button = false)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP |
						(default_button ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
					0, x, y, cx, cy, id, L"Button", text);
}

void AddEdit(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
			 const wchar_t* text, DWORD dwExtraStyle = 0)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | dwExtraStyle,
					WS_EX_CLIENTEDGE, x, y, cx, cy, id, L"Edit", text);
}

void AddListBox(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | WS_VSCROLL |
						LBS_NOINTEGRALHEIGHT | LBS_NOTIFY,
					WS_EX_CLIENTEDGE, x, y, cx, cy, id, L"ListBox", nullptr);
}

void AddCombo(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, x, y, cx,
					cy, id, L"ComboBox", nullptr);
}

void AddComboEditable(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
					  const wchar_t* text)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWN | CBS_AUTOHSCROLL |
						WS_VSCROLL,
					0, x, y, cx, cy, id, L"ComboBox", text);
}

void AddTab(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | TCS_TABS, 0, x, y, cx, cy, id,
					L"SysTabControl32", nullptr);
}

void AddTree(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_NOHSCROLL | TVS_HASBUTTONS |
						TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS,
					0, x, y, cx, cy, id, L"SysTreeView32", nullptr);
}

void AddShellTree(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(0x56030232u, 0x00000204u, x, y, cx, cy, id, L"SysTreeView32", nullptr);
}
void AddShellTab(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id)
{
	builder.AddItem(0x56000040u, 0x00000004u, x, y, cx, cy, id, L"SysTabControl32", nullptr);
}
void AddShellButton(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
					const wchar_t* text, DWORD dwStyle)
{
	builder.AddItem(dwStyle, 0x00000004u, x, y, cx, cy, id, L"Button", text);
}

void AddThreeState(DialogTemplateBuilder& builder, short x, short y, short cx, short cy, WORD id,
				   const wchar_t* text)
{
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTO3STATE, 0, x, y, cx, cy, id,
					L"Button", text);
}

void SetDlgText(HWND dlg, int id, const std::wstring& text)
{
	::SetDlgItemTextW(dlg, id, text.c_str());
}

struct OptionsTreeNodeSpec {
	const wchar_t* m_pText;
	int m_nNode;
	int m_nPage;
};
constexpr OptionsTreeNodeSpec kOptionsRootNodes[] = {
	{L"General", 0, kPageGeneral},	   {L"UI", 1, kPageView},
	{L"History", 9, kPageView},		   {L"Indexes", 10, kPageIndexes},
	{L"ETP/FTP Server", 16, kPageEtp}, {L"HTTP Server", 17, kPageHttp},
};
constexpr int kOptionsRootCount =
	static_cast<int>(sizeof(kOptionsRootNodes) / sizeof(kOptionsRootNodes[0]));
constexpr int kOptionsNodeCount = 18;

const wchar_t* const kOptionsNodeTitles[kOptionsNodeCount] = {
	L"General",		   L"UI",		  L"Home",		   L"Search",
	L"Results",		   L"View",		  L"Context Menu", L"Fonts and Colors",
	L"Keyboard",	   L"History",	  L"Indexes",	   L"NTFS",
	L"ReFS",		   L"Folders",	  L"File Lists",   L"Exclude",
	L"ETP/FTP Server", L"HTTP Server"};
struct OptionsTreeChildSpec {
	const wchar_t* m_pText;
	int m_nNode;
};
constexpr OptionsTreeChildSpec kOptionsUiChildren[] = {
	{L"Home", 2},		  {L"Search", 3},			{L"Results", 4}, {L"View", 5},
	{L"Context Menu", 6}, {L"Fonts and Colors", 7}, {L"Keyboard", 8}};
constexpr OptionsTreeChildSpec kOptionsIndexChildren[] = {
	{L"NTFS", 11}, {L"ReFS", 12}, {L"Folders", 13}, {L"File Lists", 14}, {L"Exclude", 15}};
constexpr int kOptionsTreeNodeCount = 6 + 7 + 5;

int OptionsNodePage(int node)
{
	if (node < 0 || node >= kOptionsNodeCount) {
		return kPageGeneral;
	}
	switch (node) {
	case 0:
		return kPageGeneral;
	case 1:
		return kPageUi;
	case 2:
		return kPageHome;
	case 3:
		return kPageSearch;
	case 4:
		return kPageResults;
	case 5:
		return kPageView;
	case 6:
		return kPageContextMenu;
	case 7:
		return kPageFonts;
	case 8:
		return kPageKeyboard;
	case 9:
		return kPageHistory;
	case 10:
		return kPageIndexes;
	case 11:
		return kPageNtfs;
	case 12:
		return kPageRefs;
	case 13:
		return kPageFolders;
	case 14:
		return kPageFileLists;
	case 15:
		return kPageExclude;
	case 16:
		return kPageEtp;
	case 17:
		return kPageHttp;
	default:
		return kPageView;
	}
}

bool IsSemanticPageNode(int node)
{

	return node >= 0 && node < kOptionsNodeCount;
}

const wchar_t* OptionsNodeTitle(int node)
{
	if (node < 0 || node >= kOptionsNodeCount) {
		return L"General";
	}
	return kOptionsNodeTitles[node];
}

const wchar_t* OptionsPageTabTitle(int node)
{
	return OptionsNodeTitle(node);
}

struct OptionsContext {
	bool m_bModeless = false;
	Settings* m_pSettings = nullptr;

	std::wstring m_wstrIniPath;
	HINSTANCE m_hInstance = nullptr;
	HWND m_hDialog = nullptr;
	HWND m_hTab = nullptr;
	HWND m_hTree = nullptr;
	HWND m_hPages[kOptionsNodeCount] = {};

	short m_nContentX = 0;
	short m_nContentY = 0;
	short m_nContentW = 300;
	short m_nContentH = 210;
	int m_nCurrentNode = 0;
	int m_nCurrent = 0;
	int m_nInitial = 0;
	int m_nLanguageAtOpen = 0;
	Settings m_Snapshot;
	bool m_bHasSnapshot = false;
	Settings m_Applied;
	bool m_bHasApplied = false;
	bool m_bCreatingPage = false;
	std::function<void()> m_pApplyLive;
};

struct PageContext {
	OptionsContext* m_pOwner = nullptr;
	int m_nPage = 0;
	int m_nNode = 0;
	int m_nFontsState = 0;
};

namespace {
const char kHelpBodySearch[] =
	"\r\nOperators:\r\n\tspace\tAND\r\n\t|\tOR\r\n\t!\tNOT\r\n\t< >\tGrouping\r\n\t\" \"\tSearch for an exact phrase.\r\n\r\nWildcards:\r\n\t*\tMatches zero or more characters.\r\n\t?\tMatches one character.\r\n\r\nMacros:\r\n\tquot:\tLiteral double quote (\")\r\n\tapos:\tLiteral apostrophe (')\r\n\tamp:\tLiteral ampersand (&)\r\n\tlt:\tLiteral less than (<)\r\n\tgt:\tLiteral greater than (>)\r\n\t#<n>:\tLiteral unicode character <n> in decimal.\r\n\t#x<n>:\tLiteral unicode character <n> in hexadecimal.\r\n\taudio:\tSearch for audio files.\r\n\tzip:\tSearch for compressed files.\r\n\tdoc:\tSearch for document files.\r\n\texe:\tSearch for executable files.\r\n\tpic:\tSearch for picture files.\r\n\tvideo:\tSearch for video files.\r\n\r\nModifiers:\r\n\tascii:\tEnable fast ASCII case comparisons.\r\n\tcase:\tMatch case.\r\n\tdiacritics:\tMatch diacritical marks.\r\n\tendwith:\tFilenames (including extension) ending with text.\r\n\tfile:\tMatch files only.\r\n\tfolder:\tMatch folders only.\r\n\tpath:\tMatch path and file name.\r\n\tregex:\tEnable regex.\r\n\tstartwith:\tSearch for filenames starting with text.\r\n\tutf8:\tDisable fast ASCII case comparisons.\r\n\twfn:\tMatch the whole filename.\r\n\twholefilename:\tMatch the whole filename.\r\n\twholeword:\tMatch whole words only.\r\n\twildcards:\tEnable wildcards.\r\n\tww:\tMatch whole words only.\r\n\tDisable a modifier with the no prefix.\r\n\r\nFunctions:\r\n\talbum:<text>\tSearch media for album metadata.\r\n\tansicontent:<text>\tSearch ANSI file content for text.\r\n\tartist:<text>\tSearch media for artist metadata.\r\n\tattrib:<attributes>\tSearch for files and folders with the specified file attributes.\r\n\tattribdupe:\tFind files and folders with the same attributes.\r\n\tattributes:<attributes>\tSearch for files and folders with the specified file attributes.\r\n\tbitdepth:<bitdepth>\tFind images with the specified bits per pixel.\r\n\tchild:<filename>\tSearch for folders that contain a child with a matching filename.\r\n\tchildcount:<count>\tSearch for folders that contain the specified number of subfolders and files.\r\n\tchildfilecount:<count>\tSearch for folders that contain the specified number of files.\r\n\tchildfoldercount:<n>\tSearch for folders that contain the specified number of subfolders.\r\n\tcomment:<text>\tSearch media for comment metadata.\r\n\tcontent:<text>\tSearch file content for text.\r\n\tcount:<max>\tLimit the number of results to max.\r\n\tdateaccessed:<date>\tSearch for files and folders with the specified date accessed.\r\n\tdatecreated:<date>\tSearch for files and folders with the specified date created.\r\n\tdatemodified:<date>\tSearch for files and folders with the specified date modified.\r\n\tdaterun:<date>\tSearch for files and folders with the specified date run.\r\n\tda:<date>\tSearch for files and folders with the specified date accessed.\r\n\tdadupe:\tFind files and folders with the same date accessed.\r\n\tdc:<date>\tSearch for files and folders with the specified date created.\r\n\tdcdupe:\tFind files and folders with the same date created.\r\n\tdimensions:<w>X<h>\tFind images with the specified width and height.\r\n\tdm:<date>\tSearch for files and folders with the specified date modified.\r\n\tdmdupe:\tFind files and folders with the same date modified.\r\n\tdr:<date>\tSearch for files and folders with the specified date run.\r\n\tdupe:\tSearch for duplicated filenames.\r\n\tempty:\tSearch for empty folders.\r\n\text:<ext1;ext2;...>\tSearch for files with a matching extension in the specified semicolon delimited extension list.\r\n\tfilelist:<fn1|fn2|...>\tSearch for a list of file names in the specified pipe (|) delimited file list.\r\n\tfilelistfilename:<name>\tSearch for files and folders belonging to the file list filename.\r\n\tfrn:<frn>\tSearch for files and folders with the specified File Reference Number.\r\n\tfsi:<index>\tSearch for files and folders in the specified zero-based internal file system index.\r\n\tgenre:<text>\tSearch media for genre metadata.\r\n\theight:<height>\tFind images with the specified height in pixels.\r\n\tinfolder:<path>\tSearch for files and folders in the specified path, excluding subfolders.\r\n\tlen:<length>\tSearch for files and folders that match the specified filename length.\r\n\tnamepartdupe:\tSearch for files and folders with the same name part.\r\n\torientation:<type>\tSearch for images with the specified orientation (landscape or portrait).\r\n\tparent:<path>\tSearch for files and folders in the specified path, excluding subfolders.\r\n\tparents:<count>\tSearch for files and folders with the specified number of parent folders.\r\n\trc:<date>\tSearch for files and folders with the specified recently changed date.\r\n\trecentchange:<date>\tSearch for files and folders with the specified recently changed date.\r\n\troot:\tSearch for files and folders with no parent folders.\r\n\truncount:<count>\tSearch for files and folders with the specified run count.\r\n\tshell:<name>\tSearch for a known shell folder name, including subfolders and files.\r\n\tsize:<size>\tSearch for files with the specified size in bytes.\r\n\tsizedupe:\tSearch for duplicated sizes.\r\n\ttitle:<text>\tSearch media for title metadata.\r\n\ttrack:<number>\tFind media files with the specified track number.\r\n\ttype:<type>\tSearch for files and folders with the specified type.\r\n\tutf16content:<text>\tSearch UTF-16 file content for text.\r\n\tutf16becontent:<text>\tSearch UTF-16 Big Endian file content for text.\r\n\tutf8content:<text>\tSearch UTF-8 file content for text.\r\n\twidth:<width>\tFind images with the specified width in pixels.\r\n\r\nFunction Syntax:\r\n\tfunction:value\tEqual to value.\r\n\tfunction:<=value\tLess than or equal to value.\r\n\tfunction:<value\tLess than value.\r\n\tfunction:=value\tEqual to value.\r\n\tfunction:>value\tGreater than value.\r\n\tfunction:>=value\tGreater than or equal to value.\r\n\tfunction:start..end\tIs in the range of values from start to end.\r\n\tfunction:start-end\tIs in the range of values from start to end.\r\n\r\nSize Syntax:\r\n\tsize[kb|mb|gb]\r\n\r\nSize Constants:\r\n\tempty\r\n\ttiny\t0 KB < size <= 10 KB\r\n\tsmall\t10 KB < size <= 100 KB\r\n\tmedium\t100 KB < size <= 1 MB\r\n\tlarge\t1 MB < size <= 16 MB\r\n\thuge\t16 MB < size <= 128 MB\r\n\tgigantic\tsize > 128 MB\r\n\tunknown\r\n\r\nDate Syntax:\r\n\tyear\r\n\tmonth/year or year/month depending on locale settings\r\n\tday/month/year, month/day/year or year/month/day depending on locale settings\r\n\tYYYY[-MM[-DD[Thh[:mm[:ss[.sss]]]]]]\r\n\tYYYYMM[DD[Thh[mm[ss[.sss]]]]]\r\n\r\nDate Constants:\r\n\ttoday\r\n\tyesterday\r\n\ttomorrow\r\n\t<last|past|prev|current|this|coming|next><year|month|week>\r\n\t<last|past|prev|coming|next><x><years|months|weeks|days|hours|minutes|mins|seconds|secs>\r\n\tjanuary|february|march|april|may|june|july|august|september|october|november|december\r\n\tjan|feb|mar|apr|may|jun|jul|aug|sep|oct|nov|dec\r\n\tsunday|monday|tuesday|wednesday|thursday|friday|saturday\r\n\tsun|mon|tue|wed|thu|fri|sat\r\n\tunknown\r\n\r\nAttribute Constants:\r\n\tA\tArchive\r\n\tC\tCompressed\r\n\tD\tDirectory\r\n\tE\tEncrypted\r\n\tH\tHidden\r\n\tI\tNot content indexed\r\n\tL\tReparse point\r\n\tN\tNormal\r\n\tO\tOffline\r\n\tP\tSparse file\r\n\tR\tRead only\r\n\tS\tSystem\r\n\tT\tTemporary\r\n\tV\tDevice";
const char kHelpBodyRegex[] =
	"\r\nRegex Syntax:\r\n\r\na|b\tMatches a or b\r\ngr(a|e)y\tMatches gray or grey\r\n.\tMatches any single character\r\n[abc]\tMatches a single character a, b or c\r\n[^abc]\tMatches any single character except a, b or c\r\n[a-z]\tMatches a single character in the range a to z\r\n[a-zA-Z]\tMatches a single character in the range a to z or A to Z\r\n^\tMatches the start of the filename\r\n$\tMatches the end of the filename\r\n( )\tDefines a marked subexpression\r\n\\n\tMatches what the nth marked subexpression matched, where n is a digit from 1 to 9\r\n\\b\tMatch word boundaries\r\n*\tMatches the preceding element zero or more times\r\n?\tMatches the preceding element zero or one times\r\n+\tMatches the preceding element one or more times\r\n*?\tLazily matches the preceding element zero or more times\r\n+?\tLazily matches the preceding element one or more times\r\n{x}\tMatches the preceding element x times\r\n{x,}\tMatches the preceding element x or more times\r\n{x,y}\tMatches the preceding element between x and y times\r\n\\\tEscape special character\r\n";
const char kHelpBodyCmdLine[] =
	"\r\nEverything.exe [filename] [-options]\r\n\r\nfilename\tOpen the specified file list.\r\n\r\n-?\tShow this help.\r\n-admin\tRun \"Everything\" as Administrator.\r\n-admin-server-share-links\tUse \\\\Server\\C$ links for ETP connections.\r\n-app-data\tStore data in application data.\r\n-bookmark <name>\tOpen a bookmark.\r\n-case\tEnable case matching.\r\n-choose-language\tShow the language selection page.\r\n-choose-volumes\tDo not automatically index volumes.\r\n-close\tClose the current search window.\r\n-config <filename>\tThe filename of the ini file.\r\n-connect <user:pass@host:port>\tConnect to an ETP server.\r\n-console\tShow the debugging console.\r\n-copyto <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n-create-file-list <filename> <path>\tCreate a file list of a path.\r\n-create-file-list-exclude-files <list>\texclude the semicolon delimited wildcard filter for files.\r\n-create-file-list-exclude-folders <list>\texclude the semicolon delimited wildcard filter for folders.\r\n-create-file-list-include-only-files <list>\tinclude only the semicolon delimited wildcard filter for files.\r\n-create-usn-journal <volume> <max-size-bytes> <allocation-delta-bytes>\r\n-db <filename>\tThe filename of the database.\r\n-debug\tShow the debugging console.\r\n-debug-log\tLog debugging information to disk\r\n-delete-usn-journal <volume>\tDelete a USN Journal.\r\n-details\tShow results in detail view.\r\n-diacritics\tEnable diacritics matching.\r\n-disable-run-as-admin\tDisable run as administrator.\r\n-disable-update-notification\tDisable update notification on startup.\r\n-drive-links\tUse C: links for ETP connections.\r\n-edit <filename>\tOpen a file list with the file list editor.\r\n-enable-run-as-admin\tEnable run as administrator.\r\n-enable-update-notification\tEnable update notification on startup.\r\n-exit\tExit \"Everything\".\r\n-first-instance\tOnly run if this is the first instance of \"Everything\".\r\n-filelist <filename>\tOpen a file list.\r\n-filename <filename>\tSearch for a file or folder by filename.\r\n-filter <name>\tSelect a search filter.\r\n-focus-bottom-result\tFocus the bottom result.\r\n-focus-last-run-result\tFocus the last run result.\r\n-focus-most-run-result\tFocus the most run result.\r\n-focus-results\tFocus the result list.\r\n-focus-top-result\tFocus the top result.\r\n-ftp-links\tUse ftp://host/C: links for ETP connections.\r\n-fullscreen\tShow the search window fullscreen.\r\n-h\tShow this help.\r\n-help\tShow this help.\r\n-home\tOpen the home search.\r\n-install <location>\tInstall \"Everything\" to a new location.\r\n-install-client-service\tInstall the \"Everything\" client as a service.\r\n-install-config <filename>\tInstall the specified ini file.\r\n-install-desktop-shortcut\tInstall desktop shortcut.\r\n-install-efu-association\tInstall EFU file association.\r\n-install-folder-context-menu\tInstall folder context menus.\r\n-install-quick-launch-shortcut\tInstall Quick Launch shortcut.\r\n-install-run-on-system-startup\tInstall \"Everything\" from the system startup.\r\n-install-service\tInstall and start the \"Everything\" service.\r\n-install-service-pipe-name <name>\tUse the specified name for the \"Everything\" service pipe name.\r\n-install-service-security-descriptor\tSpecify the pipe security descriptor.\r\n-install-start-menu-shortcuts\tInstall \"Everything\" shortcuts from the Start menu.\r\n-install-url-protocol\tInstall URL Protocol.\r\n-instance <name>\tThe name of the \"Everything\" instance.\r\n-l\tLoad the local database.\r\n-language <langID>\tSet the language to the specified language ID.\r\n-load-delay <milliseconds>\tThe delay in milliseconds before loading the database.\r\n-local\tLoad the local database.\r\n-matchpath\tEnable full path matching.\r\n-maximized\tMaximize the search window.\r\n-minimized\tMinimize the search window.\r\n-moveto <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n-name-part <filename>\tSearch for the name part of a filename.\r\n-newwindow\tCreate a new search window.\r\n-noapp-data\tStore data in executable location.\r\n-nocase\tDisable case matching.\r\n-nodb\tDo not save to or load from the \"Everything\" database file.\r\n-nodiacritics\tDisable diacritics matching.\r\n-nofullscreen\tShow the search window in a window.\r\n-nomatchpath\tDisable full path matching.\r\n-nomaximized\tUnmaximize the search window.\r\n-nominimized\tUnminimize the search window.\r\n-nonewwindow\tShow an existing search window.\r\n-noontop\tDisable always on top.\r\n-noregex\tDisable Regex.\r\n-noverbose\tDisplay only basic debug messages.\r\n-nowholeword\tDisable match whole word.\r\n-noww\tDisable match whole word.\r\n-ontop\tEnable always on top.\r\n-p <path>\tSearch for a path.\r\n-parent <path>\tSearch for files and folders in the specified folder.\r\n-parentpath <path>\tSearch for the parent of a path.\r\n-path <path>\tSearch for a path.\r\n-quit\tExit \"Everything\".\r\n-read-only\tLoads the database in read-only mode.\r\n-regex\tEnable Regex.\r\n-reindex\tForce database rebuild.\r\n-rename <filename1> <...>\tShow the multi-file renamer with the specified filenames.\r\n-rescan-all\tRescan all folder indexes.\r\n-s <text>\tSet the search.\r\n-search <text>\tSet the search.\r\n-search-file-list <filename>\tSearch the specified text file for a list of file names.\r\n-select <filename>\tFocus and select the specified result.\r\n-server-share-links\tUse \\\\Server\\C: links for ETP connections.\r\n-service-pipe-name <name>\tconnect to the service pipe with the specified name.\r\n-sort <name>\tSet the sort to the specified name.\r\n-sort-ascending\tSort ascending.\r\n-sort-descending\tSort descending.\r\n-start-client-service\tStart the \"Everything\" client service.\r\n-start-service\tStart the \"Everything\" service.\r\n-startup\tRun \"Everything\" in the background.\r\n-stop-client-service\tStop the \"Everything\" client service.\r\n-stop-service\tStop the \"Everything\" service.\r\n-svc\tRun \"Everything\" as a service.\r\n-svc-pipe-name <name>\tHost the pipe server with the specified name.\r\n-svc-security-descriptor <sd>\tHost the pipe server with the security descriptor.\r\n-thumbnail-size <size>\tSpecify the size of thumbnails in pixels.\r\n-thumbnails\tShow results in thumbnail view.\r\n-toggle-window\tHides the current foreground search window or shows the search window.\r\n-uninstall [path]\tUninstall \"Everything\" from the specified path.\r\n-uninstall-client-service\tUninstall the \"Everything\" client service.\r\n-uninstall-desktop-shortcut\tUninstall desktop shortcut.\r\n-uninstall-efu-association\tUninstall EFU file association.\r\n-uninstall-folder-context-menu\tUninstall folder context menus.\r\n-uninstall-quick-launch-shortcut\tUninstall Quick Launch shortcut.\r\n-uninstall-run-on-system-startup\tRemove \"Everything\" from the system startup.\r\n-uninstall-service\tUninstall the \"Everything\" service.\r\n-uninstall-start-menu-shortcuts\tUninstall \"Everything\" shortcuts from the Start menu.\r\n-uninstall-url-protocol\tUninstall URL Protocol.\r\n-uninstall-user\tUninstall user files.\r\n-update\tSave the database to disk.\r\n-url <[es:]search>\tSet the search from an ES: URL.\r\n-verbose\tDisplay all debug messages.\r\n-wholeword\tEnable match whole word.\r\n-ww\tEnable match whole word.";

struct HelpTextKind {
	const char* m_pBody;
	const wchar_t* m_pTitle;
	int m_nClientW96;
	int m_nClientH96;
};
const HelpTextKind kHelpTextKinds[] = {
	{kHelpBodySearch, L"Search Syntax - Everything", 640, 480},
	{kHelpBodyRegex, L"Regex Syntax - Everything", 512, 384},
	{kHelpBodyCmdLine, L"Command Line Options - Everything", 512, 480},
};
HWND g_hHelpTextWnd[3] = {};

LRESULT CALLBACK HelpTextWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_SIZE: {
		HWND edit = reinterpret_cast<HWND>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (edit) {
			::MoveWindow(edit, 0, 0, LOWORD(lparam), HIWORD(lparam), TRUE);
		}
		return 0;
	}
	case WM_SETFOCUS: {
		HWND edit = reinterpret_cast<HWND>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (edit) {
			::SetFocus(edit);
		}
		return 0;
	}
	case WM_COMMAND:
		if (LOWORD(wparam) == IDCANCEL) {
			::DestroyWindow(hwnd);
			return 0;
		}
		break;
	case WM_CLOSE:
		::DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		if (HANDLE hFont = ::RemovePropW(hwnd, L"EV_HELP_FONT")) {
			::DeleteObject(hFont);
		}
		for (int i = 0; i < 3; ++i) {
			if (g_hHelpTextWnd[i] == hwnd) {
				g_hHelpTextWnd[i] = nullptr;
			}
		}
		return 0;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

void EnsureHelpTextClass(HINSTANCE instance)
{
	static ATOM atom = 0;
	if (atom) {
		return;
	}
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = HelpTextWndProc;
	wc.hInstance = instance;
	wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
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
	wc.lpszClassName = L"EVERYTHING_HELP";
	atom = ::RegisterClassExW(&wc);
}
}

struct OptionsVolumeRow {
	std::wstring m_wstrGuid;
	std::wstring m_wstrPath;
	std::wstring m_wstrRoot;
	std::wstring m_wstrIncludeOnly;
	std::wstring m_wstrLabel;
	int m_nInclude = 1;
	int m_nMonitor = 1;
	int m_nLoadRecent = 0;
	bool m_bJournalVisible = false;
	bool m_bAccessDenied = false;
	// True when the row came from the saved settings (and so must be written
	// back), false for a volume only discovered by enumeration.  Discovered
	// rows are shown but not persisted unless the user edits them.
	bool m_bFromSettings = false;
	bool m_bModified = false;
};

struct VolumePageIds {
	int m_nList = 0, m_nRemove = 0, m_nGroup = 0, m_nInclude = 0, m_nIncludeOnly = 0,
		m_nJournal = 0, m_nMaxSize = 0, m_nAllocDelta = 0, m_nLoadRecent = 0, m_nMonitor = 0,
		m_nAccessDenied = 0, m_nIcon = 0, m_nAutoFixed = 0, m_nAutoRemovable = 0,
		m_nAutoOffline = 0;
};

static VolumePageIds NtfsPageIds()
{
	return VolumePageIds{1234, 1235, 1233, 1246, 1248, 1239, 1242, 1245,
						 1250, 1249, 1251, 1252, 1236, 1237, 1238};
}
static VolumePageIds RefsPageIds()
{
	return VolumePageIds{1254, 1255, 1253, 1266, 1268, 1259, 1262, 1265,
						 1270, 1269, 1271, 1272, 1256, 1257, 1258};
}

static std::vector<OptionsVolumeRow> g_vecNtfsVolumeRows;
static std::vector<OptionsVolumeRow> g_vecRefsVolumeRows;
static int g_nNtfsVolumeSel = -1;
static int g_nRefsVolumeSel = -1;
static std::vector<std::wstring> g_vecFileLists;
static std::vector<int> g_vecFileListMonitors;
static int g_nFileListSel = -1;

static std::vector<OptionsVolumeRow>& VolumeRows(bool bRefs)
{
	return bRefs ? g_vecRefsVolumeRows : g_vecNtfsVolumeRows;
}
static int& VolumeSel(bool bRefs)
{
	return bRefs ? g_nRefsVolumeSel : g_nNtfsVolumeSel;
}

static std::wstring TrimTrailingSlash(const std::wstring& in)
{
	std::wstring out = in;
	while (!out.empty() && out.back() == static_cast<wchar_t>(0x5C)) {
		out.pop_back();
	}
	return out;
}

static std::wstring VolumeDisplayLabel(const std::wstring& root_path)
{
	wchar_t label[MAX_PATH + 1] = {};
	wchar_t root_dir[MAX_PATH + 8] = {};
	std::wstring dir = root_path;
	if (!dir.empty()) {
		dir += static_cast<wchar_t>(0x5C);
	}
	::lstrcpynW(root_dir, dir.c_str(), static_cast<int>(std::size(root_dir)));
	if (!::GetVolumeInformationW(root_dir, label, static_cast<DWORD>(std::size(label)), nullptr,
								 nullptr, nullptr, nullptr, 0)
		|| label[0] == 0)
	{
		::lstrcpynW(label, L"Local Disk", static_cast<int>(std::size(label)));
	}
	return std::wstring(label) + L" (" + root_path + L")";
}

static const ev::index::Volume* FindVolumeByRootPath(const std::vector<ev::index::Volume>& vols,
													 const std::wstring& path)
{
	const std::wstring norm = TrimTrailingSlash(path);
	if (norm.empty()) {
		return nullptr;
	}
	for (const ev::index::Volume& v : vols) {
		if (::_wcsicmp(TrimTrailingSlash(v.root_path).c_str(), norm.c_str()) == 0) {
			return &v;
		}
	}
	return nullptr;
}

static void BuildVolumeRowsFromSettings(bool bRefs, const Settings& s)
{
	std::vector<OptionsVolumeRow>& rows = VolumeRows(bRefs);
	rows.clear();

	ev::index::VolumeEnumOptions enum_opt;
	enum_opt.include_removable = true;
	enum_opt.include_cdrom = false;
	enum_opt.include_network = false;
	const std::vector<ev::index::Volume> enum_vols = ev::index::EnumerateVolumes(enum_opt);
	const std::vector<std::wstring>& guids = bRefs ? s.refs_volume_guids : s.ntfs_volume_guids;
	const std::vector<std::wstring>& paths = bRefs ? s.refs_volume_paths : s.ntfs_volume_paths;
	const std::vector<std::wstring>& roots = bRefs ? s.refs_volume_roots : s.ntfs_volume_roots;
	const std::vector<std::wstring>& onlys =
		bRefs ? s.refs_volume_include_onlys : s.ntfs_volume_include_onlys;
	const std::vector<int>& includes = bRefs ? s.refs_volume_includes : s.ntfs_volume_includes;
	const std::vector<int>& monitors = bRefs ? s.refs_volume_monitors : s.ntfs_volume_monitors;
	const std::vector<int>& recents =
		bRefs ? s.refs_volume_load_recent_changes : s.ntfs_volume_load_recent_changes;
	const size_t n = guids.size();
	for (size_t i = 0; i < n; ++i) {
		OptionsVolumeRow row;
		row.m_wstrGuid = TrimTrailingSlash(guids[i]);
		row.m_wstrPath = i < paths.size() ? paths[i] : std::wstring();
		row.m_wstrRoot = i < roots.size() ? roots[i] : std::wstring();
		row.m_wstrIncludeOnly = i < onlys.size() ? onlys[i] : std::wstring();
		row.m_nInclude = i < includes.size() ? includes[i] : 1;
		row.m_nMonitor = i < monitors.size() ? monitors[i] : 1;
		row.m_nLoadRecent = i < recents.size() ? recents[i] : 0;
		row.m_wstrLabel = VolumeDisplayLabel(row.m_wstrPath);
		row.m_bFromSettings = true;
		if (const ev::index::Volume* v = FindVolumeByRootPath(enum_vols, row.m_wstrPath)) {
			row.m_bJournalVisible = v->journal_enabled;
			row.m_bAccessDenied = !v->journal_enabled;
		}
		rows.push_back(row);
	}
	if (!rows.empty()) {
		return;
	}

	for (const ev::index::Volume& v : enum_vols) {
		if (bRefs ? !v.refs : !v.ntfs) {
			continue;
		}
		OptionsVolumeRow row;
		row.m_wstrGuid = TrimTrailingSlash(v.mount_path);
		row.m_wstrPath = TrimTrailingSlash(v.root_path);
		if (row.m_wstrPath.empty()) {
			continue;
		}
		row.m_wstrLabel = VolumeDisplayLabel(row.m_wstrPath);
		row.m_bJournalVisible = v.journal_enabled;
		row.m_bAccessDenied = !v.journal_enabled;
		rows.push_back(row);
	}
}

static void SaveVolumeRowFromControls(HWND dlg, bool bRefs, int idx)
{
	std::vector<OptionsVolumeRow>& rows = VolumeRows(bRefs);
	if (idx < 0 || static_cast<size_t>(idx) >= rows.size()) {
		return;
	}
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	OptionsVolumeRow& row = rows[static_cast<size_t>(idx)];
	const int include = ::IsDlgButtonChecked(dlg, ids.m_nInclude) == BST_CHECKED ? 1 : 0;
	const int monitor = ::IsDlgButtonChecked(dlg, ids.m_nMonitor) == BST_CHECKED ? 1 : 0;
	const int load_recent = ::IsDlgButtonChecked(dlg, ids.m_nLoadRecent) == BST_CHECKED ? 1 : 0;
	wchar_t gdt_b[2048] = {};
	const int gdt_n =
		::GetDlgItemTextW(dlg, ids.m_nIncludeOnly, gdt_b, static_cast<int>(std::size(gdt_b)));
	const std::wstring include_only(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
	if (include != row.m_nInclude
		|| monitor != row.m_nMonitor
		|| load_recent != row.m_nLoadRecent
		|| include_only != row.m_wstrIncludeOnly)
	{
		row.m_bModified = true;
	}
	row.m_nInclude = include;
	row.m_nMonitor = monitor;
	row.m_nLoadRecent = load_recent;
	row.m_wstrIncludeOnly = include_only;
}

static void LoadVolumeRowToControls(HWND dlg, bool bRefs, int idx)
{
	std::vector<OptionsVolumeRow>& rows = VolumeRows(bRefs);
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	const bool has = idx >= 0 && static_cast<size_t>(idx) < rows.size();
	if (HWND group = ::GetDlgItem(dlg, ids.m_nGroup)) {
		const std::wstring text =
			has ? (L"Settings for " + rows[static_cast<size_t>(idx)].m_wstrLabel)
				: (bRefs ? L"Settings for selected local ReFS volume"
						 : L"Settings for selected local NTFS volume");
		::SetWindowTextW(group, text.c_str());
	}
	if (!has) {
		const int ids_to_disable[] = {ids.m_nInclude, ids.m_nIncludeOnly, ids.m_nJournal,
									  ids.m_nMaxSize, ids.m_nAllocDelta,  ids.m_nLoadRecent,
									  ids.m_nMonitor};
		for (int id : ids_to_disable) {
			if (HWND h = ::GetDlgItem(dlg, id)) {
				::EnableWindow(h, FALSE);
			}
		}
		if (HWND denied = ::GetDlgItem(dlg, ids.m_nAccessDenied)) {
			::ShowWindow(denied, SW_HIDE);
		}
		if (HWND icon = ::GetDlgItem(dlg, ids.m_nIcon)) {
			::ShowWindow(icon, SW_HIDE);
		}
		return;
	}
	OptionsVolumeRow& row = rows[static_cast<size_t>(idx)];
	::CheckDlgButton(dlg, ids.m_nInclude, row.m_nInclude ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, ids.m_nMonitor, row.m_nMonitor ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, ids.m_nLoadRecent, row.m_nLoadRecent ? BST_CHECKED : BST_UNCHECKED);
	::SetDlgItemTextW(dlg, ids.m_nIncludeOnly, row.m_wstrIncludeOnly.c_str());
	::EnableWindow(::GetDlgItem(dlg, ids.m_nInclude), TRUE);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nIncludeOnly), TRUE);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nMonitor), TRUE);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nLoadRecent), row.m_bJournalVisible ? TRUE : FALSE);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nJournal), row.m_bJournalVisible ? TRUE : FALSE);

	::CheckDlgButton(dlg, ids.m_nJournal, row.m_bJournalVisible ? BST_CHECKED : BST_UNCHECKED);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nMaxSize), row.m_bJournalVisible ? TRUE : FALSE);
	::EnableWindow(::GetDlgItem(dlg, ids.m_nAllocDelta), row.m_bJournalVisible ? TRUE : FALSE);
	if (HWND denied = ::GetDlgItem(dlg, ids.m_nAccessDenied)) {
		::ShowWindow(denied, row.m_bAccessDenied ? SW_SHOW : SW_HIDE);
	}

	if (HWND icon = ::GetDlgItem(dlg, ids.m_nIcon)) {
		::ShowWindow(icon, row.m_bAccessDenied ? SW_SHOW : SW_HIDE);
	}

	::SetDlgItemTextW(dlg, ids.m_nMaxSize, L"32768");
	::SetDlgItemTextW(dlg, ids.m_nAllocDelta, L"4096");
}

static void FillVolumePage(HWND dlg, bool bRefs, const Settings& s)
{
	BuildVolumeRowsFromSettings(bRefs, s);
	for (const OptionsVolumeRow& row : VolumeRows(bRefs)) {
	}
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	std::vector<OptionsVolumeRow>& rows = VolumeRows(bRefs);
	if (HWND list = ::GetDlgItem(dlg, ids.m_nList)) {
		::SendMessageW(list, LB_RESETCONTENT, 0, 0);
		for (const OptionsVolumeRow& row : rows) {
			::SendMessageW(list, LB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(row.m_wstrLabel.c_str()));
		}
	}
	::CheckDlgButton(dlg, ids.m_nAutoFixed,
					 bRefs ? (s.auto_include_fixed_refs_volumes ? BST_CHECKED : BST_UNCHECKED)
						   : (s.auto_include_fixed_volumes ? BST_CHECKED : BST_UNCHECKED));
	::CheckDlgButton(dlg, ids.m_nAutoRemovable,
					 bRefs ? (s.auto_include_removable_refs_volumes ? BST_CHECKED : BST_UNCHECKED)
						   : (s.auto_include_removable_volumes ? BST_CHECKED : BST_UNCHECKED));
	::CheckDlgButton(dlg, ids.m_nAutoOffline,
					 bRefs ? (s.auto_remove_offline_refs_volumes ? BST_CHECKED : BST_UNCHECKED)
						   : (s.auto_remove_offline_ntfs_volumes ? BST_CHECKED : BST_UNCHECKED));
	int& sel = VolumeSel(bRefs);
	sel = rows.empty() ? -1 : 0;

	for (size_t i = 0; i < rows.size(); ++i) {
		if (!rows[i].m_bAccessDenied) {
			sel = static_cast<int>(i);
			break;
		}
	}
	if (HWND list = ::GetDlgItem(dlg, ids.m_nList)) {
		::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(sel), 0);
	}
	LoadVolumeRowToControls(dlg, bRefs, sel);
}

static void StoreVolumeRowsToSettings(bool bRefs, Settings& s)
{
	std::vector<std::wstring> guids, paths, roots, onlys;
	std::vector<int> includes, monitors, recents;
	for (const OptionsVolumeRow& row : VolumeRows(bRefs)) {
		if (!row.m_bFromSettings && !row.m_bModified) {
			continue;
		}
		guids.push_back(row.m_wstrGuid);
		paths.push_back(row.m_wstrPath);
		roots.push_back(row.m_wstrRoot);
		onlys.push_back(row.m_wstrIncludeOnly);
		includes.push_back(row.m_nInclude);
		monitors.push_back(row.m_nMonitor);
		recents.push_back(row.m_nLoadRecent);
	}
	if (bRefs) {
		s.refs_volume_guids = guids;
		s.refs_volume_paths = paths;
		s.refs_volume_roots = roots;
		s.refs_volume_include_onlys = onlys;
		s.refs_volume_includes = includes;
		s.refs_volume_monitors = monitors;
		s.refs_volume_load_recent_changes = recents;
	} else {
		s.ntfs_volume_guids = guids;
		s.ntfs_volume_paths = paths;
		s.ntfs_volume_roots = roots;
		s.ntfs_volume_include_onlys = onlys;
		s.ntfs_volume_includes = includes;
		s.ntfs_volume_monitors = monitors;
		s.ntfs_volume_load_recent_changes = recents;
	}
}

static void CommitVolumePage(HWND dlg, bool bRefs, Settings& s)
{
	SaveVolumeRowFromControls(dlg, bRefs, VolumeSel(bRefs));
	StoreVolumeRowsToSettings(bRefs, s);
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	const bool auto_fixed = ::IsDlgButtonChecked(dlg, ids.m_nAutoFixed) == BST_CHECKED;
	const bool auto_removable = ::IsDlgButtonChecked(dlg, ids.m_nAutoRemovable) == BST_CHECKED;
	const bool auto_offline = ::IsDlgButtonChecked(dlg, ids.m_nAutoOffline) == BST_CHECKED;
	if (bRefs) {
		s.auto_include_fixed_refs_volumes = auto_fixed;
		s.auto_include_removable_refs_volumes = auto_removable;
		s.auto_remove_offline_refs_volumes = auto_offline;
	} else {
		s.auto_include_fixed_volumes = auto_fixed;
		s.auto_include_removable_volumes = auto_removable;
		s.auto_remove_offline_ntfs_volumes = auto_offline;
	}
}

static void VolumeSelectionChanged(HWND dlg, bool bRefs)
{
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	HWND list = ::GetDlgItem(dlg, ids.m_nList);
	int& sel = VolumeSel(bRefs);
	if (!list) {
		return;
	}
	SaveVolumeRowFromControls(dlg, bRefs, sel);
	const int new_sel = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
	sel = new_sel;
	LoadVolumeRowToControls(dlg, bRefs, sel);
}

static void RemoveVolumeRow(HWND dlg, bool bRefs)
{
	const VolumePageIds ids = bRefs ? RefsPageIds() : NtfsPageIds();
	std::vector<OptionsVolumeRow>& rows = VolumeRows(bRefs);
	int& sel = VolumeSel(bRefs);
	if (sel < 0 || static_cast<size_t>(sel) >= rows.size()) {
		return;
	}
	rows.erase(rows.begin() + sel);
	if (HWND list = ::GetDlgItem(dlg, ids.m_nList)) {
		::SendMessageW(list, LB_DELETESTRING, static_cast<WPARAM>(sel), 0);
	}
	if (sel >= static_cast<int>(rows.size())) {
		sel = static_cast<int>(rows.size()) - 1;
	}
	if (HWND list = ::GetDlgItem(dlg, ids.m_nList)) {
		::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(sel), 0);
	}
	LoadVolumeRowToControls(dlg, bRefs, sel);
}

static void LoadFileListRowToControls(HWND dlg, int idx)
{
	const bool has = idx >= 0 && static_cast<size_t>(idx) < g_vecFileLists.size();
	if (HWND group = ::GetDlgItem(dlg, 1210)) {
		std::wstring name = L"Settings for selected filelist";
		if (has) {
			const size_t pos =
				g_vecFileLists[static_cast<size_t>(idx)].find_last_of(static_cast<wchar_t>(0x5C));
			name =
				L"Settings for " + (pos == std::wstring::npos
										? g_vecFileLists[static_cast<size_t>(idx)]
										: g_vecFileLists[static_cast<size_t>(idx)].substr(pos + 1));
		}
		::SetWindowTextW(group, name.c_str());
	}
	const int monitor = has && static_cast<size_t>(idx) < g_vecFileListMonitors.size()
							? g_vecFileListMonitors[static_cast<size_t>(idx)]
							: 0;
	if (HWND chk = ::GetDlgItem(dlg, 1211)) {
		::EnableWindow(chk, has ? TRUE : FALSE);
		::CheckDlgButton(dlg, 1211, monitor ? BST_CHECKED : BST_UNCHECKED);
	}
}

static void SaveFileListRowFromControls(HWND dlg, int idx)
{
	if (idx < 0 || static_cast<size_t>(idx) >= g_vecFileLists.size()) {
		return;
	}
	if (g_vecFileListMonitors.size() <= static_cast<size_t>(idx)) {
		g_vecFileListMonitors.resize(g_vecFileLists.size(), 0);
	}
	g_vecFileListMonitors[static_cast<size_t>(idx)] =
		::IsDlgButtonChecked(dlg, 1211) == BST_CHECKED ? 1 : 0;
}

static void FillFileListPage(HWND dlg, const Settings& s)
{
	g_vecFileLists = s.filelists;
	g_vecFileListMonitors = s.filelist_monitor_changes;
	g_vecFileListMonitors.resize(g_vecFileLists.size(), 0);
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		::SendMessageW(list, LB_RESETCONTENT, 0, 0);
		for (const std::wstring& item : g_vecFileLists) {
			::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
		}
	}
	g_nFileListSel = g_vecFileLists.empty() ? -1 : 0;
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(g_nFileListSel), 0);
	}
	LoadFileListRowToControls(dlg, g_nFileListSel);
}

static void CommitFileListPage(HWND dlg, Settings& s)
{
	SaveFileListRowFromControls(dlg, g_nFileListSel);
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		g_vecFileLists.clear();
		const int count = static_cast<int>(::SendMessageW(list, LB_GETCOUNT, 0, 0));
		for (int i = 0; i < count; ++i) {
			const int length =
				static_cast<int>(::SendMessageW(list, LB_GETTEXTLEN, static_cast<WPARAM>(i), 0));
			if (length <= 0) {
				g_vecFileLists.push_back(std::wstring());
				continue;
			}
			std::wstring text(static_cast<size_t>(length), L'\0');
			::SendMessageW(list, LB_GETTEXT, static_cast<WPARAM>(i),
						   reinterpret_cast<LPARAM>(text.data()));
			g_vecFileLists.push_back(text);
		}
	}
	g_vecFileListMonitors.resize(g_vecFileLists.size(), 0);
	s.filelists = g_vecFileLists;
	s.filelist_monitor_changes = g_vecFileListMonitors;
}

static void FileListSelectionChanged(HWND dlg)
{
	HWND list = ::GetDlgItem(dlg, 1207);
	if (!list) {
		return;
	}
	SaveFileListRowFromControls(dlg, g_nFileListSel);
	g_nFileListSel = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
	LoadFileListRowToControls(dlg, g_nFileListSel);
}

static void RemoveFileListRow(HWND dlg)
{
	if (g_nFileListSel < 0 || static_cast<size_t>(g_nFileListSel) >= g_vecFileLists.size()) {
		return;
	}
	g_vecFileLists.erase(g_vecFileLists.begin() + g_nFileListSel);
	if (g_nFileListSel < static_cast<int>(g_vecFileListMonitors.size())) {
		g_vecFileListMonitors.erase(g_vecFileListMonitors.begin() + g_nFileListSel);
	}
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		::SendMessageW(list, LB_DELETESTRING, static_cast<WPARAM>(g_nFileListSel), 0);
	}
	if (g_nFileListSel >= static_cast<int>(g_vecFileLists.size())) {
		g_nFileListSel = static_cast<int>(g_vecFileLists.size()) - 1;
	}
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(g_nFileListSel), 0);
	}
	LoadFileListRowToControls(dlg, g_nFileListSel);
}

static void AddFileListRow(HWND dlg)
{
	std::wstring path;
	if (!BrowseForFile(dlg,
					   L"File lists (*.efu;*.txt;*.m3u)\0*.efu;*.txt;*.m3u\0All files (*.*)\0*.*\0",
					   &path))
	{
		return;
	}
	if (path.empty()) {
		return;
	}
	g_vecFileLists.push_back(path);
	g_vecFileListMonitors.push_back(0);
	if (HWND list = ::GetDlgItem(dlg, 1207)) {
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(path.c_str()));
		g_nFileListSel = static_cast<int>(g_vecFileLists.size()) - 1;
		::SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(g_nFileListSel), 0);
	}
	LoadFileListRowToControls(dlg, g_nFileListSel);
}

double g_options_px_per_dlu_x = 1.7;
double g_options_px_per_dlu_y = 2.0;

double g_page_px_per_dlu_x = 1.5;
double g_page_px_per_dlu_y = 1.7;

short OptionsDluX(int pixels)
{
	if (g_page_px_per_dlu_x <= 0.01) {
		return static_cast<short>(pixels);
	}
	return static_cast<short>(pixels / g_page_px_per_dlu_x);
}
short OptionsDluY(int pixels)
{
	if (g_page_px_per_dlu_y <= 0.01) {
		return static_cast<short>(pixels);
	}
	return static_cast<short>(pixels / g_page_px_per_dlu_y);
}

struct PageControlEntryOld {
	WORD m_dwId;
	const wchar_t* m_pCls;
	DWORD m_dwStyle;
	short m_nX, m_nY, m_nCx, m_nCy;
	const wchar_t* m_pText;
};

struct PageControlEntry {
	WORD m_dwId;
	const wchar_t* m_pCls;
	DWORD m_dwStyle;
	DWORD m_dwExStyle;
	short m_nX, m_nY, m_nCx, m_nCy;
	const wchar_t* m_pText;
};

struct PageMeta {
	int m_nPageId;
	short m_nX, m_nY, m_nCx, m_nCy;
	DWORD m_dwStyle;
	DWORD m_dwExStyle;
};

int OptionsPx120(int value, int dpi)
{
	return ::MulDiv(value, dpi, 120);
}

void AddPageControlEntry(DialogTemplateBuilder& builder, const PageControlEntryOld& c)
{
	const int dpi = ThemeGetDpi(nullptr);

	const auto scale = [dpi](int value) { return ::MulDiv(value, dpi, 96); };
	const short x = OptionsDluX(scale(c.m_nX));
	const short y = OptionsDluY(scale(c.m_nY));
	const short cx = OptionsDluX(std::max(1, scale(c.m_nCx)));
	const short cy = OptionsDluY(std::max(1, scale(c.m_nCy)));
	// The legacy tables carry the old control styles: SS_ICON warning
	// statics, numeric size edits, disabled attribute buttons, the size grip
	// and the visible flags of the conditional warnings.  Keep them as-is
	// instead of replacing them with per-class defaults.
	const std::wstring cls = c.m_pCls;
	DWORD dwExStyle = 0;
	if (cls == L"Button") {
		dwExStyle = WS_EX_NOPARENTNOTIFY;
	} else if (cls == L"ListBox") {
		dwExStyle = WS_EX_CLIENTEDGE | WS_EX_NOPARENTNOTIFY;
	}
	builder.AddItem(c.m_dwStyle, dwExStyle, x, y, cx, cy, c.m_dwId, c.m_pCls, c.m_pText);
}

void AddPageControlEntry(DialogTemplateBuilder& builder, const PageControlEntry& c)
{
	const int dpi = ThemeGetDpi(nullptr);
	const short x = OptionsDluX(OptionsPx120(c.m_nX, dpi));
	const short y = OptionsDluY(OptionsPx120(c.m_nY, dpi));
	const short cx = OptionsDluX(std::max(1, OptionsPx120(c.m_nCx, dpi)));
	const short cy = OptionsDluY(std::max(1, OptionsPx120(c.m_nCy, dpi)));
	builder.AddItem(c.m_dwStyle, c.m_dwExStyle, x, y, cx, cy, c.m_dwId, c.m_pCls,
					c.m_pText ? c.m_pText : L"");
}

const PageControlEntryOld kIndexesControls[] = {
	{0, L"Static", kStyleLabel, 8, 10, 316, 14, L"Database &location:"},
	{1188, L"Button", kStyleButton, 249, 28, 74, 22, L"&Browse..."},
	{1187, L"Edit", kStyleEditGroup, 8, 29, 234, 21, L""},
	{1189, L"Button", kStyleCheck, 8, 57, 316, 14, L"&Multi-user database filename"},
	{1192, L"Button", kStyleCheck, 8, 78, 316, 14, L"&Compress database"},
	{1193, L"Button", kStyleCheck, 8, 99, 316, 14, L"Index recent chan&ges"},
	{1194, L"Button", kStyleCheck, 8, 120, 152, 14, L"Index file &size"},
	{1195, L"Button", kStyleCheck, 172, 120, 152, 14, L"Fast s&ize sort"},
	{1204, L"Button", kStyleCheck, 8, 141, 316, 14, L"Index folder si&ze"},
	{1196, L"Button", kStyleCheck, 8, 162, 152, 14, L"Index &date created"},
	{1197, L"Button", kStyleCheckDisabled, 172, 162, 152, 14, L"Fast date created sort"},
	{1198, L"Button", kStyleCheck, 8, 183, 152, 14, L"Index da&te modified"},
	{1199, L"Button", kStyleCheck, 172, 183, 152, 14, L"Fast date modified s&ort"},
	{1200, L"Button", kStyleCheck, 8, 204, 152, 14, L"Index dat&e accessed"},
	{1201, L"Button", kStyleCheckDisabled, 172, 204, 152, 14, L"Fast date accessed sort"},
	{1202, L"Button", kStyleCheck, 8, 225, 152, 14, L"Index &attributes"},
	{1203, L"Button", kStyleCheckDisabled, 172, 225, 152, 14, L"Fast attrib&utes sort"},
	{1205, L"Button", kStyleCheck, 172, 246, 152, 14, L"Fast &path sort"},
	{1206, L"Button", kStyleCheck, 172, 267, 152, 14, L"Fast e&xtension sort"},
	{1191, L"Button", kStyleButton, 8, 288, 86, 22, L"&Force Rebuild"},
	{1190, L"Button", kStyleButton, 225, 347, 98, 22, L"&Restore Defaults"},
};

const PageControlEntryOld kHttpControls[] = {
	{1291, L"Button", kStyleCheck, 8, 10, 316, 14, L"&Enable HTTP server"},
	{1313, L"Edit", kStyleEditGroupDisabled, 96, 30, 226, 21, L""},
	{1312, L"Static", kStyleLabelDisabled, 8, 34, 89, 14, L"Bind to &interfaces:"},
	{1303, L"Edit", kStyleEditNumberDisabled, 96, 58, 74, 21, L"80"},
	{1302, L"Static", kStyleLabelDisabled, 8, 61, 89, 14, L"Listen on &port:"},
	{1309, L"Edit", kStyleEditGroupDisabled, 96, 85, 226, 21, L""},
	{1308, L"Static", kStyleLabelDisabled, 8, 88, 89, 14, L"&Username:"},
	{1311, L"Edit", 0x5E0100A0u, 96, 112, 226, 21, L""},
	{1310, L"Static", kStyleLabelDisabled, 8, 114, 89, 14, L"Pass&word:"},
	{1292, L"Button", kStyleCheckDisabled, 8, 138, 316, 14, L"Enable &logging"},
	{1305, L"Static", kStyleLabelDisabled, 8, 160, 316, 14, L"Log &file:"},
	{1294, L"Edit", kStyleEditGroupDisabled, 8, 178, 242, 21, L""},
	{1295, L"Button", kStyleButtonDisabled, 256, 178, 66, 22, L"Selec&t..."},
	{1304, L"Edit", 0x5E032080u, 81, 206, 74, 21, L"4096"},
	{1306, L"Static", kStyleLabelDisabled, 8, 210, 74, 14, L"Maximum si&ze:"},
	{1307, L"Static", kStyleLabelDisabled, 164, 210, 74, 14, L"KB"},
	{1296, L"Static", kStyleLabelDisabled, 8, 234, 316, 14, L"&Serve pages from:"},
	{1298, L"Button", kStyleButtonDisabled, 256, 252, 66, 22, L"&Browse..."},
	{1297, L"Edit", kStyleEditGroupDisabled, 8, 253, 242, 21, L""},
	{1299, L"Static", kStyleLabelDisabled, 8, 281, 316, 14, L"&Default page:"},
	{1301, L"Button", kStyleButtonDisabled, 256, 298, 66, 22, L"Sele&ct..."},
	{1300, L"Edit", kStyleEditGroupDisabled, 8, 300, 242, 21, L""},
	{1293, L"Button", kStyleCheckDisabled, 8, 328, 316, 14, L"&Allow file download"},
	{1314, L"Button", kStyleButton, 224, 346, 98, 22, L"&Restore Defaults"},
};

const int kHttpDependentIds[] = {1313, 1312, 1303, 1302, 1309, 1308, 1311, 1310, 1292, 1305, 1294,
								 1295, 1304, 1306, 1307, 1296, 1298, 1297, 1299, 1301, 1300, 1293};

void UpdateHttpEnabledState(HWND dlg)
{
	const BOOL enabled = ::IsDlgButtonChecked(dlg, 1291) == BST_CHECKED;
	for (int id : kHttpDependentIds) {
		if (HWND control = ::GetDlgItem(dlg, id)) {
			::EnableWindow(control, enabled);
		}
	}
}

const PageControlEntry kNodeControls0[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 17, 67, 18, L"&Language:"},
	{1064, L"ComboBox", kStyleCombo, 0x00000000u, 77, 13, 217, 24, L""},
	{1052, L"Button", kStyleButton, 0x00000004u, 302, 12, 102, 28, L"&Download..."},
	{1053, L"Button", kStyleCheck, 0x00000000u, 10, 48, 395, 18,
	 L"Store settings and data in %APPDATA%\\Everything"},
	{1060, L"Button", kStyleCheck, 0x00000000u, 10, 75, 395, 18, L"Check for &updates on startup"},
	{1059, L"Button", kStyleCheck3, 0x00000000u, 10, 101, 395, 18,
	 L"Start Everything on system &startup"},
	{1054, L"Button", kStyleCheck, 0x00000000u, 10, 127, 395, 18, L"Ru&n as administrator"},
	{1055, L"Button", kStyleCheck, 0x00000000u, 10, 153, 395, 18, L"Everything Ser&vice"},
	{1061, L"Button", kStyleCheck, 0x00000000u, 10, 180, 395, 18,
	 L"Show Search Everything folder context &menu item"},
	{1056, L"Button", kStyleCheck, 0x00000000u, 10, 206, 395, 18, L"S&tart menu shortcuts"},
	{1058, L"Button", kStyleCheck, 0x00000000u, 10, 232, 395, 18, L"D&esktop shortcut"},
	{1057, L"Button", kStyleCheck, 0x00000000u, 10, 258, 395, 18, L"&Quick Launch shortcut"},
	{1062, L"Button", kStyleCheck, 0x00000000u, 10, 285, 395, 18, L"URL &protocol"},
	{1063, L"Button", kStyleCheck3, 0x00000000u, 10, 311, 395, 18, L"EFU file &association"},
	{1065, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls1[] = {
	{1066, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18, L"Run in &background"},
	{1069, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18, L"Show tray &icon"},
	{1071, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 65, 395, 18, L"Single click &tray"},
	{1068, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 91, 395, 18,
	 L"Create a new &window from the system tray"},
	{1067, L"Button", kStyleCheck, 0x00000000u, 10, 117, 395, 18,
	 L"Create a &new window when running Everything"},
	{1072, L"Button", kStyleCheck, 0x00000000u, 10, 143, 395, 18, L"&Search as you type"},
	{1073, L"Button", kStyleCheck, 0x00000000u, 10, 170, 395, 18, L"Select search on &mouse click"},
	{1074, L"Button", kStyleCheck, 0x00000000u, 10, 196, 395, 18, L"Focus search on &activate"},
	{1079, L"Button", kStyleCheck, 0x00000000u, 10, 222, 395, 18, L"&Full row select"},
	{1075, L"Static", kStyleLabel, 0x00000000u, 10, 253, 123, 18, L"Single click &open:"},
	{1076, L"ComboBox", kStyleCombo, 0x00000000u, 133, 248, 147, 24, L""},
	{1077, L"Static", kStyleLabel, 0x00000000u, 10, 287, 123, 18, L"&Underline icon titles:"},
	{1078, L"ComboBox", kStyleCombo, 0x00000000u, 133, 282, 147, 24, L""},
	{1070, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls2[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 17, 117, 18, L"Match &case:"},
	{1100, L"ComboBox", kStyleCombo, 0x00000000u, 127, 12, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 51, 117, 18, L"Match &whole word:"},
	{1101, L"ComboBox", kStyleCombo, 0x00000000u, 127, 46, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 85, 117, 18, L"Match &path:"},
	{1102, L"ComboBox", kStyleCombo, 0x00000000u, 127, 80, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 118, 117, 18, L"Match &diacritics:"},
	{1103, L"ComboBox", kStyleCombo, 0x00000000u, 127, 113, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 152, 117, 18, L"Match &regex:"},
	{1104, L"ComboBox", kStyleCombo, 0x00000000u, 127, 147, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 186, 73, 18, L"&Search:"},
	{1105, L"ComboBox", kStyleCombo, 0x00000000u, 83, 181, 113, 24, L""},
	{1106, L"Edit", kStyleEditGroup, 0x00000204u, 205, 181, 200, 26, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 220, 73, 18, L"&Filter:"},
	{1107, L"ComboBox", kStyleCombo, 0x00000000u, 83, 215, 321, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 253, 73, 18, L"Sor&t:"},
	{1108, L"ComboBox", kStyleCombo, 0x00000000u, 83, 248, 321, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 287, 73, 18, L"&View:"},
	{1109, L"ComboBox", kStyleCombo, 0x00000000u, 83, 282, 321, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 321, 73, 18, L"&Index:"},
	{1110, L"ComboBox", kStyleCombo, 0x00000000u, 83, 316, 120, 24, L""},
	{1111, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 355, 73, 18, L"File &list:"},
	{1112, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 83, 351, 220, 26, L""},
	{1113, L"Button", kStyleButtonDisabled, 0x00000004u, 311, 350, 93, 28, L"&Browse..."},
	{1114, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 390, 73, 18, L"&ETP server:"},
	{1115, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 83, 386, 145, 26, L""},
	{1116, L"Static", kStyleLabelDisabled, 0x00000000u, 236, 391, 62, 18, L"Lin&k type:"},
	{1117, L"ComboBox", kStyleComboDisabled, 0x00000000u, 298, 386, 106, 24, L""},
	{1118, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls3[] = {
	{1119, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18, L"Fast &ASCII search"},
	{1120, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18,
	 L"Match &path when a search term contains a path separator"},
	{1121, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18,
	 L"Match &whole filename when using wildcards"},
	{1122, L"Button", kStyleCheck, 0x00000000u, 10, 91, 395, 18, L"Allow &literal operators"},
	{1123, L"Button", kStyleCheck, 0x00000000u, 10, 117, 395, 18, L"Allow round &bracket grouping"},
	{1124, L"Button", kStyleCheck, 0x00000000u, 10, 143, 395, 18, L"&Expand environment variables"},
	{1125, L"Button", kStyleCheck, 0x00000000u, 10, 170, 395, 18,
	 L"Replace &forward slashes with backslashes"},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 201, 132, 18, L"&Operator precedence:"},
	{1126, L"ComboBox", kStyleCombo, 0x00000000u, 142, 196, 92, 24, L""},
	{1127, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls4[] = {
	{1128, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18,
	 L"&Hide results when the search is empty"},
	{1129, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18, L"Cle&ar selection on search"},
	{1133, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18, L"&Close window on execute"},
	{1134, L"Button", kStyleCheck, 0x00000000u, 10, 91, 395, 18,
	 L"Open &path with double click in path column"},
	{1135, L"Button", kStyleCheck, 0x00000000u, 10, 117, 395, 18, L"Automatically scroll &view"},
	{1136, L"Button", kStyleCheck, 0x00000000u, 10, 143, 395, 18, L"Double &quote copy as path"},
	{1137, L"Button", kStyleCheck, 0x00000000u, 10, 170, 395, 18,
	 L"Do not select &extension when renaming"},
	{1130, L"Button", kStyleCheck, 0x00000000u, 10, 196, 395, 18, L"Sort &date descending first"},
	{1131, L"Button", kStyleCheck, 0x00000000u, 10, 222, 395, 18, L"Sort &size descending first"},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 253, 101, 18, L"Result &list focus:"},
	{1132, L"ComboBox", kStyleCombo, 0x00000000u, 111, 248, 145, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 287, 110, 18, L"Load &icon priority:"},
	{1138, L"ComboBox", kStyleCombo, 0x00000000u, 120, 282, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 321, 142, 18, L"Load &thumbnail priority:"},
	{1139, L"ComboBox", kStyleCombo, 0x00000000u, 152, 316, 113, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 355, 207, 18,
	 L"Load extended in&formation priority:"},
	{1140, L"ComboBox", kStyleCombo, 0x00000000u, 217, 350, 113, 24, L""},
	{1141, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls5[] = {
	{1080, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18, L"&Double buffer"},
	{1082, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18, L"&Alternate row color"},
	{1081, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18, L"Show row &mouseover"},
	{1084, L"Button", kStyleCheck, 0x00000000u, 10, 91, 395, 18, L"Show &highlighted search terms"},
	{1085, L"Button", kStyleCheck, 0x00000000u, 10, 117, 395, 18,
	 L"Show selected item in status &bar"},
	{1086, L"Button", kStyleCheck, 0x00000000u, 10, 143, 395, 18,
	 L"Show the result &count with the selection count"},
	{1087, L"Button", kStyleCheck, 0x00000000u, 10, 170, 395, 18, L"Show si&ze in status bar"},
	{1091, L"Button", kStyleCheck, 0x00000000u, 10, 196, 395, 18, L"Show &tooltips"},
	{1090, L"Button", kStyleCheck, 0x00000000u, 10, 222, 395, 18,
	 L"&Update display immediately after scrolling"},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 253, 77, 18, L"Size &format:"},
	{1088, L"ComboBox", kStyleCombo, 0x00000000u, 87, 248, 65, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 287, 121, 18, L"&Selection rectangle:"},
	{1089, L"ComboBox", kStyleCombo, 0x00000000u, 131, 282, 142, 24, L""},
	{1083, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

constexpr const wchar_t* kContextMenuDefaultCommands[] = {
	L"$exec(\"%1\")",
	L"$exec(\"%1\")",
	L"$openpath(\"%1\")",
	L"$exec(\"%SystemRoot%\\explorer.exe\" /n,/e,\"%1\")",
	L"$exec(\"%SystemRoot%\\explorer.exe\" /n,/e,/select,\"%1\")",
};

const wchar_t* ContextMenuDefaultCommand(int nKind)
{
	if (nKind < 0 || nKind >= static_cast<int>(std::size(kContextMenuDefaultCommands))) {
		return L"";
	}
	return kContextMenuDefaultCommands[nKind];
}

struct ContextMenuPageItem {
	const wchar_t* m_pLabel;
	int m_nKind;
	int m_nIndex;
};
constexpr ContextMenuPageItem kContextMenuPageItems[] = {
	{L"Open (Folders)", 0, 0},	{L"Open (Files)", 1, 0},	{L"Open Path", 2, 0},
	{L"Explore", 3, 0},			{L"Explore Path", 4, 0},	{L"Custom Verb 1", 5, 0},
	{L"Custom Verb 2", 5, 1},	{L"Custom Verb 3", 5, 2},	{L"Custom Verb 4", 5, 3},
	{L"Custom Verb 5", 5, 4},	{L"Custom Verb 6", 5, 5},	{L"Custom Verb 7", 5, 6},
	{L"Custom Verb 8", 5, 7},	{L"Custom Verb 9", 5, 8},	{L"Custom Verb 10", 5, 9},
	{L"Custom Verb 11", 5, 10}, {L"Custom Verb 12", 5, 11},
};

std::wstring* ContextMenuPageCommandPtr(Settings& settings, int nKind, int nIndex)
{
	switch (nKind) {
	case 0:
		return &settings.open_folder_command;
	case 1:
		return &settings.open_file_command;
	case 2:
		return &settings.open_folder_path_command;
	case 3:
		return &settings.explore_command;
	case 4:
		return &settings.explore_path_command;
	case 5:
		if (nIndex >= 0 && nIndex < 12) {
			return &settings.custom_verb[nIndex];
		}
		break;
	default:
		break;
	}
	return nullptr;
}

int ContextMenuPageSelectedIndex(HWND hPage)
{
	if (!hPage) {
		return -1;
	}
	HWND hList = ::GetDlgItem(hPage, 1092);
	if (!hList) {
		return -1;
	}
	return static_cast<int>(::SendMessageW(hList, LB_GETCURSEL, 0, 0));
}

void RefreshContextMenuPageSelection(HWND hPage, Settings& settings)
{
	const int nSel = ContextMenuPageSelectedIndex(hPage);
	if (nSel < 0 || nSel >= static_cast<int>(std::size(kContextMenuPageItems))) {
		return;
	}
	const ContextMenuPageItem& item = kContextMenuPageItems[nSel];
	wchar_t title[256] = {};

	std::swprintf(title, std::size(title), L"Settings for %s context menu item", item.m_pLabel);
	::SetDlgItemTextW(hPage, 1093, title);
	const std::wstring* pCommand = ContextMenuPageCommandPtr(settings, item.m_nKind, item.m_nIndex);
	const wchar_t* lpcwszDefault = ContextMenuDefaultCommand(item.m_nKind);
	if (pCommand && !pCommand->empty()) {
		::SetDlgItemTextW(hPage, 1095, pCommand->c_str());
	} else {
		::SetDlgItemTextW(hPage, 1095, lpcwszDefault);
	}
}

void SaveContextMenuPageSelection(HWND hPage, Settings& settings)
{
	const int nSel = ContextMenuPageSelectedIndex(hPage);
	if (nSel < 0 || nSel >= static_cast<int>(std::size(kContextMenuPageItems))) {
		return;
	}
	const ContextMenuPageItem& item = kContextMenuPageItems[nSel];
	std::wstring* pCommand = ContextMenuPageCommandPtr(settings, item.m_nKind, item.m_nIndex);
	if (!pCommand) {
		return;
	}
	wchar_t buffer[2048] = {};
	const int n = ::GetDlgItemTextW(hPage, 1095, buffer, static_cast<int>(std::size(buffer)));
	const std::wstring text(buffer, static_cast<size_t>(n > 0 ? n : 0));

	const wchar_t* lpcwszDefault = ContextMenuDefaultCommand(item.m_nKind);
	if (pCommand->empty() && text == lpcwszDefault) {
		return;
	}
	*pCommand = text;
}

void FillContextMenuPage(HWND hPage, Settings& settings)
{
	HWND hList = ::GetDlgItem(hPage, 1092);
	if (!hList) {
		return;
	}
	::SendMessageW(hList, LB_RESETCONTENT, 0, 0);
	for (int i = 0; i < static_cast<int>(std::size(kContextMenuPageItems)); ++i) {
		const int nItem = static_cast<int>(::SendMessageW(
			hList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(kContextMenuPageItems[i].m_pLabel)));
		if (nItem >= 0) {
			::SendMessageW(hList, LB_SETITEMDATA, static_cast<WPARAM>(nItem),
						   static_cast<LPARAM>(i));
		}
	}
	::SendMessageW(hList, LB_SETCURSEL, 0, 0);
	RefreshContextMenuPageSelection(hPage, settings);
}

const PageControlEntry kNodeControls6[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 12, 395, 18, L"Context menu &items:"},
	{1092, L"ListBox", kStyleListGroup, 0x00000200u, 10, 35, 395, 133, L""},
	{1093, L"Button", kStyleGroupBox, 0x00000020u, 10, 176, 395, 143,
	 L"Settings for Open (Folders) context menu item"},
	{1096, L"Button", 0x5E030009u, 0x00000000u, 25, 198, 365, 18, L"&Show this item"},
	{1097, L"Button", kStyleRadioDisabled, 0x00000000u, 25, 225, 365, 18,
	 L"Show this item when the Shift &key is down"},
	{1098, L"Button", kStyleRadioDisabled, 0x00000000u, 25, 251, 365, 18, L"Do not s&how this item"},
	{1094, L"Static", kStyleLabel, 0x00000000u, 25, 282, 70, 18, L"&Command:"},
	{1095, L"Edit", kStyleEditGroup, 0x00000204u, 95, 278, 295, 26, L""},
	{1099, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls7[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 12, 295, 18, L"&Font:"},
	{1142, L"ComboBox", 0x56210203u, 0x00000000u, 10, 35, 295, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 320, 12, 85, 18, L"&Size:"},
	{1143, L"ComboBox", 0x56010242u, 0x00000000u, 320, 35, 85, 24, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 68, 395, 18, L"&Item states:"},
	{1144, L"ListBox", kStyleListMulti, 0x00000200u, 10, 91, 395, 133, L""},
	{1145, L"Button", kStyleGroupBox, 0x00000020u, 10, 232, 395, 186,
	 L"Settings for Normal item state"},
	{0, L"Static", kStyleLabel, 0x00000000u, 25, 260, 110, 18, L"Foreground &color:"},
	{1146, L"Button", kStyleRadioGroup, 0x00000000u, 142, 260, 77, 18, L"Default"},
	{1147, L"Button", kStyleRadio, 0x00000000u, 227, 260, 77, 18, L"Custom"},
	{1148, L"Button", kStyleButtonOwnerDraw, 0x00000004u, 312, 255, 77, 28, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 25, 296, 110, 18, L"&Background color:"},
	{1149, L"Button", kStyleRadioGroup, 0x00000000u, 142, 296, 77, 18, L"Default"},
	{1150, L"Button", kStyleRadio, 0x00000000u, 227, 296, 77, 18, L"Custom"},
	{1151, L"Button", kStyleButtonOwnerDraw, 0x00000004u, 312, 291, 77, 28, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 25, 332, 110, 18, L"Font st&yle:"},
	{1152, L"Button", kStyleRadioGroup, 0x00000000u, 142, 332, 77, 18, L"Default"},
	{1153, L"Button", kStyleRadio, 0x00000000u, 227, 332, 77, 18, L"Custom"},
	{1154, L"Button", kStyleCheck, 0x00000000u, 312, 332, 77, 18, L"Bold"},
	{0, L"Static", kStyleLabel, 0x00000000u, 25, 376, 110, 18, L"Sample:"},
	{1155, L"Static", 0x5600000Du, 0x00000200u, 142, 363, 247, 40, L""},
	{1156, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls8[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 16, 172, 18, L"&New window Hotkey:"},
	{1164, L"Edit", kStyleEdit, 0x00000204u, 182, 13, 222, 26, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 50, 172, 18, L"&Show window Hotkey:"},
	{1165, L"Edit", kStyleEdit, 0x00000204u, 182, 47, 222, 26, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 83, 172, 18, L"&Toggle window Hotkey:"},
	{1166, L"Edit", kStyleEdit, 0x00000204u, 182, 81, 222, 26, L""},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 117, 172, 18, L"Show &commands containing:"},
	{1167, L"Edit", kStyleEdit, 0x00000204u, 182, 115, 222, 26, L""},
	{1157, L"ListBox", kStyleListMulti, 0x00000200u, 10, 147, 395, 125, L""},
	{1158, L"Button", kStyleGroupBox, 0x00000020u, 10, 280, 395, 138,
	 L"Shortcuts for File | New Search Window command"},
	{1159, L"ListBox", kStyleListGroup, 0x00000200u, 25, 302, 263, 101, L""},
	{1160, L"Button", kStyleButton, 0x00000004u, 296, 302, 93, 28, L"&Add..."},
	{1161, L"Button", kStyleButton, 0x00000004u, 296, 338, 93, 28, L"&Edit..."},
	{1162, L"Button", kStyleButton, 0x00000004u, 296, 375, 93, 28, L"Remo&ve"},
	{1163, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls9[] = {
	{1171, L"Button", kStyleGroupBox, 0x00000020u, 10, 12, 395, 186, L"Search History"},
	{1172, L"Button", kStyleCheck, 0x00000000u, 25, 35, 365, 18, L"&Enable search history"},
	{1173, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 65, 158, 18, L"&Keep search history for"},
	{1174, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 183, 61, 56, 26, L"90"},
	{1175, L"Static", kStyleLabelDisabled, 0x00000000u, 247, 65, 142, 18, L"days"},
	{1177, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 95, 365, 18,
	 L"&Always show search suggestions"},
	{1178, L"Static", kStyleLabelDisabled, 0x00000000u, 25, 125, 196, 18,
	 L"&Sort all search history results by:"},
	{1179, L"ComboBox", kStyleComboDisabled, 0x00000000u, 221, 121, 116, 24, L""},
	{1176, L"Button", kStyleButton, 0x00000004u, 296, 155, 93, 28, L"&Clear Now"},
	{1180, L"Button", kStyleGroupBox, 0x00000020u, 10, 212, 395, 126, L"Run History"},
	{1181, L"Button", kStyleCheck, 0x00000000u, 25, 235, 365, 18, L"Enable run &history"},
	{1182, L"Button", kStyleCheck, 0x00000000u, 25, 265, 140, 18, L"Keep run history &for"},
	{1183, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 165, 261, 56, 26, L"90"},
	{1184, L"Static", kStyleLabel, 0x00000000u, 228, 265, 161, 18, L"days"},
	{1185, L"Button", kStyleButton, 0x00000004u, 296, 295, 93, 28, L"Clear &Now"},
	{1186, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls10[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 12, 395, 18, L"Database &location:"},
	{1187, L"Edit", kStyleEditGroup, 0x00000204u, 10, 36, 293, 26, L""},
	{1188, L"Button", kStyleButton, 0x00000004u, 311, 35, 93, 28, L"&Browse..."},
	{1189, L"Button", kStyleCheck, 0x00000000u, 10, 71, 395, 18, L"&Multi-user database filename"},
	{1192, L"Button", kStyleCheck, 0x00000000u, 10, 97, 395, 18, L"&Compress database"},
	{1193, L"Button", kStyleCheck, 0x00000000u, 10, 123, 395, 18, L"Index recent chan&ges"},
	{1194, L"Button", kStyleCheck, 0x00000000u, 10, 150, 190, 18, L"Index file &size"},
	{1195, L"Button", kStyleCheck, 0x00000000u, 215, 150, 190, 18, L"Fast s&ize sort"},
	{1204, L"Button", kStyleCheck, 0x00000000u, 10, 176, 395, 18, L"Index folder si&ze"},
	{1196, L"Button", kStyleCheck, 0x00000000u, 10, 202, 190, 18, L"Index &date created"},
	{1197, L"Button", kStyleCheckDisabled, 0x00000000u, 215, 202, 190, 18, L"Fast date created sort"},
	{1198, L"Button", kStyleCheck, 0x00000000u, 10, 228, 190, 18, L"Index da&te modified"},
	{1199, L"Button", kStyleCheck, 0x00000000u, 215, 228, 190, 18, L"Fast date modified s&ort"},
	{1200, L"Button", kStyleCheck, 0x00000000u, 10, 255, 190, 18, L"Index dat&e accessed"},
	{1201, L"Button", kStyleCheckDisabled, 0x00000000u, 215, 255, 190, 18, L"Fast date accessed sort"},
	{1202, L"Button", kStyleCheck, 0x00000000u, 10, 281, 190, 18, L"Index &attributes"},
	{1203, L"Button", kStyleCheckDisabled, 0x00000000u, 215, 281, 190, 18, L"Fast attrib&utes sort"},
	{1205, L"Button", kStyleCheck, 0x00000000u, 215, 307, 190, 18, L"Fast &path sort"},
	{1206, L"Button", kStyleCheck, 0x00000000u, 215, 333, 190, 18, L"Fast e&xtension sort"},
	{1191, L"Button", kStyleButton, 0x00000004u, 10, 360, 107, 28, L"&Force Rebuild"},
	{1190, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls11[] = {
	{1236, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18,
	 L"Automatically include new &fixed volumes"},
	{1237, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18,
	 L"Automatically include new &removable volumes"},
	{1238, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18,
	 L"Automatically remo&ve offline volumes"},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 91, 395, 18, L"&Local NTFS volumes:"},
	{1234, L"ListBox", kStyleList, 0x00000200u, 10, 113, 293, 105, L""},
	{1235, L"Button", kStyleButtonDisabled, 0x00000004u, 311, 113, 93, 28, L"&Remove"},
	{1233, L"Button", kStyleGroupBox, 0x00000020u, 10, 226, 395, 236, L"Settings for Local Disk (C:)"},
	{1246, L"Button", kStyleCheck, 0x00000000u, 25, 248, 365, 18, L"&Include in database"},
	{1247, L"Static", kStyleLabel, 0x00000000u, 25, 278, 80, 18, L"Include &only:"},
	{1248, L"Edit", kStyleEdit, 0x00000204u, 105, 275, 285, 26, L""},
	{1239, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 308, 365, 18, L"Enable &USN Journal"},
	{1252, L"Static", kStyleCheckNoTab, 0x00000000u, 25, 335, 40, 40, L""},
	{1251, L"Static", kStylePanel, 0x00000000u, 72, 338, 317, 60,
	 L"Access denied: Install the Everything service or run as administrator to index this volume."},
	{1240, L"Static", 0x4600000Cu, 0x00000000u, 25, 338, 98, 18, L"Maximum &size:"},
	{1242, L"Edit", 0x46012080u, 0x00000204u, 123, 335, 93, 26, L""},
	{1241, L"Static", 0x4600000Cu, 0x00000000u, 225, 338, 165, 18, L"KB"},
	{1243, L"Static", 0x4600000Cu, 0x00000000u, 25, 372, 98, 18, L"Allocation &delta:"},
	{1245, L"Edit", 0x46012080u, 0x00000204u, 123, 368, 93, 26, L""},
	{1244, L"Static", 0x4600000Cu, 0x00000000u, 225, 372, 165, 18, L"KB"},
	{1250, L"Button", kStyleCheck, 0x00000000u, 25, 402, 365, 18,
	 L"Load recent &changes from USN journal"},
	{1249, L"Button", kStyleCheck, 0x00000000u, 25, 428, 365, 18, L"&Monitor changes"},
};

const PageControlEntry kNodeControls12[] = {
	{1256, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18,
	 L"Automatically include new &fixed volumes"},
	{1257, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18,
	 L"Automatically include new &removable volumes"},
	{1258, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18,
	 L"Automatically remo&ve offline volumes"},
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 91, 395, 18, L"&Local ReFS volumes:"},
	{1254, L"ListBox", kStyleList, 0x00000200u, 10, 113, 293, 105, L""},
	{1255, L"Button", kStyleButtonDisabled, 0x00000004u, 311, 113, 93, 28, L"&Remove"},
	{1253, L"Button", 0x5E000007u, 0x00000020u, 10, 226, 395, 236,
	 L"Settings for selected local ReFS volume"},
	{1266, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 248, 365, 18, L"&Include in database"},
	{1267, L"Static", kStyleLabelDisabled, 0x00000000u, 25, 278, 80, 18, L"Include &only:"},
	{1268, L"Edit", 0x5E010080u, 0x00000204u, 105, 275, 285, 26, L""},
	{1259, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 308, 365, 18, L"Enable &USN Journal"},
	{1272, L"Static", 0x46000003u, 0x00000000u, 25, 335, 40, 40, L""},
	{1271, L"Static", 0x46000000u, 0x00000000u, 72, 338, 317, 60,
	 L"Access denied: Install the Everything service or run as administrator to index this volume."},
	{1260, L"Static", kStyleLabelDisabled, 0x00000000u, 25, 338, 98, 18, L"Maximum &size:"},
	{1262, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 123, 335, 93, 26, L""},
	{1261, L"Static", kStyleLabelDisabled, 0x00000000u, 225, 338, 165, 18, L"KB"},
	{1263, L"Static", kStyleLabelDisabled, 0x00000000u, 25, 372, 98, 18, L"Allocation &delta:"},
	{1265, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 123, 368, 93, 26, L""},
	{1264, L"Static", kStyleLabelDisabled, 0x00000000u, 225, 372, 165, 18, L"KB"},
	{1270, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 402, 365, 18,
	 L"Include USN Journal in recent &changes"},
	{1269, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 428, 365, 18, L"&Monitor changes"},
};

const PageControlEntry kNodeControls13[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 12, 395, 18, L"&Folders:"},
	{1213, L"ListBox", kStyleList, 0x00000200u, 10, 35, 270, 207, L""},
	{1214, L"Button", kStyleButton, 0x00000004u, 287, 35, 117, 28, L"&Add..."},
	{1217, L"Button", kStyleButtonDisabled, 0x00000004u, 287, 72, 117, 28, L"&Remove"},
	{1215, L"Button", kStyleButtonDisabled, 0x00000004u, 287, 110, 117, 28, L"Rescan N&ow"},
	{1216, L"Button", kStyleButton, 0x00000004u, 287, 147, 117, 28, L"Rescan All &Now"},
	{1218, L"Button", 0x5E000007u, 0x00000020u, 10, 250, 395, 212, L"Settings for selected folder"},
	{1219, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 272, 365, 18, L"Attempt to &monitor changes"},
	{1220, L"Static", kStyleLabelDisabled, 0x00000000u, 25, 302, 72, 18, L"Buffer &size:"},
	{1221, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 97, 298, 93, 26, L"0"},
	{1222, L"Static", kStyleLabelDisabled, 0x00000000u, 198, 302, 191, 18, L"KB"},
	{1223, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 332, 365, 18, L"Rescan on full &buffer"},
	{1224, L"Button", 0x5E020009u, 0x00000000u, 25, 362, 70, 18, L"Res&can"},
	{1225, L"Button", kStyleRadioDisabled, 0x00000000u, 25, 396, 105, 18, L"Rescan &every"},
	{1226, L"Button", kStyleRadioDisabled, 0x00000000u, 25, 430, 365, 18, L"Ne&ver rescan"},
	{1230, L"ComboBox", kStyleComboDisabled, 0x00000000u, 95, 358, 135, 24, L""},
	{1229, L"Static", kStyleLabelDisabled, 0x00000000u, 237, 362, 17, 18, L"a&t"},
	{1231, L"ComboBox", kStyleComboDisabled, 0x00000000u, 255, 358, 90, 24, L""},
	{1228, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 130, 392, 45, 26, L"0"},
	{1227, L"ComboBox", kStyleComboDisabled, 0x00000000u, 182, 392, 78, 24, L""},
};

const PageControlEntry kNodeControls14[] = {
	{0, L"Static", kStyleLabel, 0x00000000u, 10, 12, 395, 18, L"&File lists:"},
	{1207, L"ListBox", 0x56010103u, 0x00000200u, 10, 35, 293, 327, L""},
	{1208, L"Button", kStyleButton, 0x00000004u, 311, 35, 93, 28, L"&Add..."},
	{1209, L"Button", kStyleButtonDisabled, 0x00000004u, 311, 72, 93, 28, L"&Remove"},
	{1210, L"Button", kStyleGroupBox, 0x00000020u, 10, 370, 395, 56,
	 L"Settings for selected filelist"},
	{1211, L"Button", kStyleCheckDisabled, 0x00000000u, 25, 392, 365, 18, L"&Monitor changes"},
	{1212, L"Button", kStyleButton, 0x00000004u, 10, 435, 110, 28, L"File List &Editor"},
};

const PageControlEntry kNodeControls15[] = {
	{1039, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18,
	 L"Exclude &hidden files and folders"},
	{1040, L"Button", kStyleCheck, 0x00000000u, 10, 38, 395, 18,
	 L"Exclude &system files and folders"},
	{1038, L"Button", kStyleCheck, 0x00000000u, 10, 65, 395, 18, L"&Enable exclude list"},
	{1041, L"Static", kStyleLabel, 0x00000000u, 10, 91, 395, 18, L"Exclude f&olders:"},
	{1042, L"ListBox", 0x56010103u, 0x00000200u, 10, 113, 283, 236, L""},
	{1047, L"Button", kStyleButton, 0x00000004u, 301, 113, 103, 28, L"Add &Folder..."},
	{1048, L"Button", kStyleButton, 0x00000004u, 301, 150, 103, 28, L"Add Fi&lter..."},
	{1049, L"Button", kStyleButtonDisabled, 0x00000004u, 301, 186, 103, 28, L"E&dit..."},
	{1050, L"Button", kStyleButtonDisabled, 0x00000004u, 301, 222, 103, 28, L"&Remove"},
	{1043, L"Static", kStyleLabel, 0x00000000u, 10, 357, 395, 18, L"&Include only files:"},
	{1044, L"Edit", kStyleEdit, 0x00000204u, 10, 380, 395, 26, L""},
	{1045, L"Static", kStyleLabel, 0x00000000u, 10, 413, 395, 18, L"E&xclude files:"},
	{1046, L"Edit", kStyleEdit, 0x00000204u, 10, 436, 395, 26, L""},
};

const PageControlEntry kNodeControls16[] = {
	{1273, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18, L"&Enable ETP/FTP server"},
	{1274, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 42, 111, 18, L"Bind to &interfaces:"},
	{1275, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 121, 38, 283, 26, L""},
	{1278, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 76, 111, 18, L"Listen on &port:"},
	{1279, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 121, 72, 93, 26, L"21"},
	{1280, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 110, 111, 18, L"&Username:"},
	{1281, L"Edit", 0x5E010080u, 0x00000204u, 121, 106, 283, 26, L""},
	{1282, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 143, 111, 18, L"Pass&word:"},
	{1283, L"Edit", 0x5E0100A0u, 0x00000204u, 121, 140, 283, 26, L""},
	{1276, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 173, 395, 18, L"Enable &logging"},
	{1287, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 200, 395, 18, L"Log &file:"},
	{1284, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 10, 223, 303, 26, L""},
	{1285, L"Button", kStyleButtonDisabled, 0x00000004u, 321, 222, 83, 28, L"Selec&t..."},
	{1288, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 262, 92, 18, L"Maximum si&ze:"},
	{1286, L"Edit", 0x5E032080u, 0x00000204u, 102, 258, 93, 26, L"4096"},
	{1289, L"Static", kStyleLabelDisabled, 0x00000000u, 205, 262, 92, 18, L"KB"},
	{1277, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 292, 395, 18, L"&Allow file download"},
	{1290, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageControlEntry kNodeControls17[] = {
	{1291, L"Button", kStyleCheck, 0x00000000u, 10, 12, 395, 18, L"&Enable HTTP server"},
	{1312, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 42, 111, 18, L"Bind to &interfaces:"},
	{1313, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 121, 38, 283, 26, L""},
	{1302, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 76, 111, 18, L"Listen on &port:"},
	{1303, L"Edit", kStyleEditNumberDisabled, 0x00000204u, 121, 72, 93, 26, L"80"},
	{1308, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 110, 111, 18, L"&Username:"},
	{1309, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 121, 106, 283, 26, L""},
	{1310, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 143, 111, 18, L"Pass&word:"},
	{1311, L"Edit", 0x5E0100A0u, 0x00000204u, 121, 140, 283, 26, L""},
	{1292, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 173, 395, 18, L"Enable &logging"},
	{1305, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 200, 395, 18, L"Log &file:"},
	{1294, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 10, 223, 303, 26, L""},
	{1295, L"Button", kStyleButtonDisabled, 0x00000004u, 321, 222, 83, 28, L"Selec&t..."},
	{1306, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 262, 92, 18, L"Maximum si&ze:"},
	{1304, L"Edit", 0x5E032080u, 0x00000204u, 102, 258, 93, 26, L"4096"},
	{1307, L"Static", kStyleLabelDisabled, 0x00000000u, 205, 262, 92, 18, L"KB"},
	{1296, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 292, 395, 18, L"&Serve pages from:"},
	{1297, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 10, 316, 303, 26, L""},
	{1298, L"Button", kStyleButtonDisabled, 0x00000004u, 321, 315, 83, 28, L"&Browse..."},
	{1299, L"Static", kStyleLabelDisabled, 0x00000000u, 10, 351, 395, 18, L"&Default page:"},
	{1300, L"Edit", kStyleEditGroupDisabled, 0x00000204u, 10, 375, 303, 26, L""},
	{1301, L"Button", kStyleButtonDisabled, 0x00000004u, 321, 373, 83, 28, L"Sele&ct..."},
	{1293, L"Button", kStyleCheckDisabled, 0x00000000u, 10, 410, 395, 18, L"&Allow file download"},
	{1314, L"Button", kStyleButton, 0x00000004u, 281, 433, 123, 28, L"&Restore Defaults"},
};

const PageMeta kNodePageMeta[kOptionsNodeCount] = {
	{1020, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1021, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1022, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1023, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1024, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1025, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1026, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1027, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1028, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1029, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1030, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1031, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1032, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1033, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1034, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1035, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1036, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
	{1037, 165, 25, 417, 473, kStyleEditMultiline, 0x00010000u},
};

struct NodeControlTable {
	const PageControlEntry* m_pControls;
	int m_nCount;
};
const NodeControlTable kNodeControlTables[kOptionsNodeCount] = {
	{kNodeControls0, 15},  {kNodeControls1, 14},  {kNodeControls2, 29},	 {kNodeControls3, 10},
	{kNodeControls4, 18},  {kNodeControls5, 14},  {kNodeControls6, 9},	 {kNodeControls7, 22},
	{kNodeControls8, 15},  {kNodeControls9, 16},  {kNodeControls10, 21}, {kNodeControls11, 21},
	{kNodeControls12, 21}, {kNodeControls13, 20}, {kNodeControls14, 7},	 {kNodeControls15, 13},
	{kNodeControls16, 18}, {kNodeControls17, 24},
};

const NodeControlTable& NodeControls(int node)
{
	static const NodeControlTable kEmpty{nullptr, 0};
	if (node < 0 || node >= kOptionsNodeCount) {
		return kEmpty;
	}
	return kNodeControlTables[node];
}

const PageControlEntry* FindPageControlEntry(int node, int id)
{
	const NodeControlTable& table = NodeControls(node);
	for (int i = 0; i < table.m_nCount; ++i) {
		if (table.m_pControls[i].m_dwId == id) {
			return &table.m_pControls[i];
		}
	}
	return nullptr;
}

void AddPageItems(DialogTemplateBuilder& builder, int node)
{
	const NodeControlTable& table = NodeControls(node);
	for (int i = 0; i < table.m_nCount; ++i) {
		AddPageControlEntry(builder, table.m_pControls[i]);
	}
}

struct FindPageControlCtx {
	HWND m_hPage;
	const PageControlEntry* m_pSpec;
	const std::vector<HWND>* m_pUsed;
	HWND m_hFound;
};

BOOL CALLBACK FindPageControlProc(HWND child, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<FindPageControlCtx*>(lparam);
	if (!ctx || !ctx->m_pSpec) {
		return TRUE;
	}
	for (HWND used : *ctx->m_pUsed) {
		if (used == child) {
			return TRUE;
		}
	}
	wchar_t text[512] = {};
	::GetWindowTextW(child, text, static_cast<int>(std::size(text)));
	const wchar_t* expected = ctx->m_pSpec->m_pText ? ctx->m_pSpec->m_pText : L"";
	if (std::wstring(text) != expected) {
		return TRUE;
	}
	wchar_t cls[64] = {};
	::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
	if (std::wstring(cls) != ctx->m_pSpec->m_pCls) {
		return TRUE;
	}
	ctx->m_hFound = child;
	return FALSE;
}

// Group boxes are created before the controls they frame, so the dialog manager
// leaves them above those controls in the z-order and a real mouse click hits
// the group box instead of the control (e.g. the Fonts and Colors color
// swatches).  Push every BS_GROUPBOX to the bottom of the page z-order.
void SendPageGroupBoxesToBack(HWND page)
{
	if (!page) {
		return;
	}
	::EnumChildWindows(
		page,
		[](HWND hChild, LPARAM) -> BOOL {
			wchar_t wszClass[32] = {};
			if (::GetClassNameW(hChild, wszClass, static_cast<int>(std::size(wszClass))) == 0) {
				return TRUE;
			}
			if (::lstrcmpiW(wszClass, L"Button") != 0) {
				return TRUE;
			}
			const LONG lStyle = ::GetWindowLongW(hChild, GWL_STYLE);
			if ((lStyle & 0x0F) == BS_GROUPBOX) {
				::SetWindowPos(hChild, HWND_BOTTOM, 0, 0, 0, 0,
							   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
			}
			return TRUE;
		},
		0);
}

void LayoutPageControlsPx(HWND page, int node)
{
	if (!page || node < 0 || node >= kOptionsNodeCount) {
		return;
	}
	const int dpi = ThemeGetDpi(page);
	const NodeControlTable& table = NodeControls(node);
	std::vector<HWND> used;
	for (int i = 0; i < table.m_nCount; ++i) {
		const PageControlEntry& c = table.m_pControls[i];
		HWND ctrl = nullptr;
		if (c.m_dwId != 0) {
			ctrl = ::GetDlgItem(page, c.m_dwId);
		} else {
			FindPageControlCtx find_ctx{page, &c, &used, nullptr};
			::EnumChildWindows(page, FindPageControlProc, reinterpret_cast<LPARAM>(&find_ctx));
			ctrl = find_ctx.m_hFound;
		}
		if (!ctrl) {
			continue;
		}
		used.push_back(ctrl);
		::SetWindowPos(ctrl, nullptr, OptionsPx120(c.m_nX, dpi), OptionsPx120(c.m_nY, dpi),
					   std::max(1, OptionsPx120(c.m_nCx, dpi)),
					   std::max(1, OptionsPx120(c.m_nCy, dpi)), SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

struct CheckBinding {
	WORD m_dwId;
	bool Settings::* m_pField;
};

void InitCheckBindings(HWND dlg, Settings& settings, const CheckBinding* bindings, int count)
{
	for (int i = 0; i < count; ++i) {
		::CheckDlgButton(dlg, bindings[i].m_dwId,
						 settings.*(bindings[i].m_pField) ? BST_CHECKED : BST_UNCHECKED);
	}
}

void CommitCheckBindings(HWND dlg, Settings& settings, const CheckBinding* bindings, int count)
{
	for (int i = 0; i < count; ++i) {
		settings.*(bindings[i].m_pField) =
			::IsDlgButtonChecked(dlg, bindings[i].m_dwId) == BST_CHECKED;
	}
}

std::wstring HotkeyVkName(int vk)
{
	if (vk <= 0) {
		return {};
	}
	const UINT scan = ::MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
	wchar_t name[64] = {};
	if (scan && ::GetKeyNameTextW(static_cast<LONG>(scan) << 16, name,
								  static_cast<int>(std::size(name))) > 0)
	{
		return name;
	}
	return {};
}

std::wstring FormatHotkey(int value)
{
	if (value == 0) {
		return {};
	}
	const int vk = value & 0xFF;
	const int mods = (value >> 8) & 0xFF;
	std::wstring text;
	if (mods & 0x1) {
		text += L"Ctrl+";
	}
	if (mods & 0x2) {
		text += L"Alt+";
	}
	if (mods & 0x4) {
		text += L"Shift+";
	}
	text += HotkeyVkName(vk);
	return text;
}

int ParseHotkeyText(const std::wstring& text)
{
	if (text.empty()) {
		return 0;
	}
	int mods = 0;
	std::wstring token;
	std::wstring key;
	size_t start = 0;
	while (start <= text.size()) {
		const size_t plus = text.find(L'+', start);
		token = text.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start);
		if (plus == std::wstring::npos) {
			key = token;
			break;
		}
		if (::lstrcmpiW(token.c_str(), L"Ctrl") == 0) {
			mods |= 0x1;
		} else if (::lstrcmpiW(token.c_str(), L"Alt") == 0) {
			mods |= 0x2;
		} else if (::lstrcmpiW(token.c_str(), L"Shift") == 0) {
			mods |= 0x4;
		} else {
			key = token;
		}
		start = plus + 1;
	}
	if (key.empty()) {
		return 0;
	}
	for (int vk = 1; vk < 255; ++vk) {
		if (::lstrcmpiW(HotkeyVkName(vk).c_str(), key.c_str()) == 0) {
			return (mods << 8) | vk;
		}
	}
	return 0;
}

struct HotkeyEntry {
	int m_nCmd;
	const wchar_t* m_pText;
};
const HotkeyEntry kKeyboardCommands[] = {
	{40010, L"File | New Search Window"},
	{40014, L"File | Open File List..."},
	{40015, L"File | Close File List"},
	{40011, L"File | Close"},
	{40012, L"File | Export..."},
	{41007, L"File | Copy Full Name to Clipboard"},
	{41008, L"File | Copy Path to Clipboard"},
	{41068, L"File | Set Run Count..."},
	{41065, L"File | Create Shortcut"},
	{41004, L"File | Delete"},
	{41005, L"File | Delete (Permanently)"},
	{41050, L"File | Edit"},
	{41000, L"File | Open"},
	{41057, L"File | Open Selection and Close Everything"},
	{41002, L"File | Explore Path"},
	{41048, L"File | Open New"},
	{41003, L"File | Open Path"},
	{41049, L"File | Open With"},
	{41056, L"File | Open With Default Verb"},
	{41051, L"File | Play"},
	{41053, L"File | Preview"},
	{41052, L"File | Print"},
	{41054, L"File | Print To"},
	{41009, L"File | Properties"},
	{41064, L"File | Read Extended Information"},
	{41006, L"File | Rename"},
	{41055, L"File | Run As"},
	{40013, L"File | Exit"},
	{41011, L"File | Copy Name to Clipboard"},
	{41076, L"File | Open Selection and do not Close Everything"},
	{41077, L"File | Open most run"},
	{41078, L"File | Open last run"},
	{41500, L"File | Custom Verb 1"},
	{41501, L"File | Custom Verb 2"},
	{41502, L"File | Custom Verb 3"},
	{41503, L"File | Custom Verb 4"},
	{41504, L"File | Custom Verb 5"},
	{41505, L"File | Custom Verb 6"},
	{41506, L"File | Custom Verb 7"},
	{41507, L"File | Custom Verb 8"},
	{41508, L"File | Custom Verb 9"},
	{41509, L"File | Custom Verb 10"},
	{41510, L"File | Custom Verb 11"},
	{41511, L"File | Custom Verb 12"},
	{41800, L"Indexes | Folders | Rescan All Now"},
	{41801, L"Indexes | Force Rebuild"},
	{40020, L"Edit | Cut"},
	{40021, L"Edit | Copy"},
	{40022, L"Edit | Paste"},
	{40023, L"Edit | Select All"},
	{40029, L"Edit | Invert Selection"},
	{40092, L"Edit | Copy to Folder..."},
	{40093, L"Edit | Move to Folder..."},
	{40094, L"Edit | Advanced | Advanced Copy to Folder..."},
	{40095, L"Edit | Advanced | Advanced Move to Folder..."},
	{40035, L"View | Filters"},
	{40055, L"View | Preview"},
	{40039, L"View | Status Bar"},
	{40051, L"View | Details"},
	{40052, L"View | Medium Thumbnails"},
	{40053, L"View | Large Thumbnails"},
	{40054, L"View | Extra Large Thumbnails"},
	{40057, L"View | Increase Thumbnail Size"},
	{40058, L"View | Decrease Thumbnail Size"},
	{40045, L"View | Window Size | Small"},
	{40046, L"View | Window Size | Medium"},
	{40047, L"View | Window Size | Large"},
	{40044, L"View | Window Size | Auto Fit"},
	{40030, L"View | Zoom | Zoom In"},
	{40031, L"View | Zoom | Zoom Out"},
	{40032, L"View | Zoom | Reset"},
	{40040, L"View | Go To | Back"},
	{40041, L"View | Go To | Forward"},
	{40049, L"View | Go To | Home"},
	{40056, L"View | Go To | Show All History"},
	{41300, L"View | Sort by | Name"},
	{41301, L"View | Sort by | Path"},
	{41302, L"View | Sort by | Size"},
	{41303, L"View | Sort by | Extension"},
	{41304, L"View | Sort by | Type"},
	{41305, L"View | Sort by | Date Modified"},
	{41306, L"View | Sort by | Date Created"},
	{41307, L"View | Sort by | Attributes"},
	{41308, L"View | Sort by | File List Filename"},
	{41309, L"View | Sort by | Run Count"},
	{41312, L"View | Sort by | Date Run"},
	{41310, L"View | Sort by | Date Recently Changed"},
	{41311, L"View | Sort by | Date Accessed"},
	{40037, L"View | Sort by | Ascending"},
	{40038, L"View | Sort by | Descending"},
	{40036, L"View | Refresh"},
	{40034, L"View | Fullscreen"},
	{40050, L"View | Toggle LTR/RTL direction"},
	{40042, L"View | On Top | Never"},
	{40043, L"View | On Top | Always"},
	{40048, L"View | On Top | While Searching"},
	{40060, L"Search | Match Case"},
	{40061, L"Search | Match Whole Word"},
	{40062, L"Search | Match Path"},
	{40066, L"Search | Match Diacritics"},
	{40063, L"Search | Enable Regex"},
	{40069, L"Search | Advanced Search..."},
	{40067, L"Search | Add to Filters..."},
	{40068, L"Search | Organize Filters..."},
	{40090, L"Bookmarks | Add to Bookmarks..."},
	{40091, L"Bookmarks | Organize Bookmarks..."},
	{40074, L"Tools | Options..."},
	{40075, L"Tools | Console"},
	{40076, L"Tools | File List Editor..."},
	{40072, L"Tools | Connect to ETP Server..."},
	{40073, L"Tools | Disconnect from ETP Server"},
	{40080, L"Help | Everything Help"},
	{40084, L"Help | Search Syntax"},
	{40086, L"Help | Regex Syntax"},
	{40085, L"Help | Command Line Options"},
	{40081, L"Help | Everything Website"},
	{40082, L"Help | Check for Updates..."},
	{40083, L"Help | About Everything..."},
	{40087, L"Help | Donate"},
	{42000, L"Search Edit | Focus Search Edit"},
	{42019, L"Search Edit | Delete Previous Word"},
	{42020, L"Search Edit | Auto Complete Search"},
	{42021, L"Search Edit | Show Search History"},
	{42022, L"Search Edit | Show All Search History"},
	{41019, L"Result List | Item Up"},
	{41018, L"Result List | Item Down"},
	{41020, L"Result List | Page Up"},
	{41021, L"Result List | Page Down"},
	{41022, L"Result List | Start of List"},
	{41023, L"Result List | End of List"},
	{41025, L"Result List | Item Up Extend"},
	{41024, L"Result List | Item Down extend"},
	{41026, L"Result List | Page Up Extend"},
	{41027, L"Result List | Page Down Extend"},
	{41028, L"Result List | Start of List Extend"},
	{41029, L"Result List | End of List Extend"},
	{41031, L"Result List | Focus Up"},
	{41030, L"Result List | Focus Down"},
	{41032, L"Result List | Focus Page Up"},
	{41033, L"Result List | Focus Page Down"},
	{41034, L"Result List | Focus Start of List"},
	{41035, L"Result List | Focus End of List"},
	{41059, L"Result List | Focus Up Extend"},
	{41058, L"Result List | Focus Down Extend"},
	{41060, L"Result List | Focus Page Up Extend"},
	{41061, L"Result List | Focus Page Down Extend"},
	{41062, L"Result List | Focus Start of List Extend"},
	{41063, L"Result List | Focus End of List Extend"},
	{41010, L"Result List | Focus Result List"},
	{41074, L"Result List | Focus Highest Run Count Result"},
	{41075, L"Result List | Focus Last Run Result"},
	{41401, L"Result List | Toggle Path Column"},
	{41402, L"Result List | Toggle Size Column"},
	{41403, L"Result List | Toggle Extension Column"},
	{41404, L"Result List | Toggle Type Column"},
	{41405, L"Result List | Toggle Date Modified Column"},
	{41406, L"Result List | Toggle Date Created Column"},
	{41407, L"Result List | Toggle Attributes Column"},
	{41408, L"Result List | Toggle File List Filename Column"},
	{41409, L"Result List | Toggle Run Count Column"},
	{41410, L"Result List | Toggle Date Recently Changed Column"},
	{41411, L"Result List | Toggle Date Accessed Column"},
	{41412, L"Result List | Toggle Date Run Column"},
	{41012, L"Result List | Size All Columns to Fit"},
	{41066, L"Result List | Size Result List to Fit"},
	{41046, L"Result List | Context Menu"},
	{41036, L"Result List | Scroll Left or Thumbnail Left"},
	{41037, L"Result List | Scroll Right or Thumbnail Right"},
	{41038, L"Result List | Scroll Page Left or Thumbnail Focus Left"},
	{41039, L"Result List | Scroll Page Right or Thumbnail Focus Right"},
	{41070, L"Result List | Left Extend"},
	{41071, L"Result List | Right Extend"},
	{41072, L"Result List | Focus Left Extend"},
	{41073, L"Result List | Focus Right Extend"},
	{41040, L"Result List | Select Focus"},
	{41041, L"Result List | Toggle Focus Selection"},
	{41067, L"Result List | Copy as CSV"},
	{42030, L"Preview | Focus Preview"},
};

const wchar_t* const kKeyboardShortcuts[] = {L"Ctrl+N (Global)"};

void FillKeyboardCommandList(HWND dlg, int list_id)
{
	HWND list = ::GetDlgItem(dlg, list_id);
	if (!list) {
		return;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);
	for (const auto& entry : kKeyboardCommands) {
		const LRESULT index =
			::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(entry.m_pText));
		if (index >= 0) {
			::SendMessageW(list, LB_SETITEMDATA, static_cast<WPARAM>(index),
						   static_cast<LPARAM>(entry.m_nCmd));
		}
	}
	::SendMessageW(list, LB_SETCURSEL, 0, 0);
}

std::vector<int> SplitCommandKeyValues(const std::wstring& value)
{
	std::vector<int> values;
	size_t start = 0;
	while (start <= value.size()) {
		size_t end = value.find(L',', start);
		if (end == std::wstring::npos) {
			end = value.size();
		}
		std::wstring part = value.substr(start, end - start);
		while (!part.empty() && iswspace(part.front())) {
			part.erase(part.begin());
		}
		while (!part.empty() && iswspace(part.back())) {
			part.pop_back();
		}
		if (!part.empty()) {
			values.push_back(_wtoi(part.c_str()));
		}
		if (end >= value.size()) {
			break;
		}
		start = end + 1;
	}
	return values;
}

std::wstring JoinCommandKeyValues(const std::vector<int>& values)
{
	std::wstring out;
	for (size_t i = 0; i < values.size(); ++i) {
		if (i) {
			out.push_back(L',');
		}
		out += std::to_wstring(values[i]);
	}
	return out;
}

int EncodeShortcut(int vk, bool ctrl, bool alt, bool shift)
{
	unsigned int mods = 0;
	if (ctrl) {
		mods |= 0x1;
	}
	if (alt) {
		mods |= 0x2;
	}
	if (shift) {
		mods |= 0x4;
	}
	return static_cast<int>(((mods & 0xFFu) << 8) | (static_cast<unsigned int>(vk) & 0xFFu));
}

constexpr int kShortcutScopeGlobal = 0x0000;
constexpr int kShortcutScopeSearchEdit = 0x1000;
constexpr int kShortcutScopeResultList = 0x2000;
constexpr int kShortcutScopeMask = 0x3000;
constexpr int kShortcutKeyMask = 0x0FFF;

const wchar_t* ShortcutScopeName(int value)
{
	switch (value & kShortcutScopeMask) {
	case kShortcutScopeSearchEdit:
		return L"Search Edit";
	case kShortcutScopeResultList:
		return L"Result List";
	default:
		return L"Global";
	}
}

int ShortcutScopeFlagFromIndex(int index)
{
	switch (index) {
	case 1:
		return kShortcutScopeSearchEdit;
	case 2:
		return kShortcutScopeResultList;
	default:
		return kShortcutScopeGlobal;
	}
}

int ShortcutScopeIndex(int value)
{
	switch (value & kShortcutScopeMask) {
	case kShortcutScopeSearchEdit:
		return 1;
	case kShortcutScopeResultList:
		return 2;
	default:
		return 0;
	}
}

std::wstring FormatShortcutKeyPart(int value)
{
	const int key_part = value & kShortcutKeyMask;
	return key_part == 0 ? std::wstring() : FormatHotkey(key_part);
}

std::wstring FormatShortcutListItem(int value)
{
	std::wstring text = FormatShortcutKeyPart(value);
	if (text.empty()) {
		text = L"0x00";
	}
	text += L" (";
	text += ShortcutScopeName(value);
	text += L")";
	return text;
}

const wchar_t* ShortcutCommandText(int command_id)
{
	for (const HotkeyEntry& entry : kKeyboardCommands) {
		if (entry.m_nCmd == command_id) {
			return entry.m_pText;
		}
	}
	return L"";
}

void FillShortcutUsedByList(HWND list, const Settings* pSettings, int value)
{
	if (!list) {
		return;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);
	const int key_part = value & kShortcutKeyMask;
	if (!pSettings || key_part == 0) {
		return;
	}

	std::vector<std::pair<int, int>> hits;
	for (const HotkeyEntry& entry : kKeyboardCommands) {
		const auto it = pSettings->command_keys.find(entry.m_nCmd);
		if (it == pSettings->command_keys.end()) {
			continue;
		}
		for (int existing : SplitCommandKeyValues(it->second)) {
			if ((existing & kShortcutKeyMask) != key_part) {
				continue;
			}
			hits.emplace_back(existing, entry.m_nCmd);
		}
	}
	std::stable_sort(hits.begin(), hits.end(),
					 [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
						 if (a.first != b.first) {
						 	return a.first < b.first;
						 }
						 return a.second < b.second;
					 });
	for (const auto& hit : hits) {
		std::wstring text = ShortcutCommandText(hit.second);
		text += L" (";
		text += ShortcutScopeName(hit.first);
		text += L")";
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
	}
}

void FillKeyboardShortcutListForCommand(HWND dlg, int list_id, const Settings* pSettings,
										int nCommand)
{
	HWND list = ::GetDlgItem(dlg, list_id);
	if (!list) {
		return;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);

	if (pSettings) {
		const auto it = pSettings->command_keys.find(nCommand);
		if (it != pSettings->command_keys.end()) {
			for (int value : SplitCommandKeyValues(it->second)) {
				const std::wstring text = FormatShortcutListItem(value);
				::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
			}
			if (::SendMessageW(list, LB_GETCOUNT, 0, 0) > 0) {
				::SendMessageW(list, LB_SETCURSEL, 0, 0);
			}
		}
		return;
	}

	for (const wchar_t* text : kKeyboardShortcuts) {
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
	}
}

struct ShortcutCaptureState {
	int m_nValue = 0;
	int m_nDpi = 120;
	bool m_bCtrl = false;
	bool m_bAlt = false;
	bool m_bShift = false;
	bool m_bOk = false;
	bool m_bEdit = false;
	const Settings* m_pSettings = nullptr;
	HWND m_hDlg = nullptr;
	HWND m_hKeyEdit = nullptr;
	HWND m_hScope = nullptr;
	HWND m_hUsedList = nullptr;
	WNDPROC m_pOldEditProc = nullptr;
	HHOOK m_hHook = nullptr;
};

ShortcutCaptureState* g_pShortcutCaptureState = nullptr;

void ShortcutCapturePlaceControl(HWND dlg, int id, int x, int y, int cx, int cy, int dpi,
								 const POINT& origin)
{
	if (HWND child = ::GetDlgItem(dlg, id)) {
		::SetWindowPos(child, nullptr, ::MulDiv(x, dpi, 120) - origin.x,
					   ::MulDiv(y, dpi, 120) - origin.y, ::MulDiv(cx, dpi, 120),
					   ::MulDiv(cy, dpi, 120), SWP_NOZORDER);
	}
}

void ShortcutCapturePlaceStatic(HWND dlg, const wchar_t* text, int x, int y, int cx, int cy,
								int dpi, const POINT& origin)
{
	for (HWND child = ::GetWindow(dlg, GW_CHILD); child; child = ::GetWindow(child, GW_HWNDNEXT)) {
		wchar_t cls[64] = {};
		::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
		if (::lstrcmpiW(cls, L"Static") != 0) {
			continue;
		}
		wchar_t buf[256] = {};
		::GetWindowTextW(child, buf, static_cast<int>(std::size(buf)));
		if (::lstrcmpW(buf, text) != 0) {
			continue;
		}
		::SetWindowPos(child, nullptr, ::MulDiv(x, dpi, 120) - origin.x,
					   ::MulDiv(y, dpi, 120) - origin.y, ::MulDiv(cx, dpi, 120),
					   ::MulDiv(cy, dpi, 120), SWP_NOZORDER);
		return;
	}
}

void ShortcutCaptureLayout(HWND dlg, int dpi)
{

	POINT origin{0, 0};
	::ClientToScreen(dlg, &origin);
	RECT wr{};
	::GetWindowRect(dlg, &wr);
	origin.x -= wr.left;
	origin.y -= wr.top;
	ShortcutCapturePlaceStatic(dlg, L"&Use shortcut in:", 18, 47, 100, 18, dpi, origin);
	ShortcutCapturePlaceControl(dlg, 1168, 18, 69, 100, 23, dpi, origin);
	ShortcutCapturePlaceStatic(dlg, L"Shortcut &key:", 133, 47, 255, 18, dpi, origin);
	ShortcutCapturePlaceControl(dlg, 1170, 133, 69, 255, 26, dpi, origin);
	ShortcutCapturePlaceStatic(dlg, L"Shortcut key &currently used by:", 18, 103, 370, 18, dpi,
							   origin);
	ShortcutCapturePlaceControl(dlg, 1169, 18, 125, 370, 90, dpi, origin);
	ShortcutCapturePlaceControl(dlg, IDOK, 193, 230, 93, 28, dpi, origin);
	ShortcutCapturePlaceControl(dlg, IDCANCEL, 294, 230, 93, 28, dpi, origin);
}

void ShortcutCaptureApplyKey(ShortcutCaptureState* state, int vk)
{
	if (!state) {
		return;
	}
	if (vk == VK_ESCAPE) {
		::PostMessageW(state->m_hDlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
		return;
	}
	if (vk == VK_RETURN) {
		::PostMessageW(state->m_hDlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
		return;
	}

	if (vk == VK_SHIFT
		|| vk == VK_LSHIFT
		|| vk == VK_RSHIFT
		|| vk == VK_CONTROL
		|| vk == VK_LCONTROL
		|| vk == VK_RCONTROL
		|| vk == VK_MENU
		|| vk == VK_LMENU
		|| vk == VK_RMENU
		|| vk == VK_LWIN
		|| vk == VK_RWIN
		|| vk == VK_CAPITAL
		|| vk == VK_NUMLOCK
		|| vk == VK_SCROLL)
	{
		return;
	}
	const bool ctrl = state->m_bCtrl || ((::GetKeyState(VK_CONTROL) & 0x8000) != 0);
	const bool alt = state->m_bAlt || ((::GetKeyState(VK_MENU) & 0x8000) != 0);
	const bool shift = state->m_bShift || ((::GetKeyState(VK_SHIFT) & 0x8000) != 0);
	state->m_nValue = EncodeShortcut(vk, ctrl, alt, shift) | (state->m_nValue & kShortcutScopeMask);
	if (state->m_hKeyEdit) {
		const std::wstring text = FormatShortcutKeyPart(state->m_nValue);
		::SetWindowTextW(state->m_hKeyEdit, text.c_str());
	}
	FillShortcutUsedByList(state->m_hUsedList, state->m_pSettings, state->m_nValue);
}

HHOOK g_shortcut_capture_hook = nullptr;

LRESULT CALLBACK ShortcutCaptureHookProc(int code, WPARAM wparam, LPARAM lparam)
{
	if (code < 0 || !g_pShortcutCaptureState) {
		return ::CallNextHookEx(g_shortcut_capture_hook, code, wparam, lparam);
	}
	const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
	const int vk = info ? static_cast<int>(info->vkCode) : 0;
	auto set_modifier = [&](int key, bool down) {
		switch (key) {
		case VK_CONTROL:
		case VK_LCONTROL:
		case VK_RCONTROL:
			g_pShortcutCaptureState->m_bCtrl = down;
			break;
		case VK_MENU:
		case VK_LMENU:
		case VK_RMENU:
			g_pShortcutCaptureState->m_bAlt = down;
			break;
		case VK_SHIFT:
		case VK_LSHIFT:
		case VK_RSHIFT:
			g_pShortcutCaptureState->m_bShift = down;
			break;
		default:
			break;
		}
	};
	if (wparam == WM_KEYUP || wparam == WM_SYSKEYUP) {
		set_modifier(vk, false);
		return ::CallNextHookEx(g_shortcut_capture_hook, code, wparam, lparam);
	}
	if (wparam != WM_KEYDOWN && wparam != WM_SYSKEYDOWN) {
		return ::CallNextHookEx(g_shortcut_capture_hook, code, wparam, lparam);
	}
	set_modifier(vk, true);
	ShortcutCaptureApplyKey(g_pShortcutCaptureState, vk);
	return 1;
}

void ShortcutCaptureSyncScope(ShortcutCaptureState* state)
{
	if (!state) {
		return;
	}
	const int index =
		state->m_hScope ? static_cast<int>(::SendMessageW(state->m_hScope, CB_GETCURSEL, 0, 0)) : 0;
	state->m_nValue = (state->m_nValue & kShortcutKeyMask) | ShortcutScopeFlagFromIndex(index);
	FillShortcutUsedByList(state->m_hUsedList, state->m_pSettings, state->m_nValue);
}

LRESULT CALLBACK ShortcutKeyEditProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* state = reinterpret_cast<ShortcutCaptureState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	switch (msg) {
	case WM_GETDLGCODE:
		return DLGC_WANTALLKEYS;
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		ShortcutCaptureApplyKey(state, static_cast<int>(wparam));
		return 0;
	case WM_CHAR:
	case WM_SYSCHAR:
		if (state) {
			return 0;
		}
		break;
	default:
		break;
	}
	WNDPROC old = state ? state->m_pOldEditProc : nullptr;
	if (old) {
		return ::CallWindowProcW(old, hwnd, msg, wparam, lparam);
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

INT_PTR CALLBACK ShortcutCaptureDlgProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* state = reinterpret_cast<ShortcutCaptureState*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG: {
		state = reinterpret_cast<ShortcutCaptureState*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
		if (!state) {
			return TRUE;
		}
		state->m_hDlg = dlg;
		state->m_hKeyEdit = ::GetDlgItem(dlg, 1170);
		state->m_hScope = ::GetDlgItem(dlg, 1168);
		state->m_hUsedList = ::GetDlgItem(dlg, 1169);

		int dpi = state->m_nDpi;
		if (dpi <= 96) {
			ScopedReleaseDc screen(nullptr, ::GetDC(nullptr));
			if (screen) {
				dpi = ::GetDeviceCaps(screen.get(), LOGPIXELSX);
			}
			if (dpi <= 0) {
				dpi = 120;
			}
		}
		::SetWindowPos(dlg, nullptr, 0, 0, ::MulDiv(406, dpi, 120), ::MulDiv(277, dpi, 120),
					   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		ShortcutCaptureLayout(dlg, dpi);

		if (HWND hScopeCombo = ::GetDlgItem(dlg, 1168)) {
			const LRESULT nItemHeight =
				::SendMessageW(hScopeCombo, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0);
			if (nItemHeight > 0) {
				::SendMessageW(hScopeCombo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1),
							   nItemHeight - 1);
			}
		}
		if (state->m_hScope) {
			::SendMessageW(state->m_hScope, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Global"));
			::SendMessageW(state->m_hScope, CB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(L"Search Edit"));
			::SendMessageW(state->m_hScope, CB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(L"Result List"));
			::SendMessageW(state->m_hScope, CB_SETCURSEL,
						   static_cast<WPARAM>(ShortcutScopeIndex(state->m_nValue)), 0);
		}
		if (state->m_hKeyEdit) {
			const std::wstring text = FormatShortcutKeyPart(state->m_nValue);
			::SetWindowTextW(state->m_hKeyEdit, text.c_str());

			const LONG nEditStyle = ::GetWindowLongW(state->m_hKeyEdit, GWL_STYLE);
			::SetWindowLongW(state->m_hKeyEdit, GWL_STYLE,
							 (nEditStyle & ~static_cast<LONG>(ES_READONLY)) | WS_CLIPSIBLINGS |
								 WS_CLIPCHILDREN);
			::SetWindowLongPtrW(state->m_hKeyEdit, GWLP_USERDATA,
								reinterpret_cast<LONG_PTR>(state));
			state->m_pOldEditProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
				state->m_hKeyEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ShortcutKeyEditProc)));
		}
		FillShortcutUsedByList(state->m_hUsedList, state->m_pSettings, state->m_nValue);
		if (state->m_hKeyEdit) {
			::SetFocus(state->m_hKeyEdit);
		}
		g_pShortcutCaptureState = state;
		::SetForegroundWindow(dlg);
		::SetActiveWindow(dlg);

		state->m_hHook = ::SetWindowsHookExW(WH_KEYBOARD_LL, &ShortcutCaptureHookProc,
											 ::GetModuleHandleW(nullptr), 0);
		return TRUE;
	}
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		ShortcutCaptureApplyKey(state, static_cast<int>(wparam));
		return TRUE;
	case WM_COMMAND:
		if (HIWORD(wparam) == CBN_SELCHANGE && LOWORD(wparam) == 1168) {
			ShortcutCaptureSyncScope(state);
			return TRUE;
		}
		if (LOWORD(wparam) == IDOK) {
			if (state) {
				ShortcutCaptureSyncScope(state);
				state->m_bOk = true;
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (LOWORD(wparam) == IDCANCEL) {
			if (state) {
				state->m_bOk = false;
			}
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		return FALSE;
	case WM_CLOSE:
		if (state) {
			state->m_bOk = false;
		}
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	case WM_DESTROY:
		if (state && state->m_hHook) {
			::UnhookWindowsHookEx(state->m_hHook);
			state->m_hHook = nullptr;
		}
		g_pShortcutCaptureState = nullptr;
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

bool CaptureShortcut(HWND owner, const Settings* pSettings, bool edit, int* pValue)
{
	if (!pValue) {
		return false;
	}

	DialogTemplateBuilder builder(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER, 0,
								  edit ? L"Edit Keyboard Shortcut" : L"Add Keyboard Shortcut", 0, 0,
								  250, 150, kFontPointSize, kFontFace);
	AddStatic(builder, 5, 5, 50, 8, 0, L"&Use shortcut in:");
	AddCombo(builder, 5, 16, 50, 60, 1168);
	AddStatic(builder, 60, 5, 100, 8, 0, L"Shortcut &key:");
	AddEdit(builder, 60, 16, 100, 9, 1170, L"");
	AddStatic(builder, 5, 28, 150, 8, 0, L"Shortcut key &currently used by:");
	AddListBox(builder, 5, 38, 150, 40, 1169);
	AddButton(builder, 90, 84, 40, 11, IDOK, L"OK", true);
	AddButton(builder, 135, 84, 40, 11, IDCANCEL, L"Cancel");
	ShortcutCaptureState state;
	state.m_bEdit = edit;
	state.m_pSettings = pSettings;
	HWND root_owner = owner ? ::GetAncestor(owner, GA_ROOTOWNER) : nullptr;
	state.m_nDpi = ThemeGetDpi(root_owner ? root_owner : owner);
	if (state.m_nDpi <= 0) {
		state.m_nDpi = 120;
	}
	state.m_nValue = *pValue & (kShortcutKeyMask | kShortcutScopeMask);
	const INT_PTR rc =
		::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), owner,
								  ShortcutCaptureDlgProc, reinterpret_cast<LPARAM>(&state));
	if (rc != IDOK || !state.m_bOk) {
		return false;
	}
	*pValue = state.m_nValue & (kShortcutKeyMask | kShortcutScopeMask);
	return true;
}

void FillKeyboardShortcutList(HWND dlg, int list_id)
{
	HWND list = ::GetDlgItem(dlg, list_id);
	if (!list) {
		return;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);
	for (const wchar_t* text : kKeyboardShortcuts) {
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
	}
}

const std::vector<std::wstring> kKeyboardSkeleton = {L"Ctrl+F - Focus search box",
													 L"F3 - Find next", L"F5 - Refresh"};

namespace {

constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kClassesRoot[] = L"Software\\Classes";

bool RegValueExists(HKEY root, const wchar_t* sub, const wchar_t* name)
{
	HKEY key = nullptr;
	if (::RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) {
		return false;
	}
	const LONG rc = ::RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr);
	::RegCloseKey(key);
	return rc == ERROR_SUCCESS;
}

bool RegKeyExists(HKEY root, const wchar_t* sub)
{
	HKEY key = nullptr;
	if (::RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) {
		return false;
	}
	::RegCloseKey(key);
	return true;
}

bool RegDefaultEquals(HKEY root, const wchar_t* sub, const wchar_t* want)
{
	HKEY key = nullptr;
	if (::RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) {
		return false;
	}
	wchar_t buf[512] = {};
	DWORD dwCb = sizeof(buf) - sizeof(wchar_t);
	DWORD dwType = 0;
	const LONG rc =
		::RegQueryValueExW(key, nullptr, nullptr, &dwType, reinterpret_cast<LPBYTE>(buf), &dwCb);
	::RegCloseKey(key);
	return rc == ERROR_SUCCESS && dwType == REG_SZ && ::lstrcmpiW(buf, want) == 0;
}

void RegSetDefault(HKEY root, const wchar_t* sub, const wchar_t* value)
{
	HKEY key = nullptr;
	if (::RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
		ERROR_SUCCESS)
	{
		return;
	}
	::RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
					 static_cast<DWORD>((::lstrlenW(value) + 1) * sizeof(wchar_t)));
	::RegCloseKey(key);
}

void RegRemoveTree(HKEY root, const wchar_t* sub)
{
	::RegDeleteTreeW(root, sub);
}

void RegSetRunValue(const wchar_t* command)
{
	HKEY key = nullptr;
	if (::RegCreateKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
						  &key, nullptr) != ERROR_SUCCESS)
	{
		return;
	}
	::RegSetValueExW(key, L"Everything", 0, REG_SZ, reinterpret_cast<const BYTE*>(command),
					 static_cast<DWORD>((::lstrlenW(command) + 1) * sizeof(wchar_t)));
	::RegCloseKey(key);
}

void RegDeleteRunValue()
{
	HKEY key = nullptr;
	if (::RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
		return;
	}
	::RegDeleteValueW(key, L"Everything");
	::RegCloseKey(key);
}

std::wstring ExpandEnvPath(const wchar_t* env_rel)
{
	wchar_t buffer[MAX_PATH * 2] = {};
	const DWORD dwN =
		::ExpandEnvironmentStringsW(env_rel, buffer, static_cast<DWORD>(std::size(buffer)));
	if (dwN == 0 || dwN > std::size(buffer)) {
		return std::wstring();
	}
	return std::wstring(buffer);
}

bool ShortcutExists(const wchar_t* env_rel)
{
	const std::wstring path = ExpandEnvPath(env_rel);
	if (path.empty()) {
		return false;
	}
	return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

const wchar_t* const kStartMenuShortcut =
	L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs\\Everything.lnk";
const wchar_t* const kCommonStartMenuShortcut =
	L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs\\Everything.lnk";
const wchar_t* const kDesktopShortcut = L"%USERPROFILE%\\Desktop\\Everything.lnk";
const wchar_t* const kCommonDesktopShortcut = L"%PUBLIC%\\Desktop\\Everything.lnk";
const wchar_t* const kQuickLaunchShortcut =
	L"%APPDATA%\\Microsoft\\Internet Explorer\\Quick Launch\\Everything.lnk";

bool ServiceIsRunning(const wchar_t* lpcwszName)
{
	SC_HANDLE hManager = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
	if (!hManager) {
		return false;
	}
	SC_HANDLE hService = ::OpenServiceW(hManager, lpcwszName, SERVICE_QUERY_STATUS);
	bool bRunning = false;
	if (hService) {
		SERVICE_STATUS status{};
		if (::QueryServiceStatus(hService, &status)) {
			bRunning = status.dwCurrentState == SERVICE_RUNNING;
		}
		::CloseServiceHandle(hService);
	}
	::CloseServiceHandle(hManager);
	return bRunning;
}

void QueryGeneralShellState(int* start_with_windows, bool* service, bool* context_menu,
							bool* start_menu, bool* desktop, bool* quick_launch,
							bool* url_protocol, int* efu_assoc)
{
	*start_with_windows =
		RegValueExists(HKEY_LOCAL_MACHINE,
					   L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Everything")
			? 2
			: (RegValueExists(HKEY_CURRENT_USER,
							  L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
							  L"Everything")
				   ? 1
				   : 0);
	*service = ServiceIsRunning(L"Everything");
	*context_menu = RegKeyExists(HKEY_CLASSES_ROOT, L"*\\shell\\Search Everything...")
		|| RegKeyExists(HKEY_CLASSES_ROOT, L"Directory\\shell\\Search Everything...");
	*start_menu = ShortcutExists(kStartMenuShortcut) || ShortcutExists(kCommonStartMenuShortcut);
	*desktop = ShortcutExists(kDesktopShortcut) || ShortcutExists(kCommonDesktopShortcut);
	*quick_launch = ShortcutExists(kQuickLaunchShortcut);
	*url_protocol = RegKeyExists(HKEY_CURRENT_USER, L"Software\\Classes\\Everything");
	// A machine-wide association shows as indeterminate (Everything does the
	// same); a per-user association shows as checked.
	if (RegKeyExists(HKEY_LOCAL_MACHINE, L"Software\\Classes\\.efu")) {
		*efu_assoc = 2;
	} else if (RegDefaultEquals(HKEY_CURRENT_USER, L"Software\\Classes\\.efu",
								L"Everything.efu")
		|| RegDefaultEquals(HKEY_CURRENT_USER, L"Software\\Classes\\.efu",
								L"Everything.FileList"))
	{
		*efu_assoc = 1;
	} else {
		*efu_assoc = 0;
	}
}

void ApplyGeneralShellState(HWND dlg, const Settings& s)
{
	::CheckDlgButton(dlg, IDC_GEN_STORE_APPDATA, BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_CHECK_UPDATES,
					 s.check_for_updates_on_startup ? BST_CHECKED : BST_UNCHECKED);
	int start_with_windows = 0, efu_assoc = 0;
	bool service = false, context_menu = false, start_menu = false, desktop = false,
		 quick_launch = false, url_protocol = false;
	QueryGeneralShellState(&start_with_windows, &service, &context_menu, &start_menu, &desktop,
						   &quick_launch, &url_protocol, &efu_assoc);
	::CheckDlgButton(dlg, IDC_GEN_START_WITH_WINDOWS,
					 start_with_windows == 2
						 ? BST_INDETERMINATE
						 : (start_with_windows ? BST_CHECKED : BST_UNCHECKED));
	::CheckDlgButton(dlg, IDC_GEN_RUN_AS_ADMIN, s.run_as_admin ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_SERVICE, service ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_CONTEXT_MENU, context_menu ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_START_MENU, start_menu ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_DESKTOP_SHORTCUT, desktop ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_QUICK_LAUNCH, quick_launch ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_URL_PROTOCOL, url_protocol ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, IDC_GEN_EFU_ASSOC, efu_assoc == 2
												 ? BST_INDETERMINATE
												 : (efu_assoc ? BST_CHECKED : BST_UNCHECKED));
}

std::wstring OptionsVolumeName(const wchar_t* root, const wchar_t* label)
{
	wchar_t drive[3] = {root[0], L':', 0};
	if (label && label[0]) {
		return std::wstring(label) + L" (" + drive + L")";
	}
	return std::wstring(L"Local Disk (") + drive + L")";
}

int FillOptionsVolumeList(HWND list, const wchar_t* filesystem)
{
	if (!list) {
		return 0;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);
	wchar_t roots[MAX_PATH * 4] = {};
	const DWORD dwTotal = ::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(roots)), roots);
	int count = 0;
	for (DWORD dwOffset = 0; dwOffset < dwTotal;) {
		const wchar_t* root = roots + dwOffset;
		dwOffset += static_cast<DWORD>(::lstrlenW(root) + 1);
		if (root[0] == 0) {
			continue;
		}
		wchar_t fs[MAX_PATH] = {};
		wchar_t label[MAX_PATH] = {};
		if (!::GetVolumeInformationW(root, label, static_cast<DWORD>(std::size(label)), nullptr,
									 nullptr, nullptr, fs, static_cast<DWORD>(std::size(fs))))
		{
			continue;
		}
		if (::lstrcmpiW(fs, filesystem) != 0) {
			continue;
		}
		const std::wstring text = OptionsVolumeName(root, label);
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
		++count;
	}
	return count;
}

void UpdateVolumeSettingsButton(HWND page, int list_id, int button_id)
{
	HWND list = ::GetDlgItem(page, list_id);
	HWND button = ::GetDlgItem(page, button_id);
	if (!list || !button) {
		return;
	}
	const int selected = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
	if (selected < 0) {
		return;
	}
	const int length =
		static_cast<int>(::SendMessageW(list, LB_GETTEXTLEN, static_cast<WPARAM>(selected), 0));
	if (length <= 0) {
		return;
	}
	std::wstring item(static_cast<size_t>(length), L'\0');
	::SendMessageW(list, LB_GETTEXT, static_cast<WPARAM>(selected),
				   reinterpret_cast<LPARAM>(item.data()));
	::SetWindowTextW(button, (L"Settings for " + item).c_str());
}

}

void EnumerateLanguagePacksInDir(const std::wstring& wstrDir, std::vector<std::wstring>* pOut)
{
	if (wstrDir.empty() || !pOut) {
		return;
	}
	WIN32_FIND_DATAW tagFd{};
	HANDLE hFind = ::FindFirstFileW((wstrDir + L"\\*.lng").c_str(), &tagFd);
	if (hFind == INVALID_HANDLE_VALUE) {
		return;
	}
	do {
		if (tagFd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			continue;
		}
		std::wstring wstrStem = tagFd.cFileName;
		const size_t nDot = wstrStem.find_last_of(L'.');
		if (nDot != std::wstring::npos) {
			wstrStem.erase(nDot);
		}
		if (!wstrStem.empty() && std::find(pOut->begin(), pOut->end(), wstrStem) == pOut->end()) {
			pOut->push_back(wstrStem);
		}
	} while (::FindNextFileW(hFind, &tagFd));
	::FindClose(hFind);
}
std::vector<std::wstring> EnumerateLanguagePacks()
{
	std::vector<std::wstring> packs;
	wchar_t wszAryExe[MAX_PATH * 2] = {};
	if (::GetModuleFileNameW(nullptr, wszAryExe, static_cast<DWORD>(std::size(wszAryExe))) > 0) {
		std::wstring wstrExe(wszAryExe);
		const size_t nSlash = wstrExe.find_last_of(L"\\/");
		if (nSlash != std::wstring::npos) {
			EnumerateLanguagePacksInDir(wstrExe.substr(0, nSlash), &packs);
		}
	}
	EnumerateLanguagePacksInDir(Settings::DefaultDataDirectory(), &packs);
	return packs;
}

size_t LoadLanguagePackFile(const std::wstring& wstrPath)
{
	HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return 0;
	}
	LARGE_INTEGER sizeFile{};
	if (!::GetFileSizeEx(hFile, &sizeFile)
		|| sizeFile.QuadPart <= 0
		|| sizeFile.QuadPart > (1 << 20))
	{
		::CloseHandle(hFile);
		return 0;
	}
	std::string strRaw(static_cast<size_t>(sizeFile.QuadPart), '\0');
	DWORD dwRead = 0;
	const BOOL bOk =
		::ReadFile(hFile, strRaw.data(), static_cast<DWORD>(strRaw.size()), &dwRead, nullptr);
	::CloseHandle(hFile);
	if (!bOk) {
		return 0;
	}
	strRaw.resize(dwRead);
	std::wstring wstrText;
	if (strRaw.size() >= 2
		&& static_cast<unsigned char>(strRaw[0]) == 0xFF
		&& static_cast<unsigned char>(strRaw[1]) == 0xFE)
	{
		wstrText.assign(reinterpret_cast<const wchar_t*>(strRaw.data() + 2),
						(strRaw.size() - 2) / sizeof(wchar_t));
	} else {
		UINT uCp = CP_ACP;
		const char* pData = strRaw.data();
		int nBytes = static_cast<int>(strRaw.size());
		if (nBytes >= 3
			&& static_cast<unsigned char>(pData[0]) == 0xEF
			&& static_cast<unsigned char>(pData[1]) == 0xBB
			&& static_cast<unsigned char>(pData[2]) == 0xBF)
		{
			uCp = CP_UTF8;
			pData += 3;
			nBytes -= 3;
		}
		const int nWide = ::MultiByteToWideChar(uCp, 0, pData, nBytes, nullptr, 0);
		if (nWide <= 0) {
			return 0;
		}
		wstrText.resize(static_cast<size_t>(nWide));
		::MultiByteToWideChar(uCp, 0, pData, nBytes, wstrText.data(), nWide);
	}
	size_t nEntries = 0;
	size_t nPos = 0;
	while (nPos <= wstrText.size()) {
		size_t nEnd = wstrText.find(L'\n', nPos);
		if (nEnd == std::wstring::npos) {
			nEnd = wstrText.size();
		}
		std::wstring wstrLine = wstrText.substr(nPos, nEnd - nPos);
		if (!wstrLine.empty() && wstrLine.back() == L'\r') {
			wstrLine.pop_back();
		}
		const size_t nFirst = wstrLine.find_first_not_of(L" \t");
		if (nFirst != std::wstring::npos
			&& wstrLine[nFirst] != L'#'
			&& wstrLine[nFirst] != L';'
			&& wstrLine.find(L'=') != std::wstring::npos)
		{
			++nEntries;
		}
		if (nEnd >= wstrText.size()) {
			break;
		}
		nPos = nEnd + 1;
	}
	return nEntries;
}


// Everything lists these languages in its language combo.  The language
// packs store localised text, but not the list itself (the names and their
// order come from Everything's own table); "User Default" and "English (US)"
// are prepended and are not part of this table.
struct LanguageChoice {
	WORD m_dwLangId;
	const wchar_t* m_pName;
};

constexpr WORD kLanguageEnglishUs = 0x0409;

// Filled from Everything.lng: every language block in the pack, in the pack's
// table order.  Everything builds its language combo from this table, so
// languages added by a newer pack (English (Canada), Armenian, the two extra
// Spanish variants, ...) appear automatically.
struct LanguagePackChoice {
	WORD m_dwLangId;
	std::wstring m_wstrName;
};

std::vector<LanguagePackChoice> g_language_pack_choices;

const LanguageChoice kLanguageChoices[] = {
	{0x0436u, L"Afrikaans"},
	{0x141Au, L"Bosanski"},
	{0x0406u, L"Dansk"},
	{0x0407u, L"Deutsch"},
	{0x0C09u, L"English (AU)"},
	{0x0809u, L"English (UK)"},
	{0x200Au, L"Espa\u00f1ol (Venezuela)"},
	{0x040Au, L"Espa\u00f1ol (Tradicional)"},
	{0x0425u, L"Eesti keel"},
	{0x040Cu, L"Fran\u00e7ais"},
	{0x041Au, L"Hrvatski"},
	{0x0410u, L"Italiano"},
	{0x0492u, L"kurd\u00ee (Soran\u00ee)"},
	{0x7C92u, L"K\u00fbrd\u00ee (\u0643\u0648\u0631\u062f\u06cc)"},
	{0x040Eu, L"Magyar"},
	{0x0413u, L"Nederlands"},
	{0x0414u, L"Norsk bokm\u00e5l"},
	{0x0443u, L"O\u02bbzbekcha"},
	{0x0415u, L"Polski"},
	{0x0416u, L"Portugu\u00eas (Brasil)"},
	{0x0418u, L"Rom\u00e2n\u0103"},
	{0x041Cu, L"Shqip"},
	{0x041Bu, L"Sloven\u010dina"},
	{0x0424u, L"Sloven\u0161\u010dina"},
	{0x081Au, L"Srpski"},
	{0x040Bu, L"Suomi"},
	{0x041Du, L"Svenska"},
	{0x042Au, L"Ti\u1ebfng Vi\u1ec7t"},
	{0x041Fu, L"T\u00fcrk\u00e7e"},
	{0x0405u, L"\u010ce\u0161tina"},
	{0x0408u, L"\u0395\u03bb\u03bb\u03b7\u03bd\u03b9\u03ba\u03ac"},
	{0x0402u, L"\u0411\u044a\u043b\u0433\u0430\u0440\u0441\u043a\u0438"},
	{0x042Fu, L"\u041c\u0430\u043a\u0435\u0434\u043e\u043d\u0441\u043a\u0438"},
	{0x0419u, L"\u0420\u0443\u0441\u0441\u043a\u0438\u0439"},
	{0x0C1Au, L"\u0421\u0440\u043f\u0441\u043a\u0438"},
	{0x0422u, L"\u0423\u043a\u0440\u0430\u0457\u043d\u0441\u044c\u043a\u0430"},
	{0x040Du, L"\u05e2\u05d1\u05e8\u05d9\u05ea"},
	{0x0480u, L"\u0626\u06c7\u064a\u063a\u06c7\u0631\u0686\u06d5"},
	{0x2401u, L"\u0639\u0631\u0628\u064a"},
	{0x0429u, L"\u0641\u0627\u0631\u0633\u06cc"},
	{0x0845u, L"\u09ac\u09be\u0982\u09b2\u09be"},
	{0x0549u, L"\u0ba4\u0bae\u0bbf\u0bb4\u0bcd (India)"},
	{0x041Eu, L"\u0e20\u0e32\u0e29\u0e32\u0e44\u0e17\u0e22"},
	{0x0051u, L"\u0f56\u0f7c\u0f51\u0f0b\u0f61\u0f72\u0f42"},
	{0x0411u, L"\u65e5\u672c\u8a9e"},
	{0x0804u, L"\u7b80\u4f53\u4e2d\u6587"},
	{0x0404u, L"\u7e41\u9ad4\u4e2d\u6587"},
	{0x0412u, L"\ud55c\uad6d\uc5b4"},
};

bool LanguagePackAvailable()
{
	return !EnumerateLanguagePacks().empty();
}

namespace {

std::unordered_map<std::wstring, std::wstring> g_language_map;
std::unordered_map<std::wstring, std::wstring> g_language_map_plain;

// Everything's Options pages all use the same "&Restore Defaults" resource
// string (base table index 600), while the English source text appears several
// times with different translations (page descriptions).  Remember the entry
// Everything uses and prefer it for every "Restore Defaults" label.
std::wstring g_language_restore_defaults;

uint16_t ReadLe16(const uint8_t* data)
{
	return static_cast<uint16_t>(data[0] | (data[1] << 8));
}

uint32_t ReadLe32(const uint8_t* data)
{
	return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
		   (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

std::wstring Utf8ToWide(const uint8_t* data, size_t size)
{
	if (data == nullptr || size == 0) {
		return std::wstring();
	}
	const int nWide = ::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
											static_cast<int>(size), nullptr, 0);
	if (nWide <= 0) {
		return std::wstring();
	}
	std::wstring out(static_cast<size_t>(nWide), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
						  static_cast<int>(size), out.data(), nWide);
	return out;
}

std::wstring StripAmpersands(const wchar_t* text)
{
	std::wstring out;
	if (!text) {
		return out;
	}
	for (const wchar_t* p = text; *p; ++p) {
		if (*p == L'&' && p[1] == L'&') {
			out.push_back(L'&');
			++p;
		} else if (*p != L'&') {
			out.push_back(*p);
		}
	}
	return out;
}

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>* out)
{
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER size{};
	if (!::GetFileSizeEx(file, &size)
		|| size.QuadPart <= 0
		|| size.QuadPart > (64LL << 20))
	{
		::CloseHandle(file);
		return false;
	}
	out->resize(static_cast<size_t>(size.QuadPart));
	DWORD dwRead = 0;
	const BOOL ok = ::ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &dwRead, nullptr);
	::CloseHandle(file);
	if (!ok) {
		return false;
	}
	out->resize(dwRead);
	return true;
}

std::wstring LanguagePackPath()
{
	wchar_t exe[MAX_PATH * 2] = {};
	if (::GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe))) > 0) {
		std::wstring path(exe);
		const size_t slash = path.find_last_of(L"\\/");
		if (slash != std::wstring::npos) {
			path.erase(slash);
			path += L"\\Everything.lng";
			if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
				return path;
			}
		}
	}
	std::wstring data = Settings::DefaultDataDirectory();
	if (!data.empty()) {
		data += L"\\Everything.lng";
		if (::GetFileAttributesW(data.c_str()) != INVALID_FILE_ATTRIBUTES) {
			return data;
		}
	}
	return std::wstring();
}

} // namespace

void LanguageApplyImpl(int language)
{
	g_language_map.clear();
	g_language_map_plain.clear();
	g_language_pack_choices.clear();
	g_language_restore_defaults.clear();

	const WORD lang_id =
		language == 0 ? ::GetSystemDefaultLangID() : static_cast<WORD>(language);

	const std::wstring path = LanguagePackPath();
	if (path.empty()) {
		return;
	}
	std::vector<uint8_t> file;
	if (!ReadWholeFile(path, &file) || file.size() < 16) {
		return;
	}

	const uint32_t table_size = ReadLe32(file.data());
	const uint32_t version = ReadLe32(file.data() + 4);
	if (version != 1 || table_size == 0 || 8 + table_size > file.size()) {
		return;
	}

	std::vector<uint8_t> table;
	std::string err;
	if (!ev::index::db::Bz2Decompress(file.data() + 8, table_size, &table, 1 << 20, &err)) {
		return;
	}
	if (table.size() < 4) {
		return;
	}

	const uint32_t count = ReadLe32(table.data());
	size_t pos = 4;
	uint32_t block_offset = 0;
	uint32_t block_size = 0;
	bool found = false;
	for (uint32_t i = 0; i < count; ++i) {
		if (pos + 11 > table.size()) {
			break;
		}
		const WORD id = ReadLe16(table.data() + pos);
		pos += 2;
		const uint32_t offset = ReadLe32(table.data() + pos);
		pos += 4;
		const uint32_t size = ReadLe32(table.data() + pos);
		pos += 4;
		const uint8_t name_len = table[pos];
		pos += 1;
		if (pos + name_len > table.size()) {
			break;
		}
		size_t text_len = name_len;
		if (text_len > 0 && table[pos + text_len - 1] == 0) {
			--text_len;
		}
		g_language_pack_choices.push_back(
			LanguagePackChoice{id, Utf8ToWide(table.data() + pos, text_len)});
		pos += name_len;
		if (id == lang_id) {
			block_offset = offset;
			block_size = size;
			found = true;
		}
	}
	if (lang_id == 0 || lang_id == kLanguageEnglishUs) {
		return;
	}
	if (!found || block_size == 0) {
		return;
	}
	const size_t start = 8 + table_size + block_offset;
	if (start + block_size > file.size()) {
		return;
	}

	std::vector<uint8_t> block;
	if (!ev::index::db::Bz2Decompress(file.data() + start, block_size, &block, 1 << 24, &err)) {
		return;
	}
	if (block.size() < 8) {
		return;
	}

	const size_t base_count = std::size(language_detail::kLanguageBaseStrings);
	pos = 8;
	size_t index = 0;
	while (pos + 4 <= block.size() && index < base_count) {
		const uint32_t len = ReadLe32(block.data() + pos);
		pos += 4;
		if (pos + len > block.size()) {
			break;
		}
		const std::wstring english = language_detail::kLanguageBaseStrings[index];
		if (len != 0) {
			size_t text_len = len;
			if (text_len > 0 && block[pos + text_len - 1] == 0) {
				--text_len;
			}
			const std::wstring translated = Utf8ToWide(block.data() + pos, text_len);
			if (!english.empty() && !translated.empty() && translated != english) {
				g_language_map[english] = translated;
				const std::wstring plain = StripAmpersands(english.c_str());
				if (!plain.empty()) {
					g_language_map_plain.emplace(plain, translated);
				}
				if (index == 600) {
					g_language_restore_defaults = translated;
				}
			}
		}
		pos += len;
		++index;
	}
	if (!g_language_restore_defaults.empty()) {
		g_language_map[L"&Restore Defaults"] = g_language_restore_defaults;
		g_language_map_plain[L"Restore Defaults"] = g_language_restore_defaults;
	}
}

const wchar_t* LanguageTranslateImpl(const wchar_t* text)
{
	if (text == nullptr || *text == L'\0' || g_language_map.empty()) {
		return text;
	}
	const auto it = g_language_map.find(text);
	if (it != g_language_map.end()) {
		return it->second.c_str();
	}
	if (std::wcschr(text, L'&') != nullptr) {
		const std::wstring plain = StripAmpersands(text);
		const auto plain_it = g_language_map_plain.find(plain);
		if (plain_it != g_language_map_plain.end()) {
			return plain_it->second.c_str();
		}
	}
	return text;
}

// ---- Fonts and Colors page ----


COLORREF FontsDefaultForeground() { return ::GetSysColor(COLOR_WINDOWTEXT); }
COLORREF FontsDefaultBackground() { return ::GetSysColor(COLOR_WINDOW); }

std::wstring FormatHexColor(COLORREF color)
{
	wchar_t buffer[16] = {};
	std::swprintf(buffer, std::size(buffer), L"#%02X%02X%02X", GetRValue(color),
				 GetGValue(color), GetBValue(color));
	return buffer;
}

struct ItemStateDefaultStyle {
	bool m_bBold;
	COLORREF m_Foreground;
	COLORREF m_Background;
};

// Default appearance of each item state, matching Everything.  The colors
// are only used while the state keeps its "Default" setting; a custom color
// stored in the settings still wins.
ItemStateDefaultStyle ItemStateDefaults(int nState)
{
	const COLORREF window = ::GetSysColor(COLOR_WINDOW);
	const COLORREF window_text = ::GetSysColor(COLOR_WINDOWTEXT);
	const COLORREF highlight = ::GetSysColor(COLOR_HIGHLIGHT);
	const COLORREF highlight_text = ::GetSysColor(COLOR_HIGHLIGHTTEXT);
	const COLORREF face = ::GetSysColor(COLOR_3DFACE);
	const COLORREF soft = RGB(247, 247, 247);
	const COLORREF mouseover = RGB(239, 239, 239);
	const COLORREF mouseover_sort = RGB(231, 231, 231);
	const COLORREF hot_selected = RGB(0, 102, 204);
	const COLORREF thumbnail = RGB(223, 238, 249);
	switch (nState) {
	case kItemStateHighlighted:
		return {true, window_text, window};
	case kItemStateCurrentSort:
		return {false, window_text, soft};
	case kItemStateCurrentSortHighlighted:
		return {true, window_text, soft};
	case kItemStateSelected:
	case kItemStateDropTarget:
		return {false, highlight_text, highlight};
	case kItemStateSelectedHighlighted:
	case kItemStateDropTargetHighlighted:
		return {true, highlight_text, highlight};
	case kItemStateSelectedInactive:
		return {false, window_text, face};
	case kItemStateSelectedInactiveHighlighted:
		return {true, window_text, face};
	case kItemStateMouseover:
		return {false, window_text, mouseover};
	case kItemStateMouseoverHighlighted:
		return {true, window_text, mouseover};
	case kItemStateCurrentSortMouseover:
		return {false, window_text, mouseover_sort};
	case kItemStateCurrentSortMouseoverHighlighted:
		return {true, window_text, mouseover_sort};
	case kItemStateAlternateRow:
		return {false, window_text, soft};
	case kItemStateAlternateRowHighlighted:
		return {true, window_text, soft};
	case kItemStateCurrentSortAlternateRow:
		return {false, window_text, mouseover};
	case kItemStateCurrentSortAlternateRowHighlighted:
		return {true, window_text, mouseover};
	case kItemStateHot:
		return {false, window_text, window};
	case kItemStateHotHighlighted:
		return {true, window_text, window};
	case kItemStateHotSelected:
	case kItemStateHotInactiveSelected:
		return {false, highlight_text, hot_selected};
	case kItemStateHotSelectedHighlighted:
	case kItemStateHotInactiveSelectedHighlighted:
		return {true, highlight_text, hot_selected};
	case kItemStateThumbnailMouseover:
		return {false, window_text, thumbnail};
	case kItemStateThumbnailMouseoverHighlighted:
		return {true, window_text, thumbnail};
	default:
		return {false, window_text, window};
	}
}

bool FontsStateBold(int nState, const ItemStateStyle& refStyle)
{
	if (refStyle.bold_custom) {
		return refStyle.bold;
	}
	return ItemStateDefaults(nState).m_bBold;
}

void FontsStateColors(int nState, const ItemStateStyle& refStyle, COLORREF* pForeground,
					  COLORREF* pBackground)
{
	const ItemStateDefaultStyle defaults = ItemStateDefaults(nState);
	COLORREF foreground = defaults.m_Foreground;
	COLORREF background = defaults.m_Background;
	ParseColorValue(refStyle.foreground, &foreground);
	ParseColorValue(refStyle.background, &background);
	if (pForeground) {
		*pForeground = foreground;
	}
	if (pBackground) {
		*pBackground = background;
	}
}

int CALLBACK FontFaceEnumProc(const LOGFONTW* pLogFont, const TEXTMETRICW*, DWORD, LPARAM lparam)
{
	auto* pFaces = reinterpret_cast<std::vector<std::wstring>*>(lparam);
	if (pLogFont && pLogFont->lfFaceName[0] != L'@') {
		pFaces->emplace_back(pLogFont->lfFaceName);
	}
	return 1;
}

std::vector<std::wstring> InstalledFontFaces()
{
	std::vector<std::wstring> faces;
	LOGFONTW log_font{};
	log_font.lfCharSet = DEFAULT_CHARSET;
	ScopedReleaseDc dc(nullptr, ::GetDC(nullptr));
	if (dc) {
		::EnumFontFamiliesExW(dc.get(), &log_font, FontFaceEnumProc,
							  reinterpret_cast<LPARAM>(&faces), 0);
	}	std::sort(faces.begin(), faces.end(), [](const std::wstring& left, const std::wstring& right) {
		return std::wcscmp(left.c_str(), right.c_str()) < 0;
	});
	faces.erase(std::unique(faces.begin(), faces.end(),
							[](const std::wstring& left, const std::wstring& right) {
								return ::lstrcmpiW(left.c_str(), right.c_str()) == 0;
							}),
				faces.end());
	return faces;
}

int FontsPageSelectedState(HWND dlg)
{
	HWND list = ::GetDlgItem(dlg, 1144);
	if (!list) {
		return 0;
	}
	const int nSel = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
	return nSel >= 0 && nSel < kItemStateCount ? nSel : 0;
}

std::wstring FontsPageComboText(HWND combo)
{
	std::wstring text;
	if (!combo) {
		return text;
	}
	const int nLen = ::GetWindowTextLengthW(combo);
	if (nLen <= 0) {
		return text;
	}
	wchar_t buffer[512] = {};
	const int nGot = ::GetWindowTextW(combo, buffer, static_cast<int>(std::size(buffer)));
	if (nGot > 0) {
		text.assign(buffer, static_cast<size_t>(nGot));
	}
	return text;
}

HFONT FontsPageSampleFont(HWND dlg, const Settings& refSettings, int nState,
						  const ItemStateStyle& refStyle)
{
	const int nDpi = ThemeGetDpi(dlg);
	const std::wstring face =
		refSettings.font_face.empty() ? std::wstring(L"Segoe UI") : refSettings.font_face;
	const int nPointSize = refSettings.font_point_size > 0 ? refSettings.font_point_size : 9;
	HFONT font = ThemeCreateFont(face, nPointSize, nDpi);
	if (!font) {
		return nullptr;
	}
	if (FontsStateBold(nState, refStyle)) {
		LOGFONTW log_font{};
		if (::GetObjectW(font, sizeof(log_font), &log_font) == sizeof(log_font)) {
			log_font.lfWeight = FW_BOLD;
			HFONT bold = ::CreateFontIndirectW(&log_font);
			if (bold) {
				::DeleteObject(font);
				return bold;
			}
		}
	}
	return font;
}

// Everything paints the color buttons as a standard push button with a
// color bitmap blitted at an offset of five pixels.  The bitmap is as large as
// the button, so only its top and left black frame lines stay visible.
void FontsPageDrawColorButton(const DRAWITEMSTRUCT& refItem, COLORREF color)
{
	HDC dc = refItem.hDC;
	RECT rc{};
	::GetClientRect(refItem.hwndItem, &rc);
	// The owner-draw DC for a button is offset by one pixel from the window
	// origin, so paint the uncovered rim with the theme's button face color.
	ScopedGdiObject rim(::CreateSolidBrush(RGB(249, 249, 249)));
	if (rim) {
		::FillRect(dc, &rc, static_cast<HBRUSH>(rim.get()));
	}
	bool drawn = false;
	if (HTHEME theme = ::OpenThemeData(refItem.hwndItem, L"Button")) {
		const int state_id = (refItem.itemState & ODS_SELECTED) ? PBS_PRESSED : PBS_NORMAL;
		drawn = SUCCEEDED(
			::DrawThemeBackground(theme, dc, BP_PUSHBUTTON, state_id, &rc, nullptr));
		::CloseThemeData(theme);
	}
	if (!drawn) {
		// Flat fallback with the same light face colors the theme uses.
		RECT inner{rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1};
		ScopedGdiObject fill(::CreateSolidBrush(RGB(253, 253, 253)));
		if (fill) {
			::FillRect(dc, &inner, static_cast<HBRUSH>(fill.get()));
		}
		ScopedGdiObject border(::CreatePen(PS_SOLID, 1, RGB(208, 208, 208)));
		if (border) {
			HGDIOBJ old_pen = ::SelectObject(dc, border.get());
			HGDIOBJ old_brush = ::SelectObject(dc, ::GetStockObject(NULL_BRUSH));
			::Rectangle(dc, rc.left, rc.top, rc.right, rc.bottom);
			::SelectObject(dc, old_brush);
			::SelectObject(dc, old_pen);
		}
	}

	// The swatch is inset five pixels on every side and framed in black.  The
	// owner-draw DC is offset by one pixel, compensated on the top/left edges.
	const int inset = std::max(0, ::MulDiv(5, rc.right - rc.left, 62) - 1);
	RECT clip = rc;
	::IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
	RECT swatch{rc.left + inset, rc.top + inset, rc.right - inset, rc.bottom - inset};
	ScopedGdiObject brush(::CreateSolidBrush(color));
	if (brush) {
		::FillRect(dc, &swatch, static_cast<HBRUSH>(brush.get()));
	}
	RECT top_line{swatch.left, swatch.top, swatch.right, swatch.top + 1};
	RECT bottom_line{swatch.left, swatch.bottom - 1, swatch.right, swatch.bottom};
	RECT left_line{swatch.left, swatch.top + 1, swatch.left + 1, swatch.bottom - 1};
	RECT right_line{swatch.right - 1, swatch.top + 1, swatch.right, swatch.bottom - 1};
	ScopedGdiObject frame(::CreateSolidBrush(RGB(0, 0, 0)));
	if (frame) {
		::FillRect(dc, &top_line, static_cast<HBRUSH>(frame.get()));
		::FillRect(dc, &bottom_line, static_cast<HBRUSH>(frame.get()));
		::FillRect(dc, &left_line, static_cast<HBRUSH>(frame.get()));
		::FillRect(dc, &right_line, static_cast<HBRUSH>(frame.get()));
	}
	::SelectClipRgn(dc, nullptr);
	if ((refItem.itemState & ODS_FOCUS) != 0) {
		::DrawFocusRect(dc, &rc);
	}
}

void FontsPageDrawSample(HWND dlg, PageContext& ctx, const DRAWITEMSTRUCT& refItem)
{
	if (!ctx.m_pOwner || !ctx.m_pOwner->m_pSettings) {
		return;
	}
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	const int nState = ctx.m_nFontsState >= 0 && ctx.m_nFontsState < kItemStateCount
						   ? ctx.m_nFontsState
						   : 0;
	const ItemStateStyle& style = settings.item_state[nState];
	COLORREF foreground = FontsDefaultForeground();
	COLORREF background = FontsDefaultBackground();
	FontsStateColors(nState, style, &foreground, &background);

	HDC dc = refItem.hDC;
	RECT rc = refItem.rcItem;

	// Everything centers the sample in a rectangle built from the dialog
	// template entry with the dialog units treated as pixels and the client
	// edge removed, which leaves the text visibly right of and below the
	// center of the resized control.
	RECT text_rect{0, 0, rc.right - rc.left, rc.bottom - rc.top};
	if (const PageControlEntry* pSpec = FindPageControlEntry(ctx.m_nNode, 1155)) {
		text_rect.right = pSpec->m_nCx - ::GetSystemMetrics(SM_CXEDGE) * 2;
		text_rect.bottom = pSpec->m_nCy - ::GetSystemMetrics(SM_CYEDGE) * 2;
	}

	ScopedGdiObject brush(::CreateSolidBrush(background));
	if (brush) {
		::FillRect(dc, &rc, static_cast<HBRUSH>(brush.get()));
	}

	ScopedGdiObject font(FontsPageSampleFont(dlg, settings, nState, style));
	ScopedSelectObject select(dc, font.get());
	const int old_mode = ::SetBkMode(dc, TRANSPARENT);
	const COLORREF old_color = ::SetTextColor(dc, foreground);
	::IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);
	::DrawTextW(dc, L"AaBbCcXxYyZz", -1, &text_rect,
				DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
	::SelectClipRgn(dc, nullptr);
	::SetTextColor(dc, old_color);
	::SetBkMode(dc, old_mode);
}

void FontsPageShowState(HWND dlg, PageContext& ctx, int nState)
{
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	if (nState < 0 || nState >= kItemStateCount) {
		nState = 0;
	}
	const ItemStateStyle& style = settings.item_state[nState];
	const bool bForegroundCustom = !style.foreground.empty();
	const bool bBackgroundCustom = !style.background.empty();
	const bool bStyleCustom = style.bold_custom;

	::CheckDlgButton(dlg, 1146, bForegroundCustom ? BST_UNCHECKED : BST_CHECKED);
	::CheckDlgButton(dlg, 1147, bForegroundCustom ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, 1149, bBackgroundCustom ? BST_UNCHECKED : BST_CHECKED);
	::CheckDlgButton(dlg, 1150, bBackgroundCustom ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, 1152, bStyleCustom ? BST_UNCHECKED : BST_CHECKED);
	::CheckDlgButton(dlg, 1153, bStyleCustom ? BST_CHECKED : BST_UNCHECKED);
	::CheckDlgButton(dlg, 1154, (bStyleCustom && style.bold) ? BST_CHECKED : BST_UNCHECKED);

	wchar_t label[160] = {};
	std::swprintf(label, std::size(label), L"Settings for %s item state",
				  kItemStateNames[nState]);
	::SetDlgItemTextW(dlg, 1145, label);

	HWND fg_button = ::GetDlgItem(dlg, 1148);
	HWND bg_button = ::GetDlgItem(dlg, 1151);
	HWND sample = ::GetDlgItem(dlg, 1155);
	if (fg_button) {
		::InvalidateRect(fg_button, nullptr, TRUE);
	}
	if (bg_button) {
		::InvalidateRect(bg_button, nullptr, TRUE);
	}
	if (sample) {
		::InvalidateRect(sample, nullptr, TRUE);
	}
}

void FontsPageSaveState(HWND dlg, PageContext& ctx, int nState)
{
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	if (nState < 0 || nState >= kItemStateCount) {
		return;
	}
	ItemStateStyle& style = settings.item_state[nState];

	if (::IsDlgButtonChecked(dlg, 1147) == BST_CHECKED) {
		if (style.foreground.empty()) {
			style.foreground = FormatHexColor(ItemStateDefaults(nState).m_Foreground);
		}
	} else {
		style.foreground.clear();
	}
	if (::IsDlgButtonChecked(dlg, 1150) == BST_CHECKED) {
		if (style.background.empty()) {
			style.background = FormatHexColor(ItemStateDefaults(nState).m_Background);
		}
	} else {
		style.background.clear();
	}
	if (::IsDlgButtonChecked(dlg, 1153) == BST_CHECKED) {
		style.bold_custom = true;
		style.bold = ::IsDlgButtonChecked(dlg, 1154) == BST_CHECKED;
	} else {
		style.bold_custom = false;
		style.bold = false;
	}
}

void FontsPagePickColor(HWND dlg, PageContext& ctx, bool bForeground)
{
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	const int nState = FontsPageSelectedState(dlg);
	ItemStateStyle& style = settings.item_state[nState];

	COLORREF initial = bForeground ? FontsDefaultForeground() : FontsDefaultBackground();
	{
		COLORREF state_foreground = FontsDefaultForeground();
		COLORREF state_background = FontsDefaultBackground();
		FontsStateColors(nState, style, &state_foreground, &state_background);
		initial = bForeground ? state_foreground : state_background;
	}
	ParseColorValue(bForeground ? style.foreground : style.background, &initial);

	static COLORREF custom_colors[16] = {};
	CHOOSECOLORW choose{};
	choose.lStructSize = sizeof(choose);
	choose.hwndOwner = dlg;
	choose.rgbResult = initial;
	choose.lpCustColors = custom_colors;
	choose.Flags = CC_FULLOPEN | CC_RGBINIT;
	if (!::ChooseColorW(&choose)) {
		return;
	}

	const std::wstring text = FormatHexColor(choose.rgbResult);
	if (bForeground) {
		style.foreground = text;
		::CheckDlgButton(dlg, 1146, BST_UNCHECKED);
		::CheckDlgButton(dlg, 1147, BST_CHECKED);
	} else {
		style.background = text;
		::CheckDlgButton(dlg, 1149, BST_UNCHECKED);
		::CheckDlgButton(dlg, 1150, BST_CHECKED);
	}
	FontsPageSaveState(dlg, ctx, nState);
	FontsPageShowState(dlg, ctx, nState);
}

void FillFontsPage(HWND dlg, PageContext& ctx)
{
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	ctx.m_nFontsState = 0;

	if (HWND fonts = ::GetDlgItem(dlg, 1142)) {
		::SendMessageW(fonts, CB_RESETCONTENT, 0, 0);
		int nSelect = 0;
		::SendMessageW(fonts, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"(Default)"));
		const std::vector<std::wstring> faces = InstalledFontFaces();
		for (size_t i = 0; i < faces.size(); ++i) {
			const int nItem = static_cast<int>(
				::SendMessageW(fonts, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(faces[i].c_str())));
			if (nItem >= 0
				&& !settings.font_face.empty()
				&& ::lstrcmpiW(faces[i].c_str(), settings.font_face.c_str()) == 0)
			{
				nSelect = nItem;
			}
		}
		::SendMessageW(fonts, CB_SETCURSEL, static_cast<WPARAM>(nSelect), 0);
	}

	if (HWND sizes = ::GetDlgItem(dlg, 1143)) {
		::SendMessageW(sizes, CB_RESETCONTENT, 0, 0);
		int nSelect = 0;
		::SendMessageW(sizes, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"(Default)"));
		for (int nSize = 6; nSize <= 24; ++nSize) {
			wchar_t buffer[8] = {};
			std::swprintf(buffer, std::size(buffer), L"%d", nSize);
			const int nItem = static_cast<int>(
				::SendMessageW(sizes, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buffer)));
			if (nItem >= 0 && settings.font_point_size == nSize) {
				nSelect = nItem;
			}
		}
		::SendMessageW(sizes, CB_SETCURSEL, static_cast<WPARAM>(nSelect), 0);
		// An editable combo selects its text when the selection changes; the
		// original shows the size unselected until the combo gets focus.  The
		// combo re-selects its text while the page is being created, so clear
		// the edit selection after the creation messages have been processed.
		if (HWND edit = ::GetWindow(sizes, GW_CHILD)) {
			::PostMessageW(edit, EM_SETSEL, 0, 0);
		}
	}

	if (HWND list = ::GetDlgItem(dlg, 1144)) {
		::SendMessageW(list, LB_RESETCONTENT, 0, 0);
		for (int i = 0; i < kItemStateCount; ++i) {
			::SendMessageW(list, LB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(kItemStateNames[i]));
		}
		::SendMessageW(list, LB_SETCURSEL, 0, 0);
	}

	FontsPageShowState(dlg, ctx, 0);
}

void FontsPageCommit(HWND dlg, PageContext& ctx)
{
	Settings& settings = *ctx.m_pOwner->m_pSettings;
	FontsPageSaveState(dlg, ctx, FontsPageSelectedState(dlg));

	std::wstring face = FontsPageComboText(::GetDlgItem(dlg, 1142));
	if (face == L"(Default)") {
		face.clear();
	}
	settings.font_face = face;

	const std::wstring size_text = FontsPageComboText(::GetDlgItem(dlg, 1143));
	int nSize = 0;
	if (!size_text.empty() && size_text != L"(Default)") {
		wchar_t* pEnd = nullptr;
		const long nValue = std::wcstol(size_text.c_str(), &pEnd, 10);
		if (pEnd && pEnd != size_text.c_str() && nValue >= 6 && nValue <= 24) {
			nSize = static_cast<int>(nValue);
		}
	}
	settings.font_point_size = nSize;
}

constexpr const wchar_t* kResultListFocusItems[] = {L"Clamp", L"Repeat",
												   L"Repeat with search"};
constexpr const wchar_t* kLoadPriorityItems[] = {L"Idle", L"Below normal", L"Normal",
												 L"Above normal", L"High"};
constexpr int kLoadPriorityValues[] = {THREAD_PRIORITY_IDLE, THREAD_PRIORITY_BELOW_NORMAL,
									   THREAD_PRIORITY_NORMAL, THREAD_PRIORITY_ABOVE_NORMAL,
									   THREAD_PRIORITY_HIGHEST};

int LoadPriorityComboIndex(int nPriority)
{
	if (nPriority <= THREAD_PRIORITY_IDLE) {
		return 0;
	}
	if (nPriority < THREAD_PRIORITY_NORMAL) {
		return 1;
	}
	if (nPriority == THREAD_PRIORITY_NORMAL) {
		return 2;
	}
	if (nPriority == THREAD_PRIORITY_ABOVE_NORMAL) {
		return 3;
	}
	return 4;
}

void FillResultsPageCombos(HWND dlg)
{
	const auto fill = [dlg](int nId, const wchar_t* const* items, int nCount) {
		HWND combo = ::GetDlgItem(dlg, nId);
		if (!combo) {
			return;
		}
		if (::SendMessageW(combo, CB_GETCOUNT, 0, 0) > 0) {
			return;
		}
		for (int i = 0; i < nCount; ++i) {
			::SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
		}
	};
	fill(1132, kResultListFocusItems, static_cast<int>(std::size(kResultListFocusItems)));
	fill(1138, kLoadPriorityItems, static_cast<int>(std::size(kLoadPriorityItems)));
	fill(1139, kLoadPriorityItems, static_cast<int>(std::size(kLoadPriorityItems)));
	fill(1140, kLoadPriorityItems, static_cast<int>(std::size(kLoadPriorityItems)));
}

constexpr const wchar_t* kHomeFilterItems[] = {
	L"Use last value", L"Everything", L"Audio", L"Compressed", L"Document",
	L"Executable",	   L"Folder",	  L"Picture", L"Video"};
constexpr const wchar_t* kHomeSortItems[] = {
	L"Use last value",
	L"Name (Ascending)",
	L"Name (Descending)",
	L"Path (Ascending)",
	L"Path (Descending)",
	L"Size (Ascending)",
	L"Size (Descending)",
	L"Extension (Ascending)",
	L"Extension (Descending)",
	L"Type (Ascending)",
	L"Type (Descending)",
	L"Date Modified (Ascending)",
	L"Date Modified (Descending)",
	L"Date Created (Ascending)",
	L"Date Created (Descending)",
	L"Date Accessed (Ascending)",
	L"Date Accessed (Descending)",
	L"Attributes (Ascending)",
	L"Attributes (Descending)",
	L"Date Recently Changed (Ascending)",
	L"Date Recently Changed (Descending)",
	L"Run Count (Ascending)",
	L"Run Count (Descending)",
	L"Date Run (Ascending)",
	L"Date Run (Descending)",
	L"File List Filename (Ascending)",
	L"File List Filename (Descending)"};
constexpr const wchar_t* kHomeViewItems[] = {
	L"Use last value",
	L"Details",
	L"Thumbnails (32 x 32)",
	L"Thumbnails (48 x 48)",
	L"Thumbnails (64 x 64) (Medium)",
	L"Thumbnails (80 x 80)",
	L"Thumbnails (96 x 96)",
	L"Thumbnails (112 x 112)",
	L"Thumbnails (128 x 128) (Large)",
	L"Thumbnails (144 x 144)",
	L"Thumbnails (160 x 160)",
	L"Thumbnails (176 x 176)",
	L"Thumbnails (192 x 192)",
	L"Thumbnails (208 x 208)",
	L"Thumbnails (224 x 224)",
	L"Thumbnails (240 x 240)",
	L"Thumbnails (256 x 256) (Extra Large)"};
constexpr const wchar_t* kHomeIndexItems[] = {L"Use last value", L"Local database", L"File list",
											  L"ETP server"};
constexpr const wchar_t* kIndexLinkTypeItems[] = {L"C:", L"\\\\Server\\C", L"\\\\Server\\C$",
												  L"ftp://host/C:"};

// Everything's Home page order for the sort columns; Date Run has no
// column in this build and is kept as a placeholder.
const Column kHomeSortColumns[] = {
	Column::Name,			Column::Path,
	Column::Size,			Column::Extension,
	Column::Type,			Column::DateModified,
	Column::DateCreated,	Column::DateAccessed,
	Column::Attributes,		Column::DateRecentlyChanged,
	Column::RunCount,		Column::Count,
	Column::FileListFilename};
constexpr int kHomeFilterCount = static_cast<int>(std::size(kHomeFilterItems)) - 1;

bool HomeTextEquals(const std::wstring& refText, const wchar_t* lpcwszText)
{
	if (!lpcwszText) {
		return false;
	}
	const size_t nLen = std::wcslen(lpcwszText);
	if (refText.size() != nLen) {
		return false;
	}
	for (size_t i = 0; i < nLen; ++i) {
		if (::towlower(refText[i]) != ::towlower(lpcwszText[i])) {
			return false;
		}
	}
	return true;
}

int HomeFilterComboIndex(const Settings& s)
{
	if (s.home_filter == 0) {
		return 0;
	}
	for (int i = 1; i <= kHomeFilterCount; ++i) {
		if (HomeTextEquals(s.filter, kHomeFilterItems[i])) {
			return i;
		}
	}
	return 1;
}

int HomeSortComboIndex(const Settings& s)
{
	if (s.home_sort == 0) {
		return 0;
	}
	const Column current = static_cast<Column>(s.sort_column);
	const int nCount = static_cast<int>(std::size(kHomeSortColumns));
	for (int i = 0; i < nCount; ++i) {
		if (kHomeSortColumns[i] == current) {
			return 1 + i * 2 + (s.sort_ascending ? 0 : 1);
		}
	}
	return 1;
}

int HomeViewComboIndex(const Settings& s)
{
	if (s.home_view == 0) {
		return 0;
	}
	if (s.view == 0) {
		return 1;
	}
	int nSize = s.thumbnail_size;
	if (nSize < 32) {
		nSize = 32;
	}
	if (nSize > 256) {
		nSize = 256;
	}
	return 2 + (nSize - 32) / 16;
}

void FillComboItems(HWND combo, const wchar_t* const* items, int nCount)
{
	if (!combo) {
		return;
	}
	if (::SendMessageW(combo, CB_GETCOUNT, 0, 0) > 0) {
		return;
	}
	for (int i = 0; i < nCount; ++i) {
		::SendMessageW(combo, CB_ADDSTRING, 0,
					   reinterpret_cast<LPARAM>(LanguageTranslate(items[i])));
	}
}

void UpdateHistoryPageEnables(HWND dlg)
{
	const BOOL run_enabled = ::IsDlgButtonChecked(dlg, 1181) == BST_CHECKED;
	const BOOL keep_days = ::IsDlgButtonChecked(dlg, 1182) == BST_CHECKED;
	if (HWND control = ::GetDlgItem(dlg, 1182)) {
		::EnableWindow(control, run_enabled);
	}
	if (HWND control = ::GetDlgItem(dlg, 1183)) {
		::EnableWindow(control, run_enabled && keep_days);
	}
}

void InitPageControls(PageContext& ctx, HWND dlg)
{
	Settings& s = *ctx.m_pOwner->m_pSettings;
	switch (ctx.m_nPage) {
	case kPageGeneral: {

		ApplyGeneralShellState(dlg, s);
		HWND combo = ::GetDlgItem(dlg, IDC_GEN_LANGUAGE);
		if (combo) {
			::SendMessageW(combo, CB_RESETCONTENT, 0, 0);
			const std::wstring wstrDefault = LanguageTranslate(L"User Default");
			::SendMessageW(combo, CB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(wstrDefault.c_str()));
			const std::wstring wstrEnglishUs = L"English (US) (" + wstrDefault + L")";
			::SendMessageW(combo, CB_ADDSTRING, 0,
						   reinterpret_cast<LPARAM>(wstrEnglishUs.c_str()));
			int nSel = 0;
			if (s.language == kLanguageEnglishUs) {
				nSel = 1;
			}
			if (!g_language_pack_choices.empty()) {
				for (size_t i = 0; i < g_language_pack_choices.size(); ++i) {
					::SendMessageW(
						combo, CB_ADDSTRING, 0,
						reinterpret_cast<LPARAM>(g_language_pack_choices[i].m_wstrName.c_str()));
					if (s.language == g_language_pack_choices[i].m_dwLangId) {
						nSel = static_cast<int>(i) + 2;
					}
				}
			} else if (LanguagePackAvailable()) {
				for (size_t i = 0; i < std::size(kLanguageChoices); ++i) {
					::SendMessageW(combo, CB_ADDSTRING, 0,
								   reinterpret_cast<LPARAM>(kLanguageChoices[i].m_pName));
					if (s.language == kLanguageChoices[i].m_dwLangId) {
						nSel = static_cast<int>(i) + 2;
					}
				}
			}
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		break;
	}
	case kPageIndexes: {

		SetDlgItemTextW(dlg, 1187, s.db_location.c_str());
		::CheckDlgButton(dlg, 1189, BST_UNCHECKED);
		::CheckDlgButton(dlg, 1192, BST_UNCHECKED);
		::CheckDlgButton(dlg, 1193, s.index_recent_changes ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1194, s.index_size ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1204, s.index_folder_size ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1196, s.index_date_created ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1198, s.index_date_modified ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1200, s.index_date_accessed ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1202, s.index_attributes ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1195, s.fast_size_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1197, s.fast_date_created_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1199, s.fast_date_modified_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1201, s.fast_date_accessed_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1203, s.fast_attributes_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1205, s.fast_path_sort ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1206, s.fast_extension_sort ? BST_CHECKED : BST_UNCHECKED);

		const struct {
			int id;
			bool enabled;
		} kFastEnable[] = {{1195, s.index_size},
						   {1197, s.index_date_created},
						   {1199, s.index_date_modified},
						   {1201, s.index_date_accessed},
						   {1203, s.index_attributes},
						   {1205, true},
						   {1206, true}};
		for (const auto& fe : kFastEnable) {
			if (HWND ctrl = ::GetDlgItem(dlg, fe.id)) {
				::EnableWindow(ctrl, fe.enabled ? TRUE : FALSE);
			}
		}
		break;
	}
	case kPageHttp: {

		::CheckDlgButton(dlg, 1291, s.http_server_enabled ? BST_CHECKED : BST_UNCHECKED);
		::SetDlgItemInt(dlg, 1303, static_cast<UINT>(s.http_server_port), FALSE);
		SetDlgText(dlg, 1309, s.http_server_username);
		SetDlgText(dlg, 1311, s.http_server_password);
		SetDlgText(dlg, 1297, s.http_server_home);
		::CheckDlgButton(dlg, 1293,
						 s.http_server_allow_file_download ? BST_CHECKED : BST_UNCHECKED);
		UpdateHttpEnabledState(dlg);
		break;
	}
	case kPageEtp: {

		::CheckDlgButton(dlg, 1273, s.etp_server_enabled ? BST_CHECKED : BST_UNCHECKED);
		::SetDlgItemInt(dlg, 1279, static_cast<UINT>(s.etp_server_port), FALSE);
		SetDlgText(dlg, 1281, s.etp_server_username);
		SetDlgText(dlg, 1283, s.etp_server_password);
		SetDlgText(dlg, 1275, L"");
		::CheckDlgButton(dlg, 1277, s.etp_server_allow_file_download ? BST_CHECKED : BST_UNCHECKED);
		{
			const BOOL enabled = s.etp_server_enabled ? TRUE : FALSE;
			static const int kEtpDependent[] = {1275, 1274, 1279, 1278, 1281, 1280, 1283, 1282,
												1276, 1287, 1284, 1285, 1286, 1288, 1289, 1277};
			for (int id : kEtpDependent) {
				if (HWND control = ::GetDlgItem(dlg, id)) {
					::EnableWindow(control, enabled);
				}
			}
		}
		break;
	}
	case kPageFolders: {

		{
			HWND flb_list = ::GetDlgItem(dlg, 1213);
			if (flb_list) {
				::SendMessageW(flb_list, LB_RESETCONTENT, 0, 0);
				for (const auto& flb_item : s.folders) {
					::SendMessageW(flb_list, LB_ADDSTRING, 0,
								   reinterpret_cast<LPARAM>(flb_item.c_str()));
				}
			}
		}
		break;
	}
	case kPageExclude: {

		::CheckDlgButton(dlg, 1038, s.exclude_list_enabled ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1039,
						 s.exclude_hidden_files_and_folders ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1040,
						 s.exclude_system_files_and_folders ? BST_CHECKED : BST_UNCHECKED);
		{
			HWND flb_list = ::GetDlgItem(dlg, 1042);
			if (flb_list) {
				::SendMessageW(flb_list, LB_RESETCONTENT, 0, 0);
				for (const auto& flb_item : s.exclude_folders) {
					::SendMessageW(flb_list, LB_ADDSTRING, 0,
								   reinterpret_cast<LPARAM>(flb_item.c_str()));
				}
			}
		}
		std::wstring exclude_files;
		for (const auto& pattern : s.exclude_files) {
			if (!exclude_files.empty()) {
				exclude_files += L';';
			}
			exclude_files += pattern;
		}
		SetDlgText(dlg, 1046, exclude_files);
		break;
	}
	case kPageView: {

		static const CheckBinding kViewBindings[] = {
			{1080, &Settings::double_buffer},
			{1081, &Settings::show_mouseover},
			{1082, &Settings::alternate_row},
			{1084, &Settings::show_highlighted_search_terms},
			{1085, &Settings::show_selected_item_in_statusbar},
			{1086, &Settings::show_number_of_results_with_selection},
			{1087, &Settings::show_size_in_statusbar},
			{1090, &Settings::update_display_after_scroll},
			{1091, &Settings::tooltips},
		};
		InitCheckBindings(dlg, s, kViewBindings, static_cast<int>(std::size(kViewBindings)));
		static const wchar_t* const kSizeFormatItems[] = {L"Auto", L"Bytes", L"KB"};
		if (HWND combo = ::GetDlgItem(dlg, 1088)) {
			FillComboItems(combo, kSizeFormatItems,
						   static_cast<int>(std::size(kSizeFormatItems)));
			const int nSel = std::clamp(s.size_format, 0, 2);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		static const wchar_t* const kSelectionRectangleItems[] = {
			L"Use system default", L"Translucent mask", L"XOR mask"};
		if (HWND combo = ::GetDlgItem(dlg, 1089)) {
			FillComboItems(combo, kSelectionRectangleItems,
						   static_cast<int>(std::size(kSelectionRectangleItems)));
			const int nSel = std::clamp(s.alpha_select, 0, 2);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		break;
	}
	case kPageHistory: {

		::CheckDlgButton(dlg, 1172, s.search_history_add ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1177, s.search_history_always_suggest ? BST_CHECKED : BST_UNCHECKED);
		{
			const BOOL enabled = ::IsDlgButtonChecked(dlg, 1172) == BST_CHECKED;
			static const int kHistoryDependent[] = {1174, 1173, 1175, 1177, 1179, 1178};
			for (int id : kHistoryDependent) {
				if (HWND control = ::GetDlgItem(dlg, id)) {
					::EnableWindow(control, enabled);
				}
			}
		}
		::CheckDlgButton(dlg, 1181, s.run_history_enabled ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1182, s.run_history_keep_forever ? BST_UNCHECKED : BST_CHECKED);
		::SetDlgItemInt(dlg, 1183,
						static_cast<UINT>(std::max(1, s.run_history_days_to_keep)), FALSE);
		{
			static const wchar_t* const kSearchHistorySortItems[] = {L"Date searched",
																	L"Search count", L"Search"};
			if (HWND combo = ::GetDlgItem(dlg, 1179)) {
				FillComboItems(combo, kSearchHistorySortItems,
							   static_cast<int>(std::size(kSearchHistorySortItems)));
				const int nSel = std::clamp(s.search_history_sort, 0, 2);
				::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
			}
		}
		UpdateHistoryPageEnables(dlg);
		break;
	}
	case kPageUi: {

		static const CheckBinding kUiBindings[] = {
			{1066, &Settings::run_in_background},
			{1069, &Settings::show_tray_icon},
			{1071, &Settings::single_click_tray},
			{1068, &Settings::allow_multiple_windows_from_tray},
			{1067, &Settings::allow_multiple_windows},
			{1072, &Settings::search_as_you_type},
			{1073, &Settings::select_search_on_mouse_click},
			{1074, &Settings::focus_search_on_activate},
			{1079, &Settings::full_row_select},
		};
		InitCheckBindings(dlg, s, kUiBindings, static_cast<int>(std::size(kUiBindings)));
		{
			const BOOL bTray = ::IsDlgButtonChecked(dlg, 1069) == BST_CHECKED;
			if (HWND control = ::GetDlgItem(dlg, 1071)) {
				::EnableWindow(control, bTray);
			}
			if (HWND control = ::GetDlgItem(dlg, 1068)) {
				::EnableWindow(control, bTray);
			}
		}
		static const wchar_t* const kSingleClickItems[] = {L"Use system settings",
														   L"Single click", L"Double click"};
		static const wchar_t* const kUnderlineItems[] = {L"Use system settings", L"Always",
														 L"Never", L"Hover"};
		if (HWND combo = ::GetDlgItem(dlg, 1076)) {
			FillComboItems(combo, kSingleClickItems,
						   static_cast<int>(std::size(kSingleClickItems)));
			const int nSel = std::clamp(s.single_click_open, 0, 2);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1078)) {
			FillComboItems(combo, kUnderlineItems,
						   static_cast<int>(std::size(kUnderlineItems)));
			const int nSel = std::clamp(s.underline_icon_titles, 0, 3);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		break;
	}
	case kPageHome: {
		static const wchar_t* const kToggleItems[] = {L"Use last value", L"Enabled", L"Disabled"};
		static const wchar_t* const kSearchItems[] = {L"Use last value", L"Custom"};
		struct HomeCombo {
			int m_nId;
			int Settings::* m_pField;
			const wchar_t* const* m_pItems;
			int m_nCount;
		};
		static const HomeCombo kHomeCombos[] = {
			{1100, &Settings::home_match_case, kToggleItems, 3},
			{1101, &Settings::home_match_whole_word, kToggleItems, 3},
			{1102, &Settings::home_match_path, kToggleItems, 3},
			{1103, &Settings::home_match_diacritics, kToggleItems, 3},
			{1104, &Settings::home_regex, kToggleItems, 3},
			{1105, &Settings::home_custom, kSearchItems, 2},
		};
		for (const HomeCombo& item : kHomeCombos) {
			HWND combo = ::GetDlgItem(dlg, item.m_nId);
			if (!combo) {
				continue;
			}
			FillComboItems(combo, item.m_pItems, item.m_nCount);
			const int nSel = std::clamp(s.*(item.m_pField), 0, item.m_nCount - 1);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1107)) {
			FillComboItems(combo, kHomeFilterItems,
						   static_cast<int>(std::size(kHomeFilterItems)));
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(HomeFilterComboIndex(s)),
						   0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1108)) {
			FillComboItems(combo, kHomeSortItems, static_cast<int>(std::size(kHomeSortItems)));
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(HomeSortComboIndex(s)), 0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1109)) {
			FillComboItems(combo, kHomeViewItems, static_cast<int>(std::size(kHomeViewItems)));
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(HomeViewComboIndex(s)), 0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1110)) {
			FillComboItems(combo, kHomeIndexItems,
						   static_cast<int>(std::size(kHomeIndexItems)));
			const int nIndex = s.home_index == 0 ? 0 : 1 + std::clamp(s.index, 0, 2);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nIndex), 0);
		}
		if (HWND combo = ::GetDlgItem(dlg, 1117)) {
			FillComboItems(combo, kIndexLinkTypeItems,
						   static_cast<int>(std::size(kIndexLinkTypeItems)));
			::SendMessageW(combo, CB_SETCURSEL,
						   static_cast<WPARAM>(std::clamp(s.index_link_type, 0, 3)), 0);
		}
		SetDlgText(dlg, 1112, s.index_file_list);
		SetDlgText(dlg, 1115, s.index_etp_server);
		break;
	}
	case kPageSearch: {

		static const CheckBinding kSearchBindings[] = {
			{1119, &Settings::fast_ascii_search},
			{1120, &Settings::match_path_when_search_contains_path_separator},
			{1121, &Settings::match_whole_filename_when_using_wildcards},
			{1122, &Settings::allow_literal_operators},
			{1123, &Settings::allow_round_bracket_parenthesis},
			{1124, &Settings::expand_environment_variables},
			{1125, &Settings::convert_forward_slash_to_backslash},
		};
		InitCheckBindings(dlg, s, kSearchBindings, static_cast<int>(std::size(kSearchBindings)));
		static const wchar_t* const kPrecedenceItems[] = {L"OR > AND", L"AND > OR"};
		if (HWND combo = ::GetDlgItem(dlg, 1126)) {
			FillComboItems(combo, kPrecedenceItems,
						   static_cast<int>(std::size(kPrecedenceItems)));
			const int nSel = std::clamp(s.operator_precedence, 0, 1);
			::SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(nSel), 0);
		}
		break;
	}
	case kPageResults: {

		static const CheckBinding kResultsBindings[] = {
			{1128, &Settings::hide_results_when_search_is_empty},
			{1129, &Settings::clear_selection_on_search},
			{1133, &Settings::close_window_on_execute},
			{1134, &Settings::open_path_with_double_click},
			{1135, &Settings::auto_scroll_view},
			{1136, &Settings::double_quote_copy_as_path},
			{1137, &Settings::do_not_select_extension_when_renaming},
			{1130, &Settings::sort_date_descending_first},
			{1131, &Settings::sort_size_descending_first},
		};
		InitCheckBindings(dlg, s, kResultsBindings, static_cast<int>(std::size(kResultsBindings)));
		FillResultsPageCombos(dlg);
		if (HWND combo = ::GetDlgItem(dlg, 1132)) {
			::SendMessageW(combo, CB_SETCURSEL,
						   static_cast<WPARAM>(std::clamp(s.wrap_focus, 0, 2)), 0);
		}
		{
			struct PriorityCombo {
				int m_nId;
				int m_nValue;
			};
			const PriorityCombo kCombos[] = {
				{1138, s.load_icon_priority},
				{1139, s.load_thumbnail_priority},
				{1140, s.load_fileinfo_priority}};
			for (const PriorityCombo& item : kCombos) {
				if (HWND combo = ::GetDlgItem(dlg, item.m_nId)) {
					::SendMessageW(combo, CB_SETCURSEL,
								   static_cast<WPARAM>(LoadPriorityComboIndex(item.m_nValue)),
								   0);
				}
			}
		}
		break;
	}
	case kPageContextMenu: {

		FillContextMenuPage(dlg, s);

		::CheckDlgButton(dlg, 1096, s.context_menu_type == 0 ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1097, s.context_menu_type == 1 ? BST_CHECKED : BST_UNCHECKED);
		::CheckDlgButton(dlg, 1098, s.context_menu_type == 2 ? BST_CHECKED : BST_UNCHECKED);
		break;
	}
	case kPageFonts: {
		FillFontsPage(dlg, ctx);
		break;
	}
	case kPageKeyboard: {

		FillKeyboardCommandList(dlg, 1157);
		FillKeyboardShortcutListForCommand(dlg, 1159, &s, KeyboardCommandIds().front());

		{
			struct KeyField {
				int m_nId;
				int m_nValue;
			};
			const KeyField kKeys[] = {
				{1164, s.new_window_key}, {1165, s.show_window_key}, {1166, s.toggle_window_key}};
			for (const auto& key : kKeys) {
				const std::wstring text = FormatHotkey(key.m_nValue);
				::SetDlgItemTextW(dlg, key.m_nId, text.c_str());
			}
		}
		break;
	}
	case kPageNtfs: {

		FillVolumePage(dlg, false, s);
		break;
	}
	case kPageRefs: {
		FillVolumePage(dlg, true, s);
		break;
	}
	case kPageFileLists: {

		FillFileListPage(dlg, s);
		break;
	}
	default:
		break;
	}
}

void CommitPageControls(PageContext& ctx, HWND dlg)
{
	Settings& s = *ctx.m_pOwner->m_pSettings;
	switch (ctx.m_nPage) {
	case kPageGeneral: {

		s.check_for_updates_on_startup =
			::IsDlgButtonChecked(dlg, IDC_GEN_CHECK_UPDATES) == BST_CHECKED;
		s.run_as_admin = ::IsDlgButtonChecked(dlg, IDC_GEN_RUN_AS_ADMIN) == BST_CHECKED;

		if (::IsDlgButtonChecked(dlg, IDC_GEN_START_WITH_WINDOWS) == BST_CHECKED) {
			wchar_t exe[MAX_PATH * 2] = {};
			if (::GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe))) > 0) {
				RegSetRunValue(exe);
			}
		} else {
			RegDeleteRunValue();
		}
		if (::IsDlgButtonChecked(dlg, IDC_GEN_URL_PROTOCOL) == BST_CHECKED) {
			RegSetDefault(HKEY_CURRENT_USER, L"Software\\Classes\\Everything", L"URL:Everything");
		} else {
			RegDeleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\Everything");
		}
		if (::IsDlgButtonChecked(dlg, IDC_GEN_EFU_ASSOC) == BST_CHECKED) {
			RegSetDefault(HKEY_CURRENT_USER, L"Software\\Classes\\.efu", L"Everything.efu");
		} else {
			RegDeleteTree(HKEY_CURRENT_USER, L"Software\\Classes\\.efu");
		}

		if (HWND combo = ::GetDlgItem(dlg, IDC_GEN_LANGUAGE)) {
			const int nSel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (nSel == 1) {
				s.language = kLanguageEnglishUs;
			} else if (nSel >= 2) {
				const size_t index = static_cast<size_t>(nSel - 2);
				if (!g_language_pack_choices.empty()) {
					s.language = index < g_language_pack_choices.size()
									 ? g_language_pack_choices[index].m_dwLangId
									 : 0;
				} else if (index < std::size(kLanguageChoices)) {
					s.language = kLanguageChoices[index].m_dwLangId;
				} else {
					s.language = 0;
				}
			} else {
				s.language = 0;
			}
		}
		break;
	}
	case kPageIndexes: {
		{
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1187, gdt_b, static_cast<int>(std::size(gdt_b)));
			s.db_location = std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}
		s.index_recent_changes = ::IsDlgButtonChecked(dlg, 1193) == BST_CHECKED;
		s.index_size = ::IsDlgButtonChecked(dlg, 1194) == BST_CHECKED;
		s.index_folder_size = ::IsDlgButtonChecked(dlg, 1204) == BST_CHECKED;
		s.index_date_created = ::IsDlgButtonChecked(dlg, 1196) == BST_CHECKED;
		s.index_date_modified = ::IsDlgButtonChecked(dlg, 1198) == BST_CHECKED;
		s.index_date_accessed = ::IsDlgButtonChecked(dlg, 1200) == BST_CHECKED;
		s.index_attributes = ::IsDlgButtonChecked(dlg, 1202) == BST_CHECKED;
		s.fast_size_sort = ::IsDlgButtonChecked(dlg, 1195) == BST_CHECKED;
		s.fast_date_created_sort = ::IsDlgButtonChecked(dlg, 1197) == BST_CHECKED;
		s.fast_date_modified_sort = ::IsDlgButtonChecked(dlg, 1199) == BST_CHECKED;
		s.fast_date_accessed_sort = ::IsDlgButtonChecked(dlg, 1201) == BST_CHECKED;
		s.fast_attributes_sort = ::IsDlgButtonChecked(dlg, 1203) == BST_CHECKED;
		s.fast_path_sort = ::IsDlgButtonChecked(dlg, 1205) == BST_CHECKED;
		s.fast_extension_sort = ::IsDlgButtonChecked(dlg, 1206) == BST_CHECKED;
		break;
	}
	case kPageHttp: {
		s.http_server_enabled = ::IsDlgButtonChecked(dlg, 1291) == BST_CHECKED;
		BOOL translated = FALSE;
		const UINT port = ::GetDlgItemInt(dlg, 1303, &translated, FALSE);
		if (translated && port > 0 && port <= 65535) {
			s.http_server_port = static_cast<int>(port);
		}
		s.http_server_username = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1309, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.http_server_password = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1311, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.http_server_home = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1297, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.http_server_allow_file_download = ::IsDlgButtonChecked(dlg, 1293) == BST_CHECKED;
		break;
	}
	case kPageEtp: {
		s.etp_server_enabled = ::IsDlgButtonChecked(dlg, 1273) == BST_CHECKED;
		BOOL translated = FALSE;
		const UINT port = ::GetDlgItemInt(dlg, 1279, &translated, FALSE);
		if (translated && port > 0 && port <= 65535) {
			s.etp_server_port = static_cast<int>(port);
		}
		s.etp_server_username = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1281, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.etp_server_password = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1283, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.etp_server_allow_file_download = ::IsDlgButtonChecked(dlg, 1277) == BST_CHECKED;
		break;
	}
	case kPageFolders: {
		HWND list = ::GetDlgItem(dlg, 1213);
		if (list) {
			s.folders.clear();
			const int count = static_cast<int>(::SendMessageW(list, LB_GETCOUNT, 0, 0));
			for (int i = 0; i < count; ++i) {
				const int length = static_cast<int>(
					::SendMessageW(list, LB_GETTEXTLEN, static_cast<WPARAM>(i), 0));
				if (length <= 0) {
					continue;
				}
				std::wstring text(static_cast<size_t>(length), L'\0');
				::SendMessageW(list, LB_GETTEXT, static_cast<WPARAM>(i),
							   reinterpret_cast<LPARAM>(text.data()));
				s.folders.push_back(text);
			}
		}
		break;
	}
	case kPageExclude: {
		s.exclude_list_enabled = ::IsDlgButtonChecked(dlg, 1038) == BST_CHECKED;
		s.exclude_hidden_files_and_folders = ::IsDlgButtonChecked(dlg, 1039) == BST_CHECKED;
		s.exclude_system_files_and_folders = ::IsDlgButtonChecked(dlg, 1040) == BST_CHECKED;
		HWND list = ::GetDlgItem(dlg, 1042);
		if (list) {
			s.exclude_folders.clear();
			const int count = static_cast<int>(::SendMessageW(list, LB_GETCOUNT, 0, 0));
			for (int i = 0; i < count; ++i) {
				const int length = static_cast<int>(
					::SendMessageW(list, LB_GETTEXTLEN, static_cast<WPARAM>(i), 0));
				if (length <= 0) {
					continue;
				}
				std::wstring text(static_cast<size_t>(length), L'\0');
				::SendMessageW(list, LB_GETTEXT, static_cast<WPARAM>(i),
							   reinterpret_cast<LPARAM>(text.data()));
				s.exclude_folders.push_back(text);
			}
		}
		std::wstring files = ([&] {
			wchar_t gdt_b[2048] = {};
			const int gdt_n =
				::GetDlgItemTextW(dlg, 1046, gdt_b, static_cast<int>(std::size(gdt_b)));
			return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
		}());
		s.exclude_files.clear();
		size_t start = 0;
		while (start <= files.size()) {
			const size_t semi = files.find(L';', start);
			const std::wstring part =
				files.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
			if (!part.empty()) {
				s.exclude_files.push_back(part);
			}
			if (semi == std::wstring::npos) {
				break;
			}
			start = semi + 1;
		}
		break;
	}
	case kPageView: {
		static const CheckBinding kViewBindings[] = {
			{1080, &Settings::double_buffer},
			{1081, &Settings::show_mouseover},
			{1082, &Settings::alternate_row},
			{1084, &Settings::show_highlighted_search_terms},
			{1085, &Settings::show_selected_item_in_statusbar},
			{1086, &Settings::show_number_of_results_with_selection},
			{1087, &Settings::show_size_in_statusbar},
			{1090, &Settings::update_display_after_scroll},
			{1091, &Settings::tooltips},
		};
		CommitCheckBindings(dlg, s, kViewBindings, static_cast<int>(std::size(kViewBindings)));
		if (HWND combo = ::GetDlgItem(dlg, 1088)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.size_format = sel;
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1089)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.alpha_select = sel;
			}
		}
		break;
	}
	case kPageHistory: {
		s.search_history_add = ::IsDlgButtonChecked(dlg, 1172) == BST_CHECKED;
		s.search_history_always_suggest = ::IsDlgButtonChecked(dlg, 1177) == BST_CHECKED;
		if (HWND combo = ::GetDlgItem(dlg, 1179)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.search_history_sort = sel;
			}
		}
		s.run_history_enabled = ::IsDlgButtonChecked(dlg, 1181) == BST_CHECKED;
		s.run_history_keep_forever = ::IsDlgButtonChecked(dlg, 1182) != BST_CHECKED;
		BOOL days_ok = FALSE;
		const UINT days = ::GetDlgItemInt(dlg, 1183, &days_ok, FALSE);
		if (days_ok && days > 0) {
			s.run_history_days_to_keep = static_cast<int>(days);
		}
		break;
	}
	case kPageUi: {
		static const CheckBinding kUiBindings[] = {
			{1066, &Settings::run_in_background},
			{1069, &Settings::show_tray_icon},
			{1071, &Settings::single_click_tray},
			{1068, &Settings::allow_multiple_windows_from_tray},
			{1067, &Settings::allow_multiple_windows},
			{1072, &Settings::search_as_you_type},
			{1073, &Settings::select_search_on_mouse_click},
			{1074, &Settings::focus_search_on_activate},
			{1079, &Settings::full_row_select},
		};
		CommitCheckBindings(dlg, s, kUiBindings, static_cast<int>(std::size(kUiBindings)));
		if (HWND combo = ::GetDlgItem(dlg, 1076)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.single_click_open = sel;
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1078)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.underline_icon_titles = sel;
			}
		}
		break;
	}
	case kPageHome: {

		{
			struct HomeCombo {
				int m_nId;
				int Settings::* m_pField;
			};
			static const HomeCombo kHomeCombos[] = {
				{1100, &Settings::home_match_case}, {1101, &Settings::home_match_whole_word},
				{1102, &Settings::home_match_path}, {1103, &Settings::home_match_diacritics},
				{1104, &Settings::home_regex},		{1105, &Settings::home_custom},
			};
			for (const HomeCombo& item : kHomeCombos) {
				if (HWND combo = ::GetDlgItem(dlg, item.m_nId)) {
					const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
					if (sel >= 0) {
						s.*(item.m_pField) = sel;
					}
				}
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1107)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel == 0) {
				s.home_filter = 0;
			} else if (sel > 0 && sel <= kHomeFilterCount) {
				s.home_filter = 1;
				std::wstring name = kHomeFilterItems[sel];
				for (wchar_t& ch : name) {
					ch = static_cast<wchar_t>(::towupper(ch));
				}
				s.filter = name;
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1108)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel == 0) {
				s.home_sort = 0;
			} else if (sel > 0) {
				s.home_sort = 1;
				const int slot = (sel - 1) / 2;
				const bool bAscending = ((sel - 1) % 2) == 0;
				const int nCount = static_cast<int>(std::size(kHomeSortColumns));
				if (slot >= 0 && slot < nCount && kHomeSortColumns[slot] != Column::Count) {
					s.sort_column = static_cast<int>(kHomeSortColumns[slot]);
					s.sort_ascending = bAscending;
				}
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1109)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel == 0) {
				s.home_view = 0;
			} else if (sel == 1) {
				s.home_view = 1;
				s.view = 0;
				s.view_mode = 0;
			} else if (sel >= 2 && sel <= 16) {
				s.home_view = 1;
				s.view = 1;
				const int nSize = 32 + (sel - 2) * 16;
				s.thumbnail_size = nSize;
				s.view_mode = nSize <= 64 ? 1 : (nSize <= 128 ? 2 : 3);
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1110)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel == 0) {
				s.home_index = 0;
			} else if (sel >= 1 && sel <= 3) {
				s.home_index = 1;
				s.index = sel - 1;
			}
		}
		if (HWND combo = ::GetDlgItem(dlg, 1117)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0 && sel < 4) {
				s.index_link_type = sel;
			}
		}
		const auto read_text = [dlg](int nId) {
			std::wstring text;
			HWND edit = ::GetDlgItem(dlg, nId);
			const int nLen = edit ? ::GetWindowTextLengthW(edit) : 0;
			if (nLen > 0) {
				text.resize(static_cast<size_t>(nLen) + 1);
				const int nGot = ::GetWindowTextW(edit, text.data(), nLen + 1);
				text.resize(nGot > 0 ? static_cast<size_t>(nGot) : 0);
			}
			return text;
		};
		s.index_file_list = read_text(1112);
		s.index_etp_server = read_text(1115);
		break;
	}
	case kPageSearch: {
		static const CheckBinding kSearchBindings[] = {
			{1119, &Settings::fast_ascii_search},
			{1120, &Settings::match_path_when_search_contains_path_separator},
			{1121, &Settings::match_whole_filename_when_using_wildcards},
			{1122, &Settings::allow_literal_operators},
			{1123, &Settings::allow_round_bracket_parenthesis},
			{1124, &Settings::expand_environment_variables},
			{1125, &Settings::convert_forward_slash_to_backslash},
		};
		CommitCheckBindings(dlg, s, kSearchBindings,
							static_cast<int>(std::size(kSearchBindings)));
		if (HWND combo = ::GetDlgItem(dlg, 1126)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.operator_precedence = sel;
			}
		}
		break;
	}
	case kPageResults: {

		static const CheckBinding kResultsBindings[] = {
			{1128, &Settings::hide_results_when_search_is_empty},
			{1129, &Settings::clear_selection_on_search},
			{1133, &Settings::close_window_on_execute},
			{1134, &Settings::open_path_with_double_click},
			{1135, &Settings::auto_scroll_view},
			{1136, &Settings::double_quote_copy_as_path},
			{1137, &Settings::do_not_select_extension_when_renaming},
			{1130, &Settings::sort_date_descending_first},
			{1131, &Settings::sort_size_descending_first},
		};
		CommitCheckBindings(dlg, s, kResultsBindings,
							static_cast<int>(std::size(kResultsBindings)));
		if (HWND combo = ::GetDlgItem(dlg, 1132)) {
			const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
			if (sel >= 0) {
				s.wrap_focus = std::clamp(sel, 0, 2);
			}
		}
		{
			struct PriorityCombo {
				int m_nId;
				int Settings::* m_pField;
			};
			const PriorityCombo kCombos[] = {{1138, &Settings::load_icon_priority},
											 {1139, &Settings::load_thumbnail_priority},
											 {1140, &Settings::load_fileinfo_priority}};
			for (const PriorityCombo& item : kCombos) {
				if (HWND combo = ::GetDlgItem(dlg, item.m_nId)) {
					const int sel = static_cast<int>(::SendMessageW(combo, CB_GETCURSEL, 0, 0));
					if (sel >= 0 && sel < static_cast<int>(std::size(kLoadPriorityValues))) {
						s.*(item.m_pField) = kLoadPriorityValues[sel];
					}
				}
			}
		}
		break;
	}
	case kPageContextMenu: {

		SaveContextMenuPageSelection(dlg, s);

		if (::IsDlgButtonChecked(dlg, 1096) == BST_CHECKED) {
			s.context_menu_type = 0;
		} else if (::IsDlgButtonChecked(dlg, 1097) == BST_CHECKED) {
			s.context_menu_type = 1;
		} else if (::IsDlgButtonChecked(dlg, 1098) == BST_CHECKED) {
			s.context_menu_type = 2;
		}
		break;
	}
	case kPageFonts: {
		FontsPageCommit(dlg, ctx);
		break;
	}
	case kPageKeyboard: {

		struct KeyField {
			int m_nId;
			int Settings::* m_pField;
		};
		static const KeyField kKeys[] = {{1164, &Settings::new_window_key},
										 {1165, &Settings::show_window_key},
										 {1166, &Settings::toggle_window_key}};
		for (const auto& key : kKeys) {
			const std::wstring text = ([&] {
				wchar_t gdt_b[2048] = {};
				const int gdt_n =
					::GetDlgItemTextW(dlg, key.m_nId, gdt_b, static_cast<int>(std::size(gdt_b)));
				return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
			}());
			const int old_value = s.*(key.m_pField);
			if (text == FormatHotkey(old_value)) {
				continue;
			}
			if (text.empty()) {
				s.*(key.m_pField) = 0;
				continue;
			}
			const int parsed = ParseHotkeyText(text);
			if (parsed != 0) {
				s.*(key.m_pField) = parsed;
			}
		}
		break;
	}
	case kPageNtfs:
		CommitVolumePage(dlg, false, s);
		break;
	case kPageRefs:
		CommitVolumePage(dlg, true, s);
		break;
	case kPageFileLists:
		CommitFileListPage(dlg, s);
		break;
	default:
		break;
	}
}

void InsertOptionsTreeItem(HWND tree, HTREEITEM parent, HTREEITEM after, const wchar_t* text,
						   int node)
{
	TVINSERTSTRUCTW item{};
	item.hParent = parent;
	item.hInsertAfter = after;
	item.item.mask = TVIF_TEXT | TVIF_PARAM;
	item.item.pszText = const_cast<wchar_t*>(LanguageTranslate(text));
	item.item.lParam = node;
	::SendMessageW(tree, TVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
}

void PopulateOptionsTree(HWND tree)
{
	::SendMessageW(tree, TVM_SETEXTENDEDSTYLE, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);

	for (int i = 0; i < kOptionsRootCount; ++i) {
		if (kOptionsRootNodes[i].m_nNode == 1) {
			continue;
		}
		InsertOptionsTreeItem(tree, TVI_ROOT, TVI_LAST, kOptionsRootNodes[i].m_pText,
							  kOptionsRootNodes[i].m_nNode);
	}

	const auto find_root = [tree](const wchar_t* text) -> HTREEITEM {
		HTREEITEM item =
			reinterpret_cast<HTREEITEM>(::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_ROOT, 0));
		while (item) {
			wchar_t buffer[128] = {};
			TVITEMW query{};
			query.mask = TVIF_TEXT;
			query.hItem = item;
			query.pszText = buffer;
			query.cchTextMax = static_cast<int>(std::size(buffer));
			::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&query));
			if (::lstrcmpW(buffer, text) == 0) {
				return item;
			}
			item = reinterpret_cast<HTREEITEM>(
				::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(item)));
		}
		return nullptr;
	};
	if (HTREEITEM general = find_root(LanguageTranslate(L"General"))) {
		InsertOptionsTreeItem(tree, general, TVI_LAST, L"UI", 1);
		for (const auto& child : kOptionsUiChildren) {
			InsertOptionsTreeItem(tree, general, TVI_LAST, child.m_pText, child.m_nNode);
		}
	}
	if (HTREEITEM indexes = find_root(LanguageTranslate(L"Indexes"))) {
		for (const auto& child : kOptionsIndexChildren) {
			InsertOptionsTreeItem(tree, indexes, TVI_LAST, child.m_pText, child.m_nNode);
		}
	}

	if (HWND tree_ctrl = tree) {
		if (HTREEITEM gen2 = find_root(LanguageTranslate(L"General"))) {
			::SendMessageW(tree_ctrl, TVM_EXPAND, TVE_EXPAND, reinterpret_cast<LPARAM>(gen2));
		}
		if (HTREEITEM idx2 = find_root(LanguageTranslate(L"Indexes"))) {
			::SendMessageW(tree_ctrl, TVM_EXPAND, TVE_EXPAND, reinterpret_cast<LPARAM>(idx2));
		}
	}
}

void UpdateOptionsTab(HWND tab, int page)
{
	if (!tab) {
		return;
	}
	::SendMessageW(tab, TCM_DELETEALLITEMS, 0, 0);
	TCITEMW item{};
	item.mask = TCIF_TEXT;
	item.pszText = const_cast<wchar_t*>(LanguageTranslate(OptionsPageTabTitle(page)));
	::SendMessageW(tab, TCM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
	::SendMessageW(tab, TCM_SETCURSEL, 0, 0);
}

void FitTranslatedButtons(HWND dlg)
{
	struct ChildInfo {
		HWND m_hWnd = nullptr;
		RECT m_rect{};
		bool m_bStatic = false;
		bool m_bButton = false;
	};
	std::vector<ChildInfo> children;
	::EnumChildWindows(
		dlg,
		[](HWND child, LPARAM lparam) -> BOOL {
			auto* list = reinterpret_cast<std::vector<ChildInfo>*>(lparam);
			wchar_t cls[32] = {};
			::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
			ChildInfo info;
			info.m_hWnd = child;
			if (!::GetWindowRect(child, &info.m_rect)) {
				return TRUE;
			}
			if (::lstrcmpiW(cls, L"Static") == 0) {
				const LONG style = ::GetWindowLongW(child, GWL_STYLE);
				if ((style & SS_TYPEMASK) == SS_ICON) {
					return TRUE;
				}
				info.m_bStatic = true;
			} else if (::lstrcmpiW(cls, L"Button") == 0) {
				const LONG style = ::GetWindowLongW(child, GWL_STYLE);
				const LONG type = style & 0x0F;
				if (type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON) {
					return TRUE;
				}
				info.m_bButton = true;
			} else {
				return TRUE;
			}
			list->push_back(info);
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&children));

	RECT client{};
	::GetClientRect(dlg, &client);
	const int nPageWidth = static_cast<int>(client.right);
	const auto measure = [](HWND child, const std::wstring& text) -> int {
		const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(child, WM_GETFONT, 0, 0));
		ScopedReleaseDc dc(child, ::GetDC(child));
		ScopedSelectObject select(dc.get(), font);
		SIZE extent{};
		::GetTextExtentPoint32W(dc.get(), text.c_str(), static_cast<int>(text.size()), &extent);
		return static_cast<int>(extent.cx);
	};

	for (auto& info : children) {
		if (!info.m_bStatic) {
			continue;
		}
		wchar_t text[512] = {};
		::GetWindowTextW(info.m_hWnd, text, static_cast<int>(std::size(text)));
		if (!text[0]) {
			continue;
		}
		const std::wstring measured = StripAmpersands(text);
		const int width = static_cast<int>(info.m_rect.right - info.m_rect.left);
		const int needed = measure(info.m_hWnd, measured) + 4;
		if (needed <= width) {
			continue;
		}
		const int delta = needed - width;
		const int height = static_cast<int>(info.m_rect.bottom - info.m_rect.top);
		POINT top_left{info.m_rect.left, info.m_rect.top};
		::MapWindowPoints(nullptr, dlg, &top_left, 1);
		::SetWindowPos(info.m_hWnd, nullptr, top_left.x, top_left.y, needed, height,
					   SWP_NOZORDER | SWP_NOACTIVATE);
		for (auto& other : children) {
			if (other.m_hWnd == info.m_hWnd) {
				continue;
			}
			if (other.m_rect.left + 2 < info.m_rect.right) {
				continue;
			}
			if (other.m_rect.top >= info.m_rect.bottom || other.m_rect.bottom <= info.m_rect.top) {
				continue;
			}
			POINT pt{other.m_rect.left, other.m_rect.top};
			::MapWindowPoints(nullptr, dlg, &pt, 1);
			const int other_width = static_cast<int>(other.m_rect.right - other.m_rect.left);
			const int other_height = static_cast<int>(other.m_rect.bottom - other.m_rect.top);
			if (pt.x + delta + other_width > nPageWidth - 2) {
				::SetWindowPos(other.m_hWnd, nullptr, nPageWidth - 2 - other_width, pt.y,
							   std::max(8, other_width - delta), other_height,
							   SWP_NOZORDER | SWP_NOACTIVATE);
			} else {
				::SetWindowPos(other.m_hWnd, nullptr, pt.x + delta, pt.y, 0, 0,
							   SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
			}
			other.m_rect.left += delta;
			other.m_rect.right += delta;
		}
	}

	for (auto& info : children) {
		if (!info.m_bButton) {
			continue;
		}
		wchar_t text[512] = {};
		::GetWindowTextW(info.m_hWnd, text, static_cast<int>(std::size(text)));
		if (!text[0]) {
			continue;
		}
		const std::wstring measured = StripAmpersands(text);
		const int width = static_cast<int>(info.m_rect.right - info.m_rect.left);
		const int height = static_cast<int>(info.m_rect.bottom - info.m_rect.top);
		const int needed =
			measure(info.m_hWnd, measured) + ::GetSystemMetrics(SM_CXEDGE) * 2 + 12;
		if (needed <= width) {
			continue;
		}
		POINT top_left{info.m_rect.left, info.m_rect.top};
		::MapWindowPoints(nullptr, dlg, &top_left, 1);
		::SetWindowPos(info.m_hWnd, nullptr, top_left.x - (needed - width), top_left.y, needed,
					   height, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

INT_PTR CALLBACK PageProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam);

void FitGeneralLanguageCombo(HWND page)
{
	if (!page) {
		return;
	}
	HWND combo = ::GetDlgItem(page, IDC_GEN_LANGUAGE);
	if (!combo) {
		return;
	}
	RECT page_rc{};
	RECT combo_rc{};
	if (!::GetClientRect(page, &page_rc)) {
		return;
	}
	if (!::GetWindowRect(combo, &combo_rc)) {
		return;
	}
	::MapWindowPoints(nullptr, page, reinterpret_cast<POINT*>(&combo_rc), 2);
	const int control_width = combo_rc.right - combo_rc.left;

	int max_text = 0;
	ScopedReleaseDc dc(combo, ::GetDC(combo));
	if (dc) {
		const int dpi = ThemeGetDpi(nullptr);
		ScopedGdiObject font(::CreateFontW(
			-::MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
			OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
			DEFAULT_PITCH | FF_DONTCARE, L"MS Shell Dlg 2"));
		ScopedSelectObject select(dc.get(), font.get());
		const int count = static_cast<int>(::SendMessageW(combo, CB_GETCOUNT, 0, 0));
		for (int i = 0; i < count; ++i) {
			const LRESULT len = ::SendMessageW(combo, CB_GETLBTEXTLEN, i, 0);
			if (len <= 0 || len > 512) {
				continue;
			}
			wchar_t text[512] = {};
			::SendMessageW(combo, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(text));
			SIZE size{};
			if (::GetTextExtentPoint32W(dc.get(), text, static_cast<int>(len), &size)) {
				if (size.cx > max_text) {
					max_text = size.cx;
				}
			}
		}
	}
	const int scrollbar = ::GetSystemMetrics(SM_CXVSCROLL);
	int dropped = std::max(control_width, max_text + scrollbar * 2 + 6);
	if (max_text + scrollbar * 2 <= control_width) {
		dropped = control_width;
	} else {
		dropped = std::max(dropped, max_text + scrollbar + 40);
	}
	::SendMessageW(combo, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(dropped), 0);

	COMBOBOXINFO info{};
	info.cbSize = sizeof(info);
	if (::SendMessageW(combo, CB_GETCOMBOBOXINFO, 0, reinterpret_cast<LPARAM>(&info))
		&& info.hwndList)
	{
		const LONG_PTR style = ::GetWindowLongPtrW(info.hwndList, GWL_STYLE);
		if ((style & WS_VSCROLL) == 0) {
			::SetWindowLongPtrW(info.hwndList, GWL_STYLE, style | WS_VSCROLL);
			::SetWindowPos(info.hwndList, nullptr, 0, 0, 0, 0,
						   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
		}
		::ShowScrollBar(info.hwndList, SB_VERT, TRUE);
	}
}

void CreateOptionsPage(OptionsContext& ctx, int node)
{
	if (node < 0 || node >= kOptionsNodeCount) {
		return;
	}

	if (node != ctx.m_nCurrentNode
		&& ctx.m_hPages[ctx.m_nCurrentNode]
		&& IsSemanticPageNode(ctx.m_nCurrentNode))
	{
		::SendMessageW(ctx.m_hPages[ctx.m_nCurrentNode], kMsgPageCommit, 0, 0);
	}
	const int content = OptionsNodePage(node);
	if (!ctx.m_hPages[node]) {
		static PageContext page_contexts[kOptionsNodeCount];
		page_contexts[node].m_pOwner = &ctx;
		page_contexts[node].m_nPage = content;
		page_contexts[node].m_nNode = node;
		const PageMeta& page_meta = kNodePageMeta[node];
		const int page_dpi = ThemeGetDpi(ctx.m_hDialog);
		DialogTemplateBuilder page_template(
			page_meta.m_dwStyle, page_meta.m_dwExStyle, L"", 0, 0,
			OptionsDluX(std::max(1, OptionsPx120(page_meta.m_nCx, page_dpi))),
			OptionsDluY(std::max(1, OptionsPx120(page_meta.m_nCy, page_dpi))), kPageFontPointSize,
			kFontFace);
		page_template.DisableFontCompensation();
		AddPageItems(page_template, node);
		ctx.m_bCreatingPage = true;
		HWND page_window = ::CreateDialogIndirectParamW(
			ctx.m_hInstance, page_template.GetTemplateData(), ctx.m_hDialog, PageProc,
			reinterpret_cast<LPARAM>(&page_contexts[node]));
		ctx.m_bCreatingPage = false;
		if (!page_window) {
			return;
		}
		::SetWindowLongW(page_window, GWL_ID, 1020 + node);
		LayoutPageControlsPx(page_window, node);
		SendPageGroupBoxesToBack(page_window);
		FitTranslatedButtons(page_window);
		ctx.m_hPages[node] = page_window;
	}
	for (int i = 0; i < kOptionsNodeCount; ++i) {
		if (!ctx.m_hPages[i]) {
			continue;
		}
		::ShowWindow(ctx.m_hPages[i], i == node ? SW_SHOW : SW_HIDE);
	}
	ctx.m_nCurrentNode = node;
	ctx.m_nCurrent = content;
	{
		if (HWND lp_page = ctx.m_hPages[node]) {
			const int dpi = ThemeGetDpi(ctx.m_hDialog);
			const PageMeta& meta = kNodePageMeta[node];
			::SetWindowPos(lp_page, HWND_TOP, OptionsPx120(meta.m_nX, dpi),
						   OptionsPx120(meta.m_nY, dpi), std::max(1, OptionsPx120(meta.m_nCx, dpi)),
						   std::max(1, OptionsPx120(meta.m_nCy, dpi)), SWP_NOACTIVATE);
		}
	}
}

void FocusFirstPageControl(OptionsContext& ctx)
{
	HWND page = ctx.m_hPages[ctx.m_nCurrentNode];
	if (!page) {
		return;
	}
	HWND found = nullptr;
	::EnumChildWindows(
		page,
		[](HWND child, LPARAM param) -> BOOL {
			if (!::IsWindowVisible(child) || !::IsWindowEnabled(child)) {
				return TRUE;
			}
			const LONG style = ::GetWindowLongW(child, GWL_STYLE);
			if ((style & WS_TABSTOP) == 0) {
				return TRUE;
			}
			wchar_t cls[64] = {};
			::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
			if (::lstrcmpiW(cls, L"Static") == 0) {
				return TRUE;
			}
			*reinterpret_cast<HWND*>(param) = child;
			return FALSE;
		},
		reinterpret_cast<LPARAM>(&found));
	if (found) {
		::SetFocus(found);
	}
}

void SelectOptionsTreeNode(HWND tree, int node)
{
	if (!tree) {
		return;
	}
	HTREEITEM item =
		reinterpret_cast<HTREEITEM>(::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_ROOT, 0));
	while (item) {
		TVITEMW query{};
		query.mask = TVIF_PARAM;
		query.hItem = item;
		::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&query));
		if (static_cast<int>(query.lParam) == node) {
			::SendMessageW(tree, TVM_SELECTITEM, TVGN_CARET, reinterpret_cast<LPARAM>(item));
			return;
		}
		HTREEITEM child = reinterpret_cast<HTREEITEM>(
			::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_CHILD, reinterpret_cast<LPARAM>(item)));
		while (child) {
			TVITEMW craw{};
			craw.mask = TVIF_PARAM;
			craw.hItem = child;
			::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&craw));
			if (static_cast<int>(craw.lParam) == node) {
				::SendMessageW(tree, TVM_SELECTITEM, TVGN_CARET, reinterpret_cast<LPARAM>(child));
				return;
			}
			child = reinterpret_cast<HTREEITEM>(
				::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(child)));
		}
		item = reinterpret_cast<HTREEITEM>(
			::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(item)));
	}
}

INT_PTR CALLBACK PageProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	PageContext* ctx = reinterpret_cast<PageContext*>(::GetWindowLongPtrW(dlg, DWLP_USER));

	switch (msg) {
	case WM_ERASEBKGND: {
		HDC dc = reinterpret_cast<HDC>(wparam);
		RECT rc{};
		::GetClientRect(dlg, &rc);
		::FillRect(dc, &rc, ::GetSysColorBrush(COLOR_WINDOW));
		return TRUE;
	}
	case WM_SHOWWINDOW:
		if (wparam && ctx && ctx->m_nPage == kPageGeneral) {
			FitGeneralLanguageCombo(dlg);
		}
		break;
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN: {
		HDC dc = reinterpret_cast<HDC>(wparam);
		::SetBkColor(dc, ::GetSysColor(COLOR_WINDOW));
		::SetBkMode(dc, TRANSPARENT);
		return reinterpret_cast<INT_PTR>(::GetSysColorBrush(COLOR_WINDOW));
	}
	case WM_DRAWITEM: {
		auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
		if (!ctx
			|| !item
			|| ctx->m_nPage != kPageFonts
			|| !ctx->m_pOwner
			|| !ctx->m_pOwner->m_pSettings)
		{
			break;
		}
		Settings& settings = *ctx->m_pOwner->m_pSettings;
		const int nState = ctx->m_nFontsState >= 0 && ctx->m_nFontsState < kItemStateCount
							   ? ctx->m_nFontsState
							   : 0;
		const ItemStateStyle& style = settings.item_state[nState];
		if (item->CtlID == 1155) {
			FontsPageDrawSample(dlg, *ctx, *item);
			return TRUE;
		}
		if (item->CtlID == 1148 || item->CtlID == 1151) {
			COLORREF foreground = FontsDefaultForeground();
			COLORREF background = FontsDefaultBackground();
			FontsStateColors(nState, style, &foreground, &background);
			FontsPageDrawColorButton(*item, item->CtlID == 1148 ? foreground : background);
			return TRUE;
		}
		break;
	}
	case WM_INITDIALOG:
		ctx = reinterpret_cast<PageContext*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		if (ctx && IsSemanticPageNode(ctx->m_nNode)) {
			InitPageControls(*ctx, dlg);
		}
		return TRUE;

	case kMsgPageCommit:
		if (ctx && IsSemanticPageNode(ctx->m_nNode)) {
			CommitPageControls(*ctx, dlg);
		}
		return TRUE;

	case WM_COMMAND: {
		if (!ctx) {
			break;
		}
		const int id = LOWORD(wparam);
		const int code = HIWORD(wparam);
		if (ctx->m_pOwner
			&& ctx->m_pOwner->m_hDialog
			&& !ctx->m_pOwner->m_bCreatingPage
			&& (code == BN_CLICKED
			|| code == CBN_SELCHANGE
			|| code == CBN_EDITCHANGE
			|| code == LBN_SELCHANGE
			|| code == LBN_DBLCLK
			|| code == EN_CHANGE))
		{
			::SendMessageW(ctx->m_pOwner->m_hDialog, kMsgPageChanged, 0, 0);
		}

		if (ctx->m_nPage == kPageContextMenu && ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
			Settings& settings = *ctx->m_pOwner->m_pSettings;
			if (id == 1092 && HIWORD(wparam) == LBN_SELCHANGE) {
				RefreshContextMenuPageSelection(dlg, settings);
				return TRUE;
			}
			if (id == 1095 && HIWORD(wparam) == EN_CHANGE) {
				SaveContextMenuPageSelection(dlg, settings);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageNtfs || ctx->m_nPage == kPageRefs) {
			const bool bRefs = ctx->m_nPage == kPageRefs;
			const VolumePageIds vids = bRefs ? RefsPageIds() : NtfsPageIds();
			if (id == vids.m_nList && HIWORD(wparam) == LBN_SELCHANGE) {
				VolumeSelectionChanged(dlg, bRefs);
				return TRUE;
			}
			if (id == vids.m_nRemove) {
				RemoveVolumeRow(dlg, bRefs);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageFileLists) {
			if (id == 1207 && HIWORD(wparam) == LBN_SELCHANGE) {
				FileListSelectionChanged(dlg);
				return TRUE;
			}
			if (id == 1209) {
				RemoveFileListRow(dlg);
				return TRUE;
			}
			if (id == 1208) {
				AddFileListRow(dlg);
				return TRUE;
			}
			if (id == 1212) {
				ShowFileListEditor(dlg);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageGeneral) {
			if (id == IDC_GEN_RESTORE_DEFAULTS) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.check_for_updates_on_startup = false;
					st.run_as_admin = false;
					st.language = 0;
				}
				::CheckDlgButton(dlg, IDC_GEN_STORE_APPDATA, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_CHECK_UPDATES, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_START_WITH_WINDOWS, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_RUN_AS_ADMIN, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_SERVICE, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_CONTEXT_MENU, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_START_MENU, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_DESKTOP_SHORTCUT, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_QUICK_LAUNCH, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_URL_PROTOCOL, BST_UNCHECKED);
				::CheckDlgButton(dlg, IDC_GEN_EFU_ASSOC, BST_UNCHECKED);
				if (HWND combo = ::GetDlgItem(dlg, IDC_GEN_LANGUAGE)) {
					::SendMessageW(combo, CB_SETCURSEL, 0, 0);
				}
				return TRUE;
			}
			if (id == IDC_GEN_DOWNLOAD) {
				::ShellExecuteW(dlg, L"open", L"https://www.voidtools.com/downloads/", nullptr,
								nullptr, SW_SHOWNORMAL);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageIndexes) {

			if (id == 1188) {
				std::wstring folder;
				if (BrowseForFolder(dlg, L"Select database location", &folder) && !folder.empty()) {
					::SetDlgItemTextW(dlg, 1187, folder.c_str());
				}
				return TRUE;
			}
			if (id == 1191) {
				return TRUE;
			}
			if (id == 1190) {
				::CheckDlgButton(dlg, 1193, BST_CHECKED);
				::CheckDlgButton(dlg, 1194, BST_CHECKED);
				::CheckDlgButton(dlg, 1204, BST_UNCHECKED);
				::CheckDlgButton(dlg, 1196, BST_UNCHECKED);
				::CheckDlgButton(dlg, 1198, BST_CHECKED);
				::CheckDlgButton(dlg, 1200, BST_UNCHECKED);
				::CheckDlgButton(dlg, 1202, BST_UNCHECKED);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageHttp) {

			if (id == 1291) {
				UpdateHttpEnabledState(dlg);
				return TRUE;
			}
			if (id == 1298) {
				std::wstring folder;
				if (BrowseForFolder(dlg, L"Serve pages from folder", &folder) && !folder.empty()) {
					::SetDlgItemTextW(dlg, 1297, folder.c_str());
				}
				return TRUE;
			}
			if (id == 1295) {
				std::wstring path = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n =
						::GetDlgItemTextW(dlg, 1294, gdt_b, static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				if (BrowseForSaveFile(dlg, L"Log files (*.log)\0*.log\0All files (*.*)\0*.*\0",
									  &path))
				{
					SetDlgText(dlg, 1294, path);
				}
				return TRUE;
			}
			if (id == 1301) {
				std::wstring path = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n =
						::GetDlgItemTextW(dlg, 1300, gdt_b, static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				if (BrowseForFile(
						dlg, L"HTML files (*.html;*.htm)\0*.html;*.htm\0All files (*.*)\0*.*\0",
						&path))
				{
					SetDlgText(dlg, 1300, path);
				}
				return TRUE;
			}
			if (id == 1314) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.http_server_enabled = false;
					st.http_server_port = 80;
					st.http_server_username.clear();
					st.http_server_password.clear();
					st.http_server_home.clear();
					st.http_server_allow_file_download = false;
				}
				::CheckDlgButton(dlg, 1291, BST_UNCHECKED);
				::SetDlgItemInt(dlg, 1303, 80, FALSE);
				::SetDlgItemTextW(dlg, 1309, L"");
				::SetDlgItemTextW(dlg, 1311, L"");
				::SetDlgItemTextW(dlg, 1297, L"");
				::CheckDlgButton(dlg, 1293, BST_UNCHECKED);
				UpdateHttpEnabledState(dlg);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageUi) {
			if (id == 1070) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings defaults;
					defaults.ApplyDefaults();
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.run_in_background = defaults.run_in_background;
					st.show_tray_icon = defaults.show_tray_icon;
					st.single_click_tray = defaults.single_click_tray;
					st.allow_multiple_windows_from_tray =
						defaults.allow_multiple_windows_from_tray;
					st.allow_multiple_windows = defaults.allow_multiple_windows;
					st.search_as_you_type = defaults.search_as_you_type;
					st.select_search_on_mouse_click = defaults.select_search_on_mouse_click;
					st.focus_search_on_activate = defaults.focus_search_on_activate;
					st.full_row_select = defaults.full_row_select;
					InitPageControls(*ctx, dlg);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageHome) {
			if (id == 1118) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings defaults;
					defaults.ApplyDefaults();
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.home_match_case = defaults.home_match_case;
					st.home_match_whole_word = defaults.home_match_whole_word;
					st.home_match_path = defaults.home_match_path;
					st.home_match_diacritics = defaults.home_match_diacritics;
					st.home_regex = defaults.home_regex;
					st.home_custom = defaults.home_custom;
					st.home_filter = defaults.home_filter;
					st.home_sort = defaults.home_sort;
					st.sort_column = defaults.sort_column;
					st.sort_ascending = defaults.sort_ascending;
					st.home_view = defaults.home_view;
					st.view = defaults.view;
					st.view_mode = defaults.view_mode;
					st.thumbnail_size = defaults.thumbnail_size;
					st.home_index = defaults.home_index;
					st.index = defaults.index;
					st.index_link_type = defaults.index_link_type;
					st.index_file_list = defaults.index_file_list;
					st.index_etp_server = defaults.index_etp_server;
					st.filter = defaults.filter;
					InitPageControls(*ctx, dlg);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageSearch) {
			if (id == 1127) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings defaults;
					defaults.ApplyDefaults();
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.fast_ascii_search = defaults.fast_ascii_search;
					st.match_path_when_search_contains_path_separator =
						defaults.match_path_when_search_contains_path_separator;
					st.match_whole_filename_when_using_wildcards =
						defaults.match_whole_filename_when_using_wildcards;
					st.allow_literal_operators = defaults.allow_literal_operators;
					st.allow_round_bracket_parenthesis =
						defaults.allow_round_bracket_parenthesis;
					st.expand_environment_variables = defaults.expand_environment_variables;
					st.convert_forward_slash_to_backslash =
						defaults.convert_forward_slash_to_backslash;
					st.operator_precedence = defaults.operator_precedence;
					InitPageControls(*ctx, dlg);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageResults) {
			if (id == 1141) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings defaults;
					defaults.ApplyDefaults();
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.hide_results_when_search_is_empty =
						defaults.hide_results_when_search_is_empty;
					st.clear_selection_on_search = defaults.clear_selection_on_search;
					st.close_window_on_execute = defaults.close_window_on_execute;
					st.open_path_with_double_click = defaults.open_path_with_double_click;
					st.auto_scroll_view = defaults.auto_scroll_view;
					st.double_quote_copy_as_path = defaults.double_quote_copy_as_path;
					st.do_not_select_extension_when_renaming =
						defaults.do_not_select_extension_when_renaming;
					st.sort_date_descending_first = defaults.sort_date_descending_first;
					st.sort_size_descending_first = defaults.sort_size_descending_first;
					st.wrap_focus = defaults.wrap_focus;
					st.load_icon_priority = defaults.load_icon_priority;
					st.load_thumbnail_priority = defaults.load_thumbnail_priority;
					st.load_fileinfo_priority = defaults.load_fileinfo_priority;
					InitPageControls(*ctx, dlg);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageContextMenu) {
			if (id == 1099) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& settings = *ctx->m_pOwner->m_pSettings;
					const int nSel = ContextMenuPageSelectedIndex(dlg);
					if (nSel >= 0 && nSel < static_cast<int>(std::size(kContextMenuPageItems))) {
						const ContextMenuPageItem& item = kContextMenuPageItems[nSel];
						if (std::wstring* pCommand =
								ContextMenuPageCommandPtr(settings, item.m_nKind, item.m_nIndex))
						{
							pCommand->clear();
						}

						RefreshContextMenuPageSelection(dlg, settings);
					}
					::CheckDlgButton(dlg, 1096, BST_CHECKED);
					::CheckDlgButton(dlg, 1097, BST_UNCHECKED);
					::CheckDlgButton(dlg, 1098, BST_UNCHECKED);
					settings.context_menu_type = 0;
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageFonts) {
			if (!ctx->m_pOwner || !ctx->m_pOwner->m_pSettings) {
				return TRUE;
			}
			Settings& settings = *ctx->m_pOwner->m_pSettings;
			if (id == 1144 && HIWORD(wparam) == LBN_SELCHANGE) {
				const int nNew = FontsPageSelectedState(dlg);
				if (nNew != ctx->m_nFontsState) {
					FontsPageSaveState(dlg, *ctx, ctx->m_nFontsState);
					ctx->m_nFontsState = nNew;
					FontsPageShowState(dlg, *ctx, nNew);
				}
				return TRUE;
			}
			if ((id == 1142 || id == 1143) && HIWORD(wparam) == CBN_SELCHANGE) {
				FontsPageCommit(dlg, *ctx);
				FontsPageShowState(dlg, *ctx, ctx->m_nFontsState);
				return TRUE;
			}
			if (id == 1148 || id == 1151) {
				FontsPagePickColor(dlg, *ctx, id == 1148);
				return TRUE;
			}
			if (id >= 1146 && id <= 1154) {
				if (id == 1154) {
					::CheckDlgButton(dlg, 1152, BST_UNCHECKED);
					::CheckDlgButton(dlg, 1153, BST_CHECKED);
				}
				FontsPageSaveState(dlg, *ctx, ctx->m_nFontsState);
				FontsPageShowState(dlg, *ctx, ctx->m_nFontsState);
				return TRUE;
			}
			if (id == 1156) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& settings = *ctx->m_pOwner->m_pSettings;
					settings.font_point_size = 0;
					settings.font_face.clear();
					for (int i = 0; i < kItemStateCount; ++i) {
						settings.item_state[i] = ItemStateStyle{};
					}
					FillFontsPage(dlg, *ctx);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageView) {

			if (id == 1083) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings defaults;
					defaults.ApplyDefaults();
					Settings& settings = *ctx->m_pOwner->m_pSettings;
					settings.double_buffer = defaults.double_buffer;
					settings.alternate_row = defaults.alternate_row;
					settings.show_mouseover = defaults.show_mouseover;
					settings.show_highlighted_search_terms =
						defaults.show_highlighted_search_terms;
					settings.show_selected_item_in_statusbar =
						defaults.show_selected_item_in_statusbar;
					settings.show_number_of_results_with_selection =
						defaults.show_number_of_results_with_selection;
					settings.show_size_in_statusbar = defaults.show_size_in_statusbar;
					settings.update_display_after_scroll =
						defaults.update_display_after_scroll;
					settings.tooltips = defaults.tooltips;
					settings.size_format = defaults.size_format;
					settings.alpha_select = defaults.alpha_select;
					InitPageControls(*ctx, dlg);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageKeyboard) {
			Settings* pSettings = ctx->m_pOwner ? ctx->m_pOwner->m_pSettings : nullptr;
			auto current_command = [&]() -> int {
				HWND list = ::GetDlgItem(dlg, 1157);
				const int sel =
					list ? static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0)) : 0;
				if (list && sel >= 0) {
					return static_cast<int>(
						::SendMessageW(list, LB_GETITEMDATA, static_cast<WPARAM>(sel), 0));
				}
				return KeyboardCommandIds().empty() ? 0 : KeyboardCommandIds().front();
			};
			if (id == 1157 && HIWORD(wparam) == LBN_SELCHANGE) {
				const int nCommand = current_command();
				FillKeyboardShortcutListForCommand(dlg, 1159, pSettings, nCommand);
				return TRUE;
			}

			if (id == 1163) {

				const int keep_command = current_command();
				if (pSettings) {
					pSettings->command_keys.clear();
					for (int command_id : KeyboardCommandIds()) {
						pSettings->command_keys[command_id] =
							KeyboardCommandDefaultKeys(command_id);
					}
				}
				FillKeyboardCommandList(dlg, 1157);
				if (HWND cmd_list = ::GetDlgItem(dlg, 1157)) {
					const int count = static_cast<int>(::SendMessageW(cmd_list, LB_GETCOUNT, 0, 0));
					for (int i = 0; i < count; ++i) {
						if (static_cast<int>(::SendMessageW(cmd_list, LB_GETITEMDATA,
															static_cast<WPARAM>(i), 0)) ==
							keep_command)
						{
							::SendMessageW(cmd_list, LB_SETCURSEL, static_cast<WPARAM>(i), 0);
							break;
						}
					}
				}
				FillKeyboardShortcutListForCommand(dlg, 1159, pSettings, keep_command);
				return TRUE;
			}
			if (id == 1160 || id == 1161 || id == 1162) {
				if (!pSettings) {
					return TRUE;
				}
				HWND list = ::GetDlgItem(dlg, 1159);
				if (!list) {
					return TRUE;
				}
				const int nCommand = current_command();
				std::vector<int> values = SplitCommandKeyValues(
					pSettings->command_keys.count(nCommand) ? pSettings->command_keys[nCommand]
															: L"");
				const int sel = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
				if (id == 1160) {
					int captured = 0;
					if (CaptureShortcut(dlg, pSettings, false, &captured)) {
						values.push_back(captured);
					}
				} else if (id == 1161) {
					if (sel >= 0 && sel < static_cast<int>(values.size())) {
						int captured = values[static_cast<size_t>(sel)];
						if (CaptureShortcut(dlg, pSettings, true, &captured)) {
							values[static_cast<size_t>(sel)] = captured;
						}
					}
				} else {
					if (sel >= 0 && sel < static_cast<int>(values.size())) {
						values.erase(values.begin() + sel);
					}
				}

				pSettings->command_keys[nCommand] = JoinCommandKeyValues(values);
				FillKeyboardShortcutListForCommand(dlg, 1159, pSettings, nCommand);

				int target = 0;
				if (!values.empty()) {
					if (id == 1160) {
						target = static_cast<int>(values.size()) - 1;
					} else if (id == 1161) {
						target = sel;
					} else {
						target = sel > 0 ? sel - 1 : 0;
					}
				}
				HWND shortcut_list = ::GetDlgItem(dlg, 1159);
				if (shortcut_list) {
					const int count =
						static_cast<int>(::SendMessageW(shortcut_list, LB_GETCOUNT, 0, 0));
					if (target >= count) {
						target = count - 1;
					}
					::SendMessageW(shortcut_list, LB_SETCURSEL,
								   static_cast<WPARAM>(target > 0 ? target : 0), 0);
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageNtfs || ctx->m_nPage == kPageRefs) {

			const int list_id = ctx->m_nPage == kPageNtfs ? 1234 : 1254;
			const int button_id = ctx->m_nPage == kPageNtfs ? 1233 : 1253;
			const int remove_id = ctx->m_nPage == kPageNtfs ? 1235 : 1255;
			if (id == list_id && HIWORD(wparam) == LBN_SELCHANGE) {
				UpdateVolumeSettingsButton(dlg, list_id, button_id);
				return TRUE;
			}
			if (id == remove_id) {
				HWND list = ::GetDlgItem(dlg, list_id);
				if (list) {
					const int selected = static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0));
					if (selected >= 0) {
						::SendMessageW(list, LB_DELETESTRING, static_cast<WPARAM>(selected), 0);
					}
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageFileLists) {

			if (id == 1212) {
				ShowFileListEditor(dlg);
				return TRUE;
			}
			if (id == 1208 || id == 1209 || id == 1210 || id == 1211) {
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageHistory) {

			if (id == 1172) {
				const BOOL enabled = ::IsDlgButtonChecked(dlg, 1172) == BST_CHECKED;
				static const int kHistoryDependent[] = {1174, 1173, 1175, 1177, 1179, 1178};
				for (int dep : kHistoryDependent) {
					if (HWND control = ::GetDlgItem(dlg, dep)) {
						::EnableWindow(control, enabled);
					}
				}
				return TRUE;
			}
			if (id == 1176) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					ctx->m_pOwner->m_pSettings->search_history.clear();
				}
				return TRUE;
			}
			if (id == 1181 || id == 1182) {
				UpdateHistoryPageEnables(dlg);
				return TRUE;
			}
			if (id == 1185) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.run_history.clear();
					st.run_history_dirty = true;
				}
				return TRUE;
			}
			if (id == 1186) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.search_history_add = false;
					st.search_history_always_suggest = false;
					st.run_history_enabled = true;
					st.run_history_keep_forever = true;
					st.run_history_days_to_keep = 90;
				}
				::CheckDlgButton(dlg, 1172, BST_UNCHECKED);
				::CheckDlgButton(dlg, 1177, BST_UNCHECKED);
				::CheckDlgButton(dlg, 1181, BST_CHECKED);
				::CheckDlgButton(dlg, 1182, BST_UNCHECKED);
				::SetDlgItemInt(dlg, 1183, 90, FALSE);
				UpdateHistoryPageEnables(dlg);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageFolders) {

			if (id == 1214) {
				std::wstring folder;
				if (BrowseForFolder(dlg, L"Select folder to add to the file list.", &folder)
					&& !folder.empty())
				{
					::SendDlgItemMessageW(dlg, 1213, LB_ADDSTRING, 0,
										  reinterpret_cast<LPARAM>(folder.c_str()));
				}
				return TRUE;
			}
			if (id == 1217) {
				int index;
				index = -1;
				{
					HWND sel_list = ::GetDlgItem(dlg, 1213);
					if (sel_list) {
						index = static_cast<int>(::SendMessageW(sel_list, LB_GETCURSEL, 0, 0));
					}
				}
				if (index >= 0) {
					::SendDlgItemMessageW(dlg, 1213, LB_DELETESTRING, static_cast<WPARAM>(index),
										  0);
				}
				return TRUE;
			}
			if (id == 1215 || id == 1216) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageExclude) {

			if (id == 1047) {
				std::wstring folder;
				if (BrowseForFolder(dlg, L"Browse for a folder to add to the exclude folder list.",
									&folder)
					&& !folder.empty())
				{
					::SendDlgItemMessageW(dlg, 1042, LB_ADDSTRING, 0,
										  reinterpret_cast<LPARAM>(folder.c_str()));
				}
				return TRUE;
			}
			if (id == 1048) {
				std::wstring pattern;
				if (ShowInputBox(dlg, L"Add Filter", L"Filter:", &pattern) && !pattern.empty()) {
					std::wstring current = ([&] {
						wchar_t gdt_b[2048] = {};
						const int gdt_n =
							::GetDlgItemTextW(dlg, 1046, gdt_b, static_cast<int>(std::size(gdt_b)));
						return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
					}());
					if (!current.empty()) {
						current += L';';
					}
					current += pattern;
					SetDlgText(dlg, 1046, current);
				}
				return TRUE;
			}
			if (id == 1049 || id == 1050) {
				if (id == 1050) {
					int index;
					index = -1;
					{
						HWND sel_list = ::GetDlgItem(dlg, 1042);
						if (sel_list) {
							index = static_cast<int>(::SendMessageW(sel_list, LB_GETCURSEL, 0, 0));
						}
					}
					if (index >= 0) {
						::SendDlgItemMessageW(dlg, 1042, LB_DELETESTRING,
											  static_cast<WPARAM>(index), 0);
					}
				}
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageEtp) {

			if (id == 1273) {
				const BOOL enabled = ::IsDlgButtonChecked(dlg, 1273) == BST_CHECKED;
				static const int kEtpDependent[] = {1275, 1274, 1279, 1278, 1281, 1280, 1283, 1282,
													1276, 1287, 1284, 1285, 1286, 1288, 1289, 1277};
				for (int dep : kEtpDependent) {
					if (HWND control = ::GetDlgItem(dlg, dep)) {
						::EnableWindow(control, enabled);
					}
				}
				return TRUE;
			}
			if (id == 1285) {
				std::wstring path = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n =
						::GetDlgItemTextW(dlg, 1284, gdt_b, static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				if (BrowseForSaveFile(dlg, L"Log files (*.log)\0*.log\0All files (*.*)\0*.*\0",
									  &path))
				{
					SetDlgText(dlg, 1284, path);
				}
				return TRUE;
			}
			if (id == 1290) {
				if (ctx->m_pOwner && ctx->m_pOwner->m_pSettings) {
					Settings& st = *ctx->m_pOwner->m_pSettings;
					st.etp_server_enabled = false;
					st.etp_server_port = 21;
					st.etp_server_username.clear();
					st.etp_server_password.clear();
					st.etp_server_allow_file_download = false;
				}
				::CheckDlgButton(dlg, 1273, BST_UNCHECKED);
				::SetDlgItemInt(dlg, 1279, 21, FALSE);
				::SetDlgItemTextW(dlg, 1281, L"");
				::SetDlgItemTextW(dlg, 1283, L"");
				::CheckDlgButton(dlg, 1277, BST_UNCHECKED);
				return TRUE;
			}
		}
		if (ctx->m_nPage == kPageKeyboard && id == IDC_KEYS_RESET) {
			{
				HWND flb_list = ::GetDlgItem(dlg, IDC_KEYS_LIST);
				if (flb_list) {
					::SendMessageW(flb_list, LB_RESETCONTENT, 0, 0);
					for (const auto& flb_item : kKeyboardSkeleton) {
						::SendMessageW(flb_list, LB_ADDSTRING, 0,
									   reinterpret_cast<LPARAM>(flb_item.c_str()));
					}
				}
			}
			return TRUE;
		}
		break;
	}
	default:
		break;
	}
	return FALSE;
}

void LayoutOptionsShellPx(HWND dlg)
{
	if (!dlg) {
		return;
	}
	const int dpi = ThemeGetDpi(dlg);

	RECT wrect{};
	::GetWindowRect(dlg, &wrect);
	RECT crect{};
	::GetClientRect(dlg, &crect);
	const int nc_w = (wrect.right - wrect.left) - crect.right;
	const int nc_h = (wrect.bottom - wrect.top) - crect.bottom;
	::SetWindowPos(dlg, nullptr, 0, 0, OptionsPx120(589, dpi) + nc_w, OptionsPx120(540, dpi) + nc_h,
				   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	auto place = [dlg, dpi](int id, int x, int y, int cx, int cy) {
		if (HWND ctrl = ::GetDlgItem(dlg, id)) {
			::SetWindowPos(ctrl, HWND_TOP, OptionsPx120(x, dpi), OptionsPx120(y, dpi),
						   OptionsPx120(cx, dpi), OptionsPx120(cy, dpi), SWP_NOACTIVATE);
		}
	};
	place(IDC_OPT_TREE, 0, 0, 152, 502);
	place(IDC_OPT_TAB, 160, 0, 425, 502);
	place(IDOK, 290, 510, 93, 28);
	place(IDCANCEL, 390, 510, 93, 28);
	place(IDC_OPT_APPLY, 491, 510, 93, 28);
	if (HWND owner = ::GetWindow(dlg, GW_OWNER)) {
		RECT orc{};
		::GetWindowRect(owner, &orc);
		RECT drc{};
		::GetWindowRect(dlg, &drc);
		const int x = orc.left + ((orc.right - orc.left) - (drc.right - drc.left)) / 2;
		const int y = orc.top + ((orc.bottom - orc.top) - (drc.bottom - drc.top)) / 2;
		::SetWindowPos(dlg, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void CommitOptionsPage(OptionsContext& ctx)
{
	if (HWND page = ctx.m_hPages[ctx.m_nCurrentNode]) {
		::SendMessageW(page, kMsgPageCommit, 0, 0);
	}
}

bool SaveOptionsSettings(OptionsContext& ctx)
{
	Settings& settings = *ctx.m_pSettings;
	settings.last_options_page = ctx.m_nCurrentNode;
	const std::wstring save_path =
		ctx.m_wstrIniPath.empty() ? Settings::DefaultIniPath() : ctx.m_wstrIniPath;
	settings.Save(save_path);
	ctx.m_Applied = settings;
	ctx.m_bHasApplied = true;
	return EffectiveLanguageId(settings.language) != ctx.m_nLanguageAtOpen;
}

void RevertOptionsSettings(OptionsContext& ctx)
{
	if (!ctx.m_pSettings) {
		return;
	}
	if (ctx.m_bHasApplied) {
		*ctx.m_pSettings = ctx.m_Applied;
	} else if (ctx.m_bHasSnapshot) {
		*ctx.m_pSettings = ctx.m_Snapshot;
	}
}

INT_PTR CALLBACK OptionsProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	OptionsContext* ctx = reinterpret_cast<OptionsContext*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_SHOWWINDOW:
		if (!wparam) {
			return TRUE;
		}
		::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
		::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		return TRUE;
	case WM_INITDIALOG: {
		ctx = reinterpret_cast<OptionsContext*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		if (!ctx) {
			return FALSE;
		}
		ctx->m_hDialog = dlg;
		if (ctx->m_pSettings) {
			ctx->m_Snapshot = *ctx->m_pSettings;
			ctx->m_bHasSnapshot = true;
			ctx->m_Applied = *ctx->m_pSettings;
			ctx->m_bHasApplied = true;
		}
		if (HWND apply_btn = ::GetDlgItem(dlg, IDC_OPT_APPLY)) {
			::EnableWindow(apply_btn, FALSE);
		}

		LayoutOptionsShellPx(dlg);
		ctx->m_hTree = ::GetDlgItem(dlg, IDC_OPT_TREE);
		ctx->m_hTab = ::GetDlgItem(dlg, IDC_OPT_TAB);
		if (ctx->m_hTab) {
			::ShowWindow(ctx->m_hTab, SW_SHOW);
		}
		if (!ctx->m_hTree || !ctx->m_hTab) {
			return FALSE;
		}
		PopulateOptionsTree(ctx->m_hTree);

		const int initial_node = std::clamp(ctx->m_nInitial, 0, kOptionsNodeCount - 1);
		UpdateOptionsTab(ctx->m_hTab, initial_node);
		CreateOptionsPage(*ctx, initial_node);
		SelectOptionsTreeNode(ctx->m_hTree, initial_node);
		FocusFirstPageControl(*ctx);
		return TRUE;
	}

	case kMsgPageChanged:
		if (!ctx) {
			return TRUE;
		}
		if (HWND apply_btn = ::GetDlgItem(dlg, IDC_OPT_APPLY)) {
			::EnableWindow(apply_btn, TRUE);
		}
		return TRUE;

	case WM_NOTIFY: {
		auto* header = reinterpret_cast<NMHDR*>(lparam);
		if (!ctx || !header) {
			break;
		}
		if (header->idFrom != IDC_OPT_TREE || header->code != TVN_SELCHANGEDW) {
			break;
		}
		auto* change = reinterpret_cast<NMTREEVIEWW*>(lparam);
		const int node = static_cast<int>(change->itemNew.lParam);
		UpdateOptionsTab(ctx->m_hTab, node);
		CreateOptionsPage(*ctx, node);
		return TRUE;
	}

	case WM_SIZE:
		if (!ctx) {
			return TRUE;
		}
		if (HWND page = ctx->m_hPages[ctx->m_nCurrentNode]) {
			const int dpi = ThemeGetDpi(dlg);
			const PageMeta& meta = kNodePageMeta[ctx->m_nCurrentNode];
			::SetWindowPos(page, HWND_TOP, OptionsPx120(meta.m_nX, dpi),
						   OptionsPx120(meta.m_nY, dpi),
						   std::max(1, OptionsPx120(meta.m_nCx, dpi)),
						   std::max(1, OptionsPx120(meta.m_nCy, dpi)), SWP_NOACTIVATE);
		}
		return TRUE;

	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		if (id == IDOK) {
			if (ctx) {
				CommitOptionsPage(*ctx);
				if (ctx->m_pSettings && SaveOptionsSettings(*ctx)) {
					g_OptionsLanguageRestart = true;
				}
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			if (ctx) {
				RevertOptionsSettings(*ctx);
			}
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		if (id == IDC_OPT_APPLY) {
			if (!ctx) {
				return TRUE;
			}
			CommitOptionsPage(*ctx);
			if (ctx->m_pSettings && SaveOptionsSettings(*ctx)) {
				g_OptionsLanguageRestart = true;
				::EndDialog(dlg, IDOK);
				return TRUE;
			}
			if (ctx->m_pApplyLive) {
				ctx->m_pApplyLive();
			}
			if (HWND apply_btn = ::GetDlgItem(dlg, IDC_OPT_APPLY)) {
				::EnableWindow(apply_btn, FALSE);
			}
			return TRUE;
		}
		if (id == IDC_GEN_DOWNLOAD) {
			::ShellExecuteW(dlg, L"open", L"https://www.voidtools.com/", nullptr, nullptr,
							SW_SHOWNORMAL);
			return TRUE;
		}
		if (id == IDC_GEN_RESTORE_DEFAULTS) {
			if (!ctx || !ctx->m_pSettings) {
				return TRUE;
			}
			ctx->m_pSettings->ApplyDefaults();
			ctx->m_pSettings->Sanitize();
			if (HWND page = ctx->m_hPages[ctx->m_nCurrentNode]) {
				::DestroyWindow(page);
				ctx->m_hPages[ctx->m_nCurrentNode] = nullptr;
			}
			CreateOptionsPage(*ctx, ctx->m_nCurrentNode);
			return TRUE;
		}
		break;
	}

	case WM_CLOSE:
		if (ctx) {
			RevertOptionsSettings(*ctx);
		}
		::EndDialog(dlg, IDCANCEL);
		return TRUE;

	default:
		break;
	}
	return FALSE;
}

namespace {
constexpr int kAboutClientW96 = 368;
constexpr int kAboutClientH96 = 290;
constexpr int kAboutBannerH96 = 89;
constexpr int kAboutBannerBmpW = 378;
constexpr int kAboutBannerBmpH = 89;
constexpr int kAboutPageBottom96 = 252;
constexpr int kAboutCreditsAreaH96 = 163;
constexpr int kAboutButtonY96 = 265;
constexpr int kAboutMiddleRight96 = 355;
constexpr int kAboutOkRight96 = 366;
constexpr int kAboutButtonH96 = 23;
constexpr int kAboutEditX96 = 60;
constexpr int kAboutEditW96 = 306;
constexpr int kAboutEditH96 = 21;
constexpr int kAboutBtnMinW96 = 51;
constexpr int kAboutBtnPad96 = 24;
constexpr int kAboutScrollMax = 3500;
constexpr int kAboutScrollTickMs = 10;
constexpr UINT_PTR kAboutTimerId = 0x4A7;
constexpr wchar_t kAboutLinkClass[] = L"EVERYTHING_LINK";
constexpr wchar_t kAboutDtFont[] = L"MS Shell Dlg 2";
constexpr WORD kAboutFontPt = 8;
constexpr wchar_t kAboutTextApp[] = L"Everything";
constexpr wchar_t kAboutTextCopyright[] = L"Copyright © 2026 voidtools";
constexpr wchar_t kAboutTextEmail[] = L"david.carpenter@voidtools.com";
constexpr wchar_t kAboutTextWebsite[] = L"https://www.voidtools.com/";
constexpr int kIdAboutLicence = 10007;
constexpr int kIdAboutCredits = 10001;
constexpr int kIdAboutEmail = 10005;
constexpr int kIdAboutWebsite = 10006;
constexpr int kIdLicenceEdit = 1100;

struct AboutState {
	int m_nPage = 0;
	int m_nScroll = 0;
	int m_nAlpha = 255;
	int m_nDelay = 0;
	int m_nPhase = 1;
	ULONGLONG m_ullLastTick = 0;
	UINT m_nDpi = 96;
	HWND m_hWnd = nullptr;
	HBITMAP m_hLogo = nullptr;
	HFONT m_hFont = nullptr;
	HFONT m_hLinkFont = nullptr;
	HFONT m_hBoldFont = nullptr;
	HWND m_hEdits[3] = {};
	HWND m_hLinks[2] = {};
	HWND m_hLicenceButton = nullptr;
	HWND m_hMiddleButton = nullptr;
	HWND m_hOkButton = nullptr;
	int m_nBtnW96 = kAboutBtnMinW96;
	int m_nMidW96 = 0;
	std::vector<std::wstring> m_vecLines;
};

int AboutScale(int dpi, int value)
{
	return value * static_cast<int>(dpi) / 96;
}
}

const wchar_t kLicenceText[] =
	L"\r\n"
	L"Everything\r\n"
	L"\r\n"
	L"\tCopyright (c) 2026 voidtools\r\n"
	L"\t\r\n"
	L"\tPermission is hereby granted, free of charge, to any person obtaining a copy of\r\n"
	L"\tthis software and associated documentation files (the \"Software\"), to deal in \r\n"
	L"\tthe Software without restriction, including without limitation the rights to \r\n"
	L"\tuse, copy, modify, merge, publish, distribute, sublicense, and/or sell copies\r\n"
	L"\tof the Software, and to permit persons to whom the Software is furnished to do\r\n"
	L"\tso, subject to the following conditions:\r\n"
	L"\t\r\n"
	L"\tThe above copyright notice and this permission notice shall be included in all\r\n"
	L"\tcopies or substantial portions of the Software.\r\n"
	L"\t\r\n"
	L"\tTHE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR \r\n"
	L"\tIMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, \r\n"
	L"\tFITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE \r\n"
	L"\tAUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER \r\n"
	L"\tLIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, \r\n"
	L"\tOUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE \r\n"
	L"\tSOFTWARE.\r\n"
	L"\r\n"
	L"Perl-Compatible Regular Expressions\r\n"
	L"\r\n"
	L"\tCopyright (c) 1997-2012 University of Cambridge\r\n"
	L"\t\r\n"
	L"\tRedistribution and use in source and binary forms, with or without\r\n"
	L"\tmodification, are permitted provided that the following conditions are met:\r\n"
	L"\t\r\n"
	L"\t* Redistributions of source code must retain the above copyright notice,\r\n"
	L"\t  this list of conditions and the following disclaimer.\r\n"
	L"\t\r\n"
	L"\t* Redistributions in binary form must reproduce the above copyright\r\n"
	L"\t  notice, this list of conditions and the following disclaimer in the\r\n"
	L"\t  documentation and/or other materials provided with the distribution.\r\n"
	L"\t\r\n"
	L"\t* Neither the name of the University of Cambridge nor the names of its\r\n"
	L"\t  contributors may be used to endorse or promote products derived from\r\n"
	L"\t  this software without specific prior written permission.\r\n"
	L"\t\r\n"
	L"\tTHIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS \"AS IS\"\r\n"
	L"\tAND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE\r\n"
	L"\tIMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE\r\n"
	L"\tARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE\r\n"
	L"\tLIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR\r\n"
	L"\tCONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF\r\n"
	L"\tSUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS\r\n"
	L"\tINTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN\r\n"
	L"\tCONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)\r\n"
	L"\tARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE\r\n"
	L"\tPOSSIBILITY OF SUCH DAMAGE.\r\n"
	L"";

const wchar_t kCreditsText[] =
	L"!Created by\nDavid Carpenter\n\n!Contributors\nPiotr J. Balwierz\nMichael Banz\n"
	L"Zsolt Péter Basák (Shiki)\nSacher Collado Benitez (ScB)\nEric Binet\nPoul Bundgaard\nMateus Scherer Cardoso\nColok and Pierre le Lidgeu\n"
	L"Cynikal\ndaspud\nLê Sỹ Đạt\nde4dcod3\nDinoTechno\ndis1\n"
	L"Downzen\nalyzeedus dwadeh\nÅke Engelbrektson\nIrshat Ghalip\nshai horn\njeiea\n"
	L"jekovcar\nReza Jelodar\nJikoo\njvh\nSazan Kërçuku\nKoray KIRCAOGLU\n"
	L"Thomas Knoop\nNedim Laletovic\nOlav Mägi\nmiyano\nAlexandru Bogdan Munteanu\nSamuel Murray\n"
	L"nagan\nOdyssey\nozzii\nStefano Piccardi\nMarko Puskaric\nrexx\n"
	L"Jadran Rudec\nSam\nJulian Seward\nDenis Sjostrom\nHenry Spencer\nStamimail\n"
	L"Zoltán Szabó (Bird)\nTekLord\ntherube\nTom\nUniversity of Cambridge\n01 Vlatce\n"
	L"WanderMax\nGT Wang\nJeroen Westera\nSepp Winkler\nxbeta\nDmitry Yerokhin\n"
	L"Carl Yuan\nZubair Ibn Zamir\nZbigniew Zienko\nஅனிஷ் பிரபு தி.(Anish Prabu T.), Ashwin and Aarthi\nนิติกร คำภักดี\n\n"
	L"\n\n\n\nThanks for using Everything!";

HFONT CreateAboutFont(HFONT base, bool bold, bool underline)
{
	LOGFONTW info{};
	if (!base || !::GetObjectW(base, sizeof(info), &info)) {
		return nullptr;
	}
	if (bold) {
		info.lfWeight = FW_BOLD;
	}
	if (underline) {
		info.lfUnderline = TRUE;
	}
	return ::CreateFontIndirectW(&info);
}

AboutState* AboutStateOf(HWND dialog)
{
	return reinterpret_cast<AboutState*>(::GetWindowLongPtrW(dialog, DWLP_USER));
}

namespace {
HFONT AboutDialogFont(HWND dialog)
{
	HFONT font = reinterpret_cast<HFONT>(::SendMessageW(dialog, WM_GETFONT, 0, 0));
	return font ? font : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
}

int AboutTextWidth96(HDC dc, int dpi, const wchar_t* text)
{
	SIZE extent{};
	if (!::GetTextExtentPoint32W(dc, text, ::lstrlenW(text), &extent)) {
		return 0;
	}
	return extent.cx * 96 / dpi;
}

void AboutFill(HDC dc, int left, int top, int right, int bottom, COLORREF color)
{
	RECT rc{left, top, right, bottom};
	HBRUSH brush = ::CreateSolidBrush(color);
	::FillRect(dc, &rc, brush);
	::DeleteObject(brush);
}

void AboutFadeRow(BYTE* row, int width, int alpha)
{
	if (alpha >= 255) {
		return;
	}
	if (alpha < 0) {
		alpha = 0;
	}
	for (int x = 0; x < width; ++x) {
		BYTE* px = row + static_cast<size_t>(x) * 4;
		px[0] = static_cast<BYTE>(255 - (255 - px[0]) * alpha / 255);
		px[1] = static_cast<BYTE>(255 - (255 - px[1]) * alpha / 255);
		px[2] = static_cast<BYTE>(255 - (255 - px[2]) * alpha / 255);
	}
}

void AboutPaintCredits(HDC dc, AboutState* state, int width, int height)
{
	BITMAPINFO bmi{};
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = width;
	bmi.bmiHeader.biHeight = -height;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP dib = ::CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!dib) {
		return;
	}
	HDC mem = ::CreateCompatibleDC(dc);
	HGDIOBJ old_bitmap = ::SelectObject(mem, dib);
	AboutFill(mem, 0, 0, width, height, RGB(255, 255, 255));
	HFONT normal = state->m_hFont ? state->m_hFont : AboutDialogFont(state->m_hWnd);
	HFONT bold = state->m_hBoldFont ? state->m_hBoldFont : normal;

	int line_h = 0;
	{
		HGDIOBJ old_font = ::SelectObject(mem, bold);
		SIZE extent{};
		if (::GetTextExtentPoint32W(mem, L"Ag", 2, &extent)) {
			line_h = extent.cy;
		}
		if (line_h <= 0) {
			TEXTMETRICW tm{};
			if (::GetTextMetricsW(mem, &tm)) {
				line_h = tm.tmHeight;
			}
		}
		::SelectObject(mem, old_font);
	}
	if (line_h <= 0) {
		line_h = 12;
	}
	const int step = line_h + 2;
	const int newlines =
		state->m_vecLines.empty() ? 0 : static_cast<int>(state->m_vecLines.size()) - 1;
	const int total = height / 2 + step / 2 + newlines * step;
	int y = height -
			static_cast<int>(static_cast<long long>(total) * state->m_nScroll / kAboutScrollMax);
	for (const std::wstring& raw : state->m_vecLines) {
		if (y + step >= 0 && y < height) {
			const bool heading = !raw.empty() && raw.front() == static_cast<wchar_t>(0x21);
			const std::wstring text = heading ? raw.substr(1) : raw;
			if (!text.empty()) {
				HGDIOBJ old_font = ::SelectObject(mem, heading ? bold : normal);
				::SetBkMode(mem, TRANSPARENT);
				::SetTextColor(mem, RGB(0, 0, 0));
				SIZE extent{};
				::GetTextExtentPoint32W(mem, text.c_str(), static_cast<int>(text.size()), &extent);
				const int x = (width - extent.cx) / 2;
				::TextOutW(mem, x, y, text.c_str(), static_cast<int>(text.size()));
				::SelectObject(mem, old_font);
			}
		}
		y += step;
	}
	const int band = height / 8;
	if (bits && band > 0) {
		BYTE* base = static_cast<BYTE*>(bits);
		const int stride = width * 4;
		for (int i = 0; i < band; ++i) {
			AboutFadeRow(base + static_cast<size_t>(i) * stride, width, i * 255 / band);
			AboutFadeRow(base + static_cast<size_t>(height - 1 - i) * stride, width,
						 i * 255 / band);
		}
		if (state->m_nAlpha != 255) {
			for (int row = 0; row < height; ++row) {
				AboutFadeRow(base + static_cast<size_t>(row) * stride, width, state->m_nAlpha);
			}
		}
	}
	::GdiFlush();
	::BitBlt(dc, 0, AboutScale(static_cast<int>(state->m_nDpi), kAboutBannerH96), width, height,
			 mem, 0, 0, SRCCOPY);
	::SelectObject(mem, old_bitmap);
	::DeleteObject(dib);
	::DeleteDC(mem);
}

void AboutPaint(HWND dialog, AboutState* state)
{
	PAINTSTRUCT ps{};
	HDC dc = ::BeginPaint(dialog, &ps);
	RECT client{};
	::GetClientRect(dialog, &client);
	const int dpi = state ? static_cast<int>(state->m_nDpi) : 96;
	const int width = AboutScale(dpi, kAboutClientW96);
	const int banner_h = AboutScale(dpi, kAboutBannerH96);
	const int page_bottom = AboutScale(dpi, kAboutPageBottom96);
	AboutFill(dc, 0, 0, width, banner_h, RGB(0, 0, 0));
	if (state && state->m_hLogo) {
		HDC mem = ::CreateCompatibleDC(dc);
		HGDIOBJ old_bitmap = ::SelectObject(mem, state->m_hLogo);

		::StretchBlt(dc, 0, 0, width, banner_h, mem, 0, 0, kAboutBannerBmpW, kAboutBannerBmpH,
					 SRCCOPY);
		::SelectObject(mem, old_bitmap);
		::DeleteDC(mem);
	}
	if (state && state->m_nPage == 1) {
		AboutPaintCredits(dc, state, width, AboutScale(dpi, kAboutCreditsAreaH96));
	} else {
		AboutFill(dc, 0, banner_h, width, page_bottom, RGB(255, 255, 255));
	}
	AboutFill(dc, 0, page_bottom, width, client.bottom, ::GetSysColor(COLOR_3DFACE));
	::EndPaint(dialog, &ps);
}

void AboutAnimStep(HWND dialog, AboutState* state)
{
	if (!state || state->m_nPage != 1) {
		return;
	}
	const ULONGLONG now = ::GetTickCount64();
	if (state->m_ullLastTick == 0) {
		state->m_ullLastTick = now;
	}
	long long elapsed = static_cast<long long>(now - state->m_ullLastTick);
	if (elapsed < kAboutScrollTickMs) {
		return;
	}
	int steps = static_cast<int>(elapsed / kAboutScrollTickMs);
	if (steps > 256) {
		steps = 256;
	}
	state->m_ullLastTick += static_cast<ULONGLONG>(steps) * kAboutScrollTickMs;
	while (steps-- > 0) {
		if (state->m_nDelay > 0) {
			--state->m_nDelay;
			continue;
		}
		if (state->m_nPhase == 1) {
			if (++state->m_nScroll >= kAboutScrollMax) {
				state->m_nScroll = kAboutScrollMax;
				state->m_nPhase = 2;
				state->m_nDelay = 128;
			}
		} else {
			state->m_nAlpha -= 3;
			if (state->m_nAlpha <= 0) {
				state->m_nAlpha = 255;
				state->m_nPhase = 1;
				state->m_nScroll = 0;
				state->m_nDelay = 128;
			}
		}
	}
	const int dpi = static_cast<int>(state->m_nDpi);
	RECT rc{0, AboutScale(dpi, kAboutBannerH96), AboutScale(dpi, kAboutClientW96),
			AboutScale(dpi, kAboutPageBottom96)};
	::InvalidateRect(dialog, &rc, FALSE);
}

LRESULT CALLBACK AboutLinkProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_PAINT: {
		PAINTSTRUCT ps{};
		HDC dc = ::BeginPaint(hwnd, &ps);
		RECT rc{};
		::GetClientRect(hwnd, &rc);
		AboutFill(dc, rc.left, rc.top, rc.right, rc.bottom, RGB(255, 255, 255));
		AboutState* state = AboutStateOf(::GetParent(hwnd));
		HFONT font =
			state && state->m_hLinkFont ? state->m_hLinkFont : AboutDialogFont(::GetParent(hwnd));
		HGDIOBJ old_font = ::SelectObject(dc, font);
		::SetBkMode(dc, TRANSPARENT);
		::SetTextColor(dc, RGB(0, 0, 255));
		const int length = ::GetWindowTextLengthW(hwnd);
		std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, static_cast<wchar_t>(0));
		::GetWindowTextW(hwnd, buffer.data(), length + 1);

		SIZE extent{};
		::GetTextExtentPoint32W(dc, buffer.data(), length, &extent);
		const int text_y = rc.top + ((rc.bottom - rc.top) - extent.cy) / 2 - 4;
		::TextOutW(dc, rc.left + 1, text_y, buffer.data(), length);
		::SelectObject(dc, old_font);
		::EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_SETCURSOR:
		::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
		return TRUE;
	case WM_LBUTTONDOWN:
		::SetFocus(hwnd);
		::SetCapture(hwnd);
		return 0;
	case WM_LBUTTONUP: {
		RECT rc{};
		::GetClientRect(hwnd, &rc);
		POINT pt{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
		const bool captured = ::GetCapture() == hwnd;
		if (captured) {
			::ReleaseCapture();
		}
		if (captured && ::PtInRect(&rc, pt)) {
			::SendMessageW(::GetParent(hwnd), WM_COMMAND, static_cast<WPARAM>(::GetDlgCtrlID(hwnd)),
						   reinterpret_cast<LPARAM>(hwnd));
		}
		return 0;
	}
	case WM_KEYDOWN:
		if (wparam == VK_SPACE) {
			::SendMessageW(::GetParent(hwnd), WM_COMMAND, static_cast<WPARAM>(::GetDlgCtrlID(hwnd)),
						   reinterpret_cast<LPARAM>(hwnd));
			return 0;
		}
		break;
	case WM_GETDLGCODE:
		return DLGC_WANTCHARS;
	default:
		break;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

void EnsureAboutLinkClass()
{
	static bool registered = false;
	if (registered) {
		return;
	}
	WNDCLASSEXW wc{};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = AboutLinkProc;
	wc.hInstance = ::GetModuleHandleW(nullptr);
	wc.hCursor = ::LoadCursorW(nullptr, IDC_HAND);
	wc.hbrBackground = static_cast<HBRUSH>(::GetStockObject(WHITE_BRUSH));
	wc.lpszClassName = kAboutLinkClass;
	if (::RegisterClassExW(&wc)) {
		registered = true;
	}
}

void AboutSizeDialog(HWND dialog, AboutState* state)
{
	if (!state) {
		return;
	}
	const UINT dpi = state->m_nDpi;
	RECT rc{0, 0, AboutScale(static_cast<int>(dpi), kAboutClientW96),
			AboutScale(static_cast<int>(dpi), kAboutClientH96)};
	const LONG style = ::GetWindowLongW(dialog, GWL_STYLE);
	const LONG ex_style = ::GetWindowLongW(dialog, GWL_EXSTYLE);
	bool adjusted = false;
	if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
		using AdjustForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
		auto adjust =
			reinterpret_cast<AdjustForDpiFn>(::GetProcAddress(user32, "AdjustWindowRectExForDpi"));
		if (adjust) {
			adjusted = adjust(&rc, static_cast<DWORD>(style), FALSE, static_cast<DWORD>(ex_style),
							  dpi) != FALSE;
		}
	}
	if (!adjusted) {
		rc.left = 0;
		rc.top = 0;
		rc.right = AboutScale(static_cast<int>(dpi), kAboutClientW96);
		rc.bottom = AboutScale(static_cast<int>(dpi), kAboutClientH96);
		::AdjustWindowRectEx(&rc, static_cast<DWORD>(style), FALSE, static_cast<DWORD>(ex_style));
	}
	RECT parent_rc{};
	HWND parent = ::GetParent(dialog);
	if (!(parent && ::GetWindowRect(parent, &parent_rc))) {
		parent_rc.left = 0;
		parent_rc.top = 0;
		parent_rc.right = ::GetSystemMetrics(SM_CXSCREEN);
		parent_rc.bottom = ::GetSystemMetrics(SM_CYSCREEN);
	}
	const int width = rc.right - rc.left;
	const int height = rc.bottom - rc.top;
	const int x = parent_rc.left + (parent_rc.right - parent_rc.left - width) / 2;
	const int y = parent_rc.top + (parent_rc.bottom - parent_rc.top - height) / 2;
	::SetWindowPos(dialog, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

HWND AboutCreateControl(HWND dialog, AboutState* state, const wchar_t* cls, int id,
						const wchar_t* text, DWORD dwStyle, DWORD dwExStyle, int x96, int y96, int w96,
						int h96)
{
	const int dpi = static_cast<int>(state->m_nDpi);
	HWND control = ::CreateWindowExW(
		dwExStyle, cls, text, dwStyle, AboutScale(dpi, x96) - ::MulDiv(6, dpi, 96),
		AboutScale(dpi, y96) - ::MulDiv(5, dpi, 96), AboutScale(dpi, w96),
		AboutScale(dpi, h96), dialog,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
		reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(dialog, GWLP_HINSTANCE)), nullptr);
	if (control && state->m_hFont) {
		::SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->m_hFont), TRUE);
	}
	if (control && id >= 10002 && id <= 10004) {

		::SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN, 0);
	}
	return control;
}

void AboutApplyPage(HWND dialog, AboutState* state, int page)
{
	if (!state) {
		return;
	}
	state->m_nPage = page;
	const int dpi = static_cast<int>(state->m_nDpi);
	const bool credits = page == 1;
	if (credits) {
		state->m_nScroll = 0;
		state->m_nAlpha = 255;
		state->m_nDelay = 0;
		state->m_nPhase = 1;
		state->m_ullLastTick = ::GetTickCount64();
		::SetTimer(dialog, kAboutTimerId, kAboutScrollTickMs, nullptr);
	} else {
		::KillTimer(dialog, kAboutTimerId);
	}
	for (HWND edit : state->m_hEdits) {
		if (edit) {
			::ShowWindow(edit, credits ? SW_HIDE : SW_SHOW);
		}
	}
	for (HWND link : state->m_hLinks) {
		if (link) {
			::ShowWindow(link, credits ? SW_HIDE : SW_SHOW);
		}
	}
	if (state->m_hMiddleButton) {
		// Only the width changes between "Credits" and "About Everything";
		// the right edge and the top stay where they are so the button does
		// not jump when the page is switched.
		RECT middle_rect{};
		::GetWindowRect(state->m_hMiddleButton, &middle_rect);
		::MapWindowPoints(HWND_DESKTOP, dialog, reinterpret_cast<POINT*>(&middle_rect), 2);
		const int middle_width = AboutScale(dpi, credits ? state->m_nMidW96 : state->m_nBtnW96);
		if (credits) {
			::SetWindowTextW(state->m_hMiddleButton, L"About Everything");
		} else {
			::SetWindowTextW(state->m_hMiddleButton, L"&Credits");
		}
		::SetWindowPos(state->m_hMiddleButton, nullptr, middle_rect.right - middle_width,
					   middle_rect.top, middle_width, AboutScale(dpi, kAboutButtonH96),
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (credits) {
		if (state->m_hMiddleButton) {
			::SetFocus(state->m_hMiddleButton);
		}
	} else if (state->m_hOkButton) {
		::SetFocus(state->m_hOkButton);
	}
	::InvalidateRect(dialog, nullptr, FALSE);
	::UpdateWindow(dialog);
}
}

INT_PTR CALLBACK AboutProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* state = AboutStateOf(dlg);
	switch (msg) {
	case WM_INITDIALOG: {
		state = new AboutState();
		state->m_hWnd = dlg;
		state->m_nDpi = static_cast<UINT>(ThemeGetDpi(dlg));
		if (state->m_nDpi == 0) {
			state->m_nDpi = 96;
		}
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
		::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
		::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(dlg, GWLP_HINSTANCE));
		state->m_hLogo = reinterpret_cast<HBITMAP>(
			::LoadImageW(instance, MAKEINTRESOURCEW(IDB_EVERYTHING_LOGO), IMAGE_BITMAP, 0, 0, 0));
		state->m_hFont = AboutDialogFont(dlg);
		state->m_hLinkFont = CreateAboutFont(state->m_hFont, false, true);
		state->m_hBoldFont = CreateAboutFont(state->m_hFont, true, false);
		{
			const std::wstring text(kCreditsText);
			size_t start = 0;
			while (start <= text.size()) {
				const size_t pos = text.find(static_cast<wchar_t>(0x0A), start);
				std::wstring line = text.substr(
					start, pos == std::wstring::npos ? std::wstring::npos : pos - start);
				if (!line.empty() && line.back() == static_cast<wchar_t>(0x0D)) {
					line.pop_back();
				}
				state->m_vecLines.push_back(std::move(line));
				if (pos == std::wstring::npos) {
					break;
				}
				start = pos + 1;
			}
		}
		const int dpi = static_cast<int>(state->m_nDpi);
		{
			ScopedReleaseDc dc(dlg, ::GetDC(dlg));
			ScopedSelectObject select(dc.get(), state->m_hFont);
			int smallest = kAboutBtnMinW96;
			const wchar_t* labels[] = {L"&License", L"&Credits", L"OK"};
			for (const wchar_t* label : labels) {
				const int width = AboutTextWidth96(dc.get(), dpi, label);
				if (width > smallest) {
					smallest = width;
				}
			}
			state->m_nBtnW96 = smallest + kAboutBtnPad96;
			int middle = kAboutBtnMinW96;
			const int middle_width = AboutTextWidth96(dc.get(), dpi, L"About Everything");
			if (middle_width > middle) {
				middle = middle_width;
			}
			state->m_nMidW96 = middle + kAboutBtnPad96;
		}
		EnsureAboutLinkClass();
		AboutSizeDialog(dlg, state);
		HWND divider = AboutCreateControl(dlg, state, L"Static", 0, L"", 0x56001000u, 0x20000u, 0,
										  0, kAboutClientW96, 2);
		if (divider) {

			::SetWindowPos(divider, nullptr, -::MulDiv(6, dpi, 96),
						   AboutScale(dpi, kAboutPageBottom96) - ::MulDiv(5, dpi, 96),
						   AboutScale(dpi, kAboutBannerBmpW), 2, SWP_NOZORDER | SWP_NOACTIVATE);
		}
		const std::wstring version =
#ifdef _WIN64
			std::wstring(L"Version ") + kAppVersion + L" (x64)";
#else
			std::wstring(L"Version ") + kAppVersion + L" (x86)";
#endif
		state->m_hEdits[0] =
			AboutCreateControl(dlg, state, L"Edit", 10002, kAboutTextApp, 0x56030880u, 0x4u,
							   kAboutEditX96, 108, kAboutEditW96, kAboutEditH96);
		state->m_hEdits[1] =
			AboutCreateControl(dlg, state, L"Edit", 10003, version.c_str(), 0x56010880u, 0x4u,
							   kAboutEditX96, 129, kAboutEditW96, kAboutEditH96);
		state->m_hEdits[2] =
			AboutCreateControl(dlg, state, L"Edit", 10004, kAboutTextCopyright, 0x56010880u, 0x4u,
							   kAboutEditX96, 150, kAboutEditW96, kAboutEditH96);
		state->m_hLinks[0] =
			AboutCreateControl(dlg, state, kAboutLinkClass, kIdAboutEmail, kAboutTextEmail,
							   kStyleButton, 0u, kAboutEditX96, 171, kAboutEditW96, kAboutEditH96);
		state->m_hLinks[1] =
			AboutCreateControl(dlg, state, kAboutLinkClass, kIdAboutWebsite, kAboutTextWebsite,
							   kStyleButton, 0u, kAboutEditX96, 192, kAboutEditW96, kAboutEditH96);
		state->m_hLicenceButton =
			AboutCreateControl(dlg, state, L"Button", kIdAboutLicence, L"&License", kStyleButtonGroup,
							   0x4u, 12, kAboutButtonY96, state->m_nBtnW96, kAboutButtonH96);
		state->m_hMiddleButton = AboutCreateControl(
			dlg, state, L"Button", kIdAboutCredits, L"&Credits", kStyleButtonGroup, 0x4u,
			kAboutMiddleRight96 - 2 * state->m_nBtnW96, kAboutButtonY96, state->m_nBtnW96, kAboutButtonH96);
		state->m_hOkButton = AboutCreateControl(dlg, state, L"Button", IDOK, L"OK", 0x56010001u,
												0x4u, kAboutOkRight96 - state->m_nBtnW96, kAboutButtonY96,
												state->m_nBtnW96, kAboutButtonH96);
		::SendMessageW(dlg, DM_SETDEFID, IDOK, 0);

		if (state->m_hOkButton) {
			::SendMessageW(dlg, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(state->m_hOkButton), TRUE);
			::PostMessageW(dlg, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(state->m_hOkButton), TRUE);
		}
		::PostMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
		::PostMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		::InvalidateRect(dlg, nullptr, FALSE);
		return TRUE;
	}
	case WM_SHOWWINDOW:
		if (wparam) {
			::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
			::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		}
		return TRUE;
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT:
		AboutPaint(dlg, state);
		return TRUE;
	case WM_CTLCOLORSTATIC:
		::SetBkMode(reinterpret_cast<HDC>(wparam), TRANSPARENT);
		::SetTextColor(reinterpret_cast<HDC>(wparam), RGB(0, 0, 0));
		return reinterpret_cast<INT_PTR>(::GetStockObject(WHITE_BRUSH));
	case WM_TIMER:
		if (state && wparam == kAboutTimerId) {
			AboutAnimStep(dlg, state);
		}
		return TRUE;
	case WM_COMMAND: {
		const WORD id = LOWORD(wparam);
		if (id == kIdAboutLicence) {
			ShowLicence(dlg);
			return TRUE;
		}
		if (id == kIdAboutCredits) {
			AboutApplyPage(dlg, state, state && state->m_nPage == 1 ? 0 : 1);
			return TRUE;
		}
		if (id == kIdAboutEmail) {
			::ShellExecuteW(dlg, L"open", L"mailto:david.carpenter@voidtools.com", nullptr, nullptr,
							SW_SHOWNORMAL);
			return TRUE;
		}
		if (id == kIdAboutWebsite) {
			::ShellExecuteW(dlg, L"open", kAboutTextWebsite, nullptr, nullptr, SW_SHOWNORMAL);
			return TRUE;
		}
		if (id == IDOK || id == IDCANCEL) {
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		::EndDialog(dlg, IDOK);
		return TRUE;
	case WM_DESTROY: {
		if (state) {
			::KillTimer(dlg, kAboutTimerId);
			if (state->m_hLogo) {
				::DeleteObject(state->m_hLogo);
			}
			if (state->m_hLinkFont) {
				::DeleteObject(state->m_hLinkFont);
			}
			if (state->m_hBoldFont) {
				::DeleteObject(state->m_hBoldFont);
			}
			delete state;
			::SetWindowLongPtrW(dlg, DWLP_USER, 0);
		}
		return TRUE;
	}
	default:
		break;
	}
	return FALSE;
}

struct InputContext {
	std::wstring* m_pValue = nullptr;
	bool m_bAccepted = false;
};

INT_PTR CALLBACK InputProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<InputContext*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG:
		ctx = reinterpret_cast<InputContext*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		if (ctx && ctx->m_pValue) {
			::SetDlgItemTextW(dlg, IDC_INPUT_EDIT, ctx->m_pValue->c_str());
			::SendDlgItemMessageW(dlg, IDC_INPUT_EDIT, EM_SETSEL, 0, -1);
			::SetFocus(::GetDlgItem(dlg, IDC_INPUT_EDIT));
		}
		return FALSE;
	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		if (id == IDOK) {
			if (ctx && ctx->m_pValue) {
				*ctx->m_pValue = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n = ::GetDlgItemTextW(dlg, IDC_INPUT_EDIT, gdt_b,
														static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				ctx->m_bAccepted = true;
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

struct AdvancedContext {
	std::wstring* m_pValue = nullptr;
	HWND m_hPage = nullptr;
	const Settings* m_pSettings = nullptr;
};

const PageControlEntryOld kAdvancedCoreControls[] = {
	{1002, L"Static", kStyleLabel, 12, 12, 538, 14, L"File names containing..."},
	{1003, L"Static", kStyleLabel, 12, 33, 102, 14, L"&all these words:"},
	{1004, L"Edit", kStyleEdit, 114, 30, 436, 21, L""},
	{1005, L"Button", kStyleCheck, 114, 57, 74, 14, L"Match case"},
	{1007, L"Button", kStyleCheck, 196, 57, 112, 14, L"Match whole words"},
	{1006, L"Button", kStyleCheck, 313, 57, 94, 14, L"Match diacritics"},
	{1008, L"Static", kStyleLabel, 12, 81, 102, 14, L"this &exact phrase:"},
	{1009, L"Edit", kStyleEdit, 114, 78, 436, 21, L""},
	{1010, L"Button", kStyleCheck, 114, 105, 74, 14, L"Match case"},
	{1012, L"Button", kStyleCheck, 196, 105, 112, 14, L"Match whole words"},
	{1011, L"Button", kStyleCheck, 313, 105, 94, 14, L"Match diacritics"},
	{1013, L"Static", kStyleLabel, 12, 129, 102, 14, L"any &of these words:"},
	{1014, L"Edit", kStyleEdit, 114, 126, 436, 21, L""},
	{1015, L"Button", kStyleCheck, 114, 153, 74, 14, L"Match case"},
	{1017, L"Button", kStyleCheck, 196, 153, 112, 14, L"Match whole words"},
	{1016, L"Button", kStyleCheck, 313, 153, 94, 14, L"Match diacritics"},
	{1018, L"Static", kStyleLabel, 12, 177, 102, 14, L"&none of these words:"},
	{1019, L"Edit", kStyleEdit, 114, 174, 436, 21, L""},
	{1020, L"Button", kStyleCheck, 114, 201, 74, 14, L"Match case"},
	{1022, L"Button", kStyleCheck, 196, 201, 112, 14, L"Match whole words"},
	{1021, L"Button", kStyleCheck, 313, 201, 94, 14, L"Match diacritics"},
	{1023, L"Static", kStyleLabel, 12, 234, 152, 14, L"A word or phrase &in the file:"},
	{1024, L"Static", 0x56000103u, 164, 233, 16, 16, L""},
	{1025, L"Edit", kStyleEdit, 12, 252, 538, 21, L""},
	{1026, L"Button", kStyleCheck, 12, 278, 74, 14, L"Match case"},
	{1028, L"Button", kStyleCheck, 93, 278, 112, 14, L"Match whole words"},
	{1027, L"Button", kStyleCheck, 210, 278, 94, 14, L"Match diacritics"},
};

constexpr wchar_t kAdvancedFocusClass[] = L"EVERYTHING_ADVANCED_SEARCH_PAGE_FOCUS";

const PageControlEntryOld kAdvancedLowerControls[] = {
	{1029, L"Static", kStyleLabel, 12, 302, 66, 14, L"Content type:"},
	{1030, L"ComboBox", kStyleCombo, 78, 300, 128, 19, L"Auto detect"},
	{1031, L"Static", kStyleLabel, 12, 338, 538, 14, L"&Located in:"},
	{1032, L"Edit", kStyleEdit, 12, 357, 458, 21, L""},
	{1033, L"Button", kStyleButton, 476, 356, 74, 22, L"Bro&wse..."},
	{1034, L"Button", kStyleCheck, 12, 384, 106, 14, L"Include subfolders"},
	{1035, L"Static", kStyleLabel, 12, 417, 81, 14, L"&Date modified:"},
	{1036, L"SysDateTimePick32", kStyleCheckBox, 12, 434, 128, 21, L"11/19/2026"},
	{1037, L"Static", kStyleLabel, 145, 438, 14, 14, L"to"},
	{1038, L"SysDateTimePick32", kStyleCheckBox, 160, 434, 128, 21, L"11/19/2026"},
	{1039, L"Static", 0x46000103u, 93, 416, 16, 16, L""},
	{1040, L"Static", kStyleLabel, 12, 530, 78, 14, L"Date created:"},
	{1041, L"SysDateTimePick32", kStyleCheckBox, 12, 549, 128, 21, L"11/19/2026"},
	{1042, L"Static", kStyleLabel, 145, 552, 14, 14, L"to"},
	{1043, L"SysDateTimePick32", kStyleCheckBox, 160, 549, 128, 21, L"11/19/2026"},
	{1044, L"Static", 0x56000103u, 89, 530, 16, 16, L""},
	{1045, L"Static", kStyleLabel, 12, 588, 108, 14, L"Date last accessed:"},
	{1046, L"SysDateTimePick32", kStyleCheckBox, 12, 606, 128, 21, L"11/19/2026"},
	{1047, L"Static", kStyleLabel, 145, 609, 14, 14, L"to"},
	{1048, L"SysDateTimePick32", kStyleCheckBox, 160, 606, 128, 21, L"11/19/2026"},
	{1049, L"Static", 0x56000103u, 120, 586, 16, 16, L""},
	{1050, L"Static", kStyleLabel, 12, 645, 538, 14, L"Date recently changed:"},
	{1051, L"SysDateTimePick32", kStyleCheckBox, 12, 662, 128, 21, L"11/19/2026"},
	{1052, L"Static", kStyleLabel, 145, 666, 14, 14, L"to"},
	{1053, L"SysDateTimePick32", kStyleCheckBox, 160, 662, 128, 21, L"11/19/2026"},
	{1054, L"Static", kStyleLabel, 12, 758, 538, 14, L"&Type:"},
	{1055, L"ComboBoxEx32", kStyleCheck, 12, 777, 538, 21, L""},
	{1056, L"Static", kStyleLabel, 12, 702, 538, 14, L"&Filter:"},
	{1057, L"ComboBox", kStyleCombo, 12, 720, 538, 19, L"Everything"},
	{1058, L"Static", kStyleLabel, 12, 816, 538, 14, L"E&xtension:"},
	{1059, L"Edit", kStyleEdit, 12, 834, 538, 21, L""},
	{1060, L"Button", kStyleCheck, 12, 861, 74, 14, L"Match case"},
	{1061, L"Button", kStyleCheck, 93, 861, 94, 14, L"Match diacritics"},
	{1062, L"Static", kStyleLabel, 12, 474, 30, 14, L"&Size:"},
	{1063, L"Edit", kStyleEditNumber, 12, 492, 96, 21, L""},
	{1064, L"ComboBox", kStyleCombo, 113, 492, 52, 19, L"MB"},
	{1065, L"Static", kStyleLabel, 172, 494, 14, 14, L"to"},
	{1066, L"Edit", kStyleEditNumber, 185, 492, 96, 21, L""},
	{1067, L"ComboBox", kStyleCombo, 288, 492, 52, 19, L"MB"},
	{1068, L"Static", 0x46000103u, 41, 473, 16, 16, L""},
	{1069, L"Static", kStyleLabel, 12, 894, 64, 14, L"Attri&butes:"},
	{1070, L"Button", kStyleCheck, 12, 912, 116, 14, L"Archive"},
	{1071, L"Button", kStyleCheck, 12, 933, 116, 14, L"Compressed"},
	{1072, L"Button", kStyleCheck, 12, 974, 116, 14, L"Directory"},
	{1073, L"Button", kStyleCheck, 12, 996, 116, 14, L"Encrypted"},
	{1074, L"Button", kStyleCheck, 12, 1017, 116, 14, L"Hidden"},
	{1075, L"Button", kStyleCheck, 12, 1058, 116, 14, L"Not Content Indexed"},
	{1076, L"Button", kStyleCheck, 12, 1122, 116, 14, L"Reparse Point"},
	{1077, L"Button", kStyleCheck, 12, 1038, 116, 14, L"Normal"},
	{1078, L"Button", kStyleCheck, 12, 1080, 116, 14, L"Offline"},
	{1079, L"Button", kStyleCheck, 12, 1142, 116, 14, L"Sparse File"},
	{1080, L"Button", kStyleCheck, 12, 1101, 116, 14, L"Read Only"},
	{1081, L"Button", kStyleCheck, 12, 1164, 116, 14, L"System"},
	{1082, L"Button", kStyleCheck, 12, 1185, 116, 14, L"Temporary"},
	{1083, L"Button", kStyleCheck, 12, 954, 116, 14, L"Device"},
	{1084, L"Static", 0x56000103u, 76, 893, 16, 16, L""},
	{1085, L"Static", kStyleLabel, 12, 1218, 538, 14, L"Matches this &regular expression:"},
	{1086, L"Edit", kStyleEdit, 12, 1236, 538, 21, L""},
	{1087, L"Button", kStyleCheck, 12, 1262, 74, 14, L"Match case"},
	{1088, L"Static", kStyleLabel, 12, 1296, 538, 14, L"File na&me length:"},
	{1089, L"Edit", kStyleEditNumber, 12, 1314, 128, 21, L""},
	{1090, L"Static", kStyleLabel, 145, 1317, 14, 14, L"to"},
	{1091, L"Edit", kStyleEditNumber, 160, 1314, 128, 21, L""},
	{1092, L"Button", kStyleCheck, 12, 1341, 80, 14, L"Include path"},
	{1093, L"Static", kStyleLabel, 12, 1374, 538, 14, L"Folder de&pth:"},
	{1094, L"Edit", kStyleEditNumber, 12, 1392, 128, 21, L""},
	{1095, L"Static", kStyleLabel, 145, 1394, 14, 14, L"to"},
	{1096, L"Edit", kStyleEditNumber, 160, 1392, 128, 21, L""},
	{1097, L"Static", kStyleLabel, 12, 1545, 538, 14,
	 L"Folders with a &child subfolder or file name containing:"},
	{1098, L"Edit", kStyleEdit, 12, 1562, 538, 21, L""},
	{1099, L"Button", kStyleCheck, 12, 1590, 74, 14, L"Match case"},
	{1100, L"Button", kStyleCheck, 210, 1590, 94, 14, L"Match diacritics"},
	{1101, L"Button", kStyleCheck, 93, 1590, 112, 14, L"Match whole words"},
	{1102, L"Static", kStyleLabel, 12, 1622, 538, 14,
	 L"Folders with this many subfolders and files:"},
	{1103, L"Edit", kStyleEditNumber, 12, 1641, 128, 21, L""},
	{1104, L"Static", kStyleLabel, 145, 1644, 14, 14, L"to"},
	{1105, L"Edit", kStyleEditNumber, 160, 1641, 128, 21, L""},
	{1106, L"Static", kStyleLabel, 12, 1680, 538, 14, L"Folders with this many files:"},
	{1107, L"Edit", kStyleEditNumber, 12, 1698, 128, 21, L""},
	{1108, L"Static", kStyleLabel, 145, 1701, 14, 14, L"to"},
	{1109, L"Edit", kStyleEditNumber, 160, 1698, 128, 21, L""},
	{1110, L"Static", kStyleLabel, 12, 1737, 538, 14, L"Folders with this many subfolders:"},
	{1111, L"Edit", kStyleEditNumber, 12, 1754, 128, 21, L""},
	{1112, L"Static", kStyleLabel, 145, 1758, 14, 14, L"to"},
	{1113, L"Edit", kStyleEditNumber, 160, 1754, 128, 21, L""},
	{1114, L"Static", kStyleLabel, 12, 1950, 538, 14, L"File list file name containin&g:"},
	{1115, L"Edit", kStyleEdit, 12, 1968, 538, 21, L""},
	{1116, L"Button", kStyleCheck, 12, 1994, 74, 14, L"Match case"},
	{1117, L"Button", kStyleCheck, 210, 1994, 94, 14, L"Match diacritics"},
	{1118, L"Button", kStyleCheck, 93, 1994, 112, 14, L"Match whole words"},
	{1119, L"Static", kStyleLabel, 12, 1430, 538, 14, L"R&un count:"},
	{1120, L"Edit", kStyleEditNumber, 12, 1449, 128, 21, L""},
	{1121, L"Static", kStyleLabel, 145, 1452, 14, 14, L"to"},
	{1122, L"Edit", kStyleEditNumber, 160, 1449, 128, 21, L""},
	{1123, L"Static", kStyleLabel, 12, 1488, 538, 14, L"Date run:"},
	{1124, L"SysDateTimePick32", kStyleCheckBox, 12, 1506, 128, 21, L"11/19/2026"},
	{1125, L"Static", kStyleLabel, 145, 1509, 14, 14, L"to"},
	{1126, L"SysDateTimePick32", kStyleCheckBox, 160, 1506, 128, 21, L"11/19/2026"},
	{1127, L"Static", kStyleLabel, 12, 1794, 64, 14, L"Duplicated:"},
	{1128, L"Button", kStyleCheck, 12, 1812, 50, 14, L"Name"},
	{1129, L"Button", kStyleCheck, 12, 1896, 42, 14, L"Size"},
	{1130, L"Button", kStyleCheck, 12, 1833, 86, 14, L"Date modified"},
	{1131, L"Button", kStyleCheckDisabled, 12, 1854, 82, 14, L"Date created"},
	{1132, L"Button", kStyleCheckDisabled, 12, 1874, 108, 14, L"Date last accessed"},
	{1133, L"Button", kStyleCheckDisabled, 12, 1917, 68, 14, L"Attributes"},
	{1134, L"Static", 0x56000103u, 76, 1793, 16, 16, L""},
	{1135, L"Static", kStyleLabel, 12, 2028, 538, 14, L"Searc&h for a list of file names:"},
	{1136, L"Edit", kStyleEdit, 12, 2046, 458, 21, L""},
	{1137, L"Button", kStyleButton, 476, 2045, 74, 22, L"Browse..."},
	{1138, L"Button", kStyleCheck, 12, 2073, 74, 14, L"Match case"},
	{1139, L"Button", kStyleCheck, 93, 2073, 94, 14, L"Match diacritics"},
	{1140, L"Static", kStyleLabel, 12, 2106, 538, 14, L"Additional search options:"},
	{1141, L"Edit", kStyleEdit, 12, 2124, 538, 21, L""},
	{1142, L"ScrollBar", 0x56000010u, 563, 442, 17, 17, L""},
};

static_assert(sizeof(kAdvancedCoreControls) / sizeof(kAdvancedCoreControls[0]) +
					  sizeof(kAdvancedLowerControls) / sizeof(kAdvancedLowerControls[0]) ==
				  141,
			  "task-91: the advanced page must contain 141 controls (+1000/OK/Cancel = 144)");

void BuildAdvancedPageTemplate(DialogTemplateBuilder& builder)
{
	for (const auto& control : kAdvancedCoreControls) {
		AddPageControlEntry(builder, control);
	}
	for (const auto& control : kAdvancedLowerControls) {
		AddPageControlEntry(builder, control);
	}
}

struct AdvancedPageState {
	std::vector<HWND> m_controls;
	std::vector<int> m_baseX;
	std::vector<int> m_baseY;
	int m_nPos = 0;
	int m_nContentHeight = 0;
	HFONT m_hBold = nullptr;
};

bool AdvancedLabelIsPlain(int id)
{
	switch (id) {
	case 1003:
	case 1008:
	case 1013:
	case 1018:
	case 1029:
	case 1037:
	case 1042:
	case 1047:
	case 1052:
	case 1065:
	case 1090:
	case 1095:
	case 1104:
	case 1108:
	case 1112:
	case 1121:
	case 1125:
		return true;
	default:
		return false;
	}
}

void AdvancedPageSetScrollPos(HWND page, int pos, bool force)
{
	auto* state = reinterpret_cast<AdvancedPageState*>(::GetWindowLongPtrW(page, DWLP_USER));
	if (!state) {
		return;
	}
	RECT client{};
	::GetClientRect(page, &client);
	int nMax = state->m_nContentHeight - static_cast<int>(client.bottom);
	if (nMax < 0) {
		nMax = 0;
	}
	if (pos < 0) {
		pos = 0;
	}
	if (pos > nMax) {
		pos = nMax;
	}
	if (pos != state->m_nPos || force) {
		for (size_t i = 0; i < state->m_controls.size(); ++i) {
			::SetWindowPos(state->m_controls[i], nullptr, state->m_baseX[i],
						   state->m_baseY[i] - pos, 0, 0,
						   SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		}
		state->m_nPos = pos;
	}
	SCROLLINFO si{};
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = state->m_nContentHeight;
	si.nPage = static_cast<UINT>(client.bottom);
	si.nPos = state->m_nPos;
	::SetScrollInfo(page, SB_VERT, &si, TRUE);
}

void AdvancedPagePrepare(HWND page)
{
	if (!page) {
		return;
	}
	auto* state = new AdvancedPageState();
	::SetWindowLongPtrW(page, DWLP_USER, reinterpret_cast<LONG_PTR>(state));

	HFONT base_font = reinterpret_cast<HFONT>(::SendMessageW(page, WM_GETFONT, 0, 0));
	if (base_font) {
		LOGFONTW log_font{};
		if (::GetObjectW(base_font, sizeof(log_font), &log_font)) {
			log_font.lfWeight = FW_BOLD;
			state->m_hBold = ::CreateFontIndirectW(&log_font);
		}
	}

	struct PrepareContext {
		AdvancedPageState* m_pState;
		HWND m_hPage;
		HFONT m_hBold;
		HICON m_hWarning;
	};
	PrepareContext context{state, page, state->m_hBold, ::LoadIconW(nullptr, IDI_WARNING)};
	::EnumChildWindows(
		page,
		[](HWND child, LPARAM lparam) -> BOOL {
			auto* ctx = reinterpret_cast<PrepareContext*>(lparam);
			wchar_t cls[64] = {};
			::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
			const LONG style = ::GetWindowLongW(child, GWL_STYLE);
			if (::lstrcmpiW(cls, L"Static") == 0) {
				if ((style & SS_TYPEMASK) == SS_ICON) {
					if (ctx->m_hWarning) {
						RECT before{};
						::GetWindowRect(child, &before);
						::SendMessageW(child, STM_SETICON,
									   reinterpret_cast<WPARAM>(ctx->m_hWarning), 0);
						::SetWindowPos(child, nullptr, 0, 0, before.right - before.left,
									   before.bottom - before.top,
									   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
					}
				} else if (ctx->m_hBold
					&& !AdvancedLabelIsPlain(::GetDlgCtrlID(child)))
				{
					::SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(ctx->m_hBold),
								   TRUE);
				}
			}
			RECT rect{};
			if (::GetParent(child) != ctx->m_hPage) {
				return TRUE;
			}
			if (!::GetWindowRect(child, &rect)) {
				return TRUE;
			}
			POINT top_left{rect.left, rect.top};
			::MapWindowPoints(nullptr, ctx->m_hPage, &top_left, 1);
			ctx->m_pState->m_controls.push_back(child);
			ctx->m_pState->m_baseX.push_back(static_cast<int>(top_left.x));
			ctx->m_pState->m_baseY.push_back(static_cast<int>(top_left.y));
			const int bottom =
				static_cast<int>(top_left.y) + static_cast<int>(rect.bottom - rect.top);
			if (bottom > ctx->m_pState->m_nContentHeight) {
				ctx->m_pState->m_nContentHeight = bottom;
			}
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&context));
	state->m_nContentHeight += 8;
	AdvancedPageSetScrollPos(page, 0, true);
}

INT_PTR CALLBACK AdvancedPageProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* state = reinterpret_cast<AdvancedPageState*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_VSCROLL: {
		if (!state) {
			break;
		}
		RECT client{};
		::GetClientRect(dlg, &client);
		int pos = state->m_nPos;
		switch (LOWORD(wparam)) {
		case SB_LINEUP:
			pos -= 16;
			break;
		case SB_LINEDOWN:
			pos += 16;
			break;
		case SB_PAGEUP:
			pos -= static_cast<int>(client.bottom);
			break;
		case SB_PAGEDOWN:
			pos += static_cast<int>(client.bottom);
			break;
		case SB_THUMBPOSITION:
		case SB_THUMBTRACK:
			pos = HIWORD(wparam);
			break;
		case SB_TOP:
			pos = 0;
			break;
		case SB_BOTTOM:
			pos = state->m_nContentHeight;
			break;
		default:
			break;
		}
		AdvancedPageSetScrollPos(dlg, pos, false);
		return TRUE;
	}
	case WM_MOUSEWHEEL: {
		if (!state) {
			break;
		}
		const int nDelta = GET_WHEEL_DELTA_WPARAM(wparam);
		AdvancedPageSetScrollPos(dlg, state->m_nPos - (nDelta / WHEEL_DELTA) * 48, false);
		return TRUE;
	}
	case WM_SIZE:
		if (state) {
			AdvancedPageSetScrollPos(dlg, state->m_nPos, true);
		}
		return TRUE;
	case WM_DESTROY:
		if (state) {
			if (state->m_hBold) {
				::DeleteObject(state->m_hBold);
			}
			delete state;
			::SetWindowLongPtrW(dlg, DWLP_USER, 0);
		}
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

struct AdvancedDateRange {
	bool m_bMinEnabled = false;
	bool m_bMaxEnabled = false;
	SYSTEMTIME m_Min{};
	SYSTEMTIME m_Max{};
};

struct AdvancedFields {
	std::wstring m_wstrAllWords, m_wstrExactPhrase, m_wstrAnyWords, m_wstrNoneWords, m_wstrInFile;
	bool m_bAllCase = false, m_bAllWhole = false, m_bAllDiacritics = false;
	bool m_bExactCase = false, m_bExactWhole = false, m_bExactDiacritics = false;
	bool m_bAnyCase = false, m_bAnyWhole = false, m_bAnyDiacritics = false;
	bool m_bNoneCase = false, m_bNoneWhole = false, m_bNoneDiacritics = false;
	bool m_bInFileCase = false, m_bInFileWhole = false, m_bInFileDiacritics = false;
	std::wstring m_wstrLocated;
	bool m_bIncludeSubfolders = false;
	std::wstring m_wstrExtension;
	bool m_bExtCase = false, m_bExtDiacritics = false;
	std::wstring m_wstrSizeMin, m_wstrSizeMax;
	std::wstring m_wstrSizeMinUnit, m_wstrSizeMaxUnit;
	bool m_bAttributeArchive = false;
	bool m_bAttributeCompressed = false;
	bool m_bAttributeDirectory = false;
	bool m_bAttributeEncrypted = false;
	bool m_bAttributeHidden = false;
	bool m_bAttributeNotContentIndexed = false;
	bool m_bAttributeReparsePoint = false;
	bool m_bAttributeNormal = false;
	bool m_bAttributeOffline = false;
	bool m_bAttributeSparse = false;
	bool m_bAttributeReadOnly = false;
	bool m_bAttributeSystem = false;
	bool m_bAttributeTemporary = false;
	bool m_bAttributeDevice = false;
	std::wstring m_wstrRegex;
	bool m_bRegexCase = false;
	std::wstring m_wstrLengthMin, m_wstrLengthMax;
	bool m_bLengthIncludePath = false;
	std::wstring m_wstrDepthMin, m_wstrDepthMax;
	std::wstring m_wstrChildName;
	bool m_bChildCase = false, m_bChildWhole = false, m_bChildDiacritics = false;
	std::wstring m_wstrChildCountMin, m_wstrChildCountMax;
	std::wstring m_wstrChildFileMin, m_wstrChildFileMax;
	std::wstring m_wstrChildFolderMin, m_wstrChildFolderMax;
	std::wstring m_wstrRunCountMin, m_wstrRunCountMax;
	AdvancedDateRange m_DateModified;
	AdvancedDateRange m_DateCreated;
	AdvancedDateRange m_DateAccessed;
	AdvancedDateRange m_DateRecentlyChanged;
	AdvancedDateRange m_DateRun;
	bool m_bDupeName = false;
	bool m_bDupeSize = false;
	bool m_bDupeDateModified = false;
	bool m_bDupeDateCreated = false;
	bool m_bDupeDateAccessed = false;
	bool m_bDupeAttributes = false;
	std::wstring m_wstrFileListNames;
	bool m_bFileListCase = false, m_bFileListWhole = false, m_bFileListDiacritics = false;
	std::wstring m_wstrFileListFilename;
	std::wstring m_wstrFilterSearch;
	std::wstring m_wstrAdditional;
	int m_nContentTypeIndex = 0;
	int m_nTypeIndex = 0;
};

namespace {

std::wstring AdvancedTrim(const std::wstring& text)
{
	const size_t first = text.find_first_not_of(L" \t\r\n");
	if (first == std::wstring::npos) return std::wstring();
	const size_t last = text.find_last_not_of(L" \t\r\n");
	return text.substr(first, last - first + 1);
}

std::wstring AdvancedQuote(const std::wstring& value, bool force)
{
	if (value.empty()) return value;
	if (!force && value.find_first_of(L" \t") == std::wstring::npos) return value;
	std::wstring out = L"\"";
	for (wchar_t ch : value) {
		if (ch == L'"') {
			out += L"#34";
		} else {
			out += ch;
		}
	}
	out += L'"';
	return out;
}

std::wstring AdvancedOrWords(const std::wstring& value)
{
	std::wstring out;
	size_t pos = 0;
	while (pos < value.size()) {
		while (pos < value.size() && iswspace(value[pos])) ++pos;
		if (pos >= value.size()) break;
		size_t end = pos;
		while (end < value.size() && !iswspace(value[end])) ++end;
		if (!out.empty()) out += L'|';
		out.append(value, pos, end - pos);
		pos = end;
	}
	return out;
}

std::wstring AdvancedNotWords(const std::wstring& value)
{
	std::wstring out;
	size_t pos = 0;
	while (pos < value.size()) {
		while (pos < value.size() && iswspace(value[pos])) ++pos;
		if (pos >= value.size()) break;
		size_t end = pos;
		while (end < value.size() && !iswspace(value[end])) ++end;
		if (!out.empty()) out += L' ';
		out += L'!';
		out.append(value, pos, end - pos);
		pos = end;
	}
	return out;
}

std::wstring AdvancedFormatDate(const SYSTEMTIME& value)
{
	wchar_t buffer[32] = {};
	std::swprintf(buffer, std::size(buffer), L"%04u-%02u-%02u", value.wYear, value.wMonth,
				  value.wDay);
	return buffer;
}

std::wstring AdvancedNumberRange(const wchar_t* function, const std::wstring& minimum,
								 const std::wstring& maximum)
{
	const std::wstring min_value = AdvancedTrim(minimum);
	const std::wstring max_value = AdvancedTrim(maximum);
	if (min_value.empty() && max_value.empty()) return std::wstring();
	std::wstring out = function;
	out += L':';
	if (!min_value.empty() && !max_value.empty()) {
		out += min_value;
		out += L"..";
		out += max_value;
	} else if (!min_value.empty()) {
		out += L">=";
		out += min_value;
	} else {
		out += L"<=";
		out += max_value;
	}
	return out;
}

std::wstring AdvancedDateToken(const wchar_t* function, const AdvancedDateRange& range)
{
	if (!range.m_bMinEnabled && !range.m_bMaxEnabled) return std::wstring();
	std::wstring out = function;
	out += L':';
	if (range.m_bMinEnabled && range.m_bMaxEnabled) {
		out += AdvancedFormatDate(range.m_Min);
		out += L"..";
		out += AdvancedFormatDate(range.m_Max);
	} else if (range.m_bMinEnabled) {
		out += L">=";
		out += AdvancedFormatDate(range.m_Min);
	} else {
		out += L"<=";
		out += AdvancedFormatDate(range.m_Max);
	}
	return out;
}

} // namespace

std::wstring ComposeAdvanced(const AdvancedFields& f)
{
	std::wstring text;
	struct ModifierState {
		bool case_sensitive = false;
		bool whole_word = false;
		bool diacritics = false;
	} state;

	// Everything modifiers change the global matching mode, so emit an explicit
	// on/off prefix whenever a field group needs a different mode than the
	// previous group.
	const auto take_modifiers = [&state](bool match_case, bool whole, bool diacritics) {
		std::wstring prefix;
		if (match_case != state.case_sensitive) {
			prefix += match_case ? L"case:" : L"nocase:";
			state.case_sensitive = match_case;
		}
		if (whole != state.whole_word) {
			prefix += whole ? L"wholeword:" : L"nowholeword:";
			state.whole_word = whole;
		}
		if (diacritics != state.diacritics) {
			prefix += diacritics ? L"diacritics:" : L"nodiacritics:";
			state.diacritics = diacritics;
		}
		return prefix;
	};
	const auto append = [&text](const std::wstring& token) {
		if (token.empty()) return;
		text += token;
		text += L' ';
	};

	if (!f.m_wstrFilterSearch.empty()) append(f.m_wstrFilterSearch);
	if (!f.m_wstrAllWords.empty()) {
		append(take_modifiers(f.m_bAllCase, f.m_bAllWhole, f.m_bAllDiacritics) +
			   f.m_wstrAllWords);
	}
	if (!f.m_wstrExactPhrase.empty()) {
		append(take_modifiers(f.m_bExactCase, f.m_bExactWhole, f.m_bExactDiacritics) +
			   AdvancedQuote(f.m_wstrExactPhrase, false));
	}
	if (!f.m_wstrAnyWords.empty()) {
		append(take_modifiers(f.m_bAnyCase, f.m_bAnyWhole, f.m_bAnyDiacritics) +
			   AdvancedOrWords(f.m_wstrAnyWords));
	}
	if (!f.m_wstrNoneWords.empty()) {
		append(take_modifiers(f.m_bNoneCase, f.m_bNoneWhole, f.m_bNoneDiacritics) +
			   AdvancedNotWords(f.m_wstrNoneWords));
	}
	if (!f.m_wstrExtension.empty()) {
		append(take_modifiers(f.m_bExtCase, false, f.m_bExtDiacritics) + L"ext:" +
			   AdvancedQuote(f.m_wstrExtension, false));
	}

	const auto size_token = [](const std::wstring& value, const std::wstring& unit,
							   bool minimum) -> std::wstring {
		const std::wstring trimmed = AdvancedTrim(value);
		if (trimmed.empty()) return std::wstring();
		std::wstring suffix = unit;
		for (wchar_t& ch : suffix) {
			ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
		}
		if (suffix == L"bytes") suffix.clear();
		return std::wstring(L"size:") + (minimum ? L">=" : L"<=") + trimmed + suffix;
	};
	append(size_token(f.m_wstrSizeMin, f.m_wstrSizeMinUnit, true));
	append(size_token(f.m_wstrSizeMax, f.m_wstrSizeMaxUnit, false));

	switch (f.m_nTypeIndex) {
	case 1:
		append(L"file:");
		break;
	case 2:
		append(L"ext:");
		break;
	case 3:
		append(L"folder:");
		break;
	case 4:
		append(L"empty:");
		break;
	case 5:
		append(L"root:");
		break;
	default:
		break;
	}

	if (!f.m_wstrInFile.empty()) {
		static const wchar_t* const kContentPrefix[] = {
			L"content:", L"ansicontent:", L"utf8content:", L"utf16content:", L"utf16becontent:"};
		const int index =
			(f.m_nContentTypeIndex >= 0 && f.m_nContentTypeIndex < 5) ? f.m_nContentTypeIndex : 0;
		append(take_modifiers(f.m_bInFileCase, f.m_bInFileWhole, f.m_bInFileDiacritics) +
			   kContentPrefix[index] + AdvancedQuote(f.m_wstrInFile, false));
	}

	if (!f.m_wstrLocated.empty()) {
		std::wstring path = AdvancedTrim(f.m_wstrLocated);
		while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) {
			path.pop_back();
		}
		if (f.m_bIncludeSubfolders) {
			// A path restricted with path: includes subfolders; a quoted trailing
			// backslash is parsed as an escaped quote and matches nothing.
			append(L"path:" + AdvancedQuote(path, false));
		} else {
			append(L"parent:" + AdvancedQuote(path, false));
		}
	}

	{
		std::wstring attributes;
		if (f.m_bAttributeArchive) attributes += L'A';
		if (f.m_bAttributeCompressed) attributes += L'C';
		if (f.m_bAttributeDirectory) attributes += L'D';
		if (f.m_bAttributeEncrypted) attributes += L'E';
		if (f.m_bAttributeHidden) attributes += L'H';
		if (f.m_bAttributeNotContentIndexed) attributes += L'I';
		if (f.m_bAttributeReparsePoint) attributes += L'L';
		if (f.m_bAttributeNormal) attributes += L'N';
		if (f.m_bAttributeOffline) attributes += L'O';
		if (f.m_bAttributeSparse) attributes += L'P';
		if (f.m_bAttributeReadOnly) attributes += L'R';
		if (f.m_bAttributeSystem) attributes += L'S';
		if (f.m_bAttributeTemporary) attributes += L'T';
		if (f.m_bAttributeDevice) attributes += L'V';
		if (!attributes.empty()) append(L"attrib:" + attributes);
	}

	if (!f.m_wstrRegex.empty()) {
		append(take_modifiers(f.m_bRegexCase, false, false) + L"regex:" +
			   AdvancedQuote(f.m_wstrRegex, false));
	}

	append(AdvancedNumberRange(f.m_bLengthIncludePath ? L"pathlen" : L"len",
							   f.m_wstrLengthMin, f.m_wstrLengthMax));
	append(AdvancedNumberRange(L"depth", f.m_wstrDepthMin, f.m_wstrDepthMax));

	if (!f.m_wstrChildName.empty()) {
		append(take_modifiers(f.m_bChildCase, f.m_bChildWhole, f.m_bChildDiacritics) +
			   L"child:" + AdvancedQuote(f.m_wstrChildName, false));
	}
	append(AdvancedNumberRange(L"childcount", f.m_wstrChildCountMin, f.m_wstrChildCountMax));
	append(AdvancedNumberRange(L"childfilecount", f.m_wstrChildFileMin, f.m_wstrChildFileMax));
	append(AdvancedNumberRange(L"childfoldercount", f.m_wstrChildFolderMin,
							   f.m_wstrChildFolderMax));
	append(AdvancedNumberRange(L"runcount", f.m_wstrRunCountMin, f.m_wstrRunCountMax));
	append(AdvancedDateToken(L"dm", f.m_DateModified));
	append(AdvancedDateToken(L"dc", f.m_DateCreated));
	append(AdvancedDateToken(L"da", f.m_DateAccessed));
	append(AdvancedDateToken(L"rc", f.m_DateRecentlyChanged));
	append(AdvancedDateToken(L"dr", f.m_DateRun));

	if (f.m_bDupeName) append(L"dupe:");
	if (f.m_bDupeSize) append(L"sizedupe:");
	if (f.m_bDupeDateModified) append(L"dmdupe:");
	if (f.m_bDupeDateCreated) append(L"dcdupe:");
	if (f.m_bDupeDateAccessed) append(L"dadupe:");
	if (f.m_bDupeAttributes) append(L"attribdupe:");

	if (!f.m_wstrFileListNames.empty()) {
		append(take_modifiers(f.m_bFileListCase, f.m_bFileListWhole, f.m_bFileListDiacritics) +
			   L"filelist:" + AdvancedQuote(f.m_wstrFileListNames, false));
	}
	if (!f.m_wstrFileListFilename.empty()) {
		append(take_modifiers(f.m_bFileListCase, f.m_bFileListWhole, f.m_bFileListDiacritics) +
			   L"filelistfilename:" + AdvancedQuote(f.m_wstrFileListFilename, false));
	}

	if (!f.m_wstrAdditional.empty()) {
		text += f.m_wstrAdditional;
		text += L' ';
	}
	return text;
}

struct AdvancedSyntaxField {
	const wchar_t* m_pName;
	const wchar_t* m_pSample;
	const wchar_t* m_pPage;
	int m_nControlId;
	const wchar_t* m_pHelp;
};

constexpr AdvancedSyntaxField kAdvancedSyntaxFields[] = {
	{L"dupeattrib:", L"dupeattrib:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same attributes."},
	{L"attribdupe:", L"attribdupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same attributes."},
	{L"attributesdupe:", L"attributesdupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same attributes."},
	{L"dupeda:", L"dupeda:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date accessed."},
	{L"dadupe:", L"dadupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date accessed."},
	{L"dateaccesseddupe:", L"dateaccesseddupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date accessed."},
	{L"dupedm:", L"dupedm:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date modified."},
	{L"dmdupe:", L"dmdupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date modified."},
	{L"datemodifieddupe:", L"datemodifieddupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date modified."},
	{L"dupedc:", L"dupedc:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date created."},
	{L"dcdupe:", L"dcdupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date created."},
	{L"datecreateddupe:", L"datecreateddupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same date created."},
	{L"dupesize:", L"dupesize:<value>", L"Duplicated", 1127,
	 L"Search for duplicated sizes."},
	{L"sizedupe:", L"sizedupe:<value>", L"Duplicated", 1127, L"Search for duplicated sizes."},
	{L"dupenamepart:", L"dupenamepart:<value>", L"Duplicated", 1127,
	 L"Search for files and folders with the same name part."},
	{L"namepartdupe:", L"namepartdupe:<value>", L"Duplicated", 1127,
	 L"Search for files and folders with the same name part."},
	{L"dupe:", L"dupe:", L"Duplicated", 1127, L"Search for duplicated filenames."},
	{L"empty:", L"empty:", L"Type", 1055, L"Search for empty folders."},
	{L"root:", L"root:", L"Type", 1055, L"Search for files and folders with no parent folders."},
	{L"regex:", L"regex:<value>", L"Regular expression", 1086, L"Enable regex."},
	{L"size:", L"size:<value>", L"Size", 1063,
	 L"Search for files with the specified size in bytes."},
	{L"nosubfolders:", L"nosubfolders:<value>", L"Located in", 1032,
	 L"Exclude subfolders."},
	{L"parent:", L"parent:<value>", L"Located in", 1032,
	 L"Search for files and folders in the specified path, excluding subfolders."},
	{L"infolder:", L"infolder:<value>", L"Located in", 1032,
	 L"Search for files and folders in the specified path, excluding subfolders."},
	{L"depth:", L"depth:<value>", L"Folder depth", 1094,
	 L"Search for files and folders with the specified folder depth."},
	{L"parents:", L"parents:<value>", L"Located in", 1032,
	 L"Search for files and folders with the specified number of parent folders."},
	{L"runcount:", L"runcount:<value>", L"Run count", 1119,
	 L"Search for files and folders with the specified run count."},
	{L"count:", L"count:<value>", L"Size / Folder depth", 1063,
	 L"Limit the number of results to max."},
	{L"filelist:", L"filelist:", L"File list file name", 1136,
	 L"Search for a list of file names in the specified pipe (|) delimited file list."},
	{L"attrib:", L"attrib:<value>", L"Attributes", 1069,
	 L"Search for files and folders with the specified file attributes."},
	{L"attribute:", L"attribute:<value>", L"Attributes", 1069,
	 L"Search for files and folders with the specified file attributes."},
	{L"attributes:", L"attributes:<value>", L"Attributes", 1069,
	 L"Search for files and folders with the specified file attributes."},
	{L"startwith:", L"startwith:<value>", L"Additional search options", 1141,
	 L"Search for filenames starting with text."},
	{L"endwith:", L"endwith:<value>", L"Additional search options", 1141,
	 L"Filenames (including extension) ending with text."},
	{L"datecreated:", L"datecreated:<value>", L"Date created", 1041,
	 L"Search for files and folders with the specified date created."},
	{L"datemodified:", L"datemodified:<value>", L"Date modified", 1036,
	 L"Search for files and folders with the specified date modified."},
	{L"type:", L"type:<value>", L"Type", 1055,
	 L"Search for files and folders with the specified type."},
	{L"filelistfilename:", L"filelistfilename:<value>", L"File list file name", 1136,
	 L"Search for files and folders belonging to the file list filename."},
	{L"genre:", L"genre:<value>", L"Additional search options", 1141,
	 L"Search media for genre metadata."},
	{L"comment:", L"comment:<value>", L"Additional search options", 1141,
	 L"Search media for comment metadata."},
	{L"album:", L"album:<value>", L"Additional search options", 1141,
	 L"Search media for album metadata."},
	{L"artist:", L"artist:<value>", L"Additional search options", 1141,
	 L"Search media for artist metadata."},
	{L"title:", L"title:<value>", L"Additional search options", 1141,
	 L"Search media for title metadata."},
	{L"year:", L"year:<value>", L"Additional search options", 1141,
	 L"Search media for year metadata."},
	{L"track:", L"track:<value>", L"Additional search options", 1141,
	 L"Find media files with the specified track number."},
	{L"orientation:", L"orientation:<value>", L"Additional search options", 1141,
	 L"Search for images with the specified orientation (landscape or portrait)."},
	{L"dimensions:", L"dimensions:<value>", L"Additional search options", 1141,
	 L"Find images with the specified width and height."},
	{L"dimension:", L"dimension:<value>", L"Additional search options", 1141,
	 L"Find images with the specified width and height."},
	{L"bitdepth:", L"bitdepth:<value>", L"Additional search options", 1141,
	 L"Find images with the specified bits per pixel."},
	{L"high:", L"high:<value>", L"Additional search options", 1141,
	 L"Find images with the specified height in pixels."},
	{L"height:", L"height:<value>", L"Additional search options", 1141,
	 L"Find images with the specified height in pixels."},
	{L"wide:", L"wide:<value>", L"Additional search options", 1141,
	 L"Find images with the specified width in pixels."},
	{L"width:", L"width:<value>", L"Additional search options", 1141,
	 L"Find images with the specified width in pixels."},
	{L"utf8content:", L"utf8content:<value>", L"In file", 1025,
	 L"Search UTF-8 file content for text."},
	{L"utf16becontent:", L"utf16becontent:<value>", L"In file", 1025,
	 L"Search UTF-16 Big Endian file content for text."},
	{L"utf16lecontent:", L"utf16lecontent:<value>", L"In file", 1025,
	 L"Search UTF-16 Little Endian file content for text."},
	{L"utf16content:", L"utf16content:<value>", L"In file", 1025,
	 L"Search UTF-16 file content for text."},
	{L"contentw:", L"contentw:<value>", L"In file / Content type", 1025,
	 L"Search UTF-16 file content for text."},
	{L"unicodecontent:", L"unicodecontent:<value>", L"In file / Content type", 1025,
	 L"Search UTF-16 file content for text."},
	{L"wcharcontent:", L"wcharcontent:<value>", L"In file / Content type", 1025,
	 L"Search UTF-16 file content for text."},
	{L"contenta:", L"contenta:<value>", L"In file / Content type", 1025,
	 L"Search ANSI file content for text."},
	{L"ansicontent:", L"ansicontent:<value>", L"In file", 1025,
	 L"Search ANSI file content for text."},
	{L"content:", L"content:<value>", L"In file", 1025,
	 L"Search file content for text."},
	{L"child:", L"child:<value>", L"Folders with a child...", 1097,
	 L"Search for folders that contain a child with a matching filename."},
	{L"childcount:", L"childcount:<value>", L"Folders with this many...", 1102,
	 L"Search for folders that contain the specified number of subfolders and files."},
	{L"childfilecount:", L"childfilecount:<value>", L"Folders with this many files", 1106,
	 L"Search for folders that contain the specified number of files."},
	{L"childfoldercount:", L"childfoldercount:<value>", L"Folders with this many subfolders", 1110,
	 L"Search for folders that contain the specified number of subfolders."},
	{L"apos:", L"apos:<value>", L"Additional search options", 1141, L"Literal apostrophe (')"},
	{L"quot:", L"quot:<value>", L"Additional search options", 1141, L"Literal double quote (\")"},
	{L"dateaccessed:", L"dateaccessed:<value>", L"Date last accessed", 1046,
	 L"Search for files and folders with the specified date accessed."},
	{L"recentchange:", L"recentchange:<value>", L"Date recently changed", 1051,
	 L"Search for files and folders with the specified recently changed date."},
	{L"shell:", L"shell:", L"Additional search options", 1141,
	 L"Search for a known shell folder name, including subfolders and files."},
	{L"nowildcards:", L"nowildcards:", L"Additional search options", 1141,
	 L"Disable wildcards."},
	{L"wildcards:", L"wildcards:<value>", L"Additional search options", 1141, L"Enable wildcards."},
	{L"ascii:", L"ascii:<value>", L"Additional search options", 1141,
	 L"Enable fast ASCII case comparisons."},
	{L"noascii:", L"noascii:<value>", L"Additional search options", 1141,
	 L"Disable fast ASCII case comparisons."},
	{L"utf8:", L"utf8:<value>", L"Additional search options", 1141,
	 L"Disable fast ASCII case comparisons."},
	{L"nowholewords:", L"nowholewords:", L"Additional search options", 1141,
	 L"Disable whole-word matching."},
	{L"noww:", L"noww:", L"Additional search options", 1141,
	 L"Disable whole-word matching."},
	{L"nowholeword:", L"nowholeword:", L"Additional search options", 1141,
	 L"Disable whole-word matching."},
	{L"wholewords:", L"wholewords:<value>", L"Additional search options", 1141,
	 L"Match whole words only."},
	{L"wholeword:", L"wholeword:<value>", L"Additional search options", 1141,
	 L"Match whole words only."},
	{L"nodiacritics:", L"nodiacritics:", L"Additional search options", 1141,
	 L"Disable diacritical mark matching."},
	{L"diacritics:", L"diacritics:<value>", L"Additional search options", 1141,
	 L"Match diacritical marks."},
	{L"noregex:", L"noregex:", L"Additional search options", 1141,
	 L"Disable regex."},
	{L"nofilterregex:", L"nofilterregex:<value>", L"Additional search options", 1141,
	 L"Disable regex for the filter."},
	{L"filterregex:", L"filterregex:<value>", L"Regular expression", 1086,
	 L"Enable regex for the filter."},
	{L"nofilterdiacritics:", L"nofilterdiacritics:<value>", L"Additional search options", 1141,
	 L"Disable diacritical mark matching for the filter."},
	{L"filterdiacritics:", L"filterdiacritics:<value>", L"Additional search options", 1141,
	 L"Match diacritical marks for the filter."},
	{L"nofilterwholeword:", L"nofilterwholeword:<value>", L"Additional search options", 1141,
	 L"Disable whole-word matching for the filter."},
	{L"filterwholeword:", L"filterwholeword:<value>", L"Additional search options", 1141,
	 L"Match whole words only for the filter."},
	{L"nofilterpath:", L"nofilterpath:<value>", L"Additional search options", 1141,
	 L"Disable path matching for the filter."},
	{L"filterpath:", L"filterpath:<value>", L"Additional search options", 1141,
	 L"Match path and file name for the filter."},
	{L"nofiltercase:", L"nofiltercase:<value>", L"Additional search options", 1141,
	 L"Disable case matching for the filter."},
	{L"filtercase:", L"filtercase:<value>", L"Additional search options", 1141,
	 L"Match case for the filter."},
	{L"nocase:", L"nocase:", L"Additional search options", 1141,
	 L"Disable match case."},
	{L"case:", L"case:<value>", L"Additional search options", 1141, L"Match case."},
	{L"nopath:", L"nopath:", L"Additional search options", 1141,
	 L"Disable path matching."},
	{L"path:", L"path:<value>", L"Additional search options", 1141, L"Match path and file name."},
	{L"nofolderonly:", L"nofolderonly:", L"Additional search options", 1141,
	 L"Disable folders-only matching."},
	{L"nofileonly:", L"nofileonly:", L"Additional search options", 1141,
	 L"Disable files-only matching."},
	{L"nofiles:", L"nofiles:", L"Additional search options", 1141,
	 L"Exclude files."},
	{L"folder:", L"folder:", L"Additional search options", 1141, L"Match folders only."},
	{L"folders:", L"folders:", L"Additional search options", 1141,
	 L"Match folders only."},
	{L"nofolders:", L"nofolders:", L"Additional search options", 1141,
	 L"Exclude folders."},
	{L"files:", L"files:", L"Additional search options", 1141,
	 L"Match files only."},
	{L"file:", L"file:", L"Additional search options", 1141, L"Match files only."},
	{L"noexact:", L"noexact:", L"Additional search options", 1141,
	 L"Disable exact matching."},
	{L"nowfn:", L"nowfn:<value>", L"Additional search options", 1141,
	 L"Disable whole filename matching."},
	{L"nowholefilename:", L"nowholefilename:<value>", L"Additional search options", 1141,
	 L"Disable whole filename matching."},
	{L"exact:", L"exact:", L"Additional search options", 1141,
	 L"Enable exact matching."},
	{L"wholefilename:", L"wholefilename:<value>", L"Additional search options", 1141,
	 L"Match the whole filename."},
	{L"daterun:", L"daterun:<value>", L"Date run", 1124,
	 L"Search for files and folders with the specified date run."},
	{L"range:", L"range:<value>", L"Additional search options", 1141,
	 L"Search within a numeric range."},
	{L"authorization:", L"authorization:<value>", L"Additional search options", 1141,
	 L"HTTP authorization header."},
	{L"Duplicated:", L"Duplicated:<value>", L"Additional search options", 1141,
	 L"Non-query string reserved for other uses."},
	{L"Search:", L"Search:<value>", L"Additional search options", 1141,
	 L"Non-query string reserved for other uses."},
	{L"Sample:", L"Sample:<value>", L"Additional search options", 1141,
	 L"Non-query string reserved for other uses."},
	{L"about:", L"about:<value>", L"Additional search options", 1141,
	 L"Open an about page."},
	{L"attributedupe:", L"attributedupe:<value>", L"Duplicated", 1127,
	 L"Find files and folders with the same attributes."},
	{L"http:", L"http:<value>", L"Additional search options", 1141,
	 L"Non-query string reserved for other uses."},
};
constexpr size_t kAdvancedSyntaxFieldCount =
	sizeof(kAdvancedSyntaxFields) / sizeof(kAdvancedSyntaxFields[0]);
static_assert(kAdvancedSyntaxFieldCount == 121, "SETTINGS_AND_CLI appendix 2: there must be 121 xxx: prefixes");

size_t AdvancedSyntaxFieldCount()
{
	return kAdvancedSyntaxFieldCount;
}
const wchar_t* AdvancedSyntaxFieldName(size_t i)
{
	return (i < kAdvancedSyntaxFieldCount) ? kAdvancedSyntaxFields[i].m_pName : nullptr;
}

void AdvancedLayout(HWND dlg, HWND page)
{
	const int dpi = ThemeGetDpi(dlg);
	RECT client{};
	::GetClientRect(dlg, &client);
	int nButtonH = ::MulDiv(22, dpi, 96);
	int nButtonY = static_cast<int>(client.bottom) - ::MulDiv(36, dpi, 96);
	const int nCancelX = static_cast<int>(client.right) - ::MulDiv(87, dpi, 96);
	const int nOkX = nCancelX - ::MulDiv(81, dpi, 96);
	const int nButtonW = ::MulDiv(74, dpi, 96);
	if (HWND ok = ::GetDlgItem(dlg, IDOK)) {
		::SetWindowPos(ok, nullptr, nOkX, nButtonY, nButtonW, nButtonH,
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (HWND cancel = ::GetDlgItem(dlg, IDCANCEL)) {
		::SetWindowPos(cancel, nullptr, nCancelX, nButtonY, nButtonW, nButtonH,
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (page) {
		int nPageH = static_cast<int>(client.bottom) - ::MulDiv(48, dpi, 96);
		if (nPageH < ::MulDiv(64, dpi, 96)) {
			nPageH = ::MulDiv(64, dpi, 96);
		}
		::SetWindowPos(page, nullptr, 0, 0, static_cast<int>(client.right), nPageH,
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void AdvancedFillTypeCombo(HWND container, const wchar_t* const* items, int count)
{
	HWND combo_ex = ::GetDlgItem(container, 1055);
	if (!combo_ex) {
		return;
	}
	struct ComboExItem {
		UINT m_nMask;
		INT_PTR m_iItem;
		LPWSTR m_pText;
		int m_nTextMax;
		int m_iImage;
		int m_iSelectedImage;
		int m_iOverlay;
		int m_iIndent;
		LPARAM m_lParam;
	};
	constexpr UINT kCbemInsertItemW = WM_USER + 11;
	constexpr UINT kCbeifText = 0x0001;
	bool inserted = false;
	for (int i = 0; i < count; ++i) {
		ComboExItem item{};
		item.m_nMask = kCbeifText;
		item.m_iItem = i;
		item.m_pText = const_cast<LPWSTR>(items[i]);
		item.m_nTextMax = -1;
		if (::SendMessageW(combo_ex, kCbemInsertItemW, 0, reinterpret_cast<LPARAM>(&item)) >= 0) {
			inserted = true;
		}
	}
	if (inserted) {
		::SendMessageW(combo_ex, CB_SETCURSEL, 0, 0);
		return;
	}
	const HWND inner = reinterpret_cast<HWND>(::SendMessageW(combo_ex, WM_USER + 6, 0, 0));
	if (!inner) {
		return;
	}
	for (int i = 0; i < count; ++i) {
		::SendMessageW(inner, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
	}
	::SendMessageW(inner, CB_SETCURSEL, 0, 0);
}

INT_PTR CALLBACK AdvancedProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<AdvancedContext*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG: {
		ctx = reinterpret_cast<AdvancedContext*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));

		DialogTemplateBuilder page(
			WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_VSCROLL | DS_CONTROL, 0, L"", 0, 0,
			580, 410, kPageFontPointSize, kFontFace);
		page.DisableFontCompensation();
		BuildAdvancedPageTemplate(page);
		HWND container = ::CreateDialogIndirectParamW(
			::GetModuleHandleW(nullptr), page.GetTemplateData(), dlg, AdvancedPageProc, 0);
		if (container) {
			::SetWindowLongW(container, GWL_ID, 1000);
			::ShowWindow(container, SW_SHOW);
		}
		ForceDialogPixelSize(dlg, 743, 620);
		AdvancedLayout(dlg, container);
		static bool focus_class_registered = false;
		if (!focus_class_registered) {
			WNDCLASSEXW cls{};
			cls.cbSize = sizeof(cls);
			cls.lpfnWndProc = ::DefWindowProcW;
			cls.hInstance = ::GetModuleHandleW(nullptr);
			cls.lpszClassName = kAdvancedFocusClass;
			::RegisterClassExW(&cls);
			focus_class_registered = true;
		}

		::CreateWindowExW(0, kAdvancedFocusClass, kAdvancedFocusClass, WS_CHILD, 0, 0, 0, 0, dlg,
						  reinterpret_cast<HMENU>(1001), ::GetModuleHandleW(nullptr), nullptr);

		if (container) {
			const auto fill_combo = [container](int id, const wchar_t* text) {
				HWND combo = ::GetDlgItem(container, id);
				if (!combo || !text) {
					return;
				}
				::SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
				::SendMessageW(combo, CB_SETCURSEL, 0, 0);
			};

			const auto fill_items = [container](int id, const wchar_t* const* items, int count) {
				HWND combo = ::GetDlgItem(container, id);
				if (!combo) {
					return;
				}
				for (int i = 0; i < count; ++i) {
					::SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
				}
				::SendMessageW(combo, CB_SETCURSEL, 0, 0);
			};
			static const wchar_t* const kContentTypes[] = {L"Auto detect", L"ANSI", L"UTF-8",
														   L"UTF-16", L"UTF-16 big endian"};
			static const wchar_t* const kFilters[] = {L"Everything", L"Audio",		L"Compressed",
													  L"Document",	 L"Executable", L"Folder",
													  L"Picture",	 L"Video"};
			static const wchar_t* const kTypes[] = {L"(All Files and Folders)", L"All File Types",
													L"Files with no Extension", L"Folders",
													L"Empty Folders",			L"Roots"};
			static const wchar_t* const kUnits[] = {L"Bytes", L"KB", L"MB", L"GB"};
			fill_items(1030, kContentTypes, 5);
			fill_items(1057, kFilters, 8);
			fill_items(1064, kUnits, 4);
			fill_items(1067, kUnits, 4);
			AdvancedFillTypeCombo(container, kTypes, 6);

			::SendDlgItemMessageW(container, 1064, CB_SETCURSEL, 2, 0);
			::SendDlgItemMessageW(container, 1067, CB_SETCURSEL, 2, 0);
		}
		if (ctx) {
			ctx->m_hPage = container;
		}

		if (container && ctx && ctx->m_pValue) {
			::SetDlgItemTextW(container, 1004, ctx->m_pValue->c_str());
		}
		if (container) {
			::CheckDlgButton(container, 1034, BST_CHECKED);
			for (const int nId : {1036, 1038, 1041, 1043, 1046, 1048, 1051, 1053, 1124,
								 1126})
			{
				if (HWND picker = ::GetDlgItem(container, nId)) {
					::SendMessageW(picker, DTM_SETSYSTEMTIME, GDT_NONE, 0);
				}
			}
			AdvancedPagePrepare(container);
		}
		::SetFocus(::GetDlgItem(container ? container : dlg, 1004));
		return FALSE;
	}
	case WM_SIZE:
		if (ctx && ctx->m_hPage) {
			AdvancedLayout(dlg, ctx->m_hPage);
		}
		return TRUE;
	case WM_GETMINMAXINFO: {
		auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
		const int dpi = ThemeGetDpi(dlg);
		info->ptMinTrackSize.x = ::MulDiv(594, dpi, 96);
		info->ptMinTrackSize.y = ::MulDiv(496, dpi, 96);
		return TRUE;
	}
	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		if (id == IDOK) {
			if (ctx && ctx->m_pValue) {
				HWND page = ctx->m_hPage ? ctx->m_hPage : dlg;
				const auto get_text = [page](int id) {
					wchar_t buffer[2048] = {};
					const int count =
						::GetDlgItemTextW(page, id, buffer, static_cast<int>(std::size(buffer)));
					return std::wstring(buffer, static_cast<size_t>(count > 0 ? count : 0));
				};
				const auto get_check = [page](int id) {
					return ::IsDlgButtonChecked(page, id) == BST_CHECKED;
				};
				const auto get_combo = [page](int id) {
					const int index =
						static_cast<int>(::SendDlgItemMessageW(page, id, CB_GETCURSEL, 0, 0));
					return index < 0 ? 0 : index;
				};
				const auto get_date = [page](int id, AdvancedDateRange* range, bool minimum) {
					if (!range) return;
					SYSTEMTIME value{};
					if (::SendDlgItemMessageW(page, id, DTM_GETSYSTEMTIME, 0,
											  reinterpret_cast<LPARAM>(&value)) == GDT_VALID) {
						if (minimum) {
							range->m_bMinEnabled = true;
							range->m_Min = value;
						} else {
							range->m_bMaxEnabled = true;
							range->m_Max = value;
						}
					}
				};

				AdvancedFields fields;
				fields.m_wstrAllWords = get_text(1004);
				fields.m_bAllCase = get_check(1005);
				fields.m_bAllWhole = get_check(1007);
				fields.m_bAllDiacritics = get_check(1006);
				fields.m_wstrExactPhrase = get_text(1009);
				fields.m_bExactCase = get_check(1010);
				fields.m_bExactWhole = get_check(1012);
				fields.m_bExactDiacritics = get_check(1011);
				fields.m_wstrAnyWords = get_text(1014);
				fields.m_bAnyCase = get_check(1015);
				fields.m_bAnyWhole = get_check(1017);
				fields.m_bAnyDiacritics = get_check(1016);
				fields.m_wstrNoneWords = get_text(1019);
				fields.m_bNoneCase = get_check(1020);
				fields.m_bNoneWhole = get_check(1022);
				fields.m_bNoneDiacritics = get_check(1021);
				fields.m_wstrInFile = get_text(1025);
				fields.m_bInFileCase = get_check(1026);
				fields.m_bInFileWhole = get_check(1028);
				fields.m_bInFileDiacritics = get_check(1027);
				fields.m_nContentTypeIndex = get_combo(1030);
				fields.m_wstrLocated = get_text(1032);
				fields.m_bIncludeSubfolders = get_check(1034);
				fields.m_wstrExtension = get_text(1059);
				fields.m_bExtCase = get_check(1060);
				fields.m_bExtDiacritics = get_check(1061);
				fields.m_wstrSizeMin = get_text(1063);
				fields.m_wstrSizeMinUnit = get_text(1064);
				fields.m_wstrSizeMax = get_text(1066);
				fields.m_wstrSizeMaxUnit = get_text(1067);
				fields.m_bAttributeArchive = get_check(1070);
				fields.m_bAttributeCompressed = get_check(1071);
				fields.m_bAttributeDirectory = get_check(1072);
				fields.m_bAttributeEncrypted = get_check(1073);
				fields.m_bAttributeHidden = get_check(1074);
				fields.m_bAttributeNotContentIndexed = get_check(1075);
				fields.m_bAttributeReparsePoint = get_check(1076);
				fields.m_bAttributeNormal = get_check(1077);
				fields.m_bAttributeOffline = get_check(1078);
				fields.m_bAttributeSparse = get_check(1079);
				fields.m_bAttributeReadOnly = get_check(1080);
				fields.m_bAttributeSystem = get_check(1081);
				fields.m_bAttributeTemporary = get_check(1082);
				fields.m_bAttributeDevice = get_check(1083);
				fields.m_wstrRegex = get_text(1086);
				fields.m_bRegexCase = get_check(1087);
				fields.m_wstrLengthMin = get_text(1089);
				fields.m_wstrLengthMax = get_text(1091);
				fields.m_bLengthIncludePath = get_check(1092);
				fields.m_wstrDepthMin = get_text(1094);
				fields.m_wstrDepthMax = get_text(1096);
				fields.m_wstrChildName = get_text(1098);
				fields.m_bChildCase = get_check(1099);
				fields.m_bChildWhole = get_check(1101);
				fields.m_bChildDiacritics = get_check(1100);
				fields.m_wstrChildCountMin = get_text(1103);
				fields.m_wstrChildCountMax = get_text(1105);
				fields.m_wstrChildFileMin = get_text(1107);
				fields.m_wstrChildFileMax = get_text(1109);
				fields.m_wstrChildFolderMin = get_text(1111);
				fields.m_wstrChildFolderMax = get_text(1113);
				fields.m_wstrRunCountMin = get_text(1120);
				fields.m_wstrRunCountMax = get_text(1122);
				get_date(1036, &fields.m_DateModified, true);
				get_date(1038, &fields.m_DateModified, false);
				get_date(1041, &fields.m_DateCreated, true);
				get_date(1043, &fields.m_DateCreated, false);
				get_date(1046, &fields.m_DateAccessed, true);
				get_date(1048, &fields.m_DateAccessed, false);
				get_date(1051, &fields.m_DateRecentlyChanged, true);
				get_date(1053, &fields.m_DateRecentlyChanged, false);
				get_date(1124, &fields.m_DateRun, true);
				get_date(1126, &fields.m_DateRun, false);
				fields.m_bDupeName = get_check(1128);
				fields.m_bDupeSize = get_check(1129);
				fields.m_bDupeDateModified = get_check(1130);
				fields.m_bDupeDateCreated = get_check(1131);
				fields.m_bDupeDateAccessed = get_check(1132);
				fields.m_bDupeAttributes = get_check(1133);
				fields.m_wstrFileListFilename = get_text(1115);
				fields.m_bFileListCase = get_check(1116);
				fields.m_bFileListWhole = get_check(1118);
				fields.m_bFileListDiacritics = get_check(1117);
				fields.m_wstrFileListNames = get_text(1136);
				fields.m_bFileListCase = get_check(1138) || fields.m_bFileListCase;
				fields.m_bFileListDiacritics = get_check(1139) || fields.m_bFileListDiacritics;
				fields.m_nTypeIndex = get_combo(1055);
				if (ctx->m_pSettings) {
					const std::wstring filter_name = get_text(1057);
					if (!filter_name.empty()) {
						for (const FilterEntry& filter : ctx->m_pSettings->filters) {
							if (::_wcsicmp(filter.name.c_str(), filter_name.c_str()) == 0) {
								fields.m_wstrFilterSearch = filter.search;
								break;
							}
						}
					}
				}
				fields.m_wstrAdditional = get_text(1141);
				*ctx->m_pValue = ComposeAdvanced(fields);
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

struct OrganizeContext {
	std::vector<SearchEntry>* m_pEntries = nullptr;
	bool m_bIsFilter = false;
};

struct EntryEditContext {
	SearchEntry* m_pEntry = nullptr;
	bool m_bAccepted = false;
};

struct EntryLayoutItem {
	int m_nId;
	int m_nX;
	int m_nY;
	int m_nW;
	int m_nH;
};

void LayoutEntryDialog(HWND dlg)
{
	const bool bookmark = ::GetDlgItem(dlg, 1029) != nullptr;
	static const EntryLayoutItem kFilter[] = {
		{2001, 15, 40, 36, 14},	 {1000, 51, 38, 340, 21}, {1001, 15, 64, 376, 14},
		{1002, 15, 86, 376, 14}, {1003, 15, 107, 376, 14}, {1004, 15, 128, 376, 14},
		{1005, 15, 148, 376, 14}, {2002, 15, 172, 42, 14},	{1006, 56, 170, 334, 21},
		{2003, 15, 200, 92, 14}, {1007, 107, 196, 284, 21}, {2004, 15, 227, 92, 14},
		{1008, 107, 224, 284, 21}, {IDOK, 235, 256, 74, 22}, {IDCANCEL, 315, 256, 74, 22},
	};
	static const EntryLayoutItem kBookmark[] = {
		{2001, 14, 40, 36, 14},	  {1000, 50, 37, 340, 21},
		{1001, 14, 64, 166, 14},  {1002, 180, 64, 210, 14},
		{1003, 14, 85, 166, 14},  {1004, 180, 85, 210, 14},
		{1005, 14, 106, 166, 14}, {1006, 180, 106, 210, 14},
		{1007, 14, 127, 166, 14}, {1008, 180, 127, 210, 14},
		{1009, 14, 148, 166, 14}, {1010, 180, 148, 210, 14},
		{1029, 14, 172, 112, 14}, {1013, 126, 169, 264, 21},
		{1025, 14, 199, 112, 14}, {1026, 126, 196, 264, 19},
		{1011, 14, 226, 112, 14}, {1012, 126, 223, 264, 19},
		{1027, 14, 253, 112, 14}, {1028, 126, 250, 264, 19},
		{1014, 14, 277, 376, 14}, {1015, 14, 302, 376, 14},
		{1016, 14, 331, 78, 14},  {1017, 93, 328, 216, 21},
		{1018, 315, 327, 74, 22}, {1019, 14, 360, 78, 14},
		{1020, 93, 357, 156, 21}, {1021, 255, 360, 50, 14},
		{1022, 305, 356, 85, 19}, {2003, 14, 392, 92, 14},
		{1023, 106, 389, 284, 21}, {2004, 14, 419, 92, 14},
		{1024, 106, 416, 284, 21}, {IDOK, 234, 449, 74, 22},
		{IDCANCEL, 315, 449, 74, 22},
	};
	RECT dialog_rect{};
	::GetWindowRect(dlg, &dialog_rect);
	POINT client_origin{0, 0};
	::ClientToScreen(dlg, &client_origin);
	const int origin_x = client_origin.x - dialog_rect.left;
	const int origin_y = client_origin.y - dialog_rect.top;
	const double scale_x = static_cast<double>(dialog_rect.right - dialog_rect.left) / 405.0;
	const double scale_y =
		static_cast<double>(dialog_rect.bottom - dialog_rect.top) / (bookmark ? 486.0 : 294.0);
	const EntryLayoutItem* items = bookmark ? kBookmark : kFilter;
	const size_t count = bookmark ? std::size(kBookmark) : std::size(kFilter);
	for (size_t i = 0; i < count; ++i) {
		HWND control = ::GetDlgItem(dlg, items[i].m_nId);
		if (!control) {
			continue;
		}
		const int x = static_cast<int>(items[i].m_nX * scale_x + 0.5) - origin_x;
		const int y = static_cast<int>(items[i].m_nY * scale_y + 0.5) - origin_y;
		const int w = static_cast<int>(items[i].m_nW * scale_x + 0.5);
		const int h = static_cast<int>(items[i].m_nH * scale_y + 0.5);
		::SetWindowPos(control, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

INT_PTR CALLBACK EntryEditProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<EntryEditContext*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	bool bookmark = false;
	int search_id = 1006;
	int macro_id = 1007;
	switch (msg) {
	case WM_INITDIALOG:
		ctx = reinterpret_cast<EntryEditContext*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		{
			wchar_t title[128] = {};
			::GetWindowTextW(dlg, title, static_cast<int>(std::size(title)));
			const bool is_filter = std::wstring(title).find(L"Filter") != std::wstring::npos;
			ForceDialogPixelSize(dlg, 506, is_filter ? 367 : 608);
		}
		bookmark = ::GetDlgItem(dlg, 1029) != nullptr;
		search_id = bookmark ? 1013 : 1006;
		macro_id = bookmark ? 1023 : 1007;
		if (ctx && ctx->m_pEntry) {
			::SetDlgItemTextW(dlg, 1000, ctx->m_pEntry->name.c_str());
			::SetDlgItemTextW(dlg, search_id, ctx->m_pEntry->search.c_str());
			::SetDlgItemTextW(dlg, macro_id, ctx->m_pEntry->macro.c_str());
		}
		{
			wchar_t name[512] = {};
			const int n = ::GetDlgItemTextW(dlg, 1000, name, static_cast<int>(std::size(name)));
			if (HWND ok = ::GetDlgItem(dlg, IDOK)) {
				::EnableWindow(ok, n > 0);
			}
		}
		if (bookmark) {
			for (int id : {1001, 1003, 1005, 1007, 1009, 1029, 1025, 1011, 1027, 1014}) {
				::CheckDlgButton(dlg, id, BST_CHECKED);
			}
			static const wchar_t* const kFilterItems[] = {L"Everything"};
			static const wchar_t* const kSortItems[] = {L"Run Count (Descending)"};
			static const wchar_t* const kViewItems[] = {L"Details"};
			static const wchar_t* const kLinkItems[] = {L"\\\\Server\\C"};
			FillComboItems(::GetDlgItem(dlg, 1026), kFilterItems, 1);
			FillComboItems(::GetDlgItem(dlg, 1012), kSortItems, 1);
			FillComboItems(::GetDlgItem(dlg, 1028), kViewItems, 1);
			FillComboItems(::GetDlgItem(dlg, 1022), kLinkItems, 1);
			for (int combo : {1026, 1012, 1028, 1022}) {
				if (HWND h = ::GetDlgItem(dlg, combo)) {
					::SendMessageW(h, CB_SETCURSEL, 0, 0);
				}
			}
			::CheckRadioButton(dlg, 1015, 1019, 1015);
			for (int id : {1017, 1018, 1020, 1021, 1022}) {
				if (HWND control = ::GetDlgItem(dlg, id)) {
					::EnableWindow(control, FALSE);
				}
			}
		}
		LayoutEntryDialog(dlg);
		::SetFocus(::GetDlgItem(dlg, 1000));
		return FALSE;
	case WM_SHOWWINDOW:
		if (wparam) {
			::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
			::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		}
		return TRUE;
	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		if ((id == 1015 || id == 1016 || id == 1019) && HIWORD(wparam) == BN_CLICKED) {
			const bool file_list = ::IsDlgButtonChecked(dlg, 1016) == BST_CHECKED;
			const bool etp = ::IsDlgButtonChecked(dlg, 1019) == BST_CHECKED;
			for (int control : {1017, 1018}) {
				if (HWND h = ::GetDlgItem(dlg, control)) {
					::EnableWindow(h, file_list);
				}
			}
			for (int control : {1020, 1021, 1022}) {
				if (HWND h = ::GetDlgItem(dlg, control)) {
					::EnableWindow(h, etp);
				}
			}
			return TRUE;
		}
		if (id == 1000 && HIWORD(wparam) == EN_CHANGE) {
			wchar_t name[512] = {};
			const int n = ::GetDlgItemTextW(dlg, 1000, name, static_cast<int>(std::size(name)));
			if (HWND ok = ::GetDlgItem(dlg, IDOK)) {
				::EnableWindow(ok, n > 0);
			}
			return TRUE;
		}
		if (id == IDOK) {
			if (ctx && ctx->m_pEntry) {
				bookmark = ::GetDlgItem(dlg, 1029) != nullptr;
				search_id = bookmark ? 1013 : 1006;
				macro_id = bookmark ? 1023 : 1007;
				ctx->m_pEntry->name = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n = ::GetDlgItemTextW(dlg, 1000, gdt_b,
														static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				ctx->m_pEntry->search = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n = ::GetDlgItemTextW(dlg, search_id, gdt_b,
														static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				ctx->m_pEntry->macro = ([&] {
					wchar_t gdt_b[2048] = {};
					const int gdt_n = ::GetDlgItemTextW(dlg, macro_id, gdt_b,
														static_cast<int>(std::size(gdt_b)));
					return std::wstring(gdt_b, static_cast<size_t>(gdt_n > 0 ? gdt_n : 0));
				}());
				ctx->m_bAccepted = true;
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

bool EditEntryDialog(HWND parent, bool is_filter, SearchEntry* entry)
{

	const bool is_new = !entry || entry->name.empty();
	const wchar_t* caption = is_filter ? (is_new ? L"New Filter" : L"Edit Filter")
									   : (is_new ? L"New Bookmark" : L"Edit Bookmark");
	DialogTemplateBuilder builder(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | DS_MODALFRAME |
			DS_SETFONT | DS_FIXEDSYS | DS_3DLOOK,
		0, caption, 0, 0, 250, is_filter ? 133 : 230, kFontPointSize, kFontFace);
	const auto add_check = [&builder](short x, short y, short w, short h, WORD id,
									  const wchar_t* text) {
		builder.AddItem(WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, x, y, w, h, id, L"Button",
						text);
	};
	const auto add_radio = [&builder](short x, short y, short w, short h, WORD id,
									  const wchar_t* text) {
		builder.AddItem(WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 0, x, y, w, h, id, L"Button",
						text);
	};

	AddStatic(builder, 8, 10, 22, 9, 2001, L"&Name:");
	AddEdit(builder, 30, 9, 207, 9, 1000, L"");
	if (is_filter) {
		add_check(12, 22, 160, 9, 1001, L"Match &case");
		add_check(12, 31, 160, 9, 1002, L"Match &whole word");
		add_check(12, 40, 160, 9, 1003, L"Match &path");
		add_check(12, 49, 160, 9, 1004, L"Match &diacritics");
		add_check(12, 58, 160, 9, 1005, L"&Regex");
		AddStatic(builder, 8, 70, 22, 9, 2002, L"&Search:");
		AddEdit(builder, 30, 69, 207, 9, 1006, L"");
		AddStatic(builder, 8, 83, 24, 9, 2003, L"&Macro:");
		AddEdit(builder, 30, 82, 207, 9, 1007, L"");
		AddStatic(builder, 8, 96, 56, 9, 2004, L"&Keyboard shortcut:");
		AddEdit(builder, 66, 95, 171, 9, 1008, L"");
		AddButton(builder, 148, 119, 27, 9, IDOK, L"OK", true);
		AddButton(builder, 185, 119, 27, 9, IDCANCEL, L"Cancel");
	} else {

		add_check(12, 22, 85, 9, 1001, L"Remember match &case:");
		add_check(12, 31, 85, 9, 1003, L"Remember match &whole word:");
		add_check(12, 40, 85, 9, 1005, L"Remember match &path:");
		add_check(12, 49, 85, 9, 1007, L"Remember match &diacritics:");
		add_check(12, 58, 85, 9, 1009, L"Remember &regex:");
		add_check(12, 67, 85, 9, 1029, L"Remember &search:");
		add_check(12, 76, 85, 9, 1025, L"Remember &filter:");
		add_check(12, 85, 85, 9, 1011, L"Remember s&ort:");
		add_check(12, 94, 85, 9, 1027, L"Remember &view:");
		add_check(12, 103, 85, 9, 1014, L"Remem&ber index:");

		add_check(100, 22, 85, 9, 1002, L"Match c&ase");
		add_check(100, 31, 85, 9, 1004, L"Match w&hole word");
		add_check(100, 40, 85, 9, 1006, L"Match pa&th");
		add_check(100, 49, 85, 9, 1008, L"Match d&iacritics");
		add_check(100, 58, 85, 9, 1010, L"Rege&x");
		AddEdit(builder, 138, 67, 100, 9, 1013, L"");
		AddCombo(builder, 138, 76, 100, 9, 1026);
		AddCombo(builder, 138, 85, 100, 9, 1012);
		AddCombo(builder, 138, 94, 100, 9, 1028);

		add_radio(12, 116, 90, 9, 1015, L"&Local database");
		add_radio(12, 127, 55, 9, 1016, L"Fil&e list:");
		AddEdit(builder, 70, 126, 110, 9, 1017, L"");
		AddButton(builder, 186, 126, 42, 9, 1018, L"Browse...", false);
		add_radio(12, 138, 55, 9, 1019, L"ETP Ser&ver:");
		AddEdit(builder, 70, 137, 110, 9, 1020, L"");
		AddStatic(builder, 186, 138, 28, 9, 1021, L"Link type:");
		AddCombo(builder, 216, 137, 22, 9, 1022);
		AddStatic(builder, 8, 190, 24, 9, 2003, L"&Macro:");
		AddEdit(builder, 30, 189, 207, 9, 1023, L"");
		AddStatic(builder, 8, 203, 56, 9, 2004, L"&Keyboard shortcut:");
		AddEdit(builder, 66, 202, 171, 9, 1024, L"");
		AddButton(builder, 148, 214, 27, 9, IDOK, L"OK", true);
		AddButton(builder, 185, 214, 27, 9, IDCANCEL, L"Cancel");
	}

	EntryEditContext context;
	context.m_pEntry = entry;
	const INT_PTR result =
		::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
								  EntryEditProc, reinterpret_cast<LPARAM>(&context));
	return result == IDOK && context.m_bAccepted;
}

constexpr wchar_t kOrgCsvHeader[] =
	L"Name,Case,Whole Word,Path,Diacritic,Regex,Sort,Descending,Filter,Search,Index,File List,Host,Link Type,Macro,Key,View";
constexpr int kOrgCsvFields = 17;

void AppendOrgCsvField(std::wstring& wstrLine, int nField, const std::wstring& wstrValue)
{
	if (nField > 0) {
		wstrLine += L',';
	}
	const bool bAlwaysQuote =
		(nField == 0 || nField == 6 || nField == 8 || nField == 9 || nField == 11 || nField == 12);
	const bool bNeedQuote =
		bAlwaysQuote || wstrValue.find_first_of(L",\"\r\n") != std::wstring::npos;
	if (!bNeedQuote) {
		wstrLine += wstrValue;
		return;
	}
	wstrLine += L'"';
	for (const wchar_t ch : wstrValue) {
		if (ch == L'"') {
			wstrLine += L'"';
		}
		wstrLine += ch;
	}
	wstrLine += L'"';
}

std::wstring BuildOrgCsvLine(const SearchEntry& refEntry)
{
	std::wstring wszAryFields[kOrgCsvFields] = {
		refEntry.name,	 L"0", L"0", L"0", L"0", L"0",			 L"Run Count", L"1", L"EVERYTHING",
		refEntry.search, L"0", L"",	 L"",  L"1", refEntry.macro, L"",		   L"0"};
	std::wstring wstrLine;
	for (int i = 0; i < kOrgCsvFields; ++i) {
		AppendOrgCsvField(wstrLine, i, wszAryFields[i]);
	}
	return wstrLine;
}

bool SplitOrgCsvLine(const std::wstring& wstrLine, std::vector<std::wstring>* pFields)
{
	if (!pFields) {
		return false;
	}
	pFields->clear();
	std::wstring wstrField;
	bool bInQuote = false;
	for (size_t i = 0; i < wstrLine.size(); ++i) {
		const wchar_t ch = wstrLine[i];
		if (bInQuote) {
			if (ch == L'"') {
				if (i + 1 < wstrLine.size() && wstrLine[i + 1] == L'"') {
					wstrField += L'"';
					++i;
				} else {
					bInQuote = false;
				}
			} else {
				wstrField += ch;
			}
		} else if (ch == L'"') {
			bInQuote = true;
		} else if (ch == L',') {
			pFields->push_back(wstrField);
			wstrField.clear();
		} else {
			wstrField += ch;
		}
	}
	pFields->push_back(wstrField);
	return true;
}

bool ReadOrgCsvFile(const std::wstring& wstrPath, std::vector<SearchEntry>* pOut,
					std::vector<std::vector<std::wstring>>* pRows)
{
	if (!pOut) {
		return false;
	}
	HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER sizeFile{};
	std::string strRaw;
	if (::GetFileSizeEx(hFile, &sizeFile)
		&& sizeFile.QuadPart > 0
		&& sizeFile.QuadPart <= (4 << 20))
	{
		strRaw.resize(static_cast<size_t>(sizeFile.QuadPart));
		DWORD dwRead = 0;
		if (!::ReadFile(hFile, strRaw.data(), static_cast<DWORD>(strRaw.size()), &dwRead, nullptr)) {
			strRaw.clear();
		} else {
			strRaw.resize(dwRead);
		}
	}
	::CloseHandle(hFile);
	if (strRaw.empty()) {
		return false;
	}
	std::wstring wstrText;
	const int nWide = ::MultiByteToWideChar(CP_ACP, 0, strRaw.data(),
											static_cast<int>(strRaw.size()), nullptr, 0);
	if (nWide <= 0) {
		return false;
	}
	wstrText.resize(static_cast<size_t>(nWide));
	::MultiByteToWideChar(CP_ACP, 0, strRaw.data(), static_cast<int>(strRaw.size()),
						  wstrText.data(), nWide);

	size_t nPos = 0;
	while (nPos <= wstrText.size()) {
		size_t nEnd = wstrText.find(L'\n', nPos);
		if (nEnd == std::wstring::npos) {
			nEnd = wstrText.size();
		}
		std::wstring wstrLine = wstrText.substr(nPos, nEnd - nPos);
		if (!wstrLine.empty() && wstrLine.back() == L'\r') {
			wstrLine.pop_back();
		}
		if (!wstrLine.empty()) {
			std::vector<std::wstring> vecFields;
			SplitOrgCsvLine(wstrLine, &vecFields);
			if (vecFields.size() >= static_cast<size_t>(kOrgCsvFields)
				&& !(vecFields[0] == L"Name"
				&& vecFields.size() > 1
				&& vecFields[1] == L"Case"))
			{
				SearchEntry refEntry;
				refEntry.name = vecFields[0];
				refEntry.search = vecFields[9];
				refEntry.macro = vecFields[14];
				pOut->push_back(refEntry);
				if (pRows) {
					pRows->push_back(vecFields);
				}
			}
		}
		if (nEnd >= wstrText.size()) {
			break;
		}
		nPos = nEnd + 1;
	}
	return true;
}

bool WriteOrgCsvFile(const std::wstring& wstrPath, const std::vector<SearchEntry>& refEntries)
{
	std::wstring wstrText = kOrgCsvHeader;
	wstrText += L"\r\n";
	for (const SearchEntry& refEntry : refEntries) {
		wstrText += BuildOrgCsvLine(refEntry);
		wstrText += L"\r\n";
	}
	const int nBytes =
		::WideCharToMultiByte(CP_ACP, 0, wstrText.data(), static_cast<int>(wstrText.size()),
							  nullptr, 0, nullptr, nullptr);
	if (nBytes <= 0) {
		return false;
	}
	std::string strBytes(static_cast<size_t>(nBytes), '\0');
	::WideCharToMultiByte(CP_ACP, 0, wstrText.data(), static_cast<int>(wstrText.size()),
						  strBytes.data(), nBytes, nullptr, nullptr);
	HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								 FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	DWORD dwWritten = 0;
	const BOOL bOk = ::WriteFile(hFile, strBytes.data(), static_cast<DWORD>(strBytes.size()),
								 &dwWritten, nullptr);
	::CloseHandle(hFile);
	return bOk && dwWritten == static_cast<DWORD>(strBytes.size());
}

struct OrganizeRun {
	std::vector<SearchEntry>* m_pEntries = nullptr;
	bool m_bIsFilter = false;
};

void UpdateOrganizeButtons(HWND dlg)
{
	HWND list = ::GetDlgItem(dlg, IDC_ORG_ITEM_LIST);
	const int selected = list ? static_cast<int>(::SendMessageW(list, LB_GETCURSEL, 0, 0)) : -1;
	const bool has = selected >= 0;
	const int ids[] = {IDC_ORG_ITEM_EDIT, IDC_ORG_ITEM_DELETE, IDC_ORG_ITEM_MOVE_UP,
					   IDC_ORG_ITEM_MOVE_DOWN};
	for (int id : ids) {
		if (HWND button = ::GetDlgItem(dlg, id)) {
			::EnableWindow(button, has);
		}
	}
}

void LayoutOrganizeDialog(HWND dlg, bool is_filter)
{
	struct Item {
		int m_nId;
		int m_nX;
		int m_nY;
		int m_nW;
		int m_nH;
	};
	const Item items[] = {
		{IDC_ORG_ITEM_LIST, 19, 42, 234, 313},
		{IDC_ORG_ITEM_NEW, 259, 42, 76, 22},
		{IDC_ORG_ITEM_EDIT, 259, 71, 76, 22},
		{IDC_ORG_ITEM_DELETE, 259, 100, 76, 22},
		{IDC_ORG_ITEM_MOVE_UP, 259, 129, 76, 22},
		{IDC_ORG_ITEM_MOVE_DOWN, 259, 158, 76, 22},
		{IDC_ORG_ITEM_IMPORT, 259, 187, 76, 22},
		{IDC_ORG_ITEM_EXPORT, 259, 216, 76, 22},
		{IDOK, 177, 367, 76, 22},
		{IDCANCEL, 259, 367, 76, 22},
	};
	RECT dialog_rect{};
	::GetWindowRect(dlg, &dialog_rect);
	POINT client_origin{0, 0};
	::ClientToScreen(dlg, &client_origin);
	const int origin_x = client_origin.x - dialog_rect.left;
	const int origin_y = client_origin.y - dialog_rect.top;
	const double scale_x = static_cast<double>(dialog_rect.right - dialog_rect.left) / 354.0;
	const double scale_y = static_cast<double>(dialog_rect.bottom - dialog_rect.top) / 410.0;
	for (const Item& item : items) {
		HWND control = ::GetDlgItem(dlg, item.m_nId);
		if (!control) {
			continue;
		}
		::SetWindowPos(control, nullptr,
					   static_cast<int>(item.m_nX * scale_x + 0.5) - origin_x,
					   static_cast<int>(item.m_nY * scale_y + 0.5) - origin_y,
					   static_cast<int>(item.m_nW * scale_x + 0.5),
					   static_cast<int>(item.m_nH * scale_y + 0.5),
					   SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (is_filter) {
		if (HWND reset = ::GetDlgItem(dlg, IDC_ORG_ITEM_RESET)) {
			::SetWindowPos(reset, nullptr,
						   static_cast<int>(259 * scale_x + 0.5) - origin_x,
						   static_cast<int>(245 * scale_y + 0.5) - origin_y,
						   static_cast<int>(76 * scale_x + 0.5),
						   static_cast<int>(22 * scale_y + 0.5),
						   SWP_NOZORDER | SWP_NOACTIVATE);
		}
	}
}

void RefreshOrganizeList(HWND dlg, const std::vector<SearchEntry>& entries, bool macro_only = false)
{
	HWND list = ::GetDlgItem(dlg, IDC_ORG_ITEM_LIST);
	if (!list) {
		return;
	}
	::SendMessageW(list, LB_RESETCONTENT, 0, 0);
	for (const SearchEntry& entry : entries) {
		if (macro_only && entry.macro.empty()) {
			continue;
		}
		const std::wstring label = entry.name;
		::SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
	}
}

INT_PTR CALLBACK OrganizeProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<OrganizeRun*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG:
		ctx = reinterpret_cast<OrganizeRun*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		ForceDialogPixelSize(dlg, 443, 512);
		if (ctx && ctx->m_pEntries) {
			RefreshOrganizeList(dlg, *ctx->m_pEntries);
		}
		{
			const bool is_filter = ctx && ctx->m_bIsFilter;
			::CreateWindowExW(0, L"ScrollBar", L"", WS_CHILD | WS_VISIBLE | SBS_SIZEGRIP, 322, 355,
							  17, 17, dlg,
							  reinterpret_cast<HMENU>(static_cast<INT_PTR>(is_filter ? 1017
																					  : 1038)),
							  reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(dlg, GWLP_HINSTANCE)),
							  nullptr);
			LayoutOrganizeDialog(dlg, is_filter);
		}
		UpdateOrganizeButtons(dlg);
		return TRUE;

	case WM_SHOWWINDOW:
		if (!wparam) {
			return TRUE;
		}
		::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
		::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		return TRUE;

	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		if (id == IDC_ORG_ITEM_LIST && HIWORD(wparam) == LBN_SELCHANGE) {
			UpdateOrganizeButtons(dlg);
			return TRUE;
		}
		if (!ctx || !ctx->m_pEntries) {
			break;
		}
		std::vector<SearchEntry>& entries = *ctx->m_pEntries;
		int selected = -1;
		if (HWND sel_list = ::GetDlgItem(dlg, IDC_ORG_ITEM_LIST)) {
			selected = static_cast<int>(::SendMessageW(sel_list, LB_GETCURSEL, 0, 0));
		}
		const int count = static_cast<int>(entries.size());
		const bool has_selection = selected >= 0 && selected < count;

		switch (id) {
		case IDC_ORG_ITEM_NEW: {
			SearchEntry entry;
			if (!EditEntryDialog(dlg, ctx->m_bIsFilter, &entry)) {
				return TRUE;
			}
			entries.push_back(entry);
			RefreshOrganizeList(dlg, entries);
			return TRUE;
		}
		case IDC_ORG_ITEM_EDIT:
			if (!has_selection) {
				return TRUE;
			}
			if (EditEntryDialog(dlg, ctx->m_bIsFilter, &entries[selected])) {
				RefreshOrganizeList(dlg, entries);
			}
			return TRUE;
		case IDC_ORG_ITEM_DELETE:
			if (!has_selection) {
				return TRUE;
			}
			entries.erase(entries.begin() + selected);
			RefreshOrganizeList(dlg, entries);
			return TRUE;
		case IDC_ORG_ITEM_MOVE_UP:
			if (selected <= 0 || selected >= count) {
				return TRUE;
			}
			std::swap(entries[selected], entries[selected - 1]);
			RefreshOrganizeList(dlg, entries);
			::SendDlgItemMessageW(dlg, IDC_ORG_ITEM_LIST, LB_SETCURSEL,
								  static_cast<WPARAM>(selected - 1), 0);
			return TRUE;
		case IDC_ORG_ITEM_MOVE_DOWN:
			if (selected < 0 || selected + 1 >= count) {
				return TRUE;
			}
			std::swap(entries[selected], entries[selected + 1]);
			RefreshOrganizeList(dlg, entries);
			::SendDlgItemMessageW(dlg, IDC_ORG_ITEM_LIST, LB_SETCURSEL,
								  static_cast<WPARAM>(selected + 1), 0);
			return TRUE;
		case IDC_ORG_ITEM_IMPORT: {
			std::wstring wstrPath;
			if (!BrowseForFile(dlg, L"Comma Separated Values (*.csv)\0*.csv\0All Files (*.*)\0*.*\0",
							   &wstrPath))
			{
				return TRUE;
			}
			std::vector<SearchEntry> vecLoaded;
			if (!ReadOrgCsvFile(wstrPath, &vecLoaded, nullptr)) {
				return TRUE;
			}
			entries.insert(entries.end(), vecLoaded.begin(), vecLoaded.end());
			RefreshOrganizeList(dlg, entries, true);
			return TRUE;
		}
		case IDC_ORG_ITEM_EXPORT: {
			std::wstring wstrPath;
			if (!BrowseForSaveFile(dlg, L"Comma Separated Values (*.csv)\0*.csv\0", &wstrPath)) {
				return TRUE;
			}
			if (!wstrPath.empty() && wstrPath.find(L'.') == std::wstring::npos) {
				wstrPath += L".csv";
			}
			WriteOrgCsvFile(wstrPath, entries);
			return TRUE;
		}
		case IDC_ORG_ITEM_RESET: {
			entries.clear();
			if (ctx->m_bIsFilter) {
				static const wchar_t* const wszAryKNames[] = {
					L"Everything", L"Audio",  L"Compressed", L"Document",
					L"Executable", L"Folder", L"Picture",	 L"Video"};
				static const wchar_t* const wszAryKMacros[] = {
					L"", L"audio:", L"zip:", L"doc:", L"exe:", L"folder:", L"pic:", L"video:"};
				for (int i = 0; i < 8; ++i) {
					SearchEntry refEntry;
					refEntry.name = wszAryKNames[i];
					refEntry.search = wszAryKMacros[i];
					entries.push_back(refEntry);
				}
			}
			RefreshOrganizeList(dlg, entries);
			return TRUE;
		}
		case IDOK:
			::EndDialog(dlg, IDOK);
			return TRUE;
		case IDCANCEL:
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		default:
			break;
		}
		break;
	}

	case WM_CLOSE:
		::EndDialog(dlg, IDCANCEL);
		return TRUE;

	default:
		break;
	}
	return FALSE;
}

INT_PTR RunOrganizeDialog(HWND parent, const wchar_t* caption, bool is_filter,
						  std::vector<SearchEntry>* entries)
{
	if (!entries) {
		return IDCANCEL;
	}

	std::vector<SearchEntry> working = *entries;

	DialogTemplateBuilder builder(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
									  WS_MAXIMIZEBOX | WS_THICKFRAME | DS_MODALFRAME | DS_SETFONT |
									  DS_CENTER,
								  0, caption, 0, 0, 219, 190, kFontPointSize, kFontFace);
	AddListBox(builder, 6, 15, 150, 158, IDC_ORG_ITEM_LIST);
	AddButton(builder, 160, 15, 49, 13, IDC_ORG_ITEM_NEW, L"&New...");
	AddButton(builder, 160, 32, 49, 13, IDC_ORG_ITEM_EDIT, L"&Edit...");
	AddButton(builder, 160, 49, 49, 13, IDC_ORG_ITEM_DELETE, L"&Delete");
	AddButton(builder, 160, 66, 49, 13, IDC_ORG_ITEM_MOVE_UP, L"Move &Up");
	AddButton(builder, 160, 83, 49, 13, IDC_ORG_ITEM_MOVE_DOWN, L"&Move Down");
	AddButton(builder, 160, 100, 49, 13, IDC_ORG_ITEM_IMPORT, L"&Import...");
	AddButton(builder, 160, 117, 49, 13, IDC_ORG_ITEM_EXPORT, L"E&xport...");
	if (is_filter) {
		AddButton(builder, 160, 134, 49, 13, IDC_ORG_ITEM_RESET, L"&Reset");
	}
	AddButton(builder, 109, 179, 44, 12, IDOK, L"OK", true);
	AddButton(builder, 160, 179, 44, 12, IDCANCEL, L"Cancel");

	OrganizeRun context;
	context.m_pEntries = &working;
	context.m_bIsFilter = is_filter;
	const INT_PTR result =
		::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
								  OrganizeProc, reinterpret_cast<LPARAM>(&context));
	if (result == IDOK) {
		*entries = working;
	}
	return result;
}

}

bool ShowNewEntryDialog(HWND parent, bool is_filter, SearchEntry* entry)
{
	return EditEntryDialog(parent, is_filter, entry);
}

struct DialogTemplateBuilder::Impl {
	WORD m_dwItemCount = 0;
};

DialogTemplateBuilder::DialogTemplateBuilder(DWORD dwStyle, DWORD dwExStyle, const wchar_t* title,
											 short x, short y, short cx, short cy, WORD point_size,
											 const wchar_t* face)
	: m_pImpl(std::make_unique<Impl>())
{
	if (point_size > 0) {
		dwStyle |= DS_SETFONT;
	}

	const auto append_bytes = [this](const void* data, size_t size) {
		const auto* bytes = static_cast<const BYTE*>(data);
		m_vecBytes.insert(m_vecBytes.end(), bytes, bytes + size);
	};
	const auto append_word = [this, &append_bytes](WORD value) {
		append_bytes(&value, sizeof(value));
	};
	const auto append_dword = [this, &append_bytes](DWORD dwValue) {
		append_bytes(&dwValue, sizeof(dwValue));
	};
	const auto append_string = [this, &append_bytes](const wchar_t* text) {
		if (!text) {
			const WORD dwZero = 0;
			append_bytes(&dwZero, sizeof(dwZero));
			return;
		}
		append_bytes(text, (std::wcslen(text) + 1) * sizeof(wchar_t));
	};

	append_dword(dwStyle);
	append_dword(dwExStyle);
	append_word(0);

	const bool fs = m_bFontCompensation;
	const auto scale_x = [fs](short value) -> WORD {
		if (!fs) {
			return static_cast<WORD>(value);
		}
		return static_cast<WORD>(static_cast<short>(static_cast<long>(value) * 1146 / 1000));
	};
	const auto scale_y = [fs](short value) -> WORD {
		if (!fs) {
			return static_cast<WORD>(value);
		}
		return static_cast<WORD>(static_cast<short>(static_cast<long>(value) * 1176 / 1000));
	};
	append_word(scale_x(x));
	append_word(scale_y(y));
	append_word(scale_x(cx));
	append_word(scale_y(cy));

	append_word(0);
	append_word(0);
	append_string(title ? LanguageTranslate(title) : L"");

	if (dwStyle & DS_SETFONT) {
		append_word(point_size);
		append_string(face ? face : L"Segoe UI");
	}
}

DialogTemplateBuilder::~DialogTemplateBuilder() = default;

void DialogTemplateBuilder::DisableFontCompensation()
{
	m_bFontCompensation = false;
}

void DialogTemplateBuilder::AddItem(DWORD dwStyle, DWORD dwExStyle, short x, short y, short cx,
									short cy, WORD id, const wchar_t* window_class,
									const wchar_t* text)
{

	while (m_vecBytes.size() % 4 != 0) {
		m_vecBytes.push_back(0);
	}

	const auto append_bytes = [this](const void* data, size_t size) {
		const auto* bytes = static_cast<const BYTE*>(data);
		m_vecBytes.insert(m_vecBytes.end(), bytes, bytes + size);
	};
	const auto append_word = [this, &append_bytes](WORD value) {
		append_bytes(&value, sizeof(value));
	};
	const auto append_dword = [this, &append_bytes](DWORD dwValue) {
		append_bytes(&dwValue, sizeof(dwValue));
	};
	const auto append_string = [this, &append_bytes](const wchar_t* value) {
		if (!value) {
			const WORD zero = 0;
			append_bytes(&zero, sizeof(zero));
			return;
		}
		append_bytes(value, (std::wcslen(value) + 1) * sizeof(wchar_t));
	};

	append_dword(dwStyle);
	append_dword(dwExStyle);

	const bool fs = m_bFontCompensation;
	const auto scale_x = [fs](short value) -> WORD {
		if (!fs) {
			return static_cast<WORD>(value);
		}
		return static_cast<WORD>(static_cast<short>(static_cast<long>(value) * 1146 / 1000));
	};
	const auto scale_y = [fs](short value) -> WORD {
		if (!fs) {
			return static_cast<WORD>(value);
		}
		return static_cast<WORD>(static_cast<short>(static_cast<long>(value) * 1176 / 1000));
	};
	append_word(scale_x(x));
	append_word(scale_y(y));
	append_word(scale_x(cx));
	append_word(scale_y(cy));
	append_word(id);

	append_string(window_class ? window_class : L"Static");
	append_string(text ? LanguageTranslate(text) : L"");
	append_word(0);

	++m_pImpl->m_dwItemCount;
	m_vecBytes[8] = static_cast<BYTE>(m_pImpl->m_dwItemCount & 0xFF);
	m_vecBytes[9] = static_cast<BYTE>((m_pImpl->m_dwItemCount >> 8) & 0xFF);
}

const DLGTEMPLATE* DialogTemplateBuilder::GetTemplateData() const
{
	return reinterpret_cast<const DLGTEMPLATE*>(m_vecBytes.data());
}

INT_PTR CALLBACK OptionsCalibrationProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	(void)dlg;
	(void)wparam;
	(void)lparam;
	if (msg == WM_INITDIALOG) {
		return TRUE;
	}
	return FALSE;
}

void ComputeOptionsShellSize(short* out_w, short* out_h)
{
	static short cached_w = 0;
	static short cached_h = 0;
	if (cached_w > 0 && cached_h > 0) {
		*out_w = cached_w;
		*out_h = cached_h;
		return;
	}
	const int dpi = ThemeGetDpi(nullptr);
	const int target_w = ::MulDiv(485, dpi, 96);
	const int target_h = ::MulDiv(470, dpi, 96);
	HINSTANCE instance = ::GetModuleHandleW(nullptr);

	int nonclient_w = 8;
	int nonclient_h = 32;
	double px_per_dlu_x = 1.7;
	double px_per_dlu_y = 2.0;
	{
		DialogTemplateBuilder probe(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT,
									0, L"", 0, 0, 200, 100, kFontPointSize, kFontFace);
		HWND probe_dialog = ::CreateDialogIndirectParamW(instance, probe.GetTemplateData(), nullptr,
														 OptionsCalibrationProc, 0);
		if (probe_dialog) {
			RECT window{};
			RECT client{};
			::GetWindowRect(probe_dialog, &window);
			::GetClientRect(probe_dialog, &client);
			const int window_w = window.right - window.left;
			const int window_h = window.bottom - window.top;
			const int client_w = client.right - client.left;
			const int client_h = client.bottom - client.top;
			if (client_w > 0 && client_h > 0) {
				px_per_dlu_x = static_cast<double>(client_w) / 200.0;
				px_per_dlu_y = static_cast<double>(client_h) / 100.0;
				nonclient_w = window_w - client_w;
				nonclient_h = window_h - client_h;
				g_options_px_per_dlu_x = px_per_dlu_x;
				g_options_px_per_dlu_y = px_per_dlu_y;

				g_page_px_per_dlu_x = px_per_dlu_x / 1.146;
				g_page_px_per_dlu_y = px_per_dlu_y / 1.176;

				DialogTemplateBuilder page_probe(WS_POPUP, 0, L"", 0, 0, 200, 100,
												 kPageFontPointSize, kFontFace);
				page_probe.DisableFontCompensation();
				HWND page_dialog = ::CreateDialogIndirectParamW(
					instance, page_probe.GetTemplateData(), nullptr, OptionsCalibrationProc, 0);
				if (page_dialog) {
					RECT page_client{};
					::GetClientRect(page_dialog, &page_client);
					if (page_client.right > 0 && page_client.bottom > 0) {

						g_page_px_per_dlu_x =
							static_cast<double>(page_client.right) / 200.0 / 1.146;
						g_page_px_per_dlu_y =
							static_cast<double>(page_client.bottom) / 100.0 / 1.176;
					}
					::DestroyWindow(page_dialog);
				}
			}
			::DestroyWindow(probe_dialog);
		}
	}
	const int target_client_w = target_w - nonclient_w;
	const int target_client_h = target_h - nonclient_h;
	short w = static_cast<short>(target_client_w / px_per_dlu_x);
	short h = static_cast<short>(target_client_h / px_per_dlu_y);
	if (w < 60) {
		w = 60;
	}
	if (h < 60) {
		h = 60;
	}
	cached_w = w;
	cached_h = h;
	*out_w = w;
	*out_h = h;
}

void BuildOptionsShellTemplate(DialogTemplateBuilder& builder, short width, short height)
{
	const short margin = 6;
	const short row_gap = 6;
	const short button_h = 14;
	const short button_w = 50;
	const short tree_w = static_cast<short>(width * 27 / 100);
	const short tab_x = static_cast<short>(margin + tree_w + 6);
	const short tab_w = static_cast<short>(width - tab_x - margin);
	const short content_h = static_cast<short>(height - margin * 2 - button_h - row_gap);
	AddShellTree(builder, margin, margin, tree_w, content_h, IDC_OPT_TREE);
	AddShellTab(builder, tab_x, margin, tab_w, content_h, IDC_OPT_TAB);
	const short buttons_y = static_cast<short>(margin + content_h + row_gap);

	const short btn_gap = 4;
	short x = static_cast<short>(width - margin - button_w * 3 - btn_gap * 2);
	AddShellButton(builder, x, buttons_y, button_w, button_h, IDOK, L"OK", 0x56030001u);
	x = static_cast<short>(x + button_w + btn_gap);
	AddShellButton(builder, x, buttons_y, button_w, button_h, IDCANCEL, L"Cancel", kStyleButton);
	x = static_cast<short>(x + button_w + btn_gap);
	AddShellButton(builder, x, buttons_y, button_w, button_h, IDC_OPT_APPLY, L"Apply", kStyleButtonDisabled);
}

INT_PTR ShowOptions(HWND parent, Settings* settings, int initial_page,
					const std::wstring& ini_path, std::function<void()> apply_live)
{
	if (!settings) {
		return IDCANCEL;
	}

	short shell_w = 260;
	short shell_h = 210;
	ComputeOptionsShellSize(&shell_w, &shell_h);
	DialogTemplateBuilder builder(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | DS_MODALFRAME |
			DS_SETFONT | DS_FIXEDSYS | DS_3DLOOK,
		0, L"Everything Options", 0, 0, shell_w, shell_h, kFontPointSize, kFontFace);
	BuildOptionsShellTemplate(builder, shell_w, shell_h);

	OptionsContext context;
	context.m_pSettings = settings;
	context.m_nLanguageAtOpen = EffectiveLanguageId(settings->language);
	g_OptionsLanguageRestart = false;
	context.m_hInstance = ::GetModuleHandleW(nullptr);
	context.m_nInitial = initial_page;
	context.m_wstrIniPath = ini_path;
	context.m_pApplyLive = std::move(apply_live);
	{
		const short margin = 6;
		const short row_gap = 6;
		const short button_h = 14;
		const short tree_w = static_cast<short>(shell_w * 27 / 100);
		const int raw_x = margin + tree_w;
		const int raw_y = margin - 4;
		const int raw_w = shell_w - raw_x - margin;
		const int raw_h = shell_h - margin * 2 - button_h - row_gap;
		context.m_nContentX = static_cast<short>(raw_x * 1146 / 1000);
		context.m_nContentY = static_cast<short>(raw_y * 1176 / 1000);
		context.m_nContentW = static_cast<short>(raw_w * 1146 / 1000);
		context.m_nContentH = static_cast<short>(raw_h * 1176 / 1000);
	}
	return ::DialogBoxIndirectParamW(context.m_hInstance, builder.GetTemplateData(), parent,
									 OptionsProc, reinterpret_cast<LPARAM>(&context));
}

HWND CreateOptionsModeless(HWND parent, Settings* settings, int initial_page)
{
	if (!settings) {
		return nullptr;
	}
	short shell_w = 260;
	short shell_h = 210;
	ComputeOptionsShellSize(&shell_w, &shell_h);
	DialogTemplateBuilder builder(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
		L"Everything Options", 0, 0, shell_w, shell_h, kFontPointSize, kFontFace);
	BuildOptionsShellTemplate(builder, shell_w, shell_h);
	auto* context = new OptionsContext();
	context->m_pSettings = settings;
	context->m_nLanguageAtOpen = EffectiveLanguageId(settings->language);
	g_OptionsLanguageRestart = false;
	context->m_hInstance = ::GetModuleHandleW(nullptr);
	context->m_nInitial = initial_page;
	context->m_bModeless = true;
	{
		const short margin = 6;
		const short row_gap = 6;
		const short button_h = 14;
		const short tree_w = static_cast<short>(shell_w * 27 / 100);
		const int raw_x = margin + tree_w;
		const int raw_y = margin - 4;
		const int raw_w = shell_w - raw_x - margin;
		const int raw_h = shell_h - margin * 2 - button_h - row_gap;
		context->m_nContentX = static_cast<short>(raw_x * 1146 / 1000);
		context->m_nContentY = static_cast<short>(raw_y * 1176 / 1000);
		context->m_nContentW = static_cast<short>(raw_w * 1146 / 1000);
		context->m_nContentH = static_cast<short>(raw_h * 1176 / 1000);
	}
	HWND dialog =
		::CreateDialogIndirectParamW(context->m_hInstance, builder.GetTemplateData(), parent,
									 OptionsProc, reinterpret_cast<LPARAM>(context));
	if (!dialog) {
		delete context;
		return nullptr;
	}
	::ShowWindow(dialog, SW_SHOWNORMAL);
	return dialog;
}

void DestroyOptionsModeless(HWND dialog)
{
	if (!dialog) {
		return;
	}
	auto* context = reinterpret_cast<OptionsContext*>(::GetWindowLongPtrW(dialog, DWLP_USER));
	::DestroyWindow(dialog);
	delete context;
}

INT_PTR ShowBookmarks(HWND parent, std::vector<Bookmark>* bookmarks)
{
	return RunOrganizeDialog(parent, L"Organize Bookmarks", false,
							 reinterpret_cast<std::vector<SearchEntry>*>(bookmarks));
}

INT_PTR ShowFilters(HWND parent, std::vector<FilterEntry>* filters)
{
	return RunOrganizeDialog(parent, L"Organize Filters", true,
							 reinterpret_cast<std::vector<SearchEntry>*>(filters));
}

void ShowHelpText(HWND owner, int kind)
{
	if (kind < 0 || kind >= 3) {
		return;
	}
	if (g_hHelpTextWnd[kind] && ::IsWindow(g_hHelpTextWnd[kind])) {
		::ShowWindow(g_hHelpTextWnd[kind], SW_SHOW);
		::SetForegroundWindow(g_hHelpTextWnd[kind]);
		HWND edit =
			reinterpret_cast<HWND>(::GetWindowLongPtrW(g_hHelpTextWnd[kind], GWLP_USERDATA));
		if (edit) {
			::SetFocus(edit);
		}
		return;
	}
	HINSTANCE instance = ::GetModuleHandleW(nullptr);
	EnsureHelpTextClass(instance);
	int dpi = owner ? ThemeGetDpi(owner) : 96;
	if (dpi <= 0) {
		dpi = 96;
	}
	const HelpTextKind& info = kHelpTextKinds[kind];
	const int client_w = ::MulDiv(info.m_nClientW96, dpi, 96);
	const int client_h = ::MulDiv(info.m_nClientH96, dpi, 96);
	RECT rect{0, 0, client_w, client_h};
	::AdjustWindowRectEx(&rect, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, FALSE, 0);
	HWND hwnd = ::CreateWindowExW(WS_EX_APPWINDOW, L"EVERYTHING_HELP", info.m_pTitle,
								  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
								  CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
								  owner, nullptr, instance, nullptr);
	if (!hwnd) {
		return;
	}
	const int wide_len = ::MultiByteToWideChar(CP_ACP, 0, info.m_pBody, -1, nullptr, 0);
	std::wstring text(static_cast<size_t>(wide_len > 0 ? wide_len - 1 : 0), L'\0');
	if (wide_len > 1) {
		::MultiByteToWideChar(CP_ACP, 0, info.m_pBody, -1, text.data(), wide_len);
	}
	HWND edit = ::CreateWindowExW(
		0x00000004u, L"Edit", text.c_str(), 0x56330884u, 0, 0, client_w, client_h, hwnd,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(10000)), instance, nullptr);
	if (edit) {
		static HFONT help_font = nullptr;
		if (!help_font) {
			help_font = ::CreateFontW(
				-::MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
				ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
				DEFAULT_PITCH | FF_DONTCARE, L"MS Shell Dlg 2");
		}
		if (help_font) {
			::SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(help_font), TRUE);
		}
	}
	::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(edit));
	g_hHelpTextWnd[kind] = hwnd;
	::ShowWindow(hwnd, SW_SHOW);
	::SetForegroundWindow(hwnd);
	if (edit) {
		::SetFocus(edit);
	}
}

INT_PTR ShowAbout(HWND parent)
{

	const DWORD dwStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPSIBLINGS | WS_CLIPCHILDREN |
						DS_3DLOOK | DS_FIXEDSYS | DS_MODALFRAME | DS_SETFONT;
	DialogTemplateBuilder builder(dwStyle, 0, L"About Everything", 0, 0, 195, 145, kAboutFontPt,
								  kAboutDtFont);
	return ::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
									 AboutProc, 0);
}

namespace {
constexpr int kAdminIcon = 10001;
constexpr int kAdminMessage = 10002;
constexpr int kAdminOptionLabel = 10003;
constexpr int kAdminRunAsAdministrator = 10004;
constexpr int kAdminInstallService = 10005;
constexpr int kAdminDoNotIndex = 10006;

void LayoutAdminDialogPx(HWND dlg)
{
	const int dpi = ThemeGetDpi(dlg);
	auto px = [dpi](int value) { return ::MulDiv(value, dpi, 120); };
	RECT wr{};
	::GetWindowRect(dlg, &wr);
	RECT cr{};
	::GetClientRect(dlg, &cr);
	const int nc_w = (wr.right - wr.left) - cr.right;
	const int nc_h = (wr.bottom - wr.top) - cr.bottom;
	::SetWindowPos(dlg, nullptr, 0, 0, px(472) + nc_w, px(261) + nc_h,
				   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	auto place = [dlg, px](int id, int x, int y, int cx, int cy) {
		if (HWND ctrl = ::GetDlgItem(dlg, id)) {
			::SetWindowPos(ctrl, nullptr, px(x), px(y), px(cx), px(cy),
						   SWP_NOZORDER | SWP_NOACTIVATE);
		}
	};
	place(kAdminIcon, 30, 30, 40, 40);
	place(kAdminMessage, 80, 30, 377, 56);
	place(kAdminOptionLabel, 80, 101, 377, 18);
	place(kAdminRunAsAdministrator, 80, 123, 377, 18);
	place(kAdminInstallService, 80, 150, 377, 18);
	place(kAdminDoNotIndex, 80, 176, 377, 18);
	place(IDOK, 262, 217, 93, 28);
	place(IDCANCEL, 363, 217, 93, 28);
}

struct AdminDialogCtx {
	AdminChoice m_choice = AdminChoice::kCancel;
};

INT_PTR CALLBACK AdminProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* ctx = reinterpret_cast<AdminDialogCtx*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG:
		ctx = reinterpret_cast<AdminDialogCtx*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
		LayoutAdminDialogPx(dlg);
		if (HICON icon = ::LoadIconW(nullptr, IDI_WARNING)) {
			::SendDlgItemMessageW(dlg, kAdminIcon, STM_SETICON, reinterpret_cast<WPARAM>(icon), 0);
		}
		::CheckRadioButton(dlg, kAdminRunAsAdministrator, kAdminDoNotIndex,
						   kAdminRunAsAdministrator);
		{
			RECT rc{};
			::GetWindowRect(dlg, &rc);
			const int w = rc.right - rc.left;
			const int h = rc.bottom - rc.top;
			int x = (::GetSystemMetrics(SM_CXSCREEN) - w) / 2;
			int y = (::GetSystemMetrics(SM_CYSCREEN) - h) / 2;
			if (HWND owner = ::GetWindow(dlg, GW_OWNER)) {
				RECT orc{};
				::GetWindowRect(owner, &orc);
				x = orc.left + ((orc.right - orc.left) - w) / 2;
				y = orc.top + ((orc.bottom - orc.top) - h) / 2;
			}
			::SetWindowPos(dlg, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		}
		::SetFocus(::GetDlgItem(dlg, kAdminRunAsAdministrator));
		return FALSE;
	case WM_COMMAND:
		if (LOWORD(wparam) == IDOK) {
			if (ctx) {
				if (::IsDlgButtonChecked(dlg, kAdminInstallService) == BST_CHECKED) {
					ctx->m_choice = AdminChoice::kInstallService;
				} else if (::IsDlgButtonChecked(dlg, kAdminDoNotIndex) == BST_CHECKED) {
					ctx->m_choice = AdminChoice::kDoNotIndexNtfs;
				} else {
					ctx->m_choice = AdminChoice::kRunAsAdministrator;
				}
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (LOWORD(wparam) == IDCANCEL) {
			if (ctx) {
				ctx->m_choice = AdminChoice::kCancel;
			}
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	case WM_CLOSE:
		if (ctx) {
			ctx->m_choice = AdminChoice::kCancel;
		}
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	default:
		break;
	}
	return FALSE;
}
}

AdminChoice ShowAdminPrivilegesDialog(HWND owner)
{
	const DWORD dwStyle = 0x96C800CCu;
	DialogTemplateBuilder builder(dwStyle, 0, L"Everything", 0, 0, 248, 112, kFontPointSize,
								  kFontFace);
	auto dx = [](int px_value) { return static_cast<short>(px_value * 10 / 19); };
	auto dy = [](int px_value) { return static_cast<short>(px_value * 10 / 23); };
	builder.AddItem(kStyleCheckNoTab, 0, dx(30), dy(30), dx(40), dy(40), kAdminIcon, L"Static", L"");
	builder.AddItem(
		kStylePanel, 0, dx(80), dy(30), dx(377), dy(56), kAdminMessage, L"Static",
		L"\"Everything\" requires administrative privileges to index NTFS volumes. "
		L"Run as administrator or install the Everything service to index NTFS volumes.");
	builder.AddItem(kStyleLabel, 0, dx(80), dy(101), dx(377), dy(18), kAdminOptionLabel, L"Static",
					L"Choose an option:");
	builder.AddItem(0x56034009u, 0, dx(80), dy(123), dx(377), dy(18), kAdminRunAsAdministrator,
					L"Button", L"Run as &administrator");
	builder.AddItem(0x56004009u, 0, dx(80), dy(150), dx(377), dy(18), kAdminInstallService,
					L"Button", L"Install the \"Everything\" &service");
	builder.AddItem(0x56004009u, 0, dx(80), dy(176), dx(377), dy(18), kAdminDoNotIndex, L"Button",
					L"&Do not index NTFS volumes");
	builder.AddItem(0x56010001u, 0, dx(262), dy(217), dx(93), dy(28), IDOK, L"Button", L"OK");
	builder.AddItem(kStyleButtonGroup, 0, dx(363), dy(217), dx(93), dy(28), IDCANCEL, L"Button",
					L"Cancel");
	AdminDialogCtx ctx;
	::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), owner,
							  AdminProc, reinterpret_cast<LPARAM>(&ctx));
	return ctx.m_choice;
}

namespace {
HWND g_licence_dialog = nullptr;

INT_PTR CALLBACK LicenceDlgProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_INITDIALOG:
		ForceDialogPixelSize(dlg, 802, 639);
		if (HWND edit = ::GetDlgItem(dlg, kIdLicenceEdit)) {
			::SetFocus(edit);
			::SendMessageW(edit, EM_SETSEL, 0, 0);
		}
		return TRUE;
	case WM_SIZE: {
		if (HWND edit = ::GetDlgItem(dlg, kIdLicenceEdit)) {
			const int width = LOWORD(lparam);
			const int height = HIWORD(lparam);
			::SetWindowPos(edit, nullptr, 0, 0, width, height, SWP_NOZORDER);
		}
		return TRUE;
	}
	case WM_SETFOCUS:
		if (HWND edit = ::GetDlgItem(dlg, kIdLicenceEdit)) {
			::SetFocus(edit);
			::SendMessageW(edit, EM_SETSEL, 0, 0);
		}
		return TRUE;
	case WM_CLOSE:
		::DestroyWindow(dlg);
		return TRUE;
	case WM_DESTROY:
		if (g_licence_dialog == dlg) {
			g_licence_dialog = nullptr;
		}
		return TRUE;
	default:
		break;
	}
	return FALSE;
}
}

INT_PTR ShowLicence(HWND parent)
{
	if (g_licence_dialog && ::IsWindow(g_licence_dialog)) {
		::ShowWindow(g_licence_dialog, SW_SHOW);
		::SetForegroundWindow(g_licence_dialog);
		return 0;
	}
	DialogTemplateBuilder builder(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_VISIBLE,
								  WS_EX_APPWINDOW, L"License - Everything", 0, 0, 802, 639, 8,
								  L"MS Shell Dlg 2");
	builder.AddItem(WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
						ES_AUTOVSCROLL | WS_BORDER,
					WS_EX_CLIENTEDGE, 0, 0, 802, 639, kIdLicenceEdit, L"Edit", kLicenceText);
	HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetModuleHandleW(nullptr));
	g_licence_dialog =
		::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), parent, LicenceDlgProc, 0);
	if (!g_licence_dialog) {
		return 0;
	}
	RECT owner_rect{};
	if (parent && ::IsWindow(parent) && ::GetWindowRect(parent, &owner_rect)) {
		RECT rect{};
		::GetWindowRect(g_licence_dialog, &rect);
		const int width = rect.right - rect.left;
		const int height = rect.bottom - rect.top;
		const int x = owner_rect.left + ((owner_rect.right - owner_rect.left) - width) / 2;
		const int y = owner_rect.top + ((owner_rect.bottom - owner_rect.top) - height) / 2;
		::SetWindowPos(g_licence_dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
	}
	::ShowWindow(g_licence_dialog, SW_SHOW);
	::UpdateWindow(g_licence_dialog);
	::SetForegroundWindow(g_licence_dialog);
	if (HWND edit = ::GetDlgItem(g_licence_dialog, kIdLicenceEdit)) {
		::SendMessageW(edit, EM_SETSEL, 0, 0);
	}
	return 0;
}

INT_PTR CALLBACK ConnectEtpProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* values = reinterpret_cast<ConnectEtpValues*>(::GetWindowLongPtrW(dlg, DWLP_USER));
	switch (msg) {
	case WM_INITDIALOG: {
		values = reinterpret_cast<ConnectEtpValues*>(lparam);
		::SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(values));
		ForceDialogPixelSize(dlg, 406, 270);
		::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
		::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		if (values) {
			::SetDlgItemTextW(dlg, 2001, values->host.c_str());
			wchar_t port[16] = {};
			std::swprintf(port, std::size(port), L"%d", values->port);
			::SetDlgItemTextW(dlg, 2002, port);
			::SetDlgItemTextW(dlg, 2003, values->username.c_str());
			::SetDlgItemTextW(dlg, 2004, values->password.c_str());
			HWND links = ::GetDlgItem(dlg, 2005);
			if (links) {
				::SendMessageW(links, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"\\\\Server\\C"));
				::SendMessageW(links, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"\\\\Server\\D"));
				::SendMessageW(links, CB_SETCURSEL, 0, 0);
			}
			::EnableWindow(::GetDlgItem(dlg, IDOK), !values->host.empty());
			::SetFocus(::GetDlgItem(dlg, 2001));
		}
		return TRUE;
	}
	case WM_SHOWWINDOW:
		if (wparam) {

			::SendMessageW(dlg, WM_SETICON, ICON_SMALL, 0);
			::SendMessageW(dlg, WM_SETICON, ICON_BIG, 0);
		}
		return TRUE;
	case WM_COMMAND: {
		const int id = LOWORD(wparam);
		const int code = HIWORD(wparam);
		if (id == 2001 && (code == EN_CHANGE || code == CBN_EDITCHANGE)) {
			wchar_t host[512] = {};
			::GetDlgItemTextW(dlg, 2001, host, static_cast<int>(std::size(host)));
			::EnableWindow(::GetDlgItem(dlg, IDOK), host[0] != L'\0');
			return TRUE;
		}
		if (id == IDOK && values) {
			wchar_t buf[512] = {};
			::GetDlgItemTextW(dlg, 2001, buf, static_cast<int>(std::size(buf)));
			values->host = buf;
			::GetDlgItemTextW(dlg, 2002, buf, static_cast<int>(std::size(buf)));
			values->port = _wtoi(buf);
			if (values->port <= 0) {
				values->port = 21;
			}
			::GetDlgItemTextW(dlg, 2003, buf, static_cast<int>(std::size(buf)));
			values->username = buf;
			::GetDlgItemTextW(dlg, 2004, buf, static_cast<int>(std::size(buf)));
			values->password = buf;
			HWND links = ::GetDlgItem(dlg, 2005);
			if (links) {
				const int sel = static_cast<int>(::SendMessageW(links, CB_GETCURSEL, 0, 0));
				if (sel >= 0) {
					wchar_t link[256] = {};
					::SendMessageW(links, CB_GETLBTEXT, static_cast<WPARAM>(sel),
								   reinterpret_cast<LPARAM>(link));
					values->link_type = link;
				}
			}
			::EndDialog(dlg, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			::EndDialog(dlg, IDCANCEL);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		::EndDialog(dlg, IDCANCEL);
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

INT_PTR ShowConnectEtp(HWND parent, ConnectEtpValues* values)
{
	ConnectEtpValues local;
	ConnectEtpValues* target = values ? values : &local;

	DialogTemplateBuilder builder(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
		L"Connect To ETP Server", 0, 0, 200, 94, kFontPointSize, kFontFace);
	AddStatic(builder, 5, 8, 32, 10, 2006, L"&Host:");
	AddComboEditable(builder, 40, 7, 155, 10, 2001, target->host.c_str());
	AddStatic(builder, 5, 23, 32, 10, 2007, L"&Port:");
	AddEdit(builder, 40, 21, 47, 11, 2002, L"21");
	AddStatic(builder, 5, 38, 32, 10, 2008, L"&Username:");
	AddEdit(builder, 40, 36, 155, 11, 2003, L"");
	AddStatic(builder, 5, 51, 32, 10, 2009, L"&Password:");
	AddEdit(builder, 40, 49, 155, 11, 2004, L"");
	AddStatic(builder, 5, 66, 32, 10, 2010, L"&Link type:");
	AddCombo(builder, 40, 64, 155, 10, 2005);
	AddButton(builder, 96, 81, 45, 10, IDOK, L"OK", true);
	AddButton(builder, 148, 81, 45, 10, IDCANCEL, L"Cancel");
	return ::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
									 ConnectEtpProc, reinterpret_cast<LPARAM>(target));
}

INT_PTR ShowAdvancedSearch(HWND parent, std::wstring* search, const Settings* settings)
{
	if (!search) {
		return IDCANCEL;
	}

	{
		short calib_w = 0;
		short calib_h = 0;
		ComputeOptionsShellSize(&calib_w, &calib_h);
	}

	DialogTemplateBuilder builder(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME |
									  WS_MAXIMIZEBOX | WS_CLIPCHILDREN | DS_MODALFRAME |
									  DS_SETFONT | DS_CENTER,
								  0, L"Advanced Search", 0, 0, 300, 240, kFontPointSize, kFontFace);
	AddButton(builder, 240, 216, 50, 14, IDOK, L"OK", true);
	AddButton(builder, 292, 216, 50, 14, IDCANCEL, L"Cancel");

	AdvancedContext context;
	context.m_pValue = search;
	context.m_pSettings = settings;
	const INT_PTR adv_rc =
		::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
								  AdvancedProc, reinterpret_cast<LPARAM>(&context));
	return adv_rc;
}

bool ShowInputBox(HWND parent, const wchar_t* title, const wchar_t* prompt, std::wstring* value)
{
	if (!value) {
		return false;
	}
	DialogTemplateBuilder builder(
		WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
		title ? title : L"Everything", 0, 0, 240, 86, kFontPointSize, kFontFace);
	AddStatic(builder, 10, 10, 220, 10, IDC_INPUT_PROMPT, prompt ? prompt : L"");
	AddEdit(builder, 10, 26, 220, 13, IDC_INPUT_EDIT, L"");
	AddButton(builder, 128, 60, 50, 14, IDOK, L"OK", true);
	AddButton(builder, 182, 60, 50, 14, IDCANCEL, L"Cancel");

	InputContext context;
	context.m_pValue = value;
	const INT_PTR result =
		::DialogBoxIndirectParamW(::GetModuleHandleW(nullptr), builder.GetTemplateData(), parent,
								  InputProc, reinterpret_cast<LPARAM>(&context));
	return result == IDOK && context.m_bAccepted;
}

bool BrowseForFile(HWND parent, const wchar_t* filter, std::wstring* path)
{
	if (!path) {
		return false;
	}
	wchar_t buffer[MAX_PATH * 2] = {};
	if (!path->empty()) {
		::lstrcpynW(buffer, path->c_str(), static_cast<int>(std::size(buffer)));
	}
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = parent;
	ofn.lpstrFilter = filter;
	ofn.lpstrFile = buffer;
	ofn.nMaxFile = static_cast<DWORD>(std::size(buffer));
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
	if (!::GetOpenFileNameW(&ofn)) {
		return false;
	}
	*path = buffer;
	return true;
}

namespace {

bool BrowseForSaveFile(HWND parent, const wchar_t* filter, std::wstring* path)
{
	if (!path) {
		return false;
	}
	wchar_t buffer[MAX_PATH * 2] = {};
	if (!path->empty()) {
		::lstrcpynW(buffer, path->c_str(), static_cast<int>(std::size(buffer)));
	}
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = parent;
	ofn.lpstrFilter = filter;
	ofn.lpstrFile = buffer;
	ofn.nMaxFile = static_cast<DWORD>(std::size(buffer));
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
	if (!::GetSaveFileNameW(&ofn)) {
		return false;
	}
	*path = buffer;
	return true;
}
}

bool BrowseForFolder(HWND parent, const wchar_t* title, std::wstring* path)
{
	if (!path) {
		return false;
	}

	BROWSEINFOW info{};
	info.hwndOwner = parent;
	info.lpszTitle = title;
	info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
	PIDLIST_ABSOLUTE id_list = ::SHBrowseForFolderW(&info);
	if (!id_list) {
		return false;
	}
	wchar_t buffer[MAX_PATH] = {};
	const bool ok = ::SHGetPathFromIDListW(id_list, buffer) != FALSE;
	::CoTaskMemFree(id_list);
	if (!ok) {
		return false;
	}
	*path = buffer;
	return true;
}

void OptionsSelfTestDiag(const wchar_t* text)
{
	HANDLE file = ::CreateFileW(L"C:/evtmp/opt_selftest_diag.txt", FILE_APPEND_DATA,
								FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
								FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file != INVALID_HANDLE_VALUE) {
		DWORD dwWritten = 0;
		::WriteFile(file, text, static_cast<DWORD>(::lstrlenW(text) * sizeof(wchar_t)), &dwWritten,
					nullptr);
		::WriteFile(file, L"\n", 2, &dwWritten, nullptr);
		::CloseHandle(file);
	}
}

int SelfTestDialogTemplates()
{
	int failures = 0;
	HINSTANCE instance = ::GetModuleHandleW(nullptr);
	if (!instance) {
		return 1;
	}

	Settings settings;
	settings.ApplyDefaults();
	settings.Sanitize();
	settings.bookmarks.push_back(Bookmark{L"test bookmark", L"test", L"tb"});
	settings.filters.push_back(FilterEntry{L"test filter", L"*.txt", L"tf"});
	settings.folders.push_back(L"C:\\");
	settings.exclude_folders.push_back(L"C:\\Windows");

	{
		short shell_w = 260;
		short shell_h = 210;
		ComputeOptionsShellSize(&shell_w, &shell_h);
		DialogTemplateBuilder builder(
			WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
			L"Everything Options", 0, 0, shell_w, shell_h, kFontPointSize, kFontFace);
		BuildOptionsShellTemplate(builder, shell_w, shell_h);

		OptionsContext context;
		context.m_pSettings = &settings;
		context.m_hInstance = instance;
		context.m_nInitial = 0;
		HWND dialog = ::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr,
												   OptionsProc, reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
			OptionsSelfTestDiag(L"opt: CreateDialogIndirectParamW failed");
		} else {
			HWND tree = ::GetDlgItem(dialog, IDC_OPT_TREE);
			HWND tab = ::GetDlgItem(dialog, IDC_OPT_TAB);
			HWND page = ::GetDlgItem(dialog, IDC_OPT_PAGE_CONTAINER);
			if (!tree) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no tree\n");
			}
			if (!tab) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no tab\n");
			}
			if (!::GetDlgItem(dialog, IDC_OPT_APPLY)) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no apply\n");
			}
			if (!::GetDlgItem(dialog, IDOK)) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no ok\n");
			}
			if (!::GetDlgItem(dialog, IDCANCEL)) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no cancel\n");
			}
			if (!page) {
				++failures;
				::OutputDebugStringW(L"[opt-test] no page\n");
			}

			{
				RECT rect{};
				::GetClientRect(dialog, &rect);
				const int dpi = ThemeGetDpi(nullptr);
				const int want_w = ::MulDiv(589, dpi, 120);
				const int want_h = ::MulDiv(540, dpi, 120);
				const int got_w = rect.right - rect.left;
				const int got_h = rect.bottom - rect.top;
				wchar_t geom[256] = {};
				std::swprintf(geom, std::size(geom), L"[opt-test] client %dx%d want %dx%d dpi=%d\n",
							  got_w, got_h, want_w, want_h, dpi);
				::OutputDebugStringW(geom);
				if (got_w < want_w - 2 || got_w > want_w + 2) {
					++failures;
					wchar_t message[256] = {};
					std::swprintf(message, std::size(message),
								  L"opt: client width got=%d want=%d dpi=%d", got_w, want_w, dpi);
					OptionsSelfTestDiag(message);
				}
				if (got_h < want_h - 2 || got_h > want_h + 2) {
					++failures;
					wchar_t message[256] = {};
					std::swprintf(message, std::size(message),
								  L"opt: client height got=%d want=%d dpi=%d", got_h, want_h, dpi);
					OptionsSelfTestDiag(message);
				}
			}

			if (tree) {
				{
					const LRESULT count = ::SendMessageW(tree, TVM_GETCOUNT, 0, 0);
					if (count != kOptionsTreeNodeCount) {
						++failures;
						wchar_t message[128] = {};
						std::swprintf(message, std::size(message),
									  L"opt: tree count got=%ld want=%d", static_cast<long>(count),
									  kOptionsTreeNodeCount);
						OptionsSelfTestDiag(message);
					}
				}
				const auto find_item = [tree](const wchar_t* text) -> HTREEITEM {
					HTREEITEM item = reinterpret_cast<HTREEITEM>(
						::SendMessageW(tree, TVM_GETNEXTITEM, TVGN_ROOT, 0));
					while (item) {
						wchar_t buffer[128] = {};
						TVITEMW query{};
						query.mask = TVIF_TEXT;
						query.hItem = item;
						query.pszText = buffer;
						query.cchTextMax = static_cast<int>(std::size(buffer));
						::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&query));
						if (::lstrcmpW(buffer, text) == 0) {
							return item;
						}
						item = reinterpret_cast<HTREEITEM>(::SendMessageW(
							tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(item)));
					}
					return nullptr;
				};
				const auto count_children = [tree](HTREEITEM parent) -> int {
					int count = 0;
					HTREEITEM child = reinterpret_cast<HTREEITEM>(::SendMessageW(
						tree, TVM_GETNEXTITEM, TVGN_CHILD, reinterpret_cast<LPARAM>(parent)));
					while (child) {
						++count;
						child = reinterpret_cast<HTREEITEM>(::SendMessageW(
							tree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(child)));
					}
					return count;
				};

				HTREEITEM general_item = find_item(L"General");
				HTREEITEM index_item = find_item(L"Indexes");
				if (!general_item || count_children(general_item) != 8) {
					++failures;
					wchar_t message[128] = {};
					std::swprintf(message, std::size(message),
								  L"opt: General children got=%d want=8",
								  general_item ? count_children(general_item) : -1);
					OptionsSelfTestDiag(message);
				}
				if (!index_item || count_children(index_item) != 5) {
					++failures;
					wchar_t message[128] = {};
					std::swprintf(message, std::size(message),
								  L"opt: Indexes children got=%d want=5",
								  index_item ? count_children(index_item) : -1);
					OptionsSelfTestDiag(message);
				}
				if (general_item) {
					HTREEITEM first_child = reinterpret_cast<HTREEITEM>(::SendMessageW(
						tree, TVM_GETNEXTITEM, TVGN_CHILD, reinterpret_cast<LPARAM>(general_item)));
					wchar_t first_text[128] = {};
					if (first_child) {
						TVITEMW query{};
						query.mask = TVIF_TEXT;
						query.hItem = first_child;
						query.pszText = first_text;
						query.cchTextMax = static_cast<int>(std::size(first_text));
						::SendMessageW(tree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&query));
					}
					if (::lstrcmpW(first_text, L"UI") != 0) {
						++failures;
						OptionsSelfTestDiag(L"opt: General first child is not UI");
					}
				}
			}
			if (page) {
				struct GeneralControl {
					WORD m_dwId;
					const wchar_t* m_pText;
				};
				static const GeneralControl kGeneralControls[] = {
					{IDC_GEN_STORE_APPDATA, L"Store settings and data in %APPDATA%\\Everything"},
					{IDC_GEN_CHECK_UPDATES, L"Check for &updates on startup"},
					{IDC_GEN_START_WITH_WINDOWS, L"Start Everything on system &startup"},
					{IDC_GEN_RUN_AS_ADMIN, L"Ru&n as administrator"},
					{IDC_GEN_SERVICE, L"Everything Ser&vice"},
					{IDC_GEN_CONTEXT_MENU, L"Show Search Everything folder context &menu item"},
					{IDC_GEN_START_MENU, L"S&tart menu shortcuts"},
					{IDC_GEN_DESKTOP_SHORTCUT, L"D&esktop shortcut"},
					{IDC_GEN_QUICK_LAUNCH, L"&Quick Launch shortcut"},
					{IDC_GEN_URL_PROTOCOL, L"URL &protocol"},
					{IDC_GEN_EFU_ASSOC, L"EFU file &association"},
					{IDC_GEN_DOWNLOAD, L"&Download..."},
					{IDC_GEN_RESTORE_DEFAULTS, L"&Restore Defaults"},
				};
				for (const auto& control : kGeneralControls) {
					HWND item = ::GetDlgItem(page, control.m_dwId);
					if (!item) {
						++failures;
						continue;
					}
					wchar_t text[512] = {};
					::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
					if (::lstrcmpW(text, control.m_pText) != 0) {
						++failures;
					}
				}
				HWND combo = ::GetDlgItem(page, IDC_GEN_LANGUAGE);
				if (!combo || ::SendMessageW(combo, CB_GETCOUNT, 0, 0) <= 0) {
					++failures;
				}
				bool language_label = false;
				::EnumChildWindows(
					page,
					[](HWND child, LPARAM param) -> BOOL {
						wchar_t text[128] = {};
						::GetWindowTextW(child, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, L"&Language:") == 0) {
							*reinterpret_cast<bool*>(param) = true;
							return FALSE;
						}
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&language_label));
				if (!language_label) {
					++failures;
					::OutputDebugStringW(L"[opt-test] no language label\n");
				}

				{
					wchar_t wszAryTemp[MAX_PATH * 2] = {};
					::GetTempPathW(static_cast<DWORD>(std::size(wszAryTemp)), wszAryTemp);
					const std::wstring wstrDir = std::wstring(wszAryTemp) + L"ev96st";
					::CreateDirectoryW(wstrDir.c_str(), nullptr);
					const auto write_bytes = [](const std::wstring& wstrPath,
												const std::string& strData) {
						HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_WRITE, 0, nullptr,
													 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
						if (hFile == INVALID_HANDLE_VALUE) {
							return false;
						}
						DWORD dwWritten = 0;
						const BOOL bOk =
							::WriteFile(hFile, strData.data(), static_cast<DWORD>(strData.size()),
										&dwWritten, nullptr);
						::CloseHandle(hFile);
						return bOk != FALSE;
					};
					const auto read_bytes = [](const std::wstring& wstrPath, std::string* pOut) {
						HANDLE hFile =
							::CreateFileW(wstrPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
										  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
						if (hFile == INVALID_HANDLE_VALUE) {
							return false;
						}
						char cAryBuf[4096] = {};
						DWORD dwRead = 0;
						std::string strData;
						while (::ReadFile(hFile, cAryBuf, sizeof(cAryBuf), &dwRead, nullptr)
							&& dwRead > 0)
						{
							strData.append(cAryBuf, dwRead);
						}
						::CloseHandle(hFile);
						if (pOut) {
							*pOut = strData;
						}
						return true;
					};
					const std::wstring wstrLngA = wstrDir + L"\\Deutsch.lng";
					const std::wstring wstrLngB = wstrDir + L"\\Francais.lng";
					if (!write_bytes(wstrLngA, "Language=Sprache\r\nOK=OK-Test\r\n")
						|| !write_bytes(wstrLngB, "OK=FR\r\n"))
					{
						++failures;
						OptionsSelfTestDiag(L"task96: write lang packs failed");
					} else {
						std::vector<std::wstring> vecPacks;
						EnumerateLanguagePacksInDir(wstrDir, &vecPacks);
						if (vecPacks.size() != 2) {
							++failures;
							OptionsSelfTestDiag(L"task96: lang pack enum != 2");
						}
						if (LoadLanguagePackFile(wstrLngA) != 2) {
							++failures;
							OptionsSelfTestDiag(L"task96: lang pack parse != 2");
						}
						if (LoadLanguagePackFile(wstrDir + L"\\missing.lng") != 0) {
							++failures;
							OptionsSelfTestDiag(L"task96: missing lang pack fallback != 0");
						}
					}
					const std::string csv_sample =
						"Name,Case,Whole Word,Path,Diacritic,Regex,Sort,Descending,Filter,Search,Index,File List,Host,"
						"Link Type,Macro,Key,View\r\n"
						"\"\",0,0,0,0,0,\"Run Count\",1,\"EVERYTHING\",\"\",0,\"\",\"\",1,,,0\r\n";
					const std::wstring wstrCsvIn = wstrDir + L"\\Bookmarks.csv";
					const std::wstring wstrCsvOut = wstrDir + L"\\Bookmarks_out.csv";
					if (!write_bytes(wstrCsvIn, csv_sample)) {
						++failures;
						OptionsSelfTestDiag(L"task96: write csv failed");
					} else {
						std::vector<SearchEntry> vecEntries;
						if (!ReadOrgCsvFile(wstrCsvIn, &vecEntries, nullptr)
							|| vecEntries.size() != 1)
						{
							++failures;
							OptionsSelfTestDiag(L"task96: csv import rows != 1");
						} else if (!WriteOrgCsvFile(wstrCsvOut, vecEntries)) {
							++failures;
							OptionsSelfTestDiag(L"task96: csv export failed");
						} else {
							std::string strOut;
							if (!read_bytes(wstrCsvOut, &strOut) || strOut != csv_sample) {
								++failures;
								OptionsSelfTestDiag(L"task96: csv roundtrip not byte-identical");
							}
						}
					}
					::DeleteFileW(wstrLngA.c_str());
					::DeleteFileW(wstrLngB.c_str());
					::DeleteFileW(wstrCsvIn.c_str());
					::DeleteFileW(wstrCsvOut.c_str());
					::RemoveDirectoryW(wstrDir.c_str());
				}
				int page_child_count = 0;
				::EnumChildWindows(
					page,
					[](HWND, LPARAM param) -> BOOL {
						++(*reinterpret_cast<int*>(param));
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&page_child_count));
				if (page_child_count != 15) {
					++failures;
					wchar_t message[128] = {};
					std::swprintf(message, std::size(message),
								  L"opt: page child count got=%d want=15", page_child_count);
					OptionsSelfTestDiag(message);
				}
			}

			if (tree) {
				SelectOptionsTreeNode(tree, 10);
				HWND indexes_page = nullptr;
				::EnumChildWindows(
					dialog,
					[](HWND child, LPARAM param) -> BOOL {
						wchar_t cls[64] = {};
						::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
						const LONG style = ::GetWindowLongW(child, GWL_STYLE);
						if (::lstrcmpW(cls, L"#32770") == 0
							&& (style & WS_VISIBLE) != 0
							&& ::GetDlgCtrlID(child) == 1030)
						{
							*reinterpret_cast<HWND*>(param) = child;
							return FALSE;
						}
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&indexes_page));
				if (!indexes_page) {
					++failures;
					OptionsSelfTestDiag(L"opt: no visible Indexes page");
				} else {
					int count = 0;
					::EnumChildWindows(
						indexes_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 21) {
						++failures;
						wchar_t message[128] = {};
						std::swprintf(message, std::size(message),
									  L"opt: Indexes page controls got=%d want=21", count);
						OptionsSelfTestDiag(message);
					}
					struct IndexesCheck {
						WORD m_dwId;
						const wchar_t* m_pText;
					};
					static const IndexesCheck kIndexesChecks[] = {
						{1187, nullptr},
						{1188, L"&Browse..."},
						{1189, L"&Multi-user database filename"},
						{1192, L"&Compress database"},
						{1193, L"Index recent chan&ges"},
						{1194, L"Index file &size"},
						{1195, L"Fast s&ize sort"},
						{1204, L"Index folder si&ze"},
						{1196, L"Index &date created"},
						{1198, L"Index da&te modified"},
						{1200, L"Index dat&e accessed"},
						{1202, L"Index &attributes"},
						{1191, L"&Force Rebuild"},
						{1190, L"&Restore Defaults"},
					};
					for (const auto& check : kIndexesChecks) {
						HWND item = ::GetDlgItem(indexes_page, check.m_dwId);
						if (!item) {
							++failures;
							wchar_t message[128] = {};
							std::swprintf(message, std::size(message),
										  L"opt: Indexes missing id=%d", check.m_dwId);
							OptionsSelfTestDiag(message);
							continue;
						}
						if (!check.m_pText) {
							continue;
						}
						wchar_t text[512] = {};
						::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, check.m_pText) != 0) {
							++failures;
							wchar_t message[256] = {};
							std::swprintf(message, std::size(message),
										  L"opt: Indexes text mismatch id=%d", check.m_dwId);
							OptionsSelfTestDiag(message);
						}
					}

					if (::IsWindowEnabled(::GetDlgItem(indexes_page, 1197))) {
						++failures;
						OptionsSelfTestDiag(L"opt: Indexes 1197 should be disabled");
					}
				}
			}

			if (tree) {
				SelectOptionsTreeNode(tree, 17);
				HWND http_page = nullptr;
				::EnumChildWindows(
					dialog,
					[](HWND child, LPARAM param) -> BOOL {
						wchar_t cls[64] = {};
						::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
						const LONG style = ::GetWindowLongW(child, GWL_STYLE);
						if (::lstrcmpW(cls, L"#32770") == 0
							&& (style & WS_VISIBLE) != 0
							&& ::GetDlgCtrlID(child) == 1037)
						{
							*reinterpret_cast<HWND*>(param) = child;
							return FALSE;
						}
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&http_page));
				if (!http_page) {
					++failures;
					OptionsSelfTestDiag(L"opt: no visible HTTP page id=1037");
				} else {
					int count = 0;
					::EnumChildWindows(
						http_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 24) {
						++failures;
						wchar_t message[128] = {};
						std::swprintf(message, std::size(message),
									  L"opt: HTTP page controls got=%d want=24", count);
						OptionsSelfTestDiag(message);
					}
					struct HttpCheck {
						WORD m_dwId;
						const wchar_t* m_pText;
					};
					static const HttpCheck kHttpChecks[] = {
						{1291, L"&Enable HTTP server"},
						{1302, L"Listen on &port:"},
						{1303, L"80"},
						{1308, L"&Username:"},
						{1310, L"Pass&word:"},
						{1292, L"Enable &logging"},
						{1305, L"Log &file:"},
						{1295, L"Selec&t..."},
						{1306, L"Maximum si&ze:"},
						{1307, L"KB"},
						{1296, L"&Serve pages from:"},
						{1298, L"&Browse..."},
						{1299, L"&Default page:"},
						{1293, L"&Allow file download"},
						{1314, L"&Restore Defaults"},
					};
					for (const auto& check : kHttpChecks) {
						HWND item = ::GetDlgItem(http_page, check.m_dwId);
						if (!item) {
							++failures;
							wchar_t message[128] = {};
							std::swprintf(message, std::size(message), L"opt: HTTP missing id=%d",
										  check.m_dwId);
							OptionsSelfTestDiag(message);
							continue;
						}
						wchar_t text[512] = {};
						::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, check.m_pText) != 0) {
							++failures;
							wchar_t message[256] = {};
							std::swprintf(message, std::size(message),
										  L"opt: HTTP text mismatch id=%d", check.m_dwId);
							OptionsSelfTestDiag(message);
						}
					}

					if (::IsWindowEnabled(::GetDlgItem(http_page, 1293))) {
						++failures;
						OptionsSelfTestDiag(L"opt: HTTP 1293 should be disabled when server off");
					}
				}
			}

			static HWND g_selftest_find_out = nullptr;
			static int g_selftest_find_id = 0;
			const auto find_visible_page = [dialog](int page_id) -> HWND {
				g_selftest_find_out = nullptr;
				g_selftest_find_id = page_id;
				::EnumChildWindows(
					dialog,
					[](HWND child, LPARAM) -> BOOL {
						wchar_t cls[64] = {};
						::GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
						const LONG style = ::GetWindowLongW(child, GWL_STYLE);
						if (::lstrcmpW(cls, L"#32770") == 0
							&& (style & WS_VISIBLE) != 0
							&& ::GetDlgCtrlID(child) == g_selftest_find_id)
						{
							g_selftest_find_out = child;
							return FALSE;
						}
						return TRUE;
					},
					0);
				return g_selftest_find_out;
			};

			if (tree) {
				SelectOptionsTreeNode(tree, 16);
				if (HWND etp_page = find_visible_page(1036)) {
					int count = 0;
					::EnumChildWindows(
						etp_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 18) {
						++failures;
						OptionsSelfTestDiag(L"opt: ETP page controls != 18");
					}
					struct EtpCheck {
						WORD m_dwId;
						const wchar_t* m_pText;
					};
					static const EtpCheck kEtpChecks[] = {{1273, L"&Enable ETP/FTP server"},
														  {1274, L"Bind to &interfaces:"},
														  {1278, L"Listen on &port:"},
														  {1280, L"&Username:"},
														  {1282, L"Pass&word:"},
														  {1276, L"Enable &logging"},
														  {1287, L"Log &file:"},
														  {1288, L"Maximum si&ze:"},
														  {1289, L"KB"},
														  {1277, L"&Allow file download"},
														  {1290, L"&Restore Defaults"}};
					for (const auto& check : kEtpChecks) {
						HWND item = ::GetDlgItem(etp_page, check.m_dwId);
						if (!item) {
							++failures;
							OptionsSelfTestDiag(L"opt: ETP missing control");
							continue;
						}
						wchar_t text[512] = {};
						::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, check.m_pText) != 0) {
							++failures;
							OptionsSelfTestDiag(L"opt: ETP text mismatch");
						}
					}
					::CheckDlgButton(etp_page, 1273, BST_CHECKED);
					::SendMessageW(etp_page, kMsgPageCommit, 0, 0);
					if (!settings.etp_server_enabled) {
						++failures;
						OptionsSelfTestDiag(L"opt: ETP commit did not set etp_server_enabled");
					}
					settings.etp_server_enabled = false;
				} else {
					++failures;
					OptionsSelfTestDiag(L"opt: no ETP page id=1036");
				}
			}

			if (tree) {
				SelectOptionsTreeNode(tree, 13);
				if (HWND folders_page = find_visible_page(1033)) {
					int count = 0;
					::EnumChildWindows(
						folders_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 20) {
						++failures;
						OptionsSelfTestDiag(L"opt: Folders page controls != 20");
					}
					if (!::GetDlgItem(folders_page, 1213)
						|| !::GetDlgItem(folders_page, 1214)
						|| !::GetDlgItem(folders_page, 1217))
					{
						++failures;
						OptionsSelfTestDiag(L"opt: Folders missing controls");
					}
					::SendDlgItemMessageW(folders_page, 1213, LB_ADDSTRING, 0,
										  reinterpret_cast<LPARAM>(L"Z:/selftest_folder"));
					::SendMessageW(folders_page, kMsgPageCommit, 0, 0);
					bool found = false;
					for (const auto& folder : settings.folders) {
						if (folder == L"Z:/selftest_folder") {
							found = true;
						}
					}
					if (!found) {
						++failures;
						OptionsSelfTestDiag(L"opt: Folders commit did not read listbox");
					}
					settings.folders.clear();
				} else {
					++failures;
					OptionsSelfTestDiag(L"opt: no Folders page id=1033");
				}
			}

			if (tree) {
				SelectOptionsTreeNode(tree, 15);
				if (HWND exclude_page = find_visible_page(1035)) {
					int count = 0;
					::EnumChildWindows(
						exclude_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 13) {
						++failures;
						OptionsSelfTestDiag(L"opt: Exclude page controls != 13");
					}
					::CheckDlgButton(exclude_page, 1038, BST_CHECKED);
					::CheckDlgButton(exclude_page, 1039, BST_CHECKED);
					::SendMessageW(exclude_page, kMsgPageCommit, 0, 0);
					if (!settings.exclude_list_enabled
						|| !settings.exclude_hidden_files_and_folders)
					{
						++failures;
						OptionsSelfTestDiag(L"opt: Exclude commit did not write flags");
					}
					settings.exclude_list_enabled = false;
					settings.exclude_hidden_files_and_folders = false;
				} else {
					++failures;
					OptionsSelfTestDiag(L"opt: no Exclude page id=1035");
				}
			}

			if (tree) {
				SelectOptionsTreeNode(tree, 5);
				HWND view_page = find_visible_page(1025);
				if (!view_page) {
					++failures;
					OptionsSelfTestDiag(L"opt: no View page id=1025");
				} else {
					int count = 0;
					::EnumChildWindows(
						view_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 14) {
						++failures;
						OptionsSelfTestDiag(L"opt: View page controls != 14");
					}
					HWND double_buffer = ::GetDlgItem(view_page, 1080);
					HWND alternate_row = ::GetDlgItem(view_page, 1082);
					if (!double_buffer || !alternate_row) {
						++failures;
						OptionsSelfTestDiag(L"opt: View missing 1080/1082");
					} else {
						::CheckDlgButton(view_page, 1080, BST_CHECKED);
						::CheckDlgButton(view_page, 1082, BST_CHECKED);
						::SendMessageW(view_page, kMsgPageCommit, 0, 0);
						if (!settings.double_buffer || !settings.alternate_row) {
							++failures;
							OptionsSelfTestDiag(L"opt: View commit did not write settings");
						}
						settings.double_buffer = false;
						settings.alternate_row = false;
					}
				}

				SelectOptionsTreeNode(tree, 5);
				if (HWND navigate_view = find_visible_page(1025)) {
					::CheckDlgButton(navigate_view, 1080, BST_CHECKED);
					SelectOptionsTreeNode(tree, 9);
					if (!settings.double_buffer) {
						++failures;
						OptionsSelfTestDiag(
							L"opt: switch page lost View double_buffer (B_navigate)");
					}
					settings.double_buffer = false;

					if (HWND navigate_history = find_visible_page(1029)) {
						::CheckDlgButton(navigate_history, 1172, BST_UNCHECKED);
						SelectOptionsTreeNode(tree, 5);
						if (settings.search_history_add) {
							++failures;
							OptionsSelfTestDiag(
								L"opt: switch page lost History search_history_add");
						}
						settings.search_history_add = true;
					}
				} else {
					++failures;
					OptionsSelfTestDiag(L"opt: B_navigate view page missing");
				}
				SelectOptionsTreeNode(tree, 8);
				HWND keyboard_page = find_visible_page(1028);
				if (!keyboard_page) {
					++failures;
					OptionsSelfTestDiag(L"opt: no Keyboard page id=1028");
				} else {
					int count = 0;
					::EnumChildWindows(
						keyboard_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 15) {
						++failures;
						OptionsSelfTestDiag(L"opt: Keyboard page controls != 15");
					}
					for (int id : {1164, 1165, 1166, 1167, 1157, 1159}) {
						if (!::GetDlgItem(keyboard_page, id)) {
							++failures;
							OptionsSelfTestDiag(L"opt: Keyboard missing control");
						}
					}

					HWND command_list = ::GetDlgItem(keyboard_page, 1157);
					if (!command_list) {
						++failures;
						OptionsSelfTestDiag(L"opt: Keyboard 1157 missing");
					} else {
						const int count =
							static_cast<int>(::SendMessageW(command_list, LB_GETCOUNT, 0, 0));
						if (count != 178) {
							++failures;
							OptionsSelfTestDiag(L"opt: Keyboard 1157 item count != 178");
						}
						struct HotkeyExpect {
							int m_nCmd;
							const wchar_t* m_pText;
						};
						static const HotkeyExpect kExpected[] = {
							{40010, L"File | New Search Window"},
							{40014, L"File | Open File List..."},
							{40015, L"File | Close File List"},
							{40011, L"File | Close"},
							{40012, L"File | Export..."},
							{41007, L"File | Copy Full Name to Clipboard"},
							{41008, L"File | Copy Path to Clipboard"},
							{41068, L"File | Set Run Count..."},
							{41065, L"File | Create Shortcut"},
							{41004, L"File | Delete"},
							{41005, L"File | Delete (Permanently)"},
							{41050, L"File | Edit"}};
						for (int i = 0; i < static_cast<int>(std::size(kExpected)); ++i) {
							wchar_t text[256] = {};
							const int length = static_cast<int>(::SendMessageW(
								command_list, LB_GETTEXTLEN, static_cast<WPARAM>(i), 0));
							if (length <= 0 || length >= static_cast<int>(std::size(text))) {
								++failures;
								OptionsSelfTestDiag(L"opt: Keyboard 1157 item text length bad");
								break;
							}
							::SendMessageW(command_list, LB_GETTEXT, static_cast<WPARAM>(i),
										   reinterpret_cast<LPARAM>(text));
							if (::lstrcmpW(text, kExpected[i].m_pText) != 0) {
								++failures;
								OptionsSelfTestDiag(L"opt: Keyboard 1157 item text mismatch");
							}
							const LRESULT data = ::SendMessageW(command_list, LB_GETITEMDATA,
																static_cast<WPARAM>(i), 0);
							if (static_cast<int>(data) != kExpected[i].m_nCmd) {
								++failures;
								OptionsSelfTestDiag(L"opt: Keyboard 1157 item cmd mismatch");
							}
						}
					}
					HWND shortcut_list = ::GetDlgItem(keyboard_page, 1159);
					if (!shortcut_list) {
						++failures;
						OptionsSelfTestDiag(L"opt: Keyboard 1159 missing");
					} else {
						const int count =
							static_cast<int>(::SendMessageW(shortcut_list, LB_GETCOUNT, 0, 0));
						if (count != 1) {
							++failures;
							OptionsSelfTestDiag(L"opt: Keyboard 1159 item count != 1");
						} else {
							wchar_t text[256] = {};
							::SendMessageW(shortcut_list, LB_GETTEXT, 0,
										   reinterpret_cast<LPARAM>(text));
							if (::lstrcmpW(text, L"Ctrl+N (Global)") != 0) {
								++failures;
								OptionsSelfTestDiag(L"opt: Keyboard 1159 text mismatch");
							}
						}
					}

					{
						auto check = [&](bool ok, const wchar_t* message) {
							if (!ok) {
								++failures;
								OptionsSelfTestDiag(message);
							}
						};
						const std::vector<int> command_ids = KeyboardCommandIds();
						check(command_ids.size() == 178, L"shortcut: command id count != 178");
						std::set<std::wstring> key_names;
						bool all_named = true;
						for (int command_id : command_ids) {
							const std::wstring key_name = KeyboardCommandIniKey(command_id);
							if (key_name.empty()) {
								all_named = false;
							}
							key_names.insert(key_name);
						}
						check(all_named && key_names.size() == 178,
							  L"shortcut: ini key names not unique/complete (178)");
						check(KeyboardCommandIniKey(40010) == L"file_new_search_window_keys",
							  L"shortcut: 40010 key name mismatch");
						check(KeyboardCommandIniKey(40011) == L"file_close_keys",
							  L"shortcut: 40011 key name mismatch");
						check(KeyboardCommandIniKey(41067) == L"result_list_copy_as_csv_keys",
							  L"shortcut: 41067 key name mismatch");
						check(EncodeShortcut('N', true, false, false) == 0x014E,
							  L"shortcut: Ctrl+N encoding mismatch");

						if (keyboard_page) {
							settings.command_keys[40010] = L"334";
							FillKeyboardShortcutListForCommand(keyboard_page, 1159, &settings,
															   40010);
							HWND shortcut_list = ::GetDlgItem(keyboard_page, 1159);
							const int count = shortcut_list ? static_cast<int>(::SendMessageW(
																  shortcut_list, LB_GETCOUNT, 0, 0))
															: -1;
							wchar_t text[64] = {};
							if (shortcut_list && count == 1) {
								::SendMessageW(shortcut_list, LB_GETTEXT, 0,
											   reinterpret_cast<LPARAM>(text));
							}
							check(count == 1 && ::lstrcmpW(text, L"Ctrl+N (Global)") == 0,
								  L"shortcut: 1159 display from command_keys mismatch");
							settings.command_keys.erase(40010);
							FillKeyboardShortcutListForCommand(keyboard_page, 1159, &settings,
															   40010);
						}

						{
							struct CaptureTimerState {
								int m_nStage = 0;
							};
							static CaptureTimerState s_capture_timer;
							s_capture_timer.m_nStage = 0;
							auto timer_proc = [](HWND, UINT, UINT_PTR timer_id, DWORD) {
								HWND capture = ::FindWindowW(L"#32770", L"Add Keyboard Shortcut");
								if (!capture) {
									return;
								}
								++s_capture_timer.m_nStage;
								if (s_capture_timer.m_nStage == 1) {
									if (HWND key_edit = ::GetDlgItem(capture, 1170)) {
										::PostMessageW(key_edit, WM_KEYDOWN, VK_F12, 0);
									}
								} else if (s_capture_timer.m_nStage == 2) {
									::PostMessageW(capture, WM_COMMAND,
												   MAKEWPARAM(IDOK, BN_CLICKED), 0);
								} else {
									::KillTimer(nullptr, timer_id);
								}
							};
							UINT_PTR timer_id = ::SetTimer(nullptr, 0, 100, timer_proc);
							int captured = 0;
							const bool captured_ok =
								CaptureShortcut(nullptr, &settings, false, &captured);
							::KillTimer(nullptr, timer_id);
							check(captured_ok && captured == 0x7B,
								  L"shortcut: capture dialog F12 encoding mismatch");

							check(FormatShortcutListItem(0x1077) == L"F8 (Search Edit)"
								&& FormatShortcutListItem(0x2078) == L"F9 (Result List)"
								&& FormatShortcutListItem(0) == L"0x00 (Global)"
								&& FormatShortcutListItem(0x4E) == L"N (Global)",
								  L"shortcut: scoped display format mismatch");
						}

						wchar_t temp_dir[MAX_PATH] = {};
						::GetTempPathW(static_cast<DWORD>(std::size(temp_dir)), temp_dir);
						std::wstring ini_path =
							std::wstring(temp_dir) + L"ev_shortcut_selftest.ini";
						{
							std::string content =
								"[Everything]\r\nfile_close_keys=343,27\r\nkeep_me=42\r\n";
							HANDLE file =
								::CreateFileW(ini_path.c_str(), GENERIC_WRITE, 0, nullptr,
											  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
							if (file != INVALID_HANDLE_VALUE) {
								DWORD dwWritten = 0;
								::WriteFile(file, content.data(),
											static_cast<DWORD>(content.size()), &dwWritten, nullptr);
								::CloseHandle(file);
							}
						}
						Settings loaded;
						loaded.Load(ini_path);
						check(loaded.command_keys.count(40011)
							&& loaded.command_keys[40011] == L"343,27",
							  L"shortcut: ini load command_keys mismatch");
						loaded.command_keys[40012] = L"339";
						loaded.Save(ini_path);
						Settings reloaded;
						reloaded.Load(ini_path);
						check(reloaded.command_keys.count(40011)
							&& reloaded.command_keys[40011] == L"343,27"
							&& reloaded.command_keys.count(40012)
							&& reloaded.command_keys[40012] == L"339",
							  L"shortcut: ini save/load roundtrip mismatch");
						::DeleteFileW(ini_path.c_str());
					}

					settings.new_window_key = 0;
					::SetDlgItemTextW(keyboard_page, 1164, L"Ctrl+F7");
					::SendMessageW(keyboard_page, kMsgPageCommit, 0, 0);
					if (settings.new_window_key != 0x0176) {
						++failures;
						OptionsSelfTestDiag(L"opt: Keyboard new_window_key parse failed");
					}
					settings.new_window_key = 0;
					::SetDlgItemTextW(keyboard_page, 1164, L"");

					if (FormatHotkey(0x0176) != L"Ctrl+F7"
						|| FormatHotkey(0x0476) != L"Shift+F7"
						|| FormatHotkey(0x0776) != L"Ctrl+Alt+Shift+F7"
						|| !FormatHotkey(0).empty())
					{
						++failures;
						OptionsSelfTestDiag(L"opt: hotkey format mismatch");
					}

					settings.new_window_key = 0x0176;
					::SetDlgItemTextW(keyboard_page, 1170, L"");
					::SetDlgItemTextW(keyboard_page, 1164, L"");
					PageContext keyboard_context{};
					keyboard_context.m_pOwner = &context;
					keyboard_context.m_nPage = kPageKeyboard;
					keyboard_context.m_nNode = 8;
					InitPageControls(keyboard_context, keyboard_page);
					wchar_t shown[64] = {};
					::GetDlgItemTextW(keyboard_page, 1164, shown,
									  static_cast<int>(std::size(shown)));
					if (::lstrcmpW(shown, L"Ctrl+F7") != 0) {
						++failures;
						OptionsSelfTestDiag(L"opt: hotkey Init display mismatch");
					}
					CommitPageControls(keyboard_context, keyboard_page);
					if (settings.new_window_key != 0x0176) {
						++failures;
						OptionsSelfTestDiag(L"opt: hotkey roundtrip changed value");
					}
					settings.new_window_key = 0;
				}
				SelectOptionsTreeNode(tree, 9);
				HWND history_page = find_visible_page(1029);
				if (!history_page) {
					++failures;
					OptionsSelfTestDiag(L"opt: no History page id=1029");
				} else {
					int count = 0;
					::EnumChildWindows(
						history_page,
						[](HWND, LPARAM param) -> BOOL {
							++(*reinterpret_cast<int*>(param));
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count));
					if (count != 16) {
						++failures;
						OptionsSelfTestDiag(L"opt: History page controls != 16");
					}
					struct HistoryCheck {
						WORD m_dwId;
						const wchar_t* m_pText;
					};
					static const HistoryCheck kHistoryChecks[] = {
						{1172, L"&Enable search history"},
						{1177, L"&Always show search suggestions"},
						{1176, L"&Clear Now"},
						{1181, L"Enable run &history"},
						{1186, L"&Restore Defaults"}};
					for (const auto& check : kHistoryChecks) {
						HWND item = ::GetDlgItem(history_page, check.m_dwId);
						if (!item) {
							++failures;
							OptionsSelfTestDiag(L"opt: History missing control");
							continue;
						}
						wchar_t text[512] = {};
						::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, check.m_pText) != 0) {
							++failures;
							OptionsSelfTestDiag(L"opt: History text mismatch");
						}
					}
					::CheckDlgButton(history_page, 1172, BST_CHECKED);
					::CheckDlgButton(history_page, 1177, BST_CHECKED);
					::SendMessageW(history_page, kMsgPageCommit, 0, 0);
					if (!settings.search_history_add || !settings.search_history_always_suggest) {
						++failures;
						OptionsSelfTestDiag(L"opt: History commit did not write settings");
					}
					settings.search_history.push_back(L"selftest-history-entry");
					::SendMessageW(history_page, WM_COMMAND, 1176, 0);
					if (!settings.search_history.empty()) {
						++failures;
						OptionsSelfTestDiag(L"opt: History Clear Now did not clear search history");
					}
				}
			}

			if (tree) {
				struct PageCheck {
					WORD m_dwId;
					const wchar_t* m_pText;
				};
				const auto check_page = [&](int node, int page_id, int expected,
											const PageCheck* checks, int check_count) {
					SelectOptionsTreeNode(tree, node);
					HWND page = find_visible_page(page_id);
					if (!page) {
						++failures;
						OptionsSelfTestDiag(L"opt: missing page in UI-subpages batch");
						return;
					}
					struct CountCtx {
						HWND m_hPage;
						int m_nCount;
					};
					CountCtx count_ctx{page, 0};
					::EnumChildWindows(
						page,
						[](HWND child, LPARAM param) -> BOOL {
							auto* ctx = reinterpret_cast<CountCtx*>(param);
							if (::GetParent(child) == ctx->m_hPage) {
								++ctx->m_nCount;
							}
							return TRUE;
						},
						reinterpret_cast<LPARAM>(&count_ctx));
					const int count = count_ctx.m_nCount;
					if (count != expected) {
						++failures;
						OptionsSelfTestDiag(L"opt: UI-subpage control count mismatch");
					}
					for (int i = 0; i < check_count; ++i) {
						HWND item = ::GetDlgItem(page, checks[i].m_dwId);
						if (!item) {
							++failures;
							OptionsSelfTestDiag(L"opt: UI-subpage missing id");
							continue;
						}
						if (!checks[i].m_pText) {
							continue;
						}
						wchar_t text[512] = {};
						::GetWindowTextW(item, text, static_cast<int>(std::size(text)));
						if (::lstrcmpW(text, checks[i].m_pText) != 0) {
							++failures;
							OptionsSelfTestDiag(L"opt: UI-subpage text mismatch");
						}
					}
				};
				static const PageCheck kUiPageChecks[] = {{1066, L"Run in &background"},
														  {1069, L"Show tray &icon"},
														  {1071, L"Single click &tray"},
														  {1079, L"&Full row select"},
														  {1070, L"&Restore Defaults"}};
				static const PageCheck kHomePageChecks[] = {
					{1100, nullptr}, {1110, nullptr}, {1118, L"&Restore Defaults"}};
				static const PageCheck kSearchPageChecks[] = {
					{1119, L"Fast &ASCII search"},
					{1120, L"Match &path when a search term contains a path separator"},
					{1127, L"&Restore Defaults"}};
				static const PageCheck kResultsPageChecks[] = {
					{1128, L"&Hide results when the search is empty"},
					{1133, L"&Close window on execute"},
					{1141, L"&Restore Defaults"}};
				static const PageCheck kContextPageChecks[] = {
					{1093, L"Settings for Open (Folders) context menu item"},
					{1094, L"&Command:"},
					{1099, L"&Restore Defaults"}};
				static const PageCheck kFontsPageChecks[] = {
					{1142, nullptr}, {1143, nullptr}, {1156, L"&Restore Defaults"}};
				check_page(1, 1021, 14, kUiPageChecks, static_cast<int>(std::size(kUiPageChecks)));
				check_page(2, 1022, 29, kHomePageChecks,
						   static_cast<int>(std::size(kHomePageChecks)));
				check_page(3, 1023, 10, kSearchPageChecks,
						   static_cast<int>(std::size(kSearchPageChecks)));
				check_page(4, 1024, 18, kResultsPageChecks,
						   static_cast<int>(std::size(kResultsPageChecks)));
				check_page(6, 1026, 9, kContextPageChecks,
						   static_cast<int>(std::size(kContextPageChecks)));

				{
					SelectOptionsTreeNode(tree, 6);
					if (HWND context_page = find_visible_page(1026)) {
						HWND hList = ::GetDlgItem(context_page, 1092);
						const LRESULT nCount =
							hList ? ::SendMessageW(hList, LB_GETCOUNT, 0, 0) : -1;
						if (nCount != static_cast<LRESULT>(std::size(kContextMenuPageItems))) {
							++failures;
							OptionsSelfTestDiag(L"opt: context list count != 17");
						} else {
							::SendMessageW(hList, LB_SETCURSEL, 1, 0);
							::SendMessageW(context_page, WM_COMMAND,
										   MAKEWPARAM(1092, LBN_SELCHANGE),
										   reinterpret_cast<LPARAM>(hList));
							wchar_t title[256] = {};
							::GetDlgItemTextW(context_page, 1093, title,
											  static_cast<int>(std::size(title)));
							if (std::wstring(title).find(L"Open (Files)") == std::wstring::npos) {
								++failures;
								OptionsSelfTestDiag(L"opt: context title not updated");
							}
							::SetDlgItemTextW(context_page, 1095, L"testcmd %1");
							::SendMessageW(
								context_page, WM_COMMAND, MAKEWPARAM(1095, EN_CHANGE),
								reinterpret_cast<LPARAM>(::GetDlgItem(context_page, 1095)));
							if (settings.open_file_command != L"testcmd %1") {
								++failures;
								OptionsSelfTestDiag(L"opt: context command edit not saved");
							}
							::SendMessageW(
								context_page, WM_COMMAND, MAKEWPARAM(1099, BN_CLICKED),
								reinterpret_cast<LPARAM>(::GetDlgItem(context_page, 1099)));
							if (!settings.open_file_command.empty()
								|| settings.context_menu_type != 0)
							{
								++failures;
								OptionsSelfTestDiag(L"opt: context restore defaults failed");
							}
						}
					}
				}
				check_page(7, 1027, 22, kFontsPageChecks,
						   static_cast<int>(std::size(kFontsPageChecks)));

				SelectOptionsTreeNode(tree, 1);
				if (HWND ui_page = find_visible_page(1021)) {
					::CheckDlgButton(ui_page, 1069, BST_UNCHECKED);
					SelectOptionsTreeNode(tree, 3);
					if (settings.show_tray_icon) {
						++failures;
						OptionsSelfTestDiag(L"opt: UI page show_tray_icon commit lost on switch");
					}
					settings.show_tray_icon = true;
				}
				SelectOptionsTreeNode(tree, 3);
				if (HWND search_page = find_visible_page(1023)) {
					::CheckDlgButton(search_page, 1120, BST_CHECKED);
					SelectOptionsTreeNode(tree, 1);
					if (!settings.match_path_when_search_contains_path_separator) {
						++failures;
						OptionsSelfTestDiag(L"opt: Search page match_path commit lost on switch");
					}
					settings.match_path_when_search_contains_path_separator = false;
				}
			}
			::DestroyWindow(dialog);
		}
	}

	{
		if (kPageCount != 18 || kOptionsNodeCount != 18) {
			++failures;
			OptionsSelfTestDiag(L"opt18: page/node count != 18");
		}
		short shell_w = 260;
		short shell_h = 210;
		ComputeOptionsShellSize(&shell_w, &shell_h);
		DialogTemplateBuilder builder(
			WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
			L"Everything Options", 0, 0, shell_w, shell_h, kFontPointSize, kFontFace);
		BuildOptionsShellTemplate(builder, shell_w, shell_h);
		Settings settings18;
		settings18.ApplyDefaults();
		settings18.Sanitize();
		OptionsContext context;
		context.m_pSettings = &settings18;
		context.m_hInstance = instance;
		context.m_nInitial = 11;
		HWND dialog = ::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr,
												   OptionsProc, reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
			OptionsSelfTestDiag(L"opt18: dialog create failed");
		} else {
			HWND tree18 = ::GetDlgItem(dialog, IDC_OPT_TREE);

			for (int node = 0; node < kOptionsNodeCount; ++node) {
				SelectOptionsTreeNode(tree18, node);
				HWND page = ::GetDlgItem(dialog, 1020 + node);
				if (!page) {
					++failures;
					wchar_t message[128] = {};
					std::swprintf(message, std::size(message), L"opt18: missing page id=%d",
								  1020 + node);
					OptionsSelfTestDiag(message);
					continue;
				}
				struct CountCtx18 {
					HWND m_hPage;
					int m_nCount;
				};
				CountCtx18 count_ctx18{page, 0};
				::EnumChildWindows(
					page,
					[](HWND child, LPARAM param) -> BOOL {
						auto* ctx = reinterpret_cast<CountCtx18*>(param);
						if (::GetParent(child) == ctx->m_hPage) {
							++ctx->m_nCount;
						}
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&count_ctx18));
				const int child_count = count_ctx18.m_nCount;
				const int want = NodeControls(node).m_nCount;
				if (child_count != want) {
					++failures;
					wchar_t message[160] = {};
					std::swprintf(message, std::size(message),
								  L"opt18: page %d controls got=%d want=%d", 1020 + node,
								  child_count, want);
					OptionsSelfTestDiag(message);
				}
			}

			SelectOptionsTreeNode(tree18, 11);
			if (HWND ntfs = ::GetDlgItem(dialog, 1031)) {
				HWND list = ::GetDlgItem(ntfs, 1234);
				if (!list || ::SendMessageW(list, LB_GETCOUNT, 0, 0) < 1) {
					++failures;
					OptionsSelfTestDiag(L"opt18: NTFS volume list empty");
				}
				if (!::GetDlgItem(ntfs, 1246)) {
					++failures;
					OptionsSelfTestDiag(L"opt18: NTFS missing 1246");
				}
			} else {
				++failures;
				OptionsSelfTestDiag(L"opt18: no NTFS page id=1031");
			}
			SelectOptionsTreeNode(tree18, 12);
			if (HWND refs = ::GetDlgItem(dialog, 1032)) {
				if (!::GetDlgItem(refs, 1254) || !::GetDlgItem(refs, 1259)) {
					++failures;
					OptionsSelfTestDiag(L"opt18: ReFS missing controls");
				}
			} else {
				++failures;
				OptionsSelfTestDiag(L"opt18: no ReFS page id=1032");
			}
			SelectOptionsTreeNode(tree18, 14);
			if (HWND file_lists = ::GetDlgItem(dialog, 1034)) {
				if (!::GetDlgItem(file_lists, 1207) || !::GetDlgItem(file_lists, 1212)) {
					++failures;
					OptionsSelfTestDiag(L"opt18: File Lists missing 1207/1212");
				}
			} else {
				++failures;
				OptionsSelfTestDiag(L"opt18: no File Lists page id=1034");
			}

			SelectOptionsTreeNode(tree18, 11);
			::SendMessageW(dialog, WM_COMMAND, IDOK, 0);
			if (settings18.last_options_page != 11) {
				++failures;
				wchar_t message[128] = {};
				std::swprintf(message, std::size(message),
							  L"opt18: last_options_page got=%d want=11",
							  settings18.last_options_page);
				OptionsSelfTestDiag(message);
			}
			if (::IsWindow(dialog)) {
				::DestroyWindow(dialog);
			}
		}
	}

	{
		const DWORD dwAboutStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPSIBLINGS |
								  WS_CLIPCHILDREN | DS_3DLOOK | DS_FIXEDSYS | DS_MODALFRAME |
								  DS_SETFONT;
		DialogTemplateBuilder builder(dwAboutStyle, 0, L"About Everything", 0, 0, 200, 150,
									  kAboutFontPt, kAboutDtFont);
		HWND dialog =
			::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr, AboutProc, 0);
		if (!dialog) {
			++failures;
		} else {
			::DestroyWindow(dialog);
		}
	}

	{
		DialogTemplateBuilder builder(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME |
										  DS_SETFONT | DS_CENTER,
									  0, L"Rename", 0, 0, 240, 86, kFontPointSize, kFontFace);
		AddStatic(builder, 10, 10, 220, 10, IDC_INPUT_PROMPT, L"New name:");
		AddEdit(builder, 10, 26, 220, 13, IDC_INPUT_EDIT, L"");
		AddButton(builder, 128, 60, 50, 14, IDOK, L"OK", true);
		AddButton(builder, 182, 60, 50, 14, IDCANCEL, L"Cancel");

		std::wstring value = L"untitled.txt";
		InputContext context;
		context.m_pValue = &value;
		HWND dialog = ::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr,
												   InputProc, reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
		} else {
			::DestroyWindow(dialog);
		}
	}

	{
		DialogTemplateBuilder builder(
			WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
			L"Advanced Search", 0, 0, 300, 120, kFontPointSize, kFontFace);
		AddStatic(builder, 10, 10, 280, 10, IDC_ADV_NOTE, L"Additional search options:");
		AddEdit(builder, 10, 24, 280, 13, IDC_ADV_SEARCH, L"");
		AddCheck(builder, 10, 44, 90, 10, IDC_ADV_CASE, L"Match &case");
		AddCheck(builder, 104, 44, 100, 10, IDC_ADV_WHOLE_WORD, L"Match &whole word");
		AddButton(builder, 188, 92, 50, 14, IDOK, L"OK", true);
		AddButton(builder, 242, 92, 50, 14, IDCANCEL, L"Cancel");

		std::wstring search = L"test";
		AdvancedContext context;
		context.m_pValue = &search;
		HWND dialog =
			::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr, AdvancedProc,
										 reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
		} else {
			::DestroyWindow(dialog);
		}
	}

	{
		DialogTemplateBuilder builder(
			WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
			L"Organize Bookmarks", 0, 0, 300, 210, kFontPointSize, kFontFace);
		AddListBox(builder, 10, 10, 220, 150, IDC_ORG_ITEM_LIST);
		AddButton(builder, 236, 10, 54, 14, IDC_ORG_ADD, L"&Add...");
		AddButton(builder, 236, 28, 54, 14, IDC_ORG_EDIT, L"&Edit...");
		AddButton(builder, 236, 46, 54, 14, IDC_ORG_REMOVE, L"&Remove");
		AddButton(builder, 236, 64, 54, 14, IDC_ORG_MOVE_UP, L"&Move Up");
		AddButton(builder, 236, 82, 54, 14, IDC_ORG_MOVE_DOWN, L"&Move Down");
		AddButton(builder, 186, 186, 50, 14, IDOK, L"OK", true);
		AddButton(builder, 240, 186, 50, 14, IDCANCEL, L"Cancel");

		std::vector<SearchEntry> entries = settings.bookmarks;
		OrganizeRun context;
		context.m_pEntries = &entries;
		context.m_bIsFilter = false;
		HWND dialog =
			::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr, OrganizeProc,
										 reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
		} else {

			HWND list = ::GetDlgItem(dialog, IDC_ORG_ITEM_LIST);
			if (!list || ::SendMessageW(list, LB_GETCOUNT, 0, 0) != 1) {
				++failures;
			}
			::DestroyWindow(dialog);
		}
	}

	{
		DialogTemplateBuilder builder(
			WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER, 0,
			L"Edit Bookmark", 0, 0, 260, 110, kFontPointSize, kFontFace);
		AddStatic(builder, 10, 10, 50, 10, IDC_ENTRY_NAME_LABEL, L"&Name:");
		AddEdit(builder, 64, 8, 184, 13, IDC_ENTRY_NAME, L"");
		AddStatic(builder, 10, 30, 50, 10, IDC_ENTRY_SEARCH_LABEL, L"&Search:");
		AddEdit(builder, 64, 28, 184, 13, IDC_ENTRY_SEARCH, L"");
		AddStatic(builder, 10, 50, 50, 10, IDC_ENTRY_MACRO_LABEL, L"&Macro:");
		AddEdit(builder, 64, 48, 184, 13, IDC_ENTRY_MACRO, L"");
		AddButton(builder, 140, 78, 50, 14, IDOK, L"OK", true);
		AddButton(builder, 198, 78, 50, 14, IDCANCEL, L"Cancel");

		SearchEntry entry{L"name", L"search", L"macro"};
		EntryEditContext context;
		context.m_pEntry = &entry;
		HWND dialog =
			::CreateDialogIndirectParamW(instance, builder.GetTemplateData(), nullptr, EntryEditProc,
										 reinterpret_cast<LPARAM>(&context));
		if (!dialog) {
			++failures;
		} else {
			::DestroyWindow(dialog);
		}
	}

	{
		const auto expect = [&failures](const wchar_t* name, AdvancedFields f,
										const wchar_t* want) {
			const std::wstring got = ComposeAdvanced(f);
			if (::lstrcmpW(got.c_str(), want) != 0) {
				++failures;
				wchar_t message[256] = {};
				std::swprintf(message, std::size(message), L"advanced %ls want=%ls got=%ls", name,
							  want, got.c_str());
				OptionsSelfTestDiag(message);
			}
		};
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			expect(L"all", f, L"abc ");
		}
		{
			AdvancedFields f;
			f.m_wstrExactPhrase = L"def";
			expect(L"phrase", f, L"def ");
		}
		{
			AdvancedFields f;
			f.m_wstrAnyWords = L"ghi";
			expect(L"any", f, L"ghi ");
		}
		{
			AdvancedFields f;
			f.m_wstrNoneWords = L"jkl";
			expect(L"none", f, L"!jkl ");
		}
		{
			AdvancedFields f;
			f.m_wstrInFile = L"content";
			expect(L"infile", f, L"content:content ");
		}
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			f.m_bAllCase = true;
			expect(L"case", f, L"case:abc ");
		}
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			f.m_bAllWhole = true;
			expect(L"whole", f, L"wholeword:abc ");
		}
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			f.m_bAllDiacritics = true;
			expect(L"dia", f, L"diacritics:abc ");
		}
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			f.m_wstrExactPhrase = L"def";
			expect(L"two", f, L"abc def ");
		}
		{
			AdvancedFields f;
			f.m_wstrLocated = L"C:\\Windows";
			expect(L"loc", f, L"parent:C:\\Windows ");
		}
		{
			AdvancedFields f;
			f.m_wstrLocated = L"C:\\Windows";
			f.m_bIncludeSubfolders = true;
			expect(L"parent", f, L"path:C:\\Windows ");
		}
		{
			AdvancedFields f;
			f.m_wstrExtension = L"txt";
			expect(L"ext", f, L"ext:txt ");
		}
		{
			AdvancedFields f;
			f.m_wstrSizeMin = L"5";
			f.m_wstrSizeMinUnit = L"MB";
			expect(L"smin", f, L"size:>=5mb ");
		}
		{
			AdvancedFields f;
			f.m_wstrSizeMin = L"5";
			f.m_wstrSizeMinUnit = L"KB";
			expect(L"smin-kb", f, L"size:>=5kb ");
		}
		{
			AdvancedFields f;
			f.m_wstrSizeMin = L"5";
			f.m_wstrSizeMinUnit = L"Bytes";
			expect(L"smin-b", f, L"size:>=5 ");
		}
		{
			AdvancedFields f;
			f.m_wstrInFile = L"abc";
			f.m_nContentTypeIndex = 2;
			expect(L"utf8", f, L"utf8content:abc ");
		}
		{
			AdvancedFields f;
			f.m_wstrInFile = L"abc";
			f.m_nContentTypeIndex = 1;
			expect(L"ansi", f, L"ansicontent:abc ");
		}
		{
			AdvancedFields f;
			f.m_nTypeIndex = 3;
			expect(L"folder", f, L"folder: ");
		}
		{
			AdvancedFields f;
			f.m_nTypeIndex = 4;
			expect(L"empty", f, L"empty: ");
		}
		{
			AdvancedFields f;
			f.m_wstrAllWords = L"abc";
			f.m_wstrInFile = L"def";
			f.m_wstrSizeMin = L"5";
			f.m_wstrSizeMinUnit = L"MB";
			expect(L"order", f, L"abc size:>=5mb content:def ");
		}
		{
			AdvancedFields f;
			f.m_wstrSizeMax = L"10";
			f.m_wstrSizeMaxUnit = L"MB";
			expect(L"smax", f, L"size:<=10mb ");
		}
		{
			AdvancedFields f;
			f.m_bAttributeArchive = true;
			expect(L"attrib", f, L"attrib:A ");
		}
		{
			AdvancedFields f;
			f.m_bAttributeArchive = true;
			f.m_bAttributeCompressed = true;
			expect(L"attrib-multi", f, L"attrib:AC ");
		}
		{
			AdvancedFields f;
			f.m_DateModified.m_bMinEnabled = true;
			f.m_DateModified.m_Min.wYear = 2020;
			f.m_DateModified.m_Min.wMonth = 1;
			f.m_DateModified.m_Min.wDay = 2;
			f.m_DateModified.m_bMaxEnabled = true;
			f.m_DateModified.m_Max.wYear = 2021;
			f.m_DateModified.m_Max.wMonth = 3;
			f.m_DateModified.m_Max.wDay = 4;
			expect(L"date-range", f, L"dm:2020-01-02..2021-03-04 ");
		}
		{
			AdvancedFields f;
			f.m_wstrRunCountMin = L"2";
			expect(L"runcount", f, L"runcount:>=2 ");
		}
		{
			AdvancedFields f;
			f.m_bDupeName = true;
			expect(L"dupe", f, L"dupe: ");
		}
		{
			AdvancedFields f;
			f.m_wstrFileListNames = L"a|b";
			expect(L"filelist", f, L"filelist:a|b ");
		}
		{
			AdvancedFields f;
			f.m_wstrFilterSearch = L"ext:mp3";
			expect(L"filter", f, L"ext:mp3 ");
		}
	}

	{
		const auto diag = [](const wchar_t* lpcwszWhat) {
			std::FILE* pF = nullptr;
			if (::_wfopen_s(&pF, L"C:\\evtmp\\t91\\ui158_diag.txt", L"a") == 0 && pF) {
				std::fwprintf(pF, L"%ls\n", lpcwszWhat);
				std::fclose(pF);
			}
		};
		bool ok = true;
		if (AdvancedSyntaxFieldCount() != 121) {
			ok = false;
			diag(L"count != 121");
		}
		for (size_t nI = 0; nI < AdvancedSyntaxFieldCount(); ++nI) {
			const AdvancedSyntaxField& refF = kAdvancedSyntaxFields[nI];
			const size_t nLen = ::wcslen(refF.m_pName);
			if (nLen < 2 || refF.m_pName[nLen - 1] != L':') {
				ok = false;
				diag(L"name not xxx:");
			}
			if (refF.m_pSample[0] == 0) {
				ok = false;
				diag(L"sample empty");
			}
			if (refF.m_pPage[0] == 0) {
				ok = false;
				diag(L"page empty");
			}
			if (refF.m_pHelp[0] == 0) {
				ok = false;
				diag(L"help empty");
			}
			if (refF.m_nControlId != 0) {
				bool bFound = false;
				for (const PageControlEntryOld& refC : kAdvancedCoreControls) {
					if (refC.m_dwId == refF.m_nControlId) {
						bFound = true;
					}
				}
				for (const PageControlEntryOld& refC : kAdvancedLowerControls) {
					if (refC.m_dwId == refF.m_nControlId) {
						bFound = true;
					}
				}
				if (!bFound) {
					ok = false;
					diag(L"control id missing in page tables");
				}
			}
		}

		DialogTemplateBuilder tagPage(WS_CHILD | DS_CONTROL | WS_CLIPCHILDREN, 0, L"", 0, 0, 580,
									  410, kPageFontPointSize, kFontFace);
		tagPage.DisableFontCompensation();
		BuildAdvancedPageTemplate(tagPage);
		HWND hPageParent = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 120, 40, nullptr,
											 nullptr, instance, nullptr);
		HWND hPage = ::CreateDialogIndirectParamW(instance, tagPage.GetTemplateData(), hPageParent,
												  AdvancedPageProc, 0);
		int nPageChildren = 0;
		if (hPage) {
			struct CountCtx {
				int* pN;
			} tagCtx{&nPageChildren};
			::EnumChildWindows(
				hPage,
				[](HWND, LPARAM p) -> BOOL {
					++*reinterpret_cast<CountCtx*>(p)->pN;
					return TRUE;
				},
				reinterpret_cast<LPARAM>(&tagCtx));
			::DestroyWindow(hPage);
		} else {
			diag(L"page dialog create failed");
		}
		if (hPageParent) {
			::DestroyWindow(hPageParent);
		}
		if (nPageChildren != 142) {
			ok = false;
			diag(L"page children != 142");
		}
		if (!ok) {
			++failures;
			OptionsSelfTestDiag(L"advanced #158: 121-field/142-control check failed");
		} else {
			diag(L"advanced #158 OK: fields=121 page_controls=142 (+1000/OK/Cancel=145)");
		}
	}

	{
		InstallDialogChrome();
		if (!g_msg_filter_hook) {
			++failures;
			OptionsSelfTestDiag(L"install: msg filter hook not installed");
		}
		HWND parent = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 120, 40, nullptr,
										nullptr, ::GetModuleHandleW(nullptr), nullptr);
		HWND edit = parent
						? ::CreateWindowExW(0, L"Edit", L"abc", WS_CHILD | WS_VISIBLE, 0, 0, 80, 20,
											parent, nullptr, ::GetModuleHandleW(nullptr), nullptr)
						: nullptr;
		if (!edit) {
			++failures;
			OptionsSelfTestDiag(L"install: edit create failed");
		} else {
			MSG msg{};
			msg.hwnd = edit;
			msg.message = WM_KEYDOWN;
			msg.wParam = L'A';
			const LRESULT consumed = DialogMsgFilterProc(0, 0, reinterpret_cast<LPARAM>(&msg));
			const LRESULT selection = ::SendMessageW(edit, EM_GETSEL, 0, 0);
			if (consumed != 1) {
				++failures;
				OptionsSelfTestDiag(L"install: WM_KEYDOWN A not consumed");
			}
			if (LOWORD(selection) != 0 || HIWORD(selection) != 3) {
				++failures;
				OptionsSelfTestDiag(L"install: EM_SETSEL select-all failed");
			}
			::DestroyWindow(edit);
			if (parent) {
				::DestroyWindow(parent);
			}
		}
	}
	return failures;
}

namespace {

HHOOK g_dialog_icon_hook = nullptr;

HICON DialogIconLarge()
{
	static HICON icon = static_cast<HICON>(
		::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON,
					 ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), 0));
	return icon;
}

HICON DialogIconSmall()
{
	static HICON icon = static_cast<HICON>(
		::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON,
					 ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), 0));
	return icon;
}

HHOOK g_msg_filter_hook = nullptr;

bool IsAnyDialogActive()
{
	struct Ctx {
		bool m_bActive = false;
	} ctx;
	::EnumThreadWindows(
		::GetCurrentThreadId(),
		[](HWND window, LPARAM param) -> BOOL {
			auto* state = reinterpret_cast<Ctx*>(param);
			if (!::IsWindowVisible(window)) {
				return TRUE;
			}
			wchar_t cls[16]{};
			if (::GetClassNameW(window, cls, static_cast<int>(std::size(cls))) <= 0) {
				return TRUE;
			}
			if (::_wcsicmp(cls, L"#32770") != 0) {
				return TRUE;
			}
			wchar_t title[128]{};
			::GetWindowTextW(window, title, static_cast<int>(std::size(title)));
			static const wchar_t* const kDialogTitles[] = {
				L"Everything Options", L"Advanced Search",		 L"Organize Filters",
				L"Organize Bookmarks", L"Everything Properties", L"Everything"};
			for (const wchar_t* known : kDialogTitles) {
				if (::_wcsicmp(title, known) == 0) {
					state->m_bActive = true;
					return FALSE;
				}
			}
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&ctx));
	return ctx.m_bActive;
}

LRESULT CALLBACK DialogMsgFilterProc(int code, WPARAM wparam, LPARAM lparam)
{
	if (code < 0) {
		return ::CallNextHookEx(nullptr, code, wparam, lparam);
	}
	if (code == 0 && lparam) {
		const MSG* msg = reinterpret_cast<const MSG*>(lparam);

		if (msg->message == WM_KEYDOWN && msg->wParam == L'A') {
			wchar_t wszAryCls[16]{};
			if (::GetClassNameW(msg->hwnd, wszAryCls, static_cast<int>(std::size(wszAryCls))) > 0
				&& ::_wcsicmp(wszAryCls, L"Edit") == 0
				&& (::GetWindowLongW(msg->hwnd, GWL_STYLE) & WS_DISABLED) == 0)
			{
				::SendMessageW(msg->hwnd, EM_SETSEL, 0, -1);
				return 1;
			}
		}
	}
	return ::CallNextHookEx(nullptr, code, wparam, lparam);
}

LRESULT CALLBACK DialogIconHookProc(int code, WPARAM wparam, LPARAM lparam)
{
	if (code == HCBT_ACTIVATE) {
		HWND hwnd = reinterpret_cast<HWND>(wparam);
		wchar_t wszAryCls[16]{};
		if (::GetClassNameW(hwnd, wszAryCls, static_cast<int>(std::size(wszAryCls))) > 0
			&& ::_wcsicmp(wszAryCls, L"#32770") == 0)
		{
			if (HICON icon_big = DialogIconLarge()) {
				::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
			}
			if (HICON icon_tiny = DialogIconSmall()) {
				::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_tiny));
			}
		}
	}
	return ::CallNextHookEx(g_dialog_icon_hook, code, wparam, lparam);
}

}

namespace {

struct DefaultKey {
	int m_nCmd;
	const wchar_t* m_pValue;
};
const DefaultKey kKeyboardDefaults[] = {
	{40010, L"334"},	   {40014, L"335"},		  {40015, L""},			 {40011, L"343"},
	{40012, L"339"},	   {41007, L"9539"},	  {41008, L""},			 {41068, L""},
	{41065, L""},		   {41004, L"8238"},	  {41005, L"9262"},		 {41050, L""},
	{41000, L"8205"},	   {41057, L""},		  {41002, L""},			 {41048, L""},
	{41003, L"8461"},	   {41049, L""},		  {41056, L""},			 {41051, L""},
	{41053, L""},		   {41052, L""},		  {41054, L""},			 {41009, L"8717"},
	{41064, L"8517"},	   {41006, L"8305"},	  {41055, L""},			 {40013, L"337"},
	{41011, L""},		   {41076, L""},		  {41077, L""},			 {41078, L""},
	{41500, L""},		   {41501, L""},		  {41502, L""},			 {41503, L""},
	{41504, L""},		   {41505, L""},		  {41506, L""},			 {41507, L""},
	{41508, L""},		   {41509, L""},		  {41510, L""},			 {41511, L""},
	{41800, L""},		   {41801, L""},		  {40020, L"8536"},		 {40021, L"8515,8493"},
	{40022, L"8534,9261"}, {40023, L"8513"},	  {40029, L""},			 {40092, L""},
	{40093, L""},		   {40094, L""},		  {40095, L""},			 {40035, L""},
	{40055, L"592"},	   {40039, L""},		  {40051, L"1334"},		 {40052, L"1331"},
	{40053, L"1330"},	   {40054, L"1329"},	  {40057, L"1467"},		 {40058, L"1469"},
	{40045, L"561"},	   {40046, L"562"},		  {40047, L"563"},		 {40044, L"564"},
	{40030, L"443"},	   {40031, L"445"},		  {40032, L"304,352"},	 {40040, L"549,166"},
	{40041, L"551,167"},   {40049, L"548"},		  {40056, L"1352,328"},	 {41300, L"305"},
	{41301, L"306"},	   {41302, L"307"},		  {41303, L"308"},		 {41304, L"309"},
	{41305, L"310"},	   {41306, L"311"},		  {41307, L"312"},		 {41308, L""},
	{41309, L""},		   {41312, L""},		  {41310, L"313"},		 {41311, L""},
	{40037, L""},		   {40038, L""},		  {40036, L"116"},		 {40034, L"122"},
	{40050, L""},		   {40042, L""},		  {40043, L""},			 {40048, L""},
	{40060, L"329"},	   {40061, L"322"},		  {40062, L"341"},		 {40066, L"333"},
	{40063, L"338"},	   {40069, L""},		  {40067, L""},			 {40068, L"1350"},
	{40090, L"324"},	   {40091, L"1346"},	  {40074, L"336"},		 {40075, L"448"},
	{40076, L""},		   {40072, L""},		  {40073, L""},			 {40080, L"112"},
	{40084, L""},		   {40086, L""},		  {40085, L""},			 {40081, L""},
	{40082, L""},		   {40083, L"368"},		  {40087, L""},			 {42000, L"326,114,580"},
	{42019, L"4360"},	   {42020, L"4384"},	  {42021, L""},			 {42022, L"4646,4648"},
	{41019, L"8230,4134"}, {41018, L"8232,4136"}, {41020, L"8225,4129"}, {41021, L"8226,4130"},
	{41022, L"8228"},	   {41023, L"8227"},	  {41025, L"9254,5158"}, {41024, L"9256,5160"},
	{41026, L"9249,5153"}, {41027, L"9250,5154"}, {41028, L"9252"},		 {41029, L"9251"},
	{41031, L"8486,4390"}, {41030, L"8488,4392"}, {41032, L"8481,4385"}, {41033, L"8482,4386"},
	{41034, L"8484"},	   {41035, L"8483"},	  {41059, L"9510,5414"}, {41058, L"9512,5416"},
	{41060, L"9505,5409"}, {41061, L"9506,5410"}, {41062, L"9508"},		 {41063, L"9507"},
	{41010, L""},		   {41074, L""},		  {41075, L""},			 {41401, L""},
	{41402, L""},		   {41403, L""},		  {41404, L""},			 {41405, L""},
	{41406, L""},		   {41407, L""},		  {41408, L""},			 {41409, L""},
	{41410, L""},		   {41411, L""},		  {41412, L""},			 {41012, L"8555"},
	{41066, L""},		   {41046, L"9337"},	  {41036, L"8229"},		 {41037, L"8231"},
	{41038, L"8485"},	   {41039, L"8487"},	  {41070, L"9253"},		 {41071, L"9255"},
	{41072, L"9509"},	   {41073, L"9511"},	  {41040, L"8224"},		 {41041, L"8480"},
	{41067, L""},		   {42030, L""},
};
}

std::wstring StripEllipsis(std::wstring text)
{
	for (size_t pos = text.find(L"..."); pos != std::wstring::npos; pos = text.find(L"...")) {
		text.replace(pos, 3, L"");
	}
	return text;
}

std::wstring TrimSpaces(std::wstring text)
{
	while (!text.empty() && iswspace(text.front())) {
		text.erase(text.begin());
	}
	while (!text.empty() && iswspace(text.back())) {
		text.pop_back();
	}
	return text;
}

std::wstring AlnumToken(const std::wstring& word)
{
	std::wstring token;
	for (wchar_t ch : word) {
		if (!((ch >= L'a'
			&& ch <= L'z')
			|| (ch >= L'A'
			&& ch <= L'Z')
			|| (ch >= L'0'
			&& ch <= L'9')))
		{
			continue;
		}
		token.push_back(static_cast<wchar_t>(towlower(ch)));
	}
	return token;
}

std::wstring NormalizeCommandPart(const std::wstring& raw_part)
{
	const std::wstring part = TrimSpaces(StripEllipsis(raw_part));
	std::wstring section;
	size_t start = 0;
	while (start <= part.size()) {
		size_t end = part.find(L' ', start);
		if (end == std::wstring::npos) {
			end = part.size();
		}
		const std::wstring token = AlnumToken(part.substr(start, end - start));
		if (!token.empty()) {
			if (!section.empty()) {
				section.push_back(L'_');
			}
			section += token;
		}
		if (end >= part.size()) {
			break;
		}
		start = end + 1;
	}
	return section;
}

std::wstring NormalizeCommandText(const wchar_t* text)
{
	if (!text) {
		return {};
	}
	const std::wstring source(text);
	std::wstring out;
	bool first = true;
	size_t start = 0;
	while (start <= source.size()) {
		size_t end = source.find(L'|', start);
		if (end == std::wstring::npos) {
			end = source.size();
		}
		const std::wstring section = NormalizeCommandPart(source.substr(start, end - start));
		if (!section.empty()) {
			if (!first) {
				out.push_back(L'_');
			}
			out += section;
			first = false;
		}
		if (end >= source.size()) {
			break;
		}
		start = end + 1;
	}
	return out;
}

std::wstring KeyboardCommandIniKey(int command_id)
{
	for (const HotkeyEntry& entry : kKeyboardCommands) {
		if (entry.m_nCmd != command_id) {
			continue;
		}
		std::wstring out = NormalizeCommandText(entry.m_pText);
		if (!out.empty()) {
			out += L"_keys";
		}
		return out;
	}
	return {};
}

std::vector<int> KeyboardCommandIds()
{
	std::vector<int> ids;
	ids.reserve(std::size(kKeyboardCommands));
	for (const HotkeyEntry& entry : kKeyboardCommands) {
		ids.push_back(entry.m_nCmd);
	}
	return ids;
}

std::wstring KeyboardCommandDefaultKeys(int command_id)
{
	for (const DefaultKey& entry : kKeyboardDefaults) {
		if (entry.m_nCmd == command_id) {
			return entry.m_pValue ? entry.m_pValue : L"";
		}
	}
	return std::wstring();
}

void InstallDialogChrome()
{
	if (!g_dialog_icon_hook) {
		g_dialog_icon_hook =
			::SetWindowsHookExW(WH_CBT, &DialogIconHookProc, nullptr, ::GetCurrentThreadId());
	}
	if (!g_msg_filter_hook) {
		g_msg_filter_hook = ::SetWindowsHookExW(WH_MSGFILTER, &DialogMsgFilterProc, nullptr,
												::GetCurrentThreadId());
	}
}

void LanguageApply(int language)
{
	LanguageApplyImpl(language);
}

const wchar_t* LanguageTranslate(const wchar_t* text)
{
	return LanguageTranslateImpl(text);
}

bool OptionsLanguageRestartPending()
{
	return g_OptionsLanguageRestart;
}

void OptionsLanguageRestartClear()
{
	g_OptionsLanguageRestart = false;
}

}

