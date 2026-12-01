#include "ev/index.h"
#include "ev/index_ntfs.h"
#include "ev/diag.h"

#include <winioctl.h>

#include <cstdio>
#include <cstring>

namespace ev::index::ntfs {
namespace {

struct ReasonBit {
	uint32_t m_ulBit;
	const wchar_t* m_pName;
};

constexpr ReasonBit kReasons[] = {
	{0x00000001u, L"DATA_OVERWRITE "},
	{0x00000002u, L"DATA_EXTEND "},
	{0x00000004u, L"DATA_TRUNCATION "},
	{0x00000010u, L"NAMED_DATA_OVERWRITE "},
	{0x00000020u, L"NAMED_DATA_EXTEND "},
	{0x00000040u, L"NAMED_DATA_TRUNCATION "},
	{0x00000100u, L"CREATE "},
	{0x00000200u, L"DELETE "},
	{0x00000400u, L"EA_CHANGE "},
	{0x00000800u, L"SECURITY_CHANGE "},
	{0x00001000u, L"RENAME_OLD_NAME "},
	{0x00002000u, L"RENAME_NEW_NAME "},
	{0x00004000u, L"INDEXABLE_CHANGE "},
	{0x00008000u, L"BASIC_INFO_CHANGE "},
	{0x00010000u, L"HARD_LINK_CHANGE "},
	{0x00020000u, L"COMPRESSION_CHANGE "},
	{0x00040000u, L"ENCRYPTION_CHANGE "},
	{0x00080000u, L"OBJECT_ID_CHANGE "},
	{0x00100000u, L"REPARSE_POINT_CHANGE "},
	{0x00200000u, L"STREAM_CHANGE "},
	{0x80000000u, L"CLOSE "},
};

constexpr uint32_t kReasonOrder[] = {
	0x00008000u, 0x80000000u, 0x00020000u, 0x00000002u, 0x00000001u, 0x00000004u, 0x00000400u,
	0x00040000u, 0x00010000u, 0x00004000u, 0x00000020u, 0x00000010u, 0x00000040u, 0x00080000u,
	0x00100000u, 0x00000800u, 0x00200000u, 0x00000100u, 0x00000200u, 0x00002000u, 0x00001000u,
};

const wchar_t* NameOf(uint32_t ulBit)
{
	for (const ReasonBit& refR : kReasons) {
		if (refR.m_ulBit == ulBit) {
			return refR.m_pName;
		}
	}
	return L"";
}

}

const wchar_t* UsnReasonName(uint32_t ulReason)
{
	const wchar_t* n = NameOf(ulReason);
	return n[0] ? n : L"UNKNOWN";
}

wstring UsnReasonNames(uint32_t ulReason)
{
	wstring wstrOut;
	for (uint32_t ulBit : kReasonOrder) {
		if ((ulReason & ulBit) == 0) {
			continue;
		}
		wstrOut += NameOf(ulBit);
	}
	return wstrOut;
}

uint64_t FoldRefsFileId128ToFrn(const uint8_t* pFileId128)
{
	uint64_t ullLow = 0;
	std::memcpy(&ullLow, pFileId128, sizeof(ullLow));
	return ullLow;
}
bool ParseUsnBuffer(const uint8_t* pData, size_t nSize, bool bLeadingUsn,
					vector<UsnRecordView>* pOut, UsnParseStats* pStats, string* pErr)
{
	if (pStats) {
		*pStats = UsnParseStats{};
	}
	if (pOut) {
		pOut->clear();
	}
	if (pErr) {
		pErr->clear();
	}
	if (!pData) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn buffer: null");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}
	if (bLeadingUsn) {
		if (nSize < sizeof(int64_t)) {

			{
				if (pErr) {
					char cAryUeBuf[256];
					std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "read usn journal: bad cb %lld\n",
								  static_cast<long long>(nSize));
					*pErr = cAryUeBuf;
				}
			};
			return false;
		}
		int64_t ullNext = 0;
		std::memcpy(&ullNext, pData, sizeof(ullNext));
		if (pStats) {
			pStats->next_usn = ullNext;
		}
		pData += sizeof(int64_t);
		nSize -= sizeof(int64_t);
	}

