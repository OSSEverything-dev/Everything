#include "ev/ipc.h"

#include "ev/util.h"

#include <atomic>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <unordered_map>

namespace ev::ipc {
namespace {

std::atomic<bool> g_bIpcEnabled{true};

std::mutex g_Mutex;
wstring g_wstrCustomPipeName;

wstring g_wstrSelfTestDetail;
int SelfTestFail(int nCaseNo, const wchar_t* pWhat)
{
	g_wstrSelfTestDetail += L"[ipc] case ";
	g_wstrSelfTestDetail += std::to_wstring(nCaseNo);
	g_wstrSelfTestDetail += L" failed: ";
	g_wstrSelfTestDetail += pWhat;
	g_wstrSelfTestDetail += L"\n";
	return nCaseNo;
}
template <typename T> T ReadStruct(const uint8_t* pBase, DWORD dwOffset)
{
	T value{};
	std::memcpy(&value, pBase + dwOffset, sizeof(T));
	return value;
}

bool ReadPayloadString(const uint8_t* p, DWORD dwBytes, bool bWide, wstring* pOut)
{
	if (!pOut) {
		return false;
	}
	pOut->clear();
	if (dwBytes == 0) {
		return false;
	}
	if (bWide) {
		const DWORD dwChars = dwBytes / 2;
		const wchar_t* w = reinterpret_cast<const wchar_t*>(p);
		for (DWORD dwI = 0; dwI < dwChars; ++dwI) {
			if (w[dwI] == L'\0') {
				pOut->assign(w, dwI);
				return true;
			}
		}
		return false;
	}
	const char* s = reinterpret_cast<const char*>(p);
	for (DWORD dwI = 0; dwI < dwBytes; ++dwI) {
		if (s[dwI] == 0) {
			*pOut = Utf8ToWide(string_view(s, dwI));
			return true;
		}
	}
	return false;
}

void AppendStringField(vector<uint8_t>* pOut, const wstring& refText, bool bWide)
{
	if (bWide) {
		const DWORD dwChars = static_cast<DWORD>(refText.size());
		const uint8_t* p = reinterpret_cast<const uint8_t*>(refText.data());
		pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&dwChars),
					 reinterpret_cast<const uint8_t*>(&dwChars) + sizeof(dwChars));
		pOut->insert(pOut->end(), p, p + static_cast<size_t>(dwChars) * sizeof(wchar_t));
		const wchar_t nul = L'\0';
		pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&nul),
					 reinterpret_cast<const uint8_t*>(&nul) + sizeof(nul));
	} else {
		const string utf8 = WideToUtf8(refText);
		const DWORD dwBytes = static_cast<DWORD>(utf8.size());
		pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&dwBytes),
					 reinterpret_cast<const uint8_t*>(&dwBytes) + sizeof(dwBytes));
		pOut->insert(pOut->end(), utf8.begin(), utf8.end());
		pOut->push_back(0);
	}
}

void AppendQword(vector<uint8_t>* pOut, uint64_t ullValue)
{
	pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&ullValue),
				 reinterpret_cast<const uint8_t*>(&ullValue) + sizeof(ullValue));
}

void AppendDword(vector<uint8_t>* pOut, DWORD dwValue)
{
	pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&dwValue),
				 reinterpret_cast<const uint8_t*>(&dwValue) + sizeof(dwValue));
}

wstring ExtensionOf(const wstring& refName)
{
	const size_t dot = refName.find_last_of(L'.');
	if (dot == wstring::npos || dot + 1 >= refName.size()) {
		return wstring();
	}
	return refName.substr(dot + 1);
}

bool IsRootPath(const wstring& refPath)
{
	return refPath.size() == 2 && refPath[1] == L':';
}

void AppendItemFields(vector<uint8_t>* pData, const ResultItem& item, DWORD dwRequestFlags,
					  bool bWide, DWORD dwBaseOffset)
{

	(void)dwBaseOffset;
	if (dwRequestFlags & kRequestFileName) {
		AppendStringField(pData, item.filename, bWide);
	}
	if (dwRequestFlags & kRequestPath) {
		AppendStringField(pData, item.path, bWide);
	}
	if (dwRequestFlags & kRequestFullPathAndFileName) {
		AppendStringField(pData, item.full_path.empty() ? item.filename : item.full_path, bWide);
	}
	if (dwRequestFlags & kRequestExtension) {
		// Folders have no extension (matches Everything's Query2 payload).
		AppendStringField(pData, (item.dwFlags & kItemFlagFolder) ? wstring() : ExtensionOf(item.filename),
						  bWide);
	}
	if (dwRequestFlags & kRequestSize) {
		AppendQword(pData, item.size);
	}
	if (dwRequestFlags & kRequestDateCreated) {
		AppendQword(pData, item.date_created);
	}
	if (dwRequestFlags & kRequestDateModified) {
		AppendQword(pData, item.date_modified);
	}
	if (dwRequestFlags & kRequestDateAccessed) {
		AppendQword(pData, item.date_accessed);
	}
	if (dwRequestFlags & kRequestAttributes) {
		AppendDword(pData, item.dwAttributes);
	}
	if (dwRequestFlags & kRequestFileListFileName) {
		AppendStringField(pData, item.file_list_filename, bWide);
	}
	if (dwRequestFlags & kRequestRunCount) {
		AppendDword(pData, item.dwRunCount);
	}
	if (dwRequestFlags & kRequestDateRun) {
		AppendQword(pData, item.date_run);
	}
	if (dwRequestFlags & kRequestDateRecentlyChanged) {
		AppendQword(pData, item.date_recently_changed);
	}
	if (dwRequestFlags & kRequestHighlightedName) {
		AppendStringField(pData, item.hl_name.empty() ? item.filename : item.hl_name, bWide);
	}
	if (dwRequestFlags & kRequestHighlightedPath) {
		AppendStringField(pData, item.hl_path.empty() ? item.path : item.hl_path, bWide);
	}
	if (dwRequestFlags & kRequestHighlightedFullPathAndFileName) {
		AppendStringField(pData,
						  item.hl_full.empty()
							  ? (item.full_path.empty() ? item.filename : item.full_path)
							  : item.hl_full,
						  bWide);
	}
}

}

void SetIpcEnabled(bool bEnabled)
{
	g_bIpcEnabled.store(bEnabled);
}
bool IpcEnabled()
{
	return g_bIpcEnabled.load();
}

wstring CustomPipeName()
{
	std::lock_guard<std::mutex> lock(g_Mutex);
	return g_wstrCustomPipeName;
}

DWORD NormalizeSortType(DWORD dwSortType)
{

	if (dwSortType <= kSortMax) {
		return dwSortType;
	}
	return 0xFFFFFFFFu;
}

namespace {

bool EncodeQueryInternal(const Query& query, bool bQuery2, vector<uint8_t>* pOut)
{
	if (!pOut) {
		return false;
	}
	const DWORD dwHeader = bQuery2 ? kQuery2HeaderSize : kQueryHeaderSize;
	const DWORD dwChars = static_cast<DWORD>(query.search.size());
	const uint64_t total = static_cast<uint64_t>(dwHeader) + (static_cast<uint64_t>(dwChars) + 1) * 2;
	if (total > kMaxQueryBytes || total > 0xFFFFFFFFull) {
		return false;
	}

	pOut->assign(static_cast<size_t>(total), 0);
	uint8_t* p = pOut->data();
	if (bQuery2) {
		Query2W q{};
		q.dwReplyHwnd = query.dwReplyHwnd;
		q.dwReplyCopydataMessage = query.dwReplyMessage;
		q.dwSearchFlags = query.dwSearchFlags;
		q.dwOffset = query.dwOffset;
		q.dwMaxResults = query.dwMaxResults;

		q.dwRequestFlags = query.dwRequestFlags;
		q.dwSortType = NormalizeSortTypeOrZero(query.dwSortType);
		std::memcpy(p, &q, sizeof(q));
	} else {
		QueryW q{};
		q.dwReplyHwnd = query.dwReplyHwnd;
		q.dwReplyCopydataMessage = query.dwReplyMessage;
		q.dwSearchFlags = query.dwSearchFlags;
		q.dwOffset = query.dwOffset;
		q.dwMaxResults = query.dwMaxResults;
		std::memcpy(p, &q, sizeof(q));
	}
	if (dwChars) {
		std::memcpy(p + dwHeader, query.search.data(), static_cast<size_t>(dwChars) * 2);
	}

	return true;
}

}

