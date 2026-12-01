#pragma once
#ifndef IPC_HFB694C7B81E021A3F9CA8C4E3B55501E
#define IPC_HFB694C7B81E021A3F9CA8C4E3B55501E

#include "ev/common.h"

#include <cstdint>
#include <functional>

namespace ev::ipc {

constexpr DWORD kCopyDataCommandLineUtf8 = 0x00;
constexpr DWORD kCopyDataQueryA = 0x01;
constexpr DWORD kCopyDataQueryW = 0x02;
constexpr DWORD kCopyDataQuery2A = 0x11;
constexpr DWORD kCopyDataQuery2W = 0x12;

constexpr DWORD kCopyDataGetRunCountA = 0x13;
constexpr DWORD kCopyDataGetRunCountW = 0x14;
constexpr DWORD kCopyDataSetRunCountA = 0x15;
constexpr DWORD kCopyDataSetRunCountW = 0x16;
constexpr DWORD kCopyDataIncRunCountA = 0x17;
constexpr DWORD kCopyDataIncRunCountW = 0x18;

constexpr DWORD kQueryHeaderSize = 0x14;
constexpr DWORD kQuery2HeaderSize = 0x1C;
constexpr DWORD kCommandLineHeaderSize = 4;

constexpr DWORD kMaxQueryBytes = 0x10000;
constexpr DWORD kMaxListBytes = 64u * 1024u * 1024u;
constexpr DWORD kMaxResultCount = 1u << 24;

constexpr DWORD kOffsetNone = 0xFFFFFFFFu;

constexpr DWORD kSearchMatchCase = 0x00000001;
constexpr DWORD kSearchMatchWholeWord = 0x00000002;
constexpr DWORD kSearchMatchPath = 0x00000004;
constexpr DWORD kSearchRegex = 0x00000008;
constexpr DWORD kSearchMatchDiacritics = 0x00000010;
constexpr DWORD kSearchAllFlags = 0x1F;

constexpr DWORD kRequestFileName = 0x00000001;
constexpr DWORD kRequestPath = 0x00000002;
constexpr DWORD kRequestFullPathAndFileName = 0x00000004;
constexpr DWORD kRequestExtension = 0x00000008;
constexpr DWORD kRequestSize = 0x00000010;
constexpr DWORD kRequestDateCreated = 0x00000020;
constexpr DWORD kRequestDateModified = 0x00000040;
constexpr DWORD kRequestDateAccessed = 0x00000080;
constexpr DWORD kRequestAttributes = 0x00000100;
constexpr DWORD kRequestFileListFileName = 0x00000200;
constexpr DWORD kRequestRunCount = 0x00000400;
constexpr DWORD kRequestDateRun = 0x00000800;
constexpr DWORD kRequestDateRecentlyChanged = 0x00001000;
constexpr DWORD kRequestHighlightedName = 0x00002000;
constexpr DWORD kRequestHighlightedPath = 0x00004000;
constexpr DWORD kRequestHighlightedFullPathAndFileName = 0x00008000;

// The SDK numbers request flags exactly like the values above
// (Everything-SDK/ipc/everything_ipc.h, EVERYTHING_IPC_QUERY2_REQUEST_*).
constexpr DWORD kRequestAll = 0x0000FFFF;

constexpr DWORD kItemFlagFolder = 0x00000001;
constexpr DWORD kItemFlagDrive = 0x00000002;
constexpr DWORD kItemFlagVolume = 0x00000004;

// EVERYTHING_WM_IPC (WM_USER) integer commands, as sent by the SDK
// (Everything-SDK/ipc/everything_ipc.h: EVERYTHING_IPC_*) and answered by
// Everything's taskbar notification window.
constexpr DWORD kIpcGetMajorVersion = 0;
constexpr DWORD kIpcGetMinorVersion = 1;
constexpr DWORD kIpcGetRevision = 2;
constexpr DWORD kIpcGetBuildNumber = 3;
constexpr DWORD kIpcExit = 4;
constexpr DWORD kIpcGetTargetMachine = 5;
constexpr DWORD kIpcIsStartMenuShortcuts = 300;
constexpr DWORD kIpcIsQuickLaunchShortcut = 301;
constexpr DWORD kIpcIsDesktopShortcut = 302;
constexpr DWORD kIpcIsFolderContextMenu = 303;
constexpr DWORD kIpcIsRunOnSystemStartup = 304;
constexpr DWORD kIpcIsUrlProtocol = 305;
constexpr DWORD kIpcIsService = 306;
constexpr DWORD kIpcIsNtfsDriveIndexed = 400;
constexpr DWORD kIpcIsDbLoaded = 401;
constexpr DWORD kIpcIsDbBusy = 402;
constexpr DWORD kIpcIsAdmin = 403;
constexpr DWORD kIpcIsAppData = 404;
constexpr DWORD kIpcRebuildDb = 405;
constexpr DWORD kIpcUpdateAllFolderIndexes = 406;
constexpr DWORD kIpcSaveDb = 407;
constexpr DWORD kIpcSaveRunHistory = 408;
constexpr DWORD kIpcDeleteRunHistory = 409;
constexpr DWORD kIpcIsFastSort = 410;
constexpr DWORD kIpcIsFileInfoIndexed = 411;
constexpr DWORD kIpcQueueRebuildDb = 412;

constexpr DWORD kSortNone = 0;
constexpr DWORD kSortNameAscending = 1;
constexpr DWORD kSortNameDescending = 2;
constexpr DWORD kSortPathAscending = 3;
constexpr DWORD kSortPathDescending = 4;
constexpr DWORD kSortSizeAscending = 5;
constexpr DWORD kSortSizeDescending = 6;
constexpr DWORD kSortExtensionAscending = 7;
constexpr DWORD kSortExtensionDescending = 8;
constexpr DWORD kSortTypeAscending = 9;
constexpr DWORD kSortTypeDescending = 10;
constexpr DWORD kSortDateCreatedAscending = 11;
constexpr DWORD kSortDateCreatedDescending = 12;
constexpr DWORD kSortDateModifiedAscending = 13;
constexpr DWORD kSortDateModifiedDescending = 14;
constexpr DWORD kSortAttributesAscending = 15;
constexpr DWORD kSortAttributesDescending = 16;
constexpr DWORD kSortFileListFilenameAscending = 17;
constexpr DWORD kSortFileListFilenameDescending = 18;
constexpr DWORD kSortRunCountAscending = 19;
constexpr DWORD kSortRunCountDescending = 20;
constexpr DWORD kSortDateRecentlyChangedAscending = 21;
constexpr DWORD kSortDateRecentlyChangedDescending = 22;
constexpr DWORD kSortDateAccessedAscending = 23;
constexpr DWORD kSortDateAccessedDescending = 24;
constexpr DWORD kSortDateRunAscending = 25;
constexpr DWORD kSortDateRunDescending = 26;
constexpr DWORD kSortMax = kSortDateRunDescending;

DWORD NormalizeSortType(DWORD dwSortType);
inline DWORD NormalizeSortTypeOrZero(DWORD dwSortType)
{
	const DWORD dwV = NormalizeSortType(dwSortType);
	return dwV == 0xFFFFFFFFu ? kSortNone : dwV;
}

#pragma pack(push, 4)

struct QueryW {
	DWORD dwReplyHwnd;
	DWORD dwReplyCopydataMessage;
	DWORD dwSearchFlags;
	DWORD dwOffset;
	DWORD dwMaxResults;
};

struct Query2W {
	DWORD dwReplyHwnd;
	DWORD dwReplyCopydataMessage;
	DWORD dwSearchFlags;
	DWORD dwOffset;
	DWORD dwMaxResults;
	DWORD dwRequestFlags;
	DWORD dwSortType;
};

struct WireListHeader {
	DWORD dwTotitems;
	DWORD dwNumitems;
	DWORD dwOffset;
	DWORD dwRequestFlags;
	DWORD dwSortCode;
};

struct WireList2Header {
	DWORD dwTotfolders;
	DWORD dwTotfiles;
	DWORD dwTotitems;
	DWORD dwOffset;
	DWORD dwNumitems;
	DWORD dwOffsetEnd;
	DWORD dwReserved;
};

struct WireListItem {
	DWORD dwFlags;
	DWORD dwDataOffset;
};

#pragma pack(pop)

static_assert(sizeof(QueryW) == 20, "EVERYTHING_IPC_QUERYW must be 20 bytes");
static_assert(sizeof(Query2W) == 28, "EVERYTHING_IPC_QUERY2W must be 28 bytes");
static_assert(sizeof(WireListHeader) == 0x14, "LIST header must be 0x14");
static_assert(sizeof(WireList2Header) == 0x1C, "LIST2 header must be 0x1C");
static_assert(sizeof(WireListItem) == 8, "ITEM header must be 8");

struct Query {
	wstring search;
	DWORD dwSearchFlags = 0;
	DWORD dwOffset = 0;
	DWORD dwMaxResults = 0;
	DWORD dwSortType = kSortNone;
	DWORD dwRequestFlags = 0;
	DWORD dwReplyHwnd = 0;
	DWORD dwReplyMessage = 0;
	bool use_query2 = false;
	bool wide = true;
};

bool EncodeQueryW(const Query& query, vector<uint8_t>* out);

struct CommandLinePayload {
	DWORD dwFlags = 0;
	wstring command_line;
	wstring working_dir;
};
bool EncodeCommandLineUtf8(const CommandLinePayload& payload, vector<uint8_t>* out);

bool DecodeQuery(const void* data, DWORD dwSize, DWORD dwKind, Query* out);
bool DecodeCommandLineUtf8(const void* data, DWORD dwSize, CommandLinePayload* out);

enum class RunCountOp : DWORD {
	kNone = 0,
	kGet,
	kSet,
	kInc,
};

struct RunCountRequest {
	RunCountOp op = RunCountOp::kNone;
	bool wide = true;
	wstring path;
	DWORD dwValue = 0;
};

void SetIpcEnabled(bool enabled);
bool IpcEnabled();

struct ResultItem {
	wstring filename;
	wstring path;
	wstring full_path;
	wstring hl_name;
	wstring hl_path;
	wstring hl_full;
	DWORD dwFlags = 0;
	uint64_t size = 0;
	uint64_t date_modified = 0;
	uint64_t date_created = 0;
	uint64_t date_accessed = 0;
	DWORD dwAttributes = 0;
	wstring file_list_filename;
	DWORD dwRunCount = 0;
	uint64_t date_run = 0;
	uint64_t date_recently_changed = 0;
};

struct ResultList {
	DWORD dwTotalItems = 0;
	DWORD dwTotalFolders = 0;
	DWORD dwOffset = 0;
	DWORD dwSortCode = 0;
	vector<ResultItem> items;
};

bool EncodeListW(const ResultList& list, DWORD dwRequestFlags, vector<uint8_t>* out,
				 bool query2 = false, bool wide = true);

bool DecodeListW(const void* data, DWORD dwSize, ResultList* out, bool query2 = false,
				 bool wide = true, DWORD dwRequestFlags = 0);

enum class CopyDataCommand : DWORD {
	kNone = 0,
	kCommandLineUtf8,
	kQueryA,
	kQueryW,
	kQuery2A,
	kQuery2W,
	kGetRunCountA,
	kGetRunCountW,
	kSetRunCountA,
	kSetRunCountW,
	kIncRunCountA,
	kIncRunCountW,
	kReserved,
};

struct CopyDataTableEntry {
	DWORD dw_data = 0;
	CopyDataCommand command = CopyDataCommand::kNone;
	DWORD dwHandlerIndex = 0;
	const char* name = nullptr;
	bool wide = true;
};

constexpr DWORD kCopyDataSlotCount = 25;

const CopyDataTableEntry* CopyDataTable();

const CopyDataTableEntry* FindCopyDataEntry(DWORD dw_data);

struct LegacyListHeader {
	DWORD dwTotFolders;
	DWORD dwTotFiles;
	DWORD dwTotItems;
	DWORD dwNumFolders;
	DWORD dwNumFiles;
	DWORD dwNumItems;
	DWORD dwOffset;
};
struct LegacyItem {
	DWORD dwFlags;
	DWORD dwFilenameOffset;
	DWORD dwPathOffset;
};
static_assert(sizeof(LegacyListHeader) == 0x1C, "legacy LIST header must be 0x1C");
static_assert(sizeof(LegacyItem) == 12, "legacy ITEM must be 12 bytes");
bool EncodeLegacyListW(const ResultList& list, vector<uint8_t>* out, bool wide = true);
bool DecodeLegacyListW(const void* data, DWORD dwSize, ResultList* out, bool wide = true);

class ICopyDataHost {
	public:
	virtual ~ICopyDataHost() = default;