	constexpr size_t nKMinUsnRecord = 0x3E;
	size_t nOffset = 0;
	while (nOffset < nSize) {
		if (nOffset + nKMinUsnRecord > nSize) {
			{
				if (pErr) {
					char cAryUeBuf[256];
					std::snprintf(cAryUeBuf, sizeof(cAryUeBuf),
								  "read usn journal: record overflow\n");
					*pErr = cAryUeBuf;
				}
			};
			if (pStats) {
				++pStats->malformed;
			}
			return pStats ? true : false;
		}
		UsnRecordV2 tagRec{};
		std::memcpy(&tagRec, pData + nOffset, sizeof(tagRec));
		if (tagRec.record_length < nKMinUsnRecord) {
			{
				if (pErr) {
					char cAryUeBuf[256];
					std::snprintf(cAryUeBuf, sizeof(cAryUeBuf),
								  "read usn journal: bad record length %lld\n",
								  static_cast<long long>(tagRec.record_length));
					*pErr = cAryUeBuf;
				}
			};
			if (pStats) {
				++pStats->malformed;
			}
			return pStats ? true : false;
		}

		uint16_t ulRecNameLen = 0;
		uint16_t ulRecNameOff = 0;
		if (tagRec.major_version == 3) {
			if (nOffset + sizeof(UsnRecordV3) > nSize) {
				if (pErr) {
					char cAryUeBuf[256];
					std::snprintf(cAryUeBuf, sizeof(cAryUeBuf),
								  "read usn journal: record overflow\n");
					*pErr = cAryUeBuf;
				};
				if (pStats) {
					++pStats->malformed;
				}
				return pStats ? true : false;
			}
			UsnRecordV3 tagV3hdr{};
			std::memcpy(&tagV3hdr, pData + nOffset, sizeof(tagV3hdr));
			ulRecNameLen = tagV3hdr.name_length;
			ulRecNameOff = tagV3hdr.name_offset;
		} else {
			ulRecNameLen = tagRec.name_length;
			ulRecNameOff = tagRec.name_offset;
		}
		const size_t nNameBegin = nOffset + ulRecNameOff;
		const size_t nNameEnd = nNameBegin + ulRecNameLen;
		if (nNameEnd > nSize) {
			{
				if (pErr) {
					char cAryUeBuf[256];
					std::snprintf(cAryUeBuf, sizeof(cAryUeBuf),
								  "read usn journal: bad file name offset %lld, length %lld\n",
								  static_cast<long long>(ulRecNameOff),
								  static_cast<long long>(ulRecNameLen));
					*pErr = cAryUeBuf;
				}
			};
			if (pStats) {
				++pStats->malformed;
			}
			return pStats ? true : false;
		}

		UsnRecordView tagView{};
		tagView.record_len = static_cast<uint16_t>(tagRec.record_length);
		tagView.major = tagRec.major_version;
		tagView.minor = tagRec.minor_version;

		if (tagRec.major_version == 2) {
			tagView.frn = tagRec.frn;
			tagView.parent_frn = tagRec.parent_frn;
			tagView.usn = tagRec.usn;
			tagView.timestamp = tagRec.timestamp;
			tagView.reason = tagRec.reason;
			tagView.source_info = tagRec.source_info;
			tagView.security_id = tagRec.security_id;
			tagView.attributes = tagRec.attributes;
			tagView.name_len = static_cast<uint16_t>(tagRec.name_length / sizeof(wchar_t));
			tagView.name = reinterpret_cast<const wchar_t*>(pData + nOffset + tagRec.name_offset);
			if (pStats) {
				++pStats->v2;
			}
		} else if (tagRec.major_version == 3) {

			UsnRecordV3 tagV3{};
			std::memcpy(&tagV3, pData + nOffset, sizeof(tagV3));
			tagView.frn = FoldRefsFileId128ToFrn(tagV3.frn);
			tagView.parent_frn = FoldRefsFileId128ToFrn(tagV3.parent_frn);
			tagView.usn = tagV3.usn;
			tagView.timestamp = tagV3.timestamp;
			tagView.reason = tagV3.reason;
			tagView.source_info = tagV3.source_info;
			tagView.security_id = tagV3.security_id;
			tagView.attributes = tagV3.attributes;
			tagView.name_len = static_cast<uint16_t>(tagV3.name_length / sizeof(wchar_t));
			tagView.name = reinterpret_cast<const wchar_t*>(pData + nOffset + tagV3.name_offset);
			if (pStats) {
				++pStats->v3;
			}
		} else {

			if (pStats) {
				++pStats->unsupported;
			}
		}

		if (tagRec.major_version == 2 || tagRec.major_version == 3) {
			if (pOut) {
				pOut->push_back(tagView);
			}
			if (pStats) {
				++pStats->records;
				pStats->bytes += tagRec.record_length;
			}
		}
		nOffset += tagRec.record_length;
		if (tagRec.record_length == 0) {
			break;
		}
	}
	return true;
}