bool EncodeQueryW(const Query& query, vector<uint8_t>* pOut)
{
	return EncodeQueryInternal(query, false, pOut);
}

bool EncodeCommandLineUtf8(const CommandLinePayload& payload, vector<uint8_t>* pOut)
{
	if (!pOut) {
		return false;
	}
	const string command_line = WideToUtf8(payload.command_line);
	const string working_dir = WideToUtf8(payload.working_dir);
	if (command_line.size() > kMaxQueryBytes || working_dir.size() > kMaxQueryBytes) {
		return false;
	}
	pOut->clear();

	const uint64_t total = static_cast<uint64_t>(payload.dwFlags ? 4 : 4) + command_line.size() + 1 +
						   working_dir.size() + 1;
	if (total > kMaxQueryBytes) {
		return false;
	}
	pOut->reserve(static_cast<size_t>(total));
	AppendDword(pOut, payload.dwFlags);
	pOut->insert(pOut->end(), command_line.begin(), command_line.end());
	pOut->push_back(0);
	pOut->insert(pOut->end(), working_dir.begin(), working_dir.end());
	pOut->push_back(0);
	return true;
}

bool DecodeQuery(const void* data, DWORD dwSize, DWORD dwKind, Query* out)
{
	if (!data || !out) {
		return false;
	}
	*out = Query();

	if (!IpcEnabled()) {
		return false;
	}

	const bool query2 = (dwKind == kCopyDataQuery2W || dwKind == kCopyDataQuery2A);
	bool bWide = false;
	switch (dwKind) {
	case kCopyDataQueryW:
	case kCopyDataQuery2W:
		bWide = true;
		break;
	case kCopyDataQueryA:
	case kCopyDataQuery2A:
		bWide = false;
		break;
	default:
		return false;
	}
	out->wide = bWide;
	out->use_query2 = query2;
	if (dwSize > kMaxQueryBytes) {
		return false;
	}

	const DWORD dwHeader = query2 ? kQuery2HeaderSize : kQueryHeaderSize;
	if (dwSize < dwHeader) {

		EV_LOG_WARN(L"bad query size in COPYDATA_IPC_QUERY %u >= %u", dwSize, dwHeader);
		return false;
	}

	const uint8_t* p = static_cast<const uint8_t*>(data);
	if (query2) {
		const Query2W q = ReadStruct<Query2W>(p, 0);
		out->dwReplyHwnd = q.dwReplyHwnd;
		out->dwReplyMessage = q.dwReplyCopydataMessage;
		out->dwSearchFlags = q.dwSearchFlags;
		out->dwOffset = q.dwOffset;
		out->dwMaxResults = q.dwMaxResults;
		out->dwRequestFlags = q.dwRequestFlags;
		out->dwSortType = NormalizeSortTypeOrZero(q.dwSortType);
		const DWORD dwBytes = dwSize - dwHeader;
		if (!ReadPayloadString(p + dwHeader, dwBytes, bWide, &out->search)) {

			EV_LOG_WARN(L"expected null terminator at the end of IPC query struct (search string)");
			return false;
		}
	} else {
		const QueryW q = ReadStruct<QueryW>(p, 0);
		out->dwReplyHwnd = q.dwReplyHwnd;
		out->dwReplyMessage = q.dwReplyCopydataMessage;
		out->dwSearchFlags = q.dwSearchFlags;
		out->dwOffset = q.dwOffset;
		out->dwMaxResults = q.dwMaxResults;
		const DWORD dwBytes = dwSize - dwHeader;
		if (dwBytes < (bWide ? 2u : 1u)) {
			return false;
		}
		if (!ReadPayloadString(p + dwHeader, dwBytes, bWide, &out->search)) {
			EV_LOG_WARN(L"expected null terminator at the end of IPC query struct (search string)");
			return false;
		}
	}
	out->dwSearchFlags &= kSearchAllFlags;
	return true;
}

bool DecodeCommandLineUtf8(const void* data, DWORD dwSize, CommandLinePayload* out)
{
	if (!data || !out) {
		return false;
	}
	*out = CommandLinePayload();
	if (dwSize < kCommandLineHeaderSize) {
		return false;
	}
	const uint8_t* p = static_cast<const uint8_t*>(data);

	out->dwFlags = ReadStruct<DWORD>(p, 0);
	DWORD dwPos = kCommandLineHeaderSize;
	auto next = [&](wstring* target) -> bool {
		const char* s = reinterpret_cast<const char*>(p + dwPos);
		const DWORD dwRemain = dwSize - dwPos;
		for (DWORD dwI = 0; dwI < dwRemain; ++dwI) {
			if (s[dwI] == 0) {
				*target = Utf8ToWide(string_view(s, dwI));
				dwPos += dwI + 1;
				return true;
			}
		}
		return false;
	};
	if (!next(&out->command_line)) {
		return false;
	}

	if (dwPos < dwSize) {
		if (!next(&out->working_dir)) {
			return false;
		}
	}
	return true;
}

static bool DecodeRunCountRequest(DWORD dw_data, const void* data, DWORD dwSize,
								  RunCountRequest* out)
{
	if (!out) {
		return false;
	}
	*out = RunCountRequest();
	if (!IpcEnabled()) {
		return false;
	}
	if (dwSize == 0 || dwSize > kMaxQueryBytes) {
		return false;
	}

	switch (dw_data) {
	case kCopyDataGetRunCountA:
	case kCopyDataGetRunCountW:
		out->op = RunCountOp::kGet;
		break;
	case kCopyDataSetRunCountA:
	case kCopyDataSetRunCountW:
		out->op = RunCountOp::kSet;
		break;
	case kCopyDataIncRunCountA:
	case kCopyDataIncRunCountW:
		out->op = RunCountOp::kInc;
		break;
	default:
		return false;
	}
	out->wide = (dw_data == kCopyDataGetRunCountW
		|| dw_data == kCopyDataSetRunCountW
		|| dw_data == kCopyDataIncRunCountW);

	const uint8_t* p = static_cast<const uint8_t*>(data);
	DWORD dwOffset = 0;

	if (out->op == RunCountOp::kSet) {
		if (dwSize < 4) {
			return false;
		}
		out->dwValue = ReadStruct<DWORD>(p, 0);
		p += 4;
		dwOffset = 4;
	}
	if (!ReadPayloadString(p, dwSize - dwOffset, out->wide, &out->path)) {
		return false;
	}
	return true;
}