	virtual bool OnCopyDataQuery(const Query& query, ResultList* out) = 0;

	virtual bool OnCopyDataCommandLine(const CommandLinePayload& payload)
	{
		(void)payload;
		return false;
	}

	virtual bool OnCopyDataRunCount(RunCountOp op, wstring_view path, DWORD dwValue, DWORD* dwResult)
	{
		(void)op;
		(void)path;
		(void)dwValue;
		(void)dwResult;
		return false;
	}

	// EVERYTHING_WM_IPC (WM_USER) integer commands, sent by the Everything SDK
	// (EVERYTHING_IPC_GET_MAJOR_VERSION ... EVERYTHING_IPC_IS_FILE_INFO_INDEXED).
	// Returns the value the sender expects as the SendMessage result.
	virtual LRESULT OnIpcCommand(DWORD dwCommand, DWORD dwParam)
	{
		(void)dwCommand;
		(void)dwParam;
		return 0;
	}
};

struct CopyDataReply {
	DWORD dwHwnd = 0;
	DWORD dwMessage = 0;
	vector<uint8_t> payload;
	bool sent = false;
};

bool ProcessCopyData(UINT message, WPARAM wparam, LPARAM lparam, HWND server_window,
					 ICopyDataHost* host, LRESULT* lresult, CopyDataReply* reply_out = nullptr);

bool SendCopyDataReply(DWORD dwReplyHwnd, DWORD dwReplyMessage, HWND server_window,
					   const vector<uint8_t>& payload, DWORD dwTimeoutMs = 3000);

wstring BuildPipeName(wstring_view instance_name, bool service);

wstring CustomPipeName();

class IQueryHandler {
	public:
	virtual ~IQueryHandler() = default;
	virtual bool OnQuery(const Query& query, ResultList* out) = 0;
	virtual bool OnCommand(wstring_view command)
	{
		(void)command;
		return false;
	}
};

wstring BuildWindowClassName(wstring_view instance_name);

HWND FindEverythingWindow();
HWND FindEverythingWindow(wstring_view instance_name);

bool SendCommandLine(HWND target, const CommandLinePayload& payload, DWORD dwTimeoutMs = 30000);

bool HandleCopyData(DWORD dw_data, const void* data, DWORD dwSize, Query* query,
					CommandLinePayload* command_line, RunCountRequest* run_count = nullptr);

int SelfTest();

const wstring& SelfTestDetail();

int SelfTestPipe();

}

#endif IPC_HFB694C7B81E021A3F9CA8C4E3B55501E