bool UsnJournalReader::Query(UsnJournalData* pOut, string* pErr, bool* pNoJournal)
{
	if (!m_pVolumeHandle) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn query: no volume handle");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}
	return m_pVolumeHandle->QueryUsnJournal(pOut, pErr, pNoJournal);
}

bool UsnJournalReader::Create(uint64_t ullMaximumSize, uint64_t ullAllocationDelta, string* pErr)
{
	if (!m_pVolumeHandle) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn create: no volume handle");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}
	CreateUsnJournalData tagData{};
	tagData.maximum_size = ullMaximumSize;
	tagData.allocation_delta = ullAllocationDelta;
	for (;;) {
		DWORD dwBytes = 0;
		string strIoctlErr;
		if (m_pVolumeHandle->Ioctl(kFsctlCreateUsnJournal, "FSCTL_CREATE_USN_JOURNAL", &tagData,
								   sizeof(tagData), nullptr, 0, &dwBytes, &strIoctlErr))
		{
			if (pErr) {
				pErr->clear();
			}
			return true;
		}
		const DWORD dwE = m_pVolumeHandle->LastError();
		if (pErr) {
			char cAryBuf[96];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "Failed to create USN Journal %lu\n",
						  static_cast<unsigned long>(dwE));
			*pErr = cAryBuf;
		}
		if (dwE != ERROR_JOURNAL_DELETE_IN_PROGRESS) {
			return false;
		}

		string strDelErr;
		Delete(0, &strDelErr);
		::Sleep(0);
	}
}

bool UsnJournalReader::Delete(uint64_t ullJournalId, string* pErr)
{
	if (!m_pVolumeHandle) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn delete: no volume handle");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}

	uint64_t ullUseId = ullJournalId;
	if (ullUseId == 0) {
		UsnJournalData tagCur{};
		bool bNoCur = false;
		string strCurErr;
		if (!Query(&tagCur, &strCurErr, &bNoCur)) {
			if (bNoCur) {
				if (pErr) {
					pErr->clear();
				}
				return true;
			}
			if (pErr) {
				*pErr = strCurErr;
			}
			return false;
		}
		ullUseId = tagCur.journal_id;
	}

	DeleteUsnJournalData tagData{};
	tagData.usn_journal_id = ullUseId;
	DWORD dwBytes = 0;
	string strIoctlErr;
	tagData.delete_flags = 0x00000001u;
	if (!m_pVolumeHandle->Ioctl(kFsctlDeleteUsnJournal, "FSCTL_DELETE_USN_JOURNAL(delete)",
								&tagData, sizeof(tagData), nullptr, 0, &dwBytes, &strIoctlErr))
	{
		const DWORD dwDel = m_pVolumeHandle->LastError();
		if (dwDel != ERROR_JOURNAL_NOT_ACTIVE && dwDel != ERROR_JOURNAL_DELETE_IN_PROGRESS) {
			if (pErr) {
				char cAryBuf[256];
				std::snprintf(
					cAryBuf, sizeof(cAryBuf),
					"DeviceIoControl(FSCTL_DELETE_USN_JOURNAL): %lu: Failed to delete USN "
					"Journal.\n",
					static_cast<unsigned long>(dwDel));
				*pErr = cAryBuf;
			}
			return false;
		}
	}

	tagData.delete_flags = 0x00000002u;
	for (int nTry = 0; nTry < 300; ++nTry) {
		dwBytes = 0;
		if (m_pVolumeHandle->Ioctl(kFsctlDeleteUsnJournal, "FSCTL_DELETE_USN_JOURNAL(notify)",
								   &tagData, sizeof(tagData), nullptr, 0, &dwBytes, &strIoctlErr))
		{
			if (pErr) {
				pErr->clear();
			}
			return true;
		}
		const DWORD dwE = m_pVolumeHandle->LastError();
		if (dwE == ERROR_JOURNAL_NOT_ACTIVE) {
			if (pErr) {
				pErr->clear();
			}
			return true;
		}
		if (dwE != ERROR_JOURNAL_DELETE_IN_PROGRESS && dwE != ERROR_JOURNAL_ENTRY_DELETED) {
			if (pErr) {
				char cAryBuf[256];
				std::snprintf(
					cAryBuf, sizeof(cAryBuf),
					"DeviceIoControl(FSCTL_DELETE_USN_JOURNAL): %lu: Failed to wait for USN "
					"Journal deletion.\n",
					static_cast<unsigned long>(dwE));
				*pErr = cAryBuf;
			}
			return false;
		}
		::Sleep(100);
	}
	if (pErr) {
		*pErr = "Failed to wait for USN Journal deletion: timeout";
	}
	return false;
}