bool EncodeListW(const ResultList& list, DWORD dwRequestFlags, vector<uint8_t>* pOut, bool bQuery2,
				 bool bWide)
{
	if (!pOut) {
		return false;
	}
	const DWORD dwCount = static_cast<DWORD>(list.items.size());
	if (dwCount > kMaxResultCount) {
		return false;
	}
	const DWORD dwHeaderSize = bQuery2 ? 0x1Cu : 0x14u;

	vector<uint8_t> data;
	vector<DWORD> data_offsets(dwCount);
	for (DWORD dwI = 0; dwI < dwCount; ++dwI) {
		data_offsets[dwI] =
			static_cast<DWORD>(dwHeaderSize + dwCount * sizeof(WireListItem) + data.size());
		AppendItemFields(&data, list.items[dwI], dwRequestFlags, bWide, data_offsets[dwI]);
	}
	const uint64_t total = static_cast<uint64_t>(dwHeaderSize) +
						   static_cast<uint64_t>(dwCount) * sizeof(WireListItem) + data.size();
	if (total > kMaxListBytes || total > 0xFFFFFFFFull) {
		return false;
	}

	pOut->assign(static_cast<size_t>(total), 0);
	uint8_t* p = pOut->data();

	DWORD dwTotitems = list.dwTotalItems ? list.dwTotalItems : dwCount;
	const DWORD dwTotalFolders = list.dwTotalFolders;
	if (bQuery2) {
		WireList2Header h{};
		h.dwTotfolders = dwTotalFolders;
		h.dwTotfiles = dwTotitems >= dwTotalFolders ? dwTotitems - dwTotalFolders : 0;
		h.dwTotitems = dwTotitems;
		h.dwOffset = list.dwOffset;
		h.dwNumitems = dwCount;
		h.dwOffsetEnd = list.dwOffset + dwCount;
		h.dwReserved = dwCount;
		std::memcpy(p, &h, sizeof(h));
	} else {
		WireListHeader h{};
		h.dwTotitems = dwTotitems;
		h.dwNumitems = dwCount;
		h.dwOffset = list.dwOffset;
		h.dwRequestFlags = dwRequestFlags & 0xFFFFu;
		h.dwSortCode = list.dwSortCode;
		std::memcpy(p, &h, sizeof(h));
	}

	for (DWORD dwI = 0; dwI < dwCount; ++dwI) {
		WireListItem ih{};
		const ResultItem& src = list.items[dwI];
		ih.dwFlags = src.dwFlags & kItemFlagFolder;
		if (IsRootPath(src.path)) {
			ih.dwFlags |= kItemFlagDrive;
		}
		ih.dwDataOffset = data_offsets[dwI];
		std::memcpy(p + dwHeaderSize + dwI * sizeof(WireListItem), &ih, sizeof(ih));
	}

	if (!data.empty()) {
		std::memcpy(p + dwHeaderSize + dwCount * sizeof(WireListItem), data.data(), data.size());
	}
	return true;
}

bool DecodeListW(const void* data_bytes, DWORD dwSize, ResultList* out, bool bQuery2, bool bWide,
				 DWORD dwRequestFlags)
{
	if (!data_bytes || !out) {
		return false;
	}
	*out = ResultList();
	if (dwSize < (bQuery2 ? 0x1Cu : 0x14u) || dwSize > kMaxListBytes) {
		return false;
	}
	const uint8_t* p = static_cast<const uint8_t*>(data_bytes);
	const DWORD dwHeaderSize = bQuery2 ? 0x1Cu : 0x14u;

	DWORD dwNumitems = 0;
	if (bQuery2) {
		const WireList2Header h = ReadStruct<WireList2Header>(p, 0);
		out->dwTotalFolders = h.dwTotfolders;
		out->dwTotalItems = h.dwTotitems;
		out->dwOffset = h.dwOffset;
		dwNumitems = h.dwNumitems;
	} else {
		const WireListHeader h = ReadStruct<WireListHeader>(p, 0);
		out->dwTotalItems = h.dwTotitems;
		out->dwOffset = h.dwOffset;
		out->dwSortCode = h.dwSortCode;
		dwNumitems = h.dwNumitems;
	}
	if (dwNumitems > kMaxResultCount) {
		return false;
	}
	const uint64_t items_bytes = static_cast<uint64_t>(dwNumitems) * sizeof(WireListItem);
	if (static_cast<uint64_t>(dwHeaderSize) + items_bytes > dwSize) {
		return false;
	}

	out->items.reserve(dwNumitems);
	for (DWORD dwI = 0; dwI < dwNumitems; ++dwI) {
		const WireListItem ih = ReadStruct<WireListItem>(p, dwHeaderSize + dwI * sizeof(WireListItem));
		if (ih.dwDataOffset >= dwSize) {
			return false;
		}
		DWORD dwPos = ih.dwDataOffset;
		ResultItem item;
		item.dwFlags = ih.dwFlags;
		auto read_str = [&](wstring* target) -> bool {
			if (dwPos + 4 > dwSize) {
				return false;
			}
			const DWORD dwLen = ReadStruct<DWORD>(p, dwPos);
			dwPos += 4;
			if (bWide) {
				const uint64_t bytes = static_cast<uint64_t>(dwLen) * 2 + 2;
				if (static_cast<uint64_t>(dwPos) + bytes > dwSize) {
					return false;
				}
				target->assign(reinterpret_cast<const wchar_t*>(p + dwPos), dwLen);
				dwPos += static_cast<DWORD>(bytes);
			} else {
				const uint64_t bytes = static_cast<uint64_t>(dwLen) + 1;
				if (static_cast<uint64_t>(dwPos) + bytes > dwSize) {
					return false;
				}
				*target = Utf8ToWide(string_view(reinterpret_cast<const char*>(p + dwPos), dwLen));
				dwPos += static_cast<DWORD>(bytes);
			}
			return true;
		};
		auto read_qword = [&](uint64_t* target) -> bool {
			if (static_cast<uint64_t>(dwPos) + 8 > dwSize) {
				return false;
			}
			std::memcpy(target, p + dwPos, 8);
			dwPos += 8;
			return true;
		};
		auto read_dword = [&](DWORD* dwTarget) -> bool {
			if (static_cast<uint64_t>(dwPos) + 4 > dwSize) {
				return false;
			}
			std::memcpy(dwTarget, p + dwPos, 4);
			dwPos += 4;
			return true;
		};

		const DWORD dwDefaultQ2Mask = kRequestFileName | kRequestPath | kRequestSize |
									  kRequestDateCreated | kRequestDateModified |
									  kRequestDateAccessed | kRequestAttributes | kRequestRunCount |
									  kRequestDateRecentlyChanged | kRequestFileListFileName;
		const DWORD dwMask =
			dwRequestFlags
				? dwRequestFlags
				: (bQuery2 ? dwDefaultQ2Mask
						   : static_cast<DWORD>(ReadStruct<WireListHeader>(p, 0).dwRequestFlags));
		item.dwFlags = ih.dwFlags;
		if (dwMask & kRequestFileName) {
			if (!read_str(&item.filename)) {
				return false;
			}
		}
		if (dwMask & kRequestPath) {
			if (!read_str(&item.path)) {
				return false;
			}
		}
		if (dwMask & kRequestFullPathAndFileName) {
			wstring tmp;
			if (!read_str(&tmp)) {
				return false;
			}
		}
		if (dwMask & kRequestExtension) {
			wstring tmp;
			if (!read_str(&tmp)) {
				return false;
			}
		}
		if (dwMask & kRequestSize) {
			if (!read_qword(&item.size)) {
				return false;
			}
		}
		if (dwMask & kRequestDateCreated) {
			if (!read_qword(&item.date_created)) {
				return false;
			}
		}
		if (dwMask & kRequestDateModified) {
			if (!read_qword(&item.date_modified)) {
				return false;
			}
		}
		if (dwMask & kRequestDateAccessed) {
			if (!read_qword(&item.date_accessed)) {
				return false;
			}
		}
		if (dwMask & kRequestAttributes) {
			if (!read_dword(&item.dwAttributes)) {
				return false;
			}
		}
		if (dwMask & kRequestFileListFileName) {
			if (!read_str(&item.file_list_filename)) {
				return false;
			}
		}
		if (dwMask & kRequestRunCount) {
			if (!read_dword(&item.dwRunCount)) {
				return false;
			}
		}
		if (dwMask & kRequestDateRun) {
			if (!read_qword(&item.date_run)) {
				return false;
			}
		}
		if (dwMask & kRequestDateRecentlyChanged) {
			if (!read_qword(&item.date_recently_changed)) {
				return false;
			}
		}
		if (dwMask & kRequestHighlightedName) {
			wstring tmp;
			if (!read_str(&tmp)) {
				return false;
			}
		}
		if (dwMask & kRequestHighlightedPath) {
			wstring tmp;
			if (!read_str(&tmp)) {
				return false;
			}
		}
		if (dwMask & kRequestHighlightedFullPathAndFileName) {
			wstring tmp;
			if (!read_str(&tmp)) {
				return false;
			}
		}
		if (!item.filename.empty() || !item.path.empty()) {
			item.full_path =
				item.path.empty() ? item.filename : ::ev::core::PathJoin(item.path, item.filename);
		}
		out->items.push_back(std::move(item));
	}
	return true;
}