bool UsnJournalReader::EnumerateAll(uint64_t ullStartFrn, int64_t ullLowUsn, int64_t ullHighUsn,
									const std::function<bool(const UsnRecordView&)>& refCb,
									const std::atomic<bool>* pCancel, UsnParseStats* pTotal,
									uint64_t* pNextFrn, string* pErr)
{
	if (!m_pVolumeHandle) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn enumerate: no volume handle");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}
	if (pTotal) {
		*pTotal = UsnParseStats{};
	}
	const size_t nBufferBytes = std::max<size_t>(m_nBufferBytes, 64 * 1024);
	vector<uint8_t> vecBuffer(nBufferBytes, 0);
	vector<UsnRecordView> vecRecords;
	uint64_t ullCurrent = ullStartFrn;
	size_t nIterations = 0;

	while (true) {
		if (pCancel && pCancel->load(std::memory_order_relaxed)) {
			break;
		}
		MftEnumData tagInput{};
		tagInput.start_frn = ullCurrent;
		tagInput.low_usn = ullLowUsn;
		tagInput.high_usn = ullHighUsn;

		DWORD dwBytes = 0;
		string strIoctlErr;
		if (!m_pVolumeHandle->Ioctl(kFsctlEnumUsnData, "FSCTL_ENUM_USN_DATA", &tagInput,
									sizeof(tagInput), vecBuffer.data(),
									static_cast<DWORD>(vecBuffer.size()), &dwBytes, &strIoctlErr))
		{

			if (m_pVolumeHandle->LastError() == ERROR_HANDLE_EOF) {
				break;
			}
			if (pErr) {
				*pErr = strIoctlErr;
			}
			return false;
		}
		if (dwBytes <= sizeof(int64_t)) {
			break;
		}

		vecRecords.clear();
		UsnParseStats tagStats{};
		string strParseErr;
		ParseUsnBuffer(vecBuffer.data(), dwBytes, true, &vecRecords, &tagStats, &strParseErr);
		if (!strParseErr.empty() && tagStats.malformed) {

			if (vecRecords.empty()) {
				if (pErr) {
					*pErr = strParseErr;
				}
				return false;
			}
		}
		if (pTotal) {
			pTotal->records += tagStats.records;
			pTotal->v2 += tagStats.v2;
			pTotal->v3 += tagStats.v3;
			pTotal->unsupported += tagStats.unsupported;
			pTotal->malformed += tagStats.malformed;
			pTotal->bytes += tagStats.bytes;
			pTotal->next_usn = tagStats.next_usn;
		}
		for (const UsnRecordView& refR : vecRecords) {
			if (pCancel && pCancel->load(std::memory_order_relaxed)) {
				break;
			}
			if (refCb && !refCb(refR)) {
				if (pNextFrn) {
					*pNextFrn = ullCurrent;
				}
				return true;
			}
		}
		const uint64_t ullNext = static_cast<uint64_t>(tagStats.next_usn);
		if (ullNext == 0 || ullNext == ullCurrent) {

			if (pNextFrn) {
				*pNextFrn = ullCurrent;
			}
			break;
		}
		ullCurrent = ullNext;
		if (pNextFrn) {
			*pNextFrn = ullCurrent;
		}
		if (++nIterations > 1000000) {
			break;
		}
	}
	return true;
}

bool UsnJournalReader::ReadDelta(int64_t ullStartUsn, uint64_t ullJournalId,
								 const std::function<bool(const UsnRecordView&)>& refCb,
								 const std::atomic<bool>* pCancel, UsnParseStats* pTotal,
								 int64_t* pNextUsn, string* pErr, DWORD dwWaitMs)
{
	if (!m_pVolumeHandle) {
		{
			if (pErr) {
				char cAryUeBuf[256];
				std::snprintf(cAryUeBuf, sizeof(cAryUeBuf), "usn read: no volume handle");
				*pErr = cAryUeBuf;
			}
		};
		return false;
	}
	if (pTotal) {
		*pTotal = UsnParseStats{};
	}
	const size_t nBufferBytes = std::max<size_t>(m_nBufferBytes, 64 * 1024);
	vector<uint8_t> vecBuffer(nBufferBytes, 0);
	vector<UsnRecordView> vecRecords;

	ReadUsnJournalDataV1 tagInput{};
	tagInput.start_usn = ullStartUsn;
	tagInput.reason_mask = 0xFFFFFFFFu;
	tagInput.return_only_on_close = 0;
	tagInput.timeout = 0;

	tagInput.bytes_to_wait_for = m_pVolumeHandle->IsOverlapped() ? 9 : 0;
	tagInput.journal_id = ullJournalId;
	tagInput.min_major_version = 3;
	tagInput.max_major_version = 3;

	DWORD dwBytes = 0;
	string strIoctlErr;
	if (!m_pVolumeHandle->Ioctl(kFsctlReadUsnJournal, "FSCTL_READ_USN_JOURNAL", &tagInput,
								sizeof(tagInput), vecBuffer.data(),
								static_cast<DWORD>(vecBuffer.size()), &dwBytes, &strIoctlErr,
								dwWaitMs))
	{
		if (m_pVolumeHandle->LastError() == ERROR_HANDLE_EOF) {
			return true;
		}

		if (m_pVolumeHandle->LastError() == ERROR_OPERATION_ABORTED) {
			if (pErr) {
				pErr->clear();
			}
			return true;
		}

		if (m_pVolumeHandle->LastError() == ERROR_IO_PENDING) {
			if (pErr) {
				pErr->clear();
			}
			return true;
		}
		if (pErr) {
			*pErr = strIoctlErr;
		}
		return false;
	}
	if (dwBytes < sizeof(int64_t)) {
		return true;
	}

	UsnParseStats tagStats{};
	string strParseErr;
	ParseUsnBuffer(vecBuffer.data(), dwBytes, true, &vecRecords, &tagStats, &strParseErr);
	if (pTotal) {
		*pTotal = tagStats;
	}
	{
		using namespace ev::diag;
		ReadCalls().fetch_add(1, std::memory_order_relaxed);
		RecordsSeen().fetch_add(tagStats.records, std::memory_order_relaxed);
		LastStart().store(ullStartUsn, std::memory_order_relaxed);
		LastNext().store(tagStats.next_usn, std::memory_order_relaxed);
		LastRecords().store(tagStats.records, std::memory_order_relaxed);
		if (tagStats.records == 0 && tagStats.next_usn > ullStartUsn + 8) {
			GapNoRecords().fetch_add(1, std::memory_order_relaxed);
		}
		for (const UsnRecordView& refDr : vecRecords) {
			if ((refDr.reason & 0x00000200u) != 0) {
				DeleteSeen().fetch_add(1, std::memory_order_relaxed);
			}
		}
	}
	if (!strParseErr.empty() && tagStats.malformed && vecRecords.empty()) {
		ev::diag::ParseFails().fetch_add(1, std::memory_order_relaxed);
		char* pDbuf = ev::diag::LastParseErrBuf();
		size_t nDi = 0;
		for (; nDi + 1 < 190 && nDi < strParseErr.size(); ++nDi) {
			const char c = strParseErr[nDi];
			pDbuf[nDi] = (c >= 32 && c < 127 && c != 34 && c != 92) ? c : 32;
		}
		pDbuf[nDi] = 0;
		ev::diag::LastParseErrLen().store(static_cast<int>(nDi), std::memory_order_relaxed);
		if (pErr) {
			*pErr = strParseErr;
		}
		return false;
	}
	for (const UsnRecordView& refR : vecRecords) {
		if (pCancel && pCancel->load(std::memory_order_relaxed)) {
			break;
		}
		if (refCb && !refCb(refR)) {
			break;
		}
	}
	if (pNextUsn) {
		*pNextUsn = tagStats.next_usn > ullStartUsn ? tagStats.next_usn : ullStartUsn;
	}
	return true;
}

}