namespace {

void AppendRawNulString(vector<uint8_t>* pOut, const wstring& refText, bool bWide)
{
	if (bWide) {
		const uint8_t* p = reinterpret_cast<const uint8_t*>(refText.data());
		pOut->insert(pOut->end(), p, p + refText.size() * sizeof(wchar_t));
		const wchar_t nul = L'\0';
		pOut->insert(pOut->end(), reinterpret_cast<const uint8_t*>(&nul),
					 reinterpret_cast<const uint8_t*>(&nul) + sizeof(nul));
	} else {
		const string utf8 = WideToUtf8(refText);
		pOut->insert(pOut->end(), utf8.begin(), utf8.end());
		pOut->push_back(0);
	}
}

bool ReadRawNulString(const uint8_t* p, DWORD dwSize, DWORD* dwPPos, bool bWide, wstring* pOut)
{
	if (!p || !dwPPos || !pOut || *dwPPos > dwSize) {
		return false;
	}
	if (bWide) {
		const wchar_t* w = reinterpret_cast<const wchar_t*>(p + *dwPPos);
		const DWORD dwChars = (dwSize - *dwPPos) / 2;
		for (DWORD dwI = 0; dwI < dwChars; ++dwI) {
			if (w[dwI] == L'\0') {
				pOut->assign(w, dwI);
				*dwPPos += (dwI + 1) * 2;
				return true;
			}
		}
		return false;
	}
	const char* s = reinterpret_cast<const char*>(p + *dwPPos);
	for (DWORD dwI = 0; dwI < dwSize - *dwPPos; ++dwI) {
		if (s[dwI] == 0) {
			*pOut = Utf8ToWide(string_view(s, dwI));
			*dwPPos += dwI + 1;
			return true;
		}
	}
	return false;
}

const CopyDataTableEntry kCopyDataTable[25] = {
	{0x00, CopyDataCommand::kCommandLineUtf8, 0, "EVERYTHING_IPC_COPYDATA_COMMAND_LINE_UTF8",
	 false},
	{0x01, CopyDataCommand::kQueryA, 1, "EVERYTHING_IPC_COPYDATA_QUERYA", false},
	{0x02, CopyDataCommand::kQueryW, 2, "EVERYTHING_IPC_COPYDATA_QUERYW", true},

	{0x03, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_03", false},
	{0x04, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_04", false},
	{0x05, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_05", false},
	{0x06, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_06", false},
	{0x07, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_07", false},
	{0x08, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_08", false},
	{0x09, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_09", false},
	{0x0A, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0A", false},
	{0x0B, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0B", false},
	{0x0C, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0C", false},
	{0x0D, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0D", false},
	{0x0E, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0E", false},
	{0x0F, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_0F", false},
	{0x10, CopyDataCommand::kReserved, 8, "EVERYTHING_IPC_COPYDATA_RESERVED_10", false},
	{0x11, CopyDataCommand::kQuery2A, 3, "EVERYTHING_IPC_COPYDATA_QUERY2A", false},
	{0x12, CopyDataCommand::kQuery2W, 4, "EVERYTHING_IPC_COPYDATA_QUERY2W", true},
	{0x13, CopyDataCommand::kGetRunCountA, 5, "EVERYTHING_IPC_COPYDATA_GET_RUN_COUNT_A", false},
	{0x14, CopyDataCommand::kGetRunCountW, 5, "EVERYTHING_IPC_COPYDATA_GET_RUN_COUNT_W", true},
	{0x15, CopyDataCommand::kSetRunCountA, 6, "EVERYTHING_IPC_COPYDATA_SET_RUN_COUNT_A", false},
	{0x16, CopyDataCommand::kSetRunCountW, 6, "EVERYTHING_IPC_COPYDATA_SET_RUN_COUNT_W", true},
	{0x17, CopyDataCommand::kIncRunCountA, 7, "EVERYTHING_IPC_COPYDATA_INC_RUN_COUNT_A", false},
	{0x18, CopyDataCommand::kIncRunCountW, 7, "EVERYTHING_IPC_COPYDATA_INC_RUN_COUNT_W", true},
};

}

const CopyDataTableEntry* CopyDataTable()
{
	return kCopyDataTable;
}

const CopyDataTableEntry* FindCopyDataEntry(DWORD dw_data)
{
	if (dw_data >= kCopyDataSlotCount) {
		return nullptr;
	}
	return &kCopyDataTable[dw_data];
}

bool EncodeLegacyListW(const ResultList& list, vector<uint8_t>* pOut, bool bWide)
{
	if (!pOut) {
		return false;
	}
	const DWORD dwCount = static_cast<DWORD>(list.items.size());
	if (dwCount > kMaxResultCount) {
		return false;
	}
	const DWORD dwHeader = sizeof(LegacyListHeader);

	vector<uint8_t> data;
	vector<LegacyItem> items(dwCount);
	DWORD dwNumFolders = 0;
	DWORD dwNumFiles = 0;
	for (DWORD dwI = 0; dwI < dwCount; ++dwI) {
		const ResultItem& src = list.items[dwI];
		LegacyItem item{};
		item.dwFlags = src.dwFlags & (kItemFlagFolder | kItemFlagDrive | kItemFlagVolume);
		item.dwFilenameOffset = dwHeader + dwCount * static_cast<DWORD>(sizeof(LegacyItem)) +
							   static_cast<DWORD>(data.size());
		AppendRawNulString(&data, src.filename, bWide);
		item.dwPathOffset = dwHeader + dwCount * static_cast<DWORD>(sizeof(LegacyItem)) +
						   static_cast<DWORD>(data.size());
		AppendRawNulString(&data, src.path, bWide);
		if ((item.dwFlags & kItemFlagFolder) != 0) {
			++dwNumFolders;
		} else {
			++dwNumFiles;
		}
		items[dwI] = item;
	}
	const uint64_t total = static_cast<uint64_t>(dwHeader) +
						   static_cast<uint64_t>(dwCount) * sizeof(LegacyItem) + data.size();
	if (total > kMaxListBytes || total > 0xFFFFFFFFull) {
		return false;
	}
	pOut->assign(static_cast<size_t>(total), 0);
	LegacyListHeader h{};
	h.dwTotItems = list.dwTotalItems ? list.dwTotalItems : dwCount;
	h.dwTotFolders = list.dwTotalFolders;
	h.dwTotFiles = h.dwTotItems >= h.dwTotFolders ? h.dwTotItems - h.dwTotFolders : 0;

	h.dwNumFolders = dwNumFolders;
	h.dwNumFiles = dwNumFiles;
	h.dwNumItems = dwCount;
	h.dwOffset = list.dwOffset;
	std::memcpy(pOut->data(), &h, sizeof(h));
	std::memcpy(pOut->data() + dwHeader, items.data(),
				static_cast<size_t>(dwCount) * sizeof(LegacyItem));
	if (!data.empty()) {
		std::memcpy(pOut->data() + dwHeader + dwCount * sizeof(LegacyItem), data.data(), data.size());
	}
	return true;
}

bool DecodeLegacyListW(const void* data_bytes, DWORD dwSize, ResultList* out, bool bWide)
{
	if (!data_bytes || !out) {
		return false;
	}
	*out = ResultList();
	const DWORD dwHeader = sizeof(LegacyListHeader);
	if (dwSize < dwHeader || dwSize > kMaxListBytes) {
		return false;
	}
	const uint8_t* p = static_cast<const uint8_t*>(data_bytes);
	const LegacyListHeader h = ReadStruct<LegacyListHeader>(p, 0);
	if (h.dwNumItems > kMaxResultCount) {
		return false;
	}
	const uint64_t items_bytes = static_cast<uint64_t>(h.dwNumItems) * sizeof(LegacyItem);
	if (static_cast<uint64_t>(dwHeader) + items_bytes > dwSize) {
		return false;
	}
	out->dwTotalFolders = h.dwTotFolders;
	out->dwTotalItems = h.dwTotItems ? h.dwTotItems : h.dwTotFolders + h.dwTotFiles;
	out->dwOffset = h.dwOffset;
	out->items.reserve(h.dwNumItems);
	for (DWORD dwI = 0; dwI < h.dwNumItems; ++dwI) {
		const LegacyItem ih = ReadStruct<LegacyItem>(p, dwHeader + dwI * sizeof(LegacyItem));
		ResultItem item;
		item.dwFlags = ih.dwFlags;
		DWORD dwPos = ih.dwFilenameOffset;
		if (!ReadRawNulString(p, dwSize, &dwPos, bWide, &item.filename)) {
			return false;
		}
		dwPos = ih.dwPathOffset;
		if (!ReadRawNulString(p, dwSize, &dwPos, bWide, &item.path)) {
			return false;
		}
		if (!item.filename.empty() || !item.path.empty()) {
			item.full_path =
				item.path.empty() ? item.filename : ::ev::core::PathJoin(item.path, item.filename);
		}
		out->items.push_back(std::move(item));
	}
	return true;
}

bool SendCopyDataReply(DWORD dwReplyHwnd, DWORD dwReplyMessage, HWND hServerWindow,
					   const vector<uint8_t>& refPayload, DWORD dwTimeoutMs)
{
	if (!dwReplyHwnd || refPayload.empty()) {
		return false;
	}
	COPYDATASTRUCT cds{};
	cds.dwData = dwReplyMessage;
	cds.cbData = static_cast<DWORD>(refPayload.size());
	cds.lpData = const_cast<uint8_t*>(refPayload.data());
	DWORD_PTR ullMessageResult = 0;

	const LRESULT sent = ::SendMessageTimeoutW(
		reinterpret_cast<HWND>(static_cast<uintptr_t>(dwReplyHwnd)), 0x004A,
		reinterpret_cast<WPARAM>(hServerWindow), reinterpret_cast<LPARAM>(&cds),
		SMTO_BLOCK | SMTO_ABORTIFHUNG, dwTimeoutMs ? dwTimeoutMs : 3000, &ullMessageResult);
	return sent != 0;
}

bool ProcessCopyData(UINT message, WPARAM wparam, LPARAM lparam, HWND hServerWindow,
					 ICopyDataHost* host, LRESULT* lresult, CopyDataReply* reply_out)
{
	(void)wparam;
	if (!lresult || message != 0x004A || !lparam) {
		return false;
	}
	const COPYDATASTRUCT* cds = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
	const CopyDataTableEntry* entry = FindCopyDataEntry(cds->dwData);
	if (!entry || entry->command == CopyDataCommand::kReserved) {
		return false;
	}
	if (!host) {
		return false;
	}
	const void* payload = cds->lpData;
	const DWORD dwSize = cds->cbData;

	switch (entry->command) {
	case CopyDataCommand::kCommandLineUtf8: {
		CommandLinePayload command_line;

		if (DecodeCommandLineUtf8(payload, dwSize, &command_line)) {
			host->OnCopyDataCommandLine(command_line);
		}
		*lresult = 1;
		return true;
	}
	case CopyDataCommand::kQueryA:
	case CopyDataCommand::kQueryW:
	case CopyDataCommand::kQuery2A:
	case CopyDataCommand::kQuery2W: {
		Query query;

		if (!DecodeQuery(payload, dwSize, cds->dwData, &query)) {
			*lresult = 0;
			return true;
		}
		ResultList list;
		host->OnCopyDataQuery(query, &list);
		vector<uint8_t> frame;
		bool bEncoded = false;
		if (entry->command == CopyDataCommand::kQueryA
			|| entry->command == CopyDataCommand::kQueryW)
		{

			bEncoded = EncodeLegacyListW(list, &frame, entry->wide);
		} else {

			bEncoded = EncodeListW(list, query.dwRequestFlags, &frame, false, entry->wide);
		}
		if (reply_out) {
			reply_out->dwHwnd = query.dwReplyHwnd;
			reply_out->dwMessage = query.dwReplyMessage;
			reply_out->payload = frame;
			reply_out->sent = false;
		}
		if (bEncoded && query.dwReplyHwnd) {
			const bool sent =
				SendCopyDataReply(query.dwReplyHwnd, query.dwReplyMessage, hServerWindow, frame);
			if (reply_out) {
				reply_out->sent = sent;
			}
		}
		*lresult = 1;
		return true;
	}
	case CopyDataCommand::kGetRunCountA:
	case CopyDataCommand::kGetRunCountW:
	case CopyDataCommand::kSetRunCountA:
	case CopyDataCommand::kSetRunCountW:
	case CopyDataCommand::kIncRunCountA:
	case CopyDataCommand::kIncRunCountW: {
		RunCountRequest request;
		if (!DecodeRunCountRequest(cds->dwData, payload, dwSize, &request)) {
			*lresult = 0;
			return true;
		}
		DWORD dwResult = 0;
		const bool ok =
			host->OnCopyDataRunCount(request.op, request.path, request.dwValue, &dwResult);

		*lresult = ok ? static_cast<LRESULT>(dwResult) : 0;
		return true;
	}
	default:
		return false;
	}
}

bool HandleCopyData(DWORD dw_data, const void* data, DWORD dwSize, Query* query,
					CommandLinePayload* command_line, RunCountRequest* run_count)
{
	const CopyDataTableEntry* entry = FindCopyDataEntry(dw_data);
	if (!entry || entry->command == CopyDataCommand::kReserved) {
		return false;
	}
	switch (entry->command) {
	case CopyDataCommand::kCommandLineUtf8:
		return command_line ? DecodeCommandLineUtf8(data, dwSize, command_line) : true;
	case CopyDataCommand::kQueryA:
	case CopyDataCommand::kQueryW:
	case CopyDataCommand::kQuery2A:
	case CopyDataCommand::kQuery2W:
		return query ? DecodeQuery(data, dwSize, dw_data, query) : true;
	case CopyDataCommand::kGetRunCountA:
	case CopyDataCommand::kGetRunCountW:
	case CopyDataCommand::kSetRunCountA:
	case CopyDataCommand::kSetRunCountW:
	case CopyDataCommand::kIncRunCountA:
	case CopyDataCommand::kIncRunCountW:
		return run_count ? DecodeRunCountRequest(dw_data, data, dwSize, run_count) : true;
	default:
		return false;
	}
}

const wstring& SelfTestDetail()
{
	return g_wstrSelfTestDetail;
}

int SelfTest()
{
	g_wstrSelfTestDetail.clear();
	int nStep = 0;

	if (sizeof(QueryW) != 20
		|| sizeof(Query2W) != 28
		|| sizeof(WireListHeader) != 0x14
		|| sizeof(WireList2Header) != 0x1C
		|| sizeof(WireListItem) != 8
		|| sizeof(LegacyListHeader) != 0x1C
		|| sizeof(LegacyItem) != 12)
	{
		return SelfTestFail(1, L"struct layout size mismatch (QueryW/Query2W/Native*List*)");
	}
	++nStep;

	{
		Query q;
		q.search = L"\u62A5\u544A *.txt";
		q.dwSearchFlags = kSearchMatchCase | kSearchRegex;
		q.dwOffset = 7;
		q.dwMaxResults = 100;
		q.dwReplyHwnd = 0x1234;
		q.dwReplyMessage = 0x4321;
		vector<uint8_t> buf;
		if (!EncodeQueryW(q, &buf)) {
			return SelfTestFail(2, L"EncodeQueryW failed");
		}
		if (buf.size() != 20 + (q.search.size() + 1) * 2) {
			return SelfTestFail(2, L"EncodeQueryW size mismatch");
		}
		Query decoded;
		if (!DecodeQuery(buf.data(), static_cast<DWORD>(buf.size()), kCopyDataQueryW, &decoded)) {
			return SelfTestFail(2, L"DecodeQuery(QUERYW) rejected");
		}
		if (decoded.search != q.search
			|| decoded.dwSearchFlags != q.dwSearchFlags
			|| decoded.dwOffset != q.dwOffset
			|| decoded.dwMaxResults != q.dwMaxResults
			|| decoded.dwReplyHwnd != q.dwReplyHwnd
			|| decoded.dwReplyMessage != q.dwReplyMessage)
		{
			return SelfTestFail(2, L"DecodeQuery(QUERYW) field mismatch");
		}
	}
	++nStep;

	{
		Query q;
		q.search = L"";
		q.dwSortType = kSortSizeDescending;
		q.dwRequestFlags = kRequestFileName | kRequestPath | kRequestSize;
		q.use_query2 = true;
		vector<uint8_t> buf;
		if (!EncodeQueryInternal(q, true, &buf)) {
			return SelfTestFail(3, L"EncodeQuery2W failed");
		}
		if (buf.size() != 28 + 2) {
			return SelfTestFail(3, L"EncodeQuery2W size mismatch");
		}

		if (ReadStruct<DWORD>(buf.data(), 0x14) != q.dwRequestFlags) {
			return SelfTestFail(3, L"QUERY2W +0x14 is not request_flags");
		}
		Query decoded;
		if (!DecodeQuery(buf.data(), static_cast<DWORD>(buf.size()), kCopyDataQuery2W, &decoded)) {
			return SelfTestFail(3, L"DecodeQuery(QUERY2W) rejected");
		}
		if (decoded.dwSortType != kSortSizeDescending || !decoded.search.empty()) {
			return SelfTestFail(3, L"DecodeQuery(QUERY2W) field mismatch");
		}
		if (decoded.dwRequestFlags != q.dwRequestFlags) {
			return SelfTestFail(3, L"DecodeQuery(QUERY2W) request_flags mismatch");
		}
		if (NormalizeSortTypeOrZero(0xFFFF) != kSortNone) {
			return SelfTestFail(3, L"NormalizeSortTypeOrZero invalid value mapping");
		}
	}
	++nStep;

	{
		Query decoded;
		uint8_t nTiny[4] = {0, 0, 0, 0};
		if (DecodeQuery(nTiny, sizeof(nTiny), kCopyDataQueryW, &decoded)) {
			return SelfTestFail(4, L"undersized QUERYW accepted");
		}

		uint8_t nNoNul[22] = {0};
		nNoNul[20] = 'A';
		nNoNul[21] = 0x01;
		if (DecodeQuery(nNoNul, sizeof(nNoNul), kCopyDataQueryW, &decoded)) {
			return SelfTestFail(4, L"QUERYW without NUL accepted");
		}

		if (DecodeQuery(nTiny, kMaxQueryBytes + 4, kCopyDataQueryW, &decoded)) {
			return SelfTestFail(4, L"oversized QUERYW accepted");
		}

		vector<uint8_t> buf;
		if (EncodeQueryW(Query{}, &buf)) {
			if (DecodeQuery(buf.data(), static_cast<DWORD>(buf.size()), kCopyDataCommandLineUtf8,
							&decoded))
			{
				return SelfTestFail(4, L"command-line dwData accepted as query");
			}
		}

		SetIpcEnabled(false);
		if (EncodeQueryW(Query{}, &buf)) {
			if (DecodeQuery(buf.data(), static_cast<DWORD>(buf.size()), kCopyDataQueryW, &decoded)) {
				return SelfTestFail(4, L"query accepted while IPC disabled");
			}
		}
		SetIpcEnabled(true);
	}
	++nStep;

	{
		ResultList list;
		list.dwTotalItems = 42;
		list.dwTotalFolders = 1;
		list.dwOffset = 3;
		for (int i = 0; i < 3; ++i) {
			ResultItem item;
			item.filename = L"file" + ::ev::core::FormatInt(i) + L".txt";
			item.path = L"C:\\\u6D4B\u8BD5\\\u76EE\u5F55" + ::ev::core::FormatInt(i);
			item.dwFlags = (i == 1) ? kItemFlagFolder : 0;
			item.size = 100 + i;
			item.dwAttributes = 0x20;
			item.dwRunCount = i;
			list.items.push_back(item);
		}
		const DWORD dwFlags = kRequestFileName | kRequestPath | kRequestSize | kRequestDateModified |
							kRequestAttributes | kRequestRunCount;
		for (int nQ2 = 0; nQ2 <= 1; ++nQ2) {
			vector<uint8_t> buf;
			if (!EncodeListW(list, dwFlags, &buf, nQ2 != 0)) {
				return SelfTestFail(5, nQ2 ? L"EncodeListW(QUERY2) failed"
										   : L"EncodeListW(QUERY) failed");
			}
			const DWORD dwHeader = nQ2 ? 0x1Cu : 0x14u;
			if (buf.size() < dwHeader + 3 * 8) {
				return SelfTestFail(5, nQ2 ? L"EncodeListW(QUERY2) too small"
										   : L"EncodeListW(QUERY) too small");
			}
			ResultList decoded;
			if (!DecodeListW(buf.data(), static_cast<DWORD>(buf.size()), &decoded, nQ2 != 0, true,
							 dwFlags))
			{
				return SelfTestFail(5, nQ2 ? L"DecodeListW(QUERY2) rejected"
										   : L"DecodeListW(QUERY) rejected");
			}
			if (decoded.dwTotalItems != 42 || decoded.items.size() != 3) {
				return SelfTestFail(5, L"DecodeListW totals/items mismatch");
			}
			if (decoded.items[0].filename != list.items[0].filename) {
				return SelfTestFail(5, L"DecodeListW filename mismatch");
			}
			if (decoded.items[1].dwFlags != kItemFlagFolder) {
				return SelfTestFail(5, L"DecodeListW folder flag mismatch");
			}
			if (decoded.items[2].size != 102) {
				return SelfTestFail(5, L"DecodeListW size field mismatch");
			}
		}
	}
	++nStep;

	{
		vector<uint8_t> buf(0x14, 0);
		WireListHeader bad{};
		bad.dwTotitems = 1;
		bad.dwNumitems = 0xFFFFFF;
		std::memcpy(buf.data(), &bad, sizeof(bad));
		ResultList decoded;
		if (DecodeListW(buf.data(), static_cast<DWORD>(buf.size()), &decoded)) {
			return SelfTestFail(6, L"oversized numitems list accepted");
		}

		bad.dwNumitems = 1;
		bad.dwTotitems = 1;
		std::memcpy(buf.data(), &bad, sizeof(bad));
		if (DecodeListW(buf.data(), static_cast<DWORD>(buf.size()), &decoded)) {
			return SelfTestFail(6, L"out-of-range item header accepted");
		}
	}
	++nStep;

	{
		CommandLinePayload payload;
		payload.dwFlags = 0x1234;
		payload.command_line = L"\"C:\\Everything\\Everything.exe\" -search \u62A5\u544A";
		payload.working_dir = L"C:\\";
		vector<uint8_t> buf;
		if (!EncodeCommandLineUtf8(payload, &buf)) {
			return SelfTestFail(7, L"EncodeCommandLineUtf8 failed");
		}
		CommandLinePayload decoded;
		if (!DecodeCommandLineUtf8(buf.data(), static_cast<DWORD>(buf.size()), &decoded)) {
			return SelfTestFail(7, L"DecodeCommandLineUtf8 rejected");
		}
		if (decoded.dwFlags != 0x1234) {
			return SelfTestFail(7, L"DecodeCommandLineUtf8 flags mismatch");
		}
		if (decoded.command_line != payload.command_line) {
			return SelfTestFail(7, L"DecodeCommandLineUtf8 command_line mismatch");
		}
		if (decoded.working_dir != payload.working_dir) {
			return SelfTestFail(7, L"DecodeCommandLineUtf8 working_dir mismatch");
		}

		CommandLinePayload truncated;
		if (buf.size() > 4
			&& DecodeCommandLineUtf8(buf.data(), static_cast<DWORD>(buf.size() - 1), &truncated))
		{
			return SelfTestFail(7, L"truncated command line payload accepted");
		}
	}
	++nStep;

	const int pipe_rc = SelfTestPipe();
	if (pipe_rc != 0) {
		g_wstrSelfTestDetail += L"[ipc] case 8 failed: SelfTestPipe rc=";
		g_wstrSelfTestDetail += std::to_wstring(pipe_rc);
		g_wstrSelfTestDetail += L"\n";
		return 100 + pipe_rc;
	}
	++nStep;

	struct FakeCopyDataHost : ICopyDataHost {
		int m_nQueryCalls = 0;
		int m_nCommandLineCalls = 0;
		int m_nRunCountCalls = 0;
		Query m_LastQuery;
		CommandLinePayload m_LastCommandLine;
		RunCountOp m_LastRunCountOp = RunCountOp::kNone;
		wstring m_wstrLastRunCountPath;
		DWORD m_dwLastRunCountValue = 0;
		DWORD m_dwRunCountResult = 9;
		bool OnCopyDataQuery(const Query& query, ResultList* out) override
		{
			++m_nQueryCalls;
			m_LastQuery = query;
			ResultList list;
			list.dwTotalItems = 5;
			list.dwTotalFolders = 2;
			list.dwOffset = query.dwOffset;
			for (int i = 0; i < 2; ++i) {
				ResultItem item;
				item.filename = L"f" + ::ev::core::FormatInt(i) + L".txt";
				item.path = L"C:\\t" + ::ev::core::FormatInt(i);
				item.dwFlags = (i == 0) ? kItemFlagFolder : 0;
				item.size = 10 + static_cast<uint64_t>(i);
				list.items.push_back(item);
			}
			*out = list;
			return true;
		}
		bool OnCopyDataCommandLine(const CommandLinePayload& payload) override
		{
			++m_nCommandLineCalls;
			m_LastCommandLine = payload;
			return true;
		}
		bool OnCopyDataRunCount(RunCountOp op, wstring_view path, DWORD dwValue,
								DWORD* dwResult) override
		{
			++m_nRunCountCalls;
			m_LastRunCountOp = op;
			m_wstrLastRunCountPath.assign(path.data(), path.size());
			m_dwLastRunCountValue = dwValue;
			if (op == RunCountOp::kGet) {
				*dwResult = m_dwRunCountResult;
			} else {
				*dwResult = 1;
			}
			return true;
		}
	};

	{
		const CopyDataTableEntry* table = CopyDataTable();
		if (!table) {
			return SelfTestFail(9, L"CopyDataTable null");
		}
		static const DWORD kIndex[25] = {0, 1, 2, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
										 8, 8, 8, 8, 3, 4, 5, 5, 6, 6, 7, 7};
		static const char* kVa[9] = {"0x4C17FB"};
		DWORD dwReserved = 0;
		for (DWORD dwI = 0; dwI < kCopyDataSlotCount; ++dwI) {
			if (table[dwI].dw_data != dwI) {
				return SelfTestFail(9, L"table dw_data index mismatch");
			}
			if (table[dwI].dwHandlerIndex != kIndex[dwI]) {
				return SelfTestFail(9, L"handler index mismatch");
			}
			if (!table[dwI].name) {
				return SelfTestFail(9, L"table entry metadata missing");
			}
			const bool expected_wide =
				(dwI == 0x02 || dwI == 0x12 || dwI == 0x14 || dwI == 0x16 || dwI == 0x18);
			if (table[dwI].wide != expected_wide) {
				return SelfTestFail(9, L"wide variant flag mismatch");
			}
			if (table[dwI].command == CopyDataCommand::kReserved) {
				if (dwI < 0x03 || dwI > 0x10) {
					return SelfTestFail(9, L"reserved slot outside 0x03..0x10");
				}
				++dwReserved;
			} else if (dwI >= 0x03 && dwI <= 0x10) {
				return SelfTestFail(9, L"0x03..0x10 must be reserved");
			}
		}
		if (dwReserved != 14) {
			return SelfTestFail(9, L"reserved slot count != 14");
		}
		if (FindCopyDataEntry(0x19) != nullptr || FindCopyDataEntry(0xFFFFFFFF) != nullptr) {
			return SelfTestFail(9, L"FindCopyDataEntry accepted dwData > 0x18");
		}
		if (FindCopyDataEntry(0x13) == nullptr) {
			return SelfTestFail(9, L"FindCopyDataEntry(0x13) null");
		}
	}
	++nStep;

	{
		FakeCopyDataHost host;
		COPYDATASTRUCT cds{};
		cds.dwData = 0x03;
		LRESULT result = 0;
		if (ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(10, L"reserved slot 0x03 handled");
		}
		for (DWORD dwSlot = 0x03; dwSlot <= 0x10; ++dwSlot) {
			cds.dwData = dwSlot;
			if (ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
				return SelfTestFail(10, L"reserved slot handled");
			}
		}
		cds.dwData = 0x19;
		if (ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(10, L"dwData 0x19 handled");
		}
		cds.dwData = 0x00;
		if (ProcessCopyData(0x004B, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(10, L"non-WM_COPYDATA handled");
		}
		Query q;
		CommandLinePayload cl;
		RunCountRequest rc;
		if (HandleCopyData(0x03, nullptr, 0, &q, &cl, &rc)) {
			return SelfTestFail(10, L"HandleCopyData accepted reserved");
		}
		if (HandleCopyData(0x19, nullptr, 0, &q, &cl, &rc)) {
			return SelfTestFail(10, L"HandleCopyData accepted dwData>0x18");
		}
	}
	++nStep;

	{
		FakeCopyDataHost host;
		const wstring search = L"abc";
		vector<uint8_t> payload(kQuery2HeaderSize + (search.size() + 1) * 2, 0);
		Query2W q{};
		q.dwReplyHwnd = 0x1111;
		q.dwReplyCopydataMessage = 0x2222;
		q.dwSearchFlags = kSearchMatchCase;
		q.dwMaxResults = 10;
		q.dwRequestFlags = kRequestFileName | kRequestPath | kRequestSize;
		q.dwSortType = kSortNameAscending;
		std::memcpy(payload.data(), &q, sizeof(q));
		std::memcpy(payload.data() + kQuery2HeaderSize, search.c_str(),
					search.size() * sizeof(wchar_t));
		COPYDATASTRUCT cds{};
		cds.dwData = kCopyDataQuery2W;
		cds.cbData = static_cast<DWORD>(payload.size());
		cds.lpData = payload.data();
		LRESULT result = 0;
		CopyDataReply reply;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds),
							 reinterpret_cast<HWND>(0x3333), &host, &result, &reply))
		{
			return SelfTestFail(11, L"QUERY2W not handled");
		}
		if (result != 1) {
			return SelfTestFail(11, L"QUERY2W lresult != 1");
		}
		if (host.m_nQueryCalls != 1 || host.m_LastQuery.search != search) {
			return SelfTestFail(11, L"QUERY2W host query mismatch");
		}
		if (host.m_LastQuery.dwRequestFlags != q.dwRequestFlags) {
			return SelfTestFail(11, L"QUERY2W request_flags lost");
		}
		if (reply.dwHwnd != q.dwReplyHwnd || reply.dwMessage != q.dwReplyCopydataMessage) {
			return SelfTestFail(11, L"reply hwnd/message mismatch");
		}
		if (reply.payload.size() < 0x14) {
			return SelfTestFail(11, L"reply payload too small");
		}
		const WireListHeader rh = ReadStruct<WireListHeader>(reply.payload.data(), 0);
		if (rh.dwTotitems != 5 || rh.dwNumitems != 2) {
			return SelfTestFail(11, L"reply header totals mismatch");
		}
		if (rh.dwRequestFlags != static_cast<WORD>(q.dwRequestFlags & 0xFFFFu)) {
			return SelfTestFail(11, L"reply header request_flags mismatch");
		}
		ResultList decoded;
		if (!DecodeListW(reply.payload.data(), static_cast<DWORD>(reply.payload.size()), &decoded,
						 false, true, q.dwRequestFlags))
		{
			return SelfTestFail(11, L"reply LIST decode failed");
		}
		if (decoded.items.size() != 2
			|| decoded.items[0].filename != L"f0.txt"
			|| decoded.items[0].path != L"C:\\t0"
			|| (decoded.items[0].dwFlags & kItemFlagFolder) == 0
			|| decoded.items[1].size != 11)
		{
			return SelfTestFail(11, L"reply item fields mismatch");
		}

		Query hq;
		if (!HandleCopyData(kCopyDataQuery2W, payload.data(), static_cast<DWORD>(payload.size()),
							&hq, nullptr, nullptr)
			|| hq.dwRequestFlags != q.dwRequestFlags)
		{
			return SelfTestFail(11, L"HandleCopyData(QUERY2W) mismatch");
		}
	}
	++nStep;

	{
		FakeCopyDataHost host;
		Query q;
		q.search = L"def";
		q.dwReplyHwnd = 0x4444;
		q.dwReplyMessage = 0x5555;
		q.dwOffset = 1;
		q.dwMaxResults = 99;
		vector<uint8_t> payload;
		if (!EncodeQueryW(q, &payload)) {
			return SelfTestFail(12, L"EncodeQueryW failed");
		}
		COPYDATASTRUCT cds{};
		cds.dwData = kCopyDataQueryW;
		cds.cbData = static_cast<DWORD>(payload.size());
		cds.lpData = payload.data();
		LRESULT result = 0;
		CopyDataReply reply;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result,
							 &reply))
		{
			return SelfTestFail(12, L"QUERYW not handled");
		}
		if (result != 1 || host.m_nQueryCalls != 1 || host.m_LastQuery.search != q.search) {
			return SelfTestFail(12, L"QUERYW query mismatch");
		}
		if (reply.payload.size() < sizeof(LegacyListHeader)) {
			return SelfTestFail(12, L"legacy reply too small");
		}
		const LegacyListHeader rh = ReadStruct<LegacyListHeader>(reply.payload.data(), 0);
		if (rh.dwTotItems != 5 || rh.dwNumItems != 2 || rh.dwTotFolders != 2 || rh.dwNumFolders != 1) {
			return SelfTestFail(12, L"legacy reply header mismatch");
		}
		ResultList decoded;
		if (!DecodeLegacyListW(reply.payload.data(), static_cast<DWORD>(reply.payload.size()),
							   &decoded, true))
		{
			return SelfTestFail(12, L"legacy LIST decode failed");
		}
		if (decoded.items.size() != 2
			|| decoded.items[0].filename != L"f0.txt"
			|| decoded.items[0].path != L"C:\\t0"
			|| decoded.items[1].filename != L"f1.txt")
		{
			return SelfTestFail(12, L"legacy item fields mismatch");
		}
	}
	++nStep;

	{
		FakeCopyDataHost host;
		CommandLinePayload payload;
		payload.dwFlags = 7;
		payload.command_line = L"\"C:\\Everything\\Everything.exe\" -search abc";
		payload.working_dir = L"C:\\";
		vector<uint8_t> bytes;
		if (!EncodeCommandLineUtf8(payload, &bytes)) {
			return SelfTestFail(13, L"EncodeCommandLineUtf8 failed");
		}
		COPYDATASTRUCT cds{};
		cds.dwData = kCopyDataCommandLineUtf8;
		cds.cbData = static_cast<DWORD>(bytes.size());
		cds.lpData = bytes.data();
		LRESULT result = 0;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(13, L"command line not handled");
		}
		if (result != 1
			|| host.m_nCommandLineCalls != 1
			|| host.m_LastCommandLine.command_line != payload.command_line
			|| host.m_LastCommandLine.working_dir != payload.working_dir)
		{
			return SelfTestFail(13, L"command line dispatch mismatch");
		}

		const wstring path = L"C:\\program files\\app.exe";
		vector<uint8_t> get_payload((path.size() + 1) * sizeof(wchar_t), 0);
		std::memcpy(get_payload.data(), path.c_str(), path.size() * sizeof(wchar_t));
		cds.dwData = kCopyDataGetRunCountW;
		cds.cbData = static_cast<DWORD>(get_payload.size());
		cds.lpData = get_payload.data();
		result = 0;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(13, L"get runcount not handled");
		}
		if (result != static_cast<LRESULT>(host.m_dwRunCountResult)
			|| host.m_wstrLastRunCountPath != path
			|| host.m_LastRunCountOp != RunCountOp::kGet)
		{
			return SelfTestFail(13, L"get runcount result mismatch");
		}

		vector<uint8_t> set_payload(4 + (path.size() + 1) * sizeof(wchar_t), 0);
		const DWORD dwSetValue = 1234;
		std::memcpy(set_payload.data(), &dwSetValue, sizeof(dwSetValue));
		std::memcpy(set_payload.data() + 4, path.c_str(), path.size() * sizeof(wchar_t));
		cds.dwData = kCopyDataSetRunCountW;
		cds.cbData = static_cast<DWORD>(set_payload.size());
		cds.lpData = set_payload.data();
		result = 0;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(13, L"set runcount not handled");
		}
		if (result != 1
			|| host.m_LastRunCountOp != RunCountOp::kSet
			|| host.m_dwLastRunCountValue != dwSetValue
			|| host.m_wstrLastRunCountPath != path)
		{
			return SelfTestFail(13, L"set runcount dispatch mismatch");
		}

		const string inc_path = "C:\\a\\b.exe";
		vector<uint8_t> inc_payload(inc_path.begin(), inc_path.end());
		inc_payload.push_back(0);
		cds.dwData = kCopyDataIncRunCountA;
		cds.cbData = static_cast<DWORD>(inc_payload.size());
		cds.lpData = inc_payload.data();
		result = 0;
		if (!ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result)) {
			return SelfTestFail(13, L"inc runcount not handled");
		}
		if (result != 1 || host.m_LastRunCountOp != RunCountOp::kInc) {
			return SelfTestFail(13, L"inc runcount dispatch mismatch");
		}
	}
	++nStep;

	{
		FakeCopyDataHost host;
		vector<uint8_t> payload(kQuery2HeaderSize + sizeof(wchar_t), 0);
		COPYDATASTRUCT cds{};
		cds.dwData = kCopyDataQuery2W;
		cds.cbData = static_cast<DWORD>(payload.size());
		cds.lpData = payload.data();
		LRESULT result = 0x7FFFFFFF;
		SetIpcEnabled(false);
		const bool handled =
			ProcessCopyData(0x004A, 0, reinterpret_cast<LPARAM>(&cds), nullptr, &host, &result);
		SetIpcEnabled(true);
		if (!handled || result != 0 || host.m_nQueryCalls != 0) {
			return SelfTestFail(14, L"IPC disabled query behavior mismatch");
		}
	}

	return 0;
}

}
