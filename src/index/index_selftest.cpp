#include "ev/index.h"
#include "ev/index_ntfs.h"

static std::wstring UsnNameOf(const ev::index::ntfs::UsnRecordView& refV)
{
	if (!refV.name || refV.name_len == 0) {
		return {};
	}
	return std::wstring(refV.name, refV.name_len);
}

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <unordered_map>

namespace ev::index {
namespace {

std::function<void(const wstring&)>& SinkFn()
{
	static std::function<void(const wstring&)> refFn;
	return refFn;
}

void DefaultEmit(const wstring& refLine)
{
	wstring wstrS = refLine;
	wstrS += L"\r\n";
	HANDLE hH = ::GetStdHandle(STD_OUTPUT_HANDLE);
	if (!hH || hH == INVALID_HANDLE_VALUE) {
		return;
	}
	DWORD dwMode = 0;
	if (::GetConsoleMode(hH, &dwMode)) {
		DWORD dwWritten = 0;
		::WriteConsoleW(hH, wstrS.c_str(), static_cast<DWORD>(wstrS.size()), &dwWritten, nullptr);
	} else {
		const string strUtf8 = WideToUtf8(wstrS);
		DWORD dwWritten = 0;
		::WriteFile(hH, strUtf8.data(), static_cast<DWORD>(strUtf8.size()), &dwWritten, nullptr);
	}
}

void Emit(const wstring& refLine)
{
	auto& refFn = SinkFn();
	if (refFn) {
		refFn(refLine);
	} else {
		DefaultEmit(refLine);
	}
}

wstring Fmt(const wchar_t* lpcwszFormat, ...)
{
	wchar_t wszAryBuffer[2048];
	va_list tagArgs;
	va_start(tagArgs, lpcwszFormat);
	const int n = vswprintf(wszAryBuffer, sizeof(wszAryBuffer) / sizeof(wszAryBuffer[0]),
							lpcwszFormat, tagArgs);
	va_end(tagArgs);
	if (n < 0) {
		return wstring(lpcwszFormat);
	}
	return wstring(wszAryBuffer, static_cast<size_t>(n));
}

void CopyTo(wchar_t* pDst, size_t nCapacity, const wchar_t* lpcwszSrc)
{
	if (!pDst || nCapacity == 0) {
		return;
	}
	size_t i = 0;
	for (; lpcwszSrc && lpcwszSrc[i] && i + 1 < nCapacity; ++i) {
		pDst[i] = lpcwszSrc[i];
	}
	pDst[i] = L'\0';
}

wstring FormatTime(uint64_t ullFiletime)
{
	if (ullFiletime == 0) {
		return L"-";
	}
	FILETIME tagFt{};
	ULARGE_INTEGER tagU{};
	tagU.QuadPart = ullFiletime;
	tagFt.dwLowDateTime = tagU.LowPart;
	tagFt.dwHighDateTime = tagU.HighPart;
	FILETIME tagLocal{};
	SYSTEMTIME tagSt{};
	if (!::FileTimeToLocalFileTime(&tagFt, &tagLocal) || !::FileTimeToSystemTime(&tagLocal, &tagSt)) {
		return Fmt(L"0x%016llX", static_cast<unsigned long long>(ullFiletime));
	}
	return Fmt(L"%04u-%02u-%02u %02u:%02u:%02u", tagSt.wYear, tagSt.wMonth, tagSt.wDay, tagSt.wHour,
			   tagSt.wMinute, tagSt.wSecond);
}

wstring FormatSize(uint64_t ullBytes)
{
	if (ullBytes < 1024) {
		return Fmt(L"%llu B", static_cast<unsigned long long>(ullBytes));
	}
	if (ullBytes < 1024ull * 1024) {
		return Fmt(L"%.2f KiB", static_cast<double>(ullBytes) / 1024.0);
	}
	if (ullBytes < 1024ull * 1024 * 1024) {
		return Fmt(L"%.2f MiB", static_cast<double>(ullBytes) / (1024.0 * 1024.0));
	}
	return Fmt(L"%.2f GiB", static_cast<double>(ullBytes) / (1024.0 * 1024.0 * 1024.0));
}

class RecordBuilder {

	public:
	RecordBuilder(size_t nRecordSize, size_t nSectorSize, uint16_t ulFlags, uint16_t ulSequence)
		: m_nRecordSize(nRecordSize), m_nSector(nSectorSize), m_nFlags(ulFlags),
		  m_nSequence(ulSequence)
	{
		m_vecData.assign(nRecordSize, 0);
		size_t nSectors = nRecordSize / m_nSector;
		if (nSectors == 0) {
			nSectors = 1;
		}
		m_nUsaCount = static_cast<uint16_t>(nSectors + 1);
		m_nUsaOffset = 0x30;
		m_nAttrsOffset = Align8(m_nUsaOffset + m_nUsaCount * 2);
		m_nPos = m_nAttrsOffset;
		m_nNextAttrId = 0;
	}

	void AddResident(uint32_t ulType, const void* pValue, size_t nValueLen, uint8_t ulNameLen = 0,
					 uint16_t ulAttrFlags = 0)
	{
		const size_t nAttrLen = Align8(0x18 + nValueLen);
		const size_t nAt = Fit(m_nPos, nAttrLen);
		ntfs::AttrResident tagRes{};
		tagRes.h.type = ulType;
		tagRes.h.length = static_cast<uint32_t>(nAttrLen);
		tagRes.h.non_resident = 0;
		tagRes.h.name_length = ulNameLen;
		tagRes.h.name_offset = ulNameLen ? 0x18 : 0;
		tagRes.h.flags = ulAttrFlags;
		tagRes.h.attribute_id = m_nNextAttrId++;
		tagRes.value_length = static_cast<uint32_t>(nValueLen);
		tagRes.value_offset = 0x18;
		tagRes.indexed_flag = 0;
		std::memcpy(m_vecData.data() + nAt, &tagRes, sizeof(tagRes));
		if (nValueLen) {
			std::memcpy(m_vecData.data() + nAt + 0x18, pValue, nValueLen);
		}
		m_nPos = nAt + nAttrLen;
	}

	void AddNonResidentData(const uint8_t* pRuns, size_t nRunsLen, uint64_t ullFileSize)
	{
		const size_t nAttrLen = Align8(0x48 + nRunsLen);
		const size_t nAt = Fit(m_nPos, nAttrLen);
		ntfs::AttrNonResident tagNr{};
		tagNr.h.type = ntfs::kAttrData;
		tagNr.h.length = static_cast<uint32_t>(nAttrLen);
		tagNr.h.non_resident = 1;
		tagNr.h.attribute_id = m_nNextAttrId++;
		tagNr.lowest_vcn = 0;
		tagNr.highest_vcn = 15;
		tagNr.mapping_pairs_offset = 0x40;
		tagNr.allocated_length = ullFileSize;
		tagNr.file_size = ullFileSize;
		tagNr.valid_data_length = ullFileSize;
		tagNr.total_allocated = ullFileSize;
		std::memcpy(m_vecData.data() + nAt, &tagNr, sizeof(tagNr));
		std::memcpy(m_vecData.data() + nAt + 0x40, pRuns, nRunsLen);
		m_nPos = nAt + nAttrLen;
	}

	void AddAttributeList(uint32_t ulType, uint64_t ullFrn, uint16_t ulSequence)
	{
		ntfs::AttrListEntry tagE{};
		tagE.type = ulType;
		tagE.length = sizeof(ntfs::AttrListEntry);
		tagE.lowest_vcn = 0;
		tagE.frn = ullFrn;
		tagE.sequence = ulSequence;
		AddResident(ntfs::kAttrAttributeList, &tagE, sizeof(tagE));
	}

	uint16_t GetAttrsOffset() const { return static_cast<uint16_t>(m_nAttrsOffset); }

	uint16_t GetUsaOffset() const { return m_nUsaOffset; }

	uint16_t GetUsaCount() const { return m_nUsaCount; }

	size_t GetBytesInUse() const { return m_nPos + 4; }

	vector<uint8_t> Finish()
	{
		ntfs::FileRecordHeader tagHdr{};
		tagHdr.magic = 0x454C4946u;
		tagHdr.usa_offset = m_nUsaOffset;
		tagHdr.usa_count = m_nUsaCount;
		tagHdr.lsn = 0x1234567890ABCDEFull;
		tagHdr.sequence = m_nSequence;
		tagHdr.link_count = 1;
		tagHdr.attrs_offset = static_cast<uint16_t>(m_nAttrsOffset);
		tagHdr.flags = m_nFlags;
		tagHdr.bytes_in_use = static_cast<uint32_t>(GetBytesInUse());
		tagHdr.bytes_allocated = static_cast<uint32_t>(m_nRecordSize);
		tagHdr.base_frn = 0;
		tagHdr.next_attr_id = m_nNextAttrId;
		std::memcpy(m_vecData.data(), &tagHdr, sizeof(tagHdr));

		const uint32_t ulEnd = 0xFFFFFFFFu;
		std::memcpy(m_vecData.data() + m_nPos, &ulEnd, sizeof(ulEnd));

		const uint16_t ulUsn = 0x0001;
		std::memcpy(m_vecData.data() + m_nUsaOffset, &ulUsn, sizeof(ulUsn));
		for (size_t i = 1; i < m_nUsaCount; ++i) {
			const uint16_t ulReplacement = static_cast<uint16_t>(0x00A0 + i);
			std::memcpy(m_vecData.data() + m_nUsaOffset + i * 2, &ulReplacement,
						sizeof(ulReplacement));
			const size_t nTail = i * m_nSector - 2;
			if (nTail + 2 <= m_vecData.size()) {
				std::memcpy(m_vecData.data() + nTail, &ulUsn, sizeof(ulUsn));
			}
		}
		return m_vecData;
	}

	private:
	static size_t Align8(size_t nV) { return (nV + 7) & ~static_cast<size_t>(7); }

	size_t Fit(size_t nPos, size_t len) const
	{
		while (true) {
			const size_t nSectorEnd = ((nPos / m_nSector) + 1) * m_nSector;
			const size_t nUsableEnd = nSectorEnd - 2;
			if (nPos + len <= nUsableEnd) {
				return nPos;
			}
			if (nPos + len > m_nRecordSize) {
				return nPos;
			}
			nPos = nSectorEnd;
		}
	}

	vector<uint8_t> m_vecData;
	size_t m_nRecordSize;
	size_t m_nSector;
	uint16_t m_nFlags;
	uint16_t m_nSequence;
	uint16_t m_nUsaOffset = 0x30;
	uint16_t m_nUsaCount = 0;
	size_t m_nAttrsOffset = 0;
	size_t m_nPos = 0;
	uint16_t m_nNextAttrId = 0;
};

bool g_bParserOk = true;

void Check(const wchar_t* lpcwszWhat, bool bOk, const wstring& refDetail = L"")
{
	if (!bOk) {
		g_bParserOk = false;
	}
	Emit(Fmt(L"    [%ls] %ls%ls", bOk ? L"OK" : L"FAIL", lpcwszWhat,
			 refDetail.empty() ? L"" : (L" — " + refDetail).c_str()));
}

void SectionVolumes(const vector<Volume>& refVolumes, bool bElevated)
{
	Emit(L"[1] Volume enumeration (FindFirstVolumeW / GetVolumeInformationW / GetDiskFreeSpaceExW)");
	Emit(Fmt(L"    Enumerated %zu volumes; current process %ls administrator privileges", refVolumes.size(),
			 bElevated ? L"has" : L"does not have"));
	for (size_t i = 0; i < refVolumes.size(); ++i) {
		const Volume& refV = refVolumes[i];
		Emit(Fmt(L"    [%zu] %ls", i, VolumeDisplayName(refV).c_str()));
		Emit(Fmt(L"        mount_path=%ls root=%ls", refV.mount_path, refV.root_path));
		Emit(Fmt(L"        fs=%ls serial=0x%08X cluster=%u sector=%u record=%u",
				 refV.ntfs ? L"NTFS" : L"other", refV.serial, refV.bytes_per_cluster,
				 refV.bytes_per_sector, refV.bytes_per_record));
		Emit(Fmt(L"        total=%ls free=%ls drive_type=%u indexable=%ls",
				 FormatSize(refV.total_bytes).c_str(), FormatSize(refV.free_bytes).c_str(),
				 refV.drive_type, refV.indexable ? L"yes" : L"no"));
		if (refV.ntfs) {
			if (refV.journal_id) {
				Emit(Fmt(L"        USN journal id=0x%016llX first_usn=%lld next_usn=%llu",
						 static_cast<unsigned long long>(refV.journal_id),
						 static_cast<long long>(refV.first_usn),
						 static_cast<unsigned long long>(refV.next_usn)));
			} else if (refV.sector_probe_error) {
				Emit(Fmt(L"        USN journal: unreadable (GetLastError=%u: %ls)",
						 refV.sector_probe_error,
						 FormatWin32Error(refV.sector_probe_error).c_str()));
			} else {
				Emit(L"        USN journal: not enabled");
			}
		}
	}
	Check(L"at least one volume enumerated", !refVolumes.empty());

	{
		const bool bClassify = IsRefsFileSystem(L"ReFS")
			&& IsRefsFileSystem(L"refs")
			&& IsRefsFileSystem(L"REFS")
			&& !IsRefsFileSystem(L"NTFS")
			&& !IsRefsFileSystem(L"exFAT")
			&& !IsRefsFileSystem(L"");
		Check(L"ReFS filesystem name detection (ReFS/refs/REFS=true; NTFS/exFAT/empty=false)", bClassify);
		size_t nRefsCount = 0;
		bool bRefsFlagsOk = true;
		for (const Volume& refV : refVolumes) {

			if (refV.refs) {
				++nRefsCount;
				if (refV.ntfs || !refV.indexable) {
					bRefsFlagsOk = false;
				}
			}
		}
		Check(Fmt(L"ReFS volume flag consistency (%zu ReFS volumes enumerated on this machine)", nRefsCount).c_str(),
			  bRefsFlagsOk);
	}
}

void SectionNtfs(const Volume& refTarget)
{
	Emit(L"[2] Volume handle and NTFS metadata (\\\\.\\X: + FSCTL_GET_NTFS_VOLUME_DATA)");
	Emit(Fmt(L"    Target volume: %ls", VolumeDisplayName(refTarget).c_str()));
	ntfs::VolumeHandle tagHandle;
	string strErr;
	if (!tagHandle.OpenPath(((refTarget).root_path[0] ? wstring((refTarget).root_path)
													  : wstring((refTarget).mount_path)),
							GENERIC_READ, &strErr))
	{
		Emit(Fmt(L"    Open failed: %ls", Utf8ToWide(strErr).c_str()));
		Emit(L"    Degraded: skipping $MFT / USN sampling. Reason: reading a volume device requires administrator privileges"
			 L" (or the Everything service).");
		Emit(L"    To reproduce: run the self-test as administrator, or install the Everything service and retry.");
		return;
	}
	ntfs::NtfsVolumeData tagNv{};
	if (tagHandle.QueryNtfsVolumeData(&tagNv, &strErr)) {
		Emit(Fmt(L"    FSCTL_GET_NTFS_VOLUME_DATA OK: bytes/sector=%u bytes/cluster=%u "
				 L"bytes/record=%u clusters/record=%u",
				 tagNv.bytes_per_sector, tagNv.bytes_per_cluster, tagNv.bytes_per_record,
				 tagNv.clusters_per_record));
		Emit(Fmt(L"      mft_start_lcn=%llu mft2_start_lcn=%llu mft_valid_data=%ls "
				 L"total_clusters=%llu serial=0x%08X",
				 static_cast<unsigned long long>(tagNv.mft_start_lcn),
				 static_cast<unsigned long long>(tagNv.mft2_start_lcn),
				 FormatSize(tagNv.mft_valid_data_length).c_str(),
				 static_cast<unsigned long long>(tagNv.total_clusters), tagNv.serial));
	} else {
		Emit(Fmt(L"    FSCTL_GET_NTFS_VOLUME_DATA failed: %ls", Utf8ToWide(strErr).c_str()));
	}
	ntfs::UsnJournalData tagJd{};
	bool bNoJournal = false;
	if (tagHandle.QueryUsnJournal(&tagJd, &strErr, &bNoJournal)) {
		Emit(Fmt(L"    FSCTL_QUERY_USN_JOURNAL OK: id=0x%016llX first=%lld next=%lld "
				 L"max=%llu delta=%llu",
				 static_cast<unsigned long long>(tagJd.journal_id),
				 static_cast<long long>(tagJd.first_usn), static_cast<long long>(tagJd.next_usn),
				 static_cast<unsigned long long>(tagJd.maximum_size),
				 static_cast<unsigned long long>(tagJd.allocation_delta)));
	} else if (bNoJournal) {
		Emit(L"    USN journal not enabled (ERROR_JOURNAL_NOT_ACTIVE)");
	} else {
		Emit(Fmt(L"    FSCTL_QUERY_USN_JOURNAL failed: %ls", Utf8ToWide(strErr).c_str()));
	}
}

void SectionUsnSample(const Volume& refTarget, ntfs::VolumeHandle* pHandle)
{
	Emit(L"[3] USN full enumeration sample (FSCTL_ENUM_USN_DATA, first 20 records)");
	if (!pHandle || !pHandle->IsValid()) {
		Emit(L"    Skipped: no usable volume handle");
		return;
	}
	ntfs::UsnJournalReader tagReader(pHandle);
	ntfs::UsnJournalData tagJd{};
	string strErr;
	bool bNoJournal = false;
	if (!tagReader.Query(&tagJd, &strErr, &bNoJournal)) {
		Emit(Fmt(L"    Skipped: %ls", Utf8ToWide(strErr).c_str()));
		return;
	}
	Emit(Fmt(L"    journal id=0x%016llX, enumerating from FRN 0, HighUsn=%lld",
			 static_cast<unsigned long long>(tagJd.journal_id),
			 static_cast<long long>(tagJd.next_usn)));

	size_t nShown = 0;
	uint64_t ullTotal = 0;
	ntfs::UsnParseStats tagStats{};
	uint64_t ullNextFrn = 0;
	const std::atomic<bool> nNoCancel{false};
	tagReader.EnumerateAll(
		0, 0, tagJd.next_usn,
		[&](const ntfs::UsnRecordView& refR) -> bool {
			++ullTotal;
			if (nShown >= 20) {
				return true;
			}
			++nShown;
			Emit(Fmt(L"    #%02zu frn=0x%016llX parent=0x%016llX attrs=0x%08X reason=%ls(%08X) "
					 L"time=%ls name=%ls",
					 nShown, static_cast<unsigned long long>(refR.frn),
					 static_cast<unsigned long long>(refR.parent_frn), refR.attributes,
					 ntfs::UsnReasonNames(refR.reason).c_str(), refR.reason,
					 FormatTime(refR.timestamp).c_str(), UsnNameOf(refR).c_str()));
			return true;
		},
		&nNoCancel, &tagStats, &ullNextFrn, &strErr);
	if (!strErr.empty()) {
		Emit(Fmt(L"    Enumeration error: %ls", Utf8ToWide(strErr).c_str()));
	}
	Emit(Fmt(
		L"    Sample stats: parsed %llu records (V2=%zu V3=%zu unsupported=%zu malformed=%zu), printed %zu, next_frn=0x%llX",
		static_cast<unsigned long long>(tagStats.records), tagStats.v2, tagStats.v3,
		tagStats.unsupported, tagStats.malformed, nShown,
		static_cast<unsigned long long>(ullNextFrn)));
	Check(L"USN record parsing", tagStats.records > 0 || ullTotal == 0);
}

void SectionMftSample(const Volume& refTarget)
{
	Emit(L"[4] $MFT sample (records 0..N, first 20 valid entries + path reconstruction)");
	ntfs::MftReader tagReader;
	string strErr;
	if (!tagReader.OpenPath(((refTarget).root_path[0] ? wstring((refTarget).root_path)
													  : wstring((refTarget).mount_path)),
							&strErr))
	{
		Emit(Fmt(L"    Skipped: %ls", Utf8ToWide(strErr).c_str()));
		return;
	}
	Emit(Fmt(L"    record size=%u sectors=%u total records=%llu $MFT runs=%zu resident_data=%ls",
			 tagReader.RecordSize(), tagReader.GetVolumeData().bytes_per_sector,
			 static_cast<unsigned long long>(tagReader.RecordCount()), tagReader.RunCount(),
			 tagReader.MftDataResident() ? L"yes" : L"no"));
	if (!tagReader.Runs().empty()) {
		const auto& refRuns = tagReader.Runs();
		Emit(Fmt(L"    first run: vcn=%lld lcn=%lld clusters=%lld%ls", refRuns[0].vcn,
				 refRuns[0].lcn, refRuns[0].clusters, refRuns[0].sparse ? L" (sparse)" : L""));
	}

	struct Sample {
		uint64_t m_ullFrnIndex = 0;
		uint64_t m_ullFrn = 0;
		uint64_t m_ullParent = 0;
		uint32_t m_ulAttributes = 0;
		uint64_t m_ullSize = 0;
		uint64_t m_ullMtime = 0;
		bool m_bDir = false;
		wstring m_wstrName;
	};
	vector<Sample> vecSamples;
	std::unordered_map<uint64_t, size_t> vecByIndex;
	size_t nShown = 0;
	uint64_t ullScanned = 0, ullSkipped = 0;
	const uint64_t ullLimitRecords = 4000;

	for (uint64_t ullFrn = 0; ullFrn < ullLimitRecords && ullFrn < tagReader.RecordCount();
		 ++ullFrn)
	{
		ntfs::ParsedRecord tagRec;
		if (!tagReader.ReadRecordParsed(ullFrn, &tagRec, nullptr)) {
			++ullSkipped;
			continue;
		}
		if (!tagRec.in_use || tagRec.is_extension || tagRec.names.empty()) {
			++ullSkipped;
			continue;
		}
		tagReader.CollectNames(ullFrn, &tagRec, nullptr);
		const ntfs::FileNameInfo* pBest = &tagRec.names.front();
		for (const auto& n : tagRec.names) {
			if (n.name_space == 1 && pBest->name_space != 1) {
				pBest = &n;
			}
		}
		Sample tagS;
		tagS.m_ullFrnIndex = ullFrn;
		tagS.m_ullFrn =
			(static_cast<uint64_t>(tagRec.sequence) << 48) | (ullFrn & 0x0000FFFFFFFFFFFFull);
		tagS.m_ullParent = pBest->parent_frn;
		tagS.m_bDir = tagRec.is_directory;
		tagS.m_ulAttributes =
			tagRec.is_directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
		tagS.m_ullSize = tagRec.is_directory ? 0 : tagRec.data_size;
		tagS.m_ullMtime =
			tagRec.has_standard_information ? tagRec.si.modification : pBest->modification;
		tagS.m_wstrName = pBest->name;
		vecByIndex[tagS.m_ullFrnIndex] = vecSamples.size();
		vecSamples.push_back(std::move(tagS));
		++ullScanned;
	}

	auto resolve_path = [&](uint64_t ullFrnIndex, const wstring& refName) -> wstring {
		wstring wstrPath = refName;
		uint64_t ullCur = ullFrnIndex;
		for (int nDepth = 0; nDepth < 64; ++nDepth) {
			auto tagIt = vecByIndex.find(ullCur);
			if (tagIt == vecByIndex.end()) {
				break;
			}
			const Sample& refS = vecSamples[tagIt->second];
			const uint64_t ullParentIndex = refS.m_ullParent & 0x0000FFFFFFFFFFFFull;
			if (ullParentIndex == ullCur || ullParentIndex == 5 || ullParentIndex == 0) {
				break;
			}
			auto tagPit = vecByIndex.find(ullParentIndex);
			if (tagPit == vecByIndex.end()) {
				break;
			}
			wstrPath = vecSamples[tagPit->second].m_wstrName + L"\\" + wstrPath;
			ullCur = ullParentIndex;
		}
		return wstring(refTarget.root_path[0] ? refTarget.root_path : L"C:\\") + wstrPath;
	};

	for (const Sample& refS : vecSamples) {
		if (nShown >= 20) {
			break;
		}
		++nShown;
		Emit(Fmt(L"    #%02zu frn=0x%016llX parent=0x%016llX %ls size=%ls mtime=%ls path=%ls",
				 nShown, static_cast<unsigned long long>(refS.m_ullFrn),
				 static_cast<unsigned long long>(refS.m_ullParent), refS.m_bDir ? L"DIR " : L"FILE",
				 FormatSize(refS.m_ullSize).c_str(), FormatTime(refS.m_ullMtime).c_str(),
				 resolve_path(refS.m_ullFrnIndex, refS.m_wstrName).c_str()));
	}
	Emit(Fmt(
		L"    Scanned %llu records, %llu valid, %llu skipped (sparse/unused/extension records), printed %zu",
		static_cast<unsigned long long>(
			ullLimitRecords < tagReader.RecordCount() ? ullLimitRecords : tagReader.RecordCount()),
		static_cast<unsigned long long>(ullScanned), static_cast<unsigned long long>(ullSkipped),
		nShown));
	Check(L"$MFT record parsing", ullScanned > 0 || tagReader.RecordCount() == 0);
}

void SectionParser()
{
	Emit(L"[5] Parser self-test (synthetic records, no privileges required)");

	{
		const uint8_t pRuns[] = {0x11, 0x03, 0x0A, 0x21, 0x02, 0xE0, 0x01,
								 0x01, 0x05, 0x11, 0x02, 0xF6, 0x00};
		vector<ntfs::DataRun> vecDecoded;
		string strErr;
		const bool bOk = ntfs::DecodeMappingPairs(pRuns, sizeof(pRuns), &vecDecoded, 64, &strErr);
		Check(L"mapping pairs decode", bOk, Utf8ToWide(strErr));
		if (bOk) {
			Check(L"  run count = 4", vecDecoded.size() == 4, Fmt(L"%zu", vecDecoded.size()));
			if (vecDecoded.size() == 4) {
				Check(L"  run[0] lcn=10 clusters=3",
					  vecDecoded[0].lcn == 10 && vecDecoded[0].clusters == 3);
				Check(L"  run[1] lcn=490 (positive offset)", vecDecoded[1].lcn == 490);
				Check(L"  run[2] sparse", vecDecoded[2].sparse && vecDecoded[2].clusters == 5);
				Check(L"  run[3] lcn=480 (negative offset)", vecDecoded[3].lcn == 480);
				int64_t ullLcn = 0;
				bool bSparse = false;
				const bool bMapped = ntfs::MapVcnToLcn(vecDecoded, 6, &ullLcn, &bSparse);
				Check(L"  MapVcn(6) hits a sparse hole", !bMapped && bSparse);
				const bool bMapped2 = ntfs::MapVcnToLcn(vecDecoded, 11, &ullLcn, &bSparse);
				Check(L"  MapVcn(11) → lcn 481", bMapped2 && ullLcn == 481);
			}
		}
	}

	{
		RecordBuilder tagBuilder(1024, 512, ntfs::kRecordFlagInUse | ntfs::kRecordFlagDirectory, 7);

		ntfs::StandardInformation tagSi{};
		tagSi.creation = 0x01D7000000000000ull;
		tagSi.modification = 0x01D7000000100000ull;
		tagSi.mft_change = 0x01D7000000200000ull;
		tagSi.last_access = 0x01D7000000300000ull;
		tagSi.dos_flags = FILE_ATTRIBUTE_DIRECTORY;
		tagBuilder.AddResident(ntfs::kAttrStandardInformation, &tagSi, sizeof(tagSi));

		{
			const wchar_t* lpcwszName = L"\u81EA\u68C0\u76EE\u5F55";
			const size_t nNameChars = wcslen(lpcwszName);
			const size_t nValueLen = 0x42 + nNameChars * 2;
			vector<uint8_t> vecBuf(nValueLen, 0);
			ntfs::FileNameAttr tagFn{};
			tagFn.parent_frn = 5;
			tagFn.creation = tagSi.creation;
			tagFn.modification = tagSi.modification;
			tagFn.mft_change = tagSi.mft_change;
			tagFn.last_access = tagSi.last_access;
			tagFn.allocated_size = 0;
			tagFn.real_size = 0;
			tagFn.flags = FILE_ATTRIBUTE_DIRECTORY;
			tagFn.name_length = static_cast<uint8_t>(nNameChars);
			tagFn.name_space = 1;
			std::memcpy(vecBuf.data(), &tagFn, sizeof(tagFn));
			std::memcpy(vecBuf.data() + 0x42, lpcwszName, nNameChars * 2);
			tagBuilder.AddResident(ntfs::kAttrFileName, vecBuf.data(), vecBuf.size());
		}

		{
			const uint8_t pRuns[] = {0x11, 0x10, 0x20, 0x00, 0x00};
			tagBuilder.AddNonResidentData(pRuns, sizeof(pRuns), 16 * 4096);
		}

		tagBuilder.AddAttributeList(ntfs::kAttrFileName, 42, 9);

		vector<uint8_t> vecRecord = tagBuilder.Finish();

		uint16_t ulTail = 0;
		std::memcpy(&ulTail, vecRecord.data() + 510, sizeof(ulTail));
		Check(L"synthetic record sector tail = USA[0]", ulTail == 0x0001, Fmt(L"0x%04X", ulTail));

		string strErr;
		const bool bFixed = ntfs::ApplyFixup(vecRecord.data(), vecRecord.size(), 512, &strErr);
		Check(L"USA fixup (1024B/512B, usa_count=3)", bFixed, Utf8ToWide(strErr));
		uint16_t ulReplaced = 0;
		std::memcpy(&ulReplaced, vecRecord.data() + 510, sizeof(ulReplaced));
		Check(L"  sector tail after fixup = USA[1]", ulReplaced == 0x00A1, Fmt(L"0x%04X", ulReplaced));

		ntfs::ParsedRecord tagParsed;
		const bool bOk =
			ntfs::ParseFileRecord(vecRecord.data(), vecRecord.size(), 100, &tagParsed, &strErr);
		Check(L"FILE record parsing", bOk, Utf8ToWide(strErr));
		if (bOk) {
			Check(L"  in_use / is_directory", tagParsed.in_use && tagParsed.is_directory);
			Check(L"  sequence=7", tagParsed.sequence == 7, Fmt(L"%u", tagParsed.sequence));
			Check(L"  attribute count >= 4", tagParsed.attr_count >= 4, Fmt(L"%u", tagParsed.attr_count));
			Check(L"  $STANDARD_INFORMATION", tagParsed.has_standard_information);
			Check(L"  creation time matches the written value", tagParsed.si.creation == tagSi.creation,
				  Fmt(L"0x%016llX", static_cast<unsigned long long>(tagParsed.si.creation)));
			Check(L"  $FILE_NAME count = 1", tagParsed.names.size() == 1,
				  Fmt(L"%zu", tagParsed.names.size()));
			if (!tagParsed.names.empty()) {
				Check(L"  file name = expected", tagParsed.names[0].name == L"\u81EA\u68C0\u76EE\u5F55",
					  tagParsed.names[0].name);
				Check(L"  parent_frn=5", tagParsed.names[0].parent_frn == 5);
				Check(L"  name_space=Win32", tagParsed.names[0].name_space == 1);
			}
			Check(L"  $DATA file_size = 65536", tagParsed.data_size == 65536,
				  Fmt(L"%llu", static_cast<unsigned long long>(tagParsed.data_size)));
			Check(L"  $ATTRIBUTE_LIST resolves to FRN 42", tagParsed.attr_list_name_frns.size() == 1
				&& tagParsed.attr_list_name_frns[0] == 42);
		}

		vector<uint8_t> vecBroken = tagBuilder.Finish();
		vecBroken[510] = 0x77;
		string strBrokenErr;
		const bool bRejected =
			!ntfs::ApplyFixup(vecBroken.data(), vecBroken.size(), 512, &strBrokenErr);
		Check(L"corrupt USA is rejected", bRejected, Utf8ToWide(strBrokenErr));
	}

	{

		RecordBuilder tagBuilder(65536, 512, ntfs::kRecordFlagInUse, 3);
		ntfs::StandardInformation tagSi{};
		tagSi.creation = 0x01D7000000000001ull;
		tagSi.modification = 0x01D7000000000002ull;
		tagBuilder.AddResident(ntfs::kAttrStandardInformation, &tagSi, sizeof(tagSi));
		vector<uint8_t> vecRecord = tagBuilder.Finish();
		string strErr;
		const bool bFixed = ntfs::ApplyFixup(vecRecord.data(), vecRecord.size(), 4096, &strErr);
		Check(L"USA fixup (64K record, fixed 512B sectors, usa_count=129)", bFixed, Utf8ToWide(strErr));
		ntfs::ParsedRecord tagParsed;
		const bool bOk =
			ntfs::ParseFileRecord(vecRecord.data(), vecRecord.size(), 200, &tagParsed, &strErr);
		Check(L"  64K record parsing", bOk, Utf8ToWide(strErr));
		if (bOk) {
			Check(L"  creation time = 0x01D7000000000001", tagParsed.si.creation == tagSi.creation);
		}

		RecordBuilder tagB4k(65536, 4096, ntfs::kRecordFlagInUse, 3);
		tagB4k.AddResident(ntfs::kAttrStandardInformation, &tagSi, sizeof(tagSi));
		vector<uint8_t> vecRec4k = tagB4k.Finish();
		string strErr4k;
		const bool bRejected4k =
			!ntfs::ApplyFixup(vecRec4k.data(), vecRec4k.size(), 4096, &strErr4k);
		Check(L"4Kn layout record is rejected under 512B semantics (bad US)", bRejected4k, Utf8ToWide(strErr4k));
	}

	{
		const wchar_t* lpcwszName = L"hello.txt";
		const size_t nNameChars = wcslen(lpcwszName);
		const size_t nRecordLen = (60 + nNameChars * 2 + 7) & ~7ull;
		vector<uint8_t> vecBuffer(8 + nRecordLen, 0);
		const int64_t ullNextUsn = 0x1F0000;
		std::memcpy(vecBuffer.data(), &ullNextUsn, sizeof(ullNextUsn));
		ntfs::UsnRecordV2 tagRec{};
		tagRec.record_length = static_cast<uint32_t>(nRecordLen);
		tagRec.major_version = 2;
		tagRec.frn = 0x0009000000001234ull;
		tagRec.parent_frn = 0x0005000000000005ull;
		tagRec.usn = 0x1EFFFF;
		tagRec.reason = 0x00000100u | 0x80000000u;
		tagRec.attributes = FILE_ATTRIBUTE_ARCHIVE;
		tagRec.name_length = static_cast<uint16_t>(nNameChars * 2);
		tagRec.name_offset = 60;
		std::memcpy(vecBuffer.data() + 8, &tagRec, sizeof(tagRec));
		std::memcpy(vecBuffer.data() + 8 + 60, lpcwszName, nNameChars * 2);

		vector<ntfs::UsnRecordView> vecViews;
		ntfs::UsnParseStats tagStats{};
		string strErr;
		const bool bOk = ntfs::ParseUsnBuffer(vecBuffer.data(), vecBuffer.size(), true, &vecViews,
											  &tagStats, &strErr);
		Check(L"USN buffer parsing", bOk, Utf8ToWide(strErr));
		Check(L"  1 record / next_usn=0x1F0000",
			  tagStats.records == 1 && tagStats.next_usn == ullNextUsn,
			  Fmt(L"records=%zu next=0x%llX", tagStats.records,
				  static_cast<unsigned long long>(tagStats.next_usn)));
		if (!vecViews.empty()) {
			Check(L"  filename = hello.txt", UsnNameOf(vecViews[0]) == L"hello.txt",
				  UsnNameOf(vecViews[0]));

			Check(L"  reason name contains CLOSE CREATE (concatenated format)",
				  ntfs::UsnReasonNames(vecViews[0].reason) == L"CLOSE CREATE ",
				  ntfs::UsnReasonNames(vecViews[0].reason));
			Check(L"  FRN = 0x0009000000001234", vecViews[0].frn == 0x0009000000001234ull);
		}

		vector<uint8_t> vecBad(8 + 64, 0);
		ntfs::UsnRecordV2 tagBadRec{};
		tagBadRec.record_length = 10;
		tagBadRec.major_version = 2;
		std::memcpy(vecBad.data() + 8, &tagBadRec, sizeof(tagBadRec));
		vector<ntfs::UsnRecordView> vecBadViews;
		ntfs::UsnParseStats tagBadStats{};
		string strBadErr;
		ntfs::ParseUsnBuffer(vecBad.data(), vecBad.size(), true, &vecBadViews, &tagBadStats,
							 &strBadErr);
		Check(L"malformed record_length detected", tagBadStats.malformed == 1 && !strBadErr.empty(),
			  Utf8ToWide(strBadErr));

		vector<uint8_t> vecBad2(8 + 64, 0);
		ntfs::UsnRecordV2 tagBad2Rec{};
		tagBad2Rec.record_length = 64;
		tagBad2Rec.major_version = 2;
		tagBad2Rec.name_length = 400;
		tagBad2Rec.name_offset = 60;
		std::memcpy(vecBad2.data() + 8, &tagBad2Rec, sizeof(tagBad2Rec));
		vector<ntfs::UsnRecordView> vecBad2Views;
		ntfs::UsnParseStats tagBad2Stats{};
		string strBad2Err;
		ntfs::ParseUsnBuffer(vecBad2.data(), vecBad2.size(), true, &vecBad2Views, &tagBad2Stats,
							 &strBad2Err);
		Check(L"out-of-range name detected", tagBad2Stats.malformed == 1 && !strBad2Err.empty(),
			  Utf8ToWide(strBad2Err));
	}
}

class DbWriter {
	public:
	void U8(uint8_t ulV) { m_vecBytes.push_back(ulV); }
	void U32(uint32_t ulV)
	{
		for (int i = 0; i < 4; ++i) {
			m_vecBytes.push_back(static_cast<uint8_t>(ulV >> (8 * i)));
		}
	}
	void U64(uint64_t ullV)
	{
		for (int i = 0; i < 8; ++i) {
			m_vecBytes.push_back(static_cast<uint8_t>(ullV >> (8 * i)));
		}
	}
	void Raw(const void* pP, size_t n)
	{
		const uint8_t* pB = static_cast<const uint8_t*>(pP);
		m_vecBytes.insert(m_vecBytes.end(), pB, pB + n);
	}
	void Zero(size_t n) { m_vecBytes.insert(m_vecBytes.end(), n, 0); }

	void VLen(uint32_t ulV)
	{
		if (ulV < 0xFF) {
			U8(static_cast<uint8_t>(ulV));
		} else {
			U8(0xFF);
			U32(ulV);
		}
	}
	void VStr(const char* pS)
	{
		const size_t n = std::strlen(pS);
		VLen(static_cast<uint32_t>(n));
		Raw(pS, n);
	}
	const vector<uint8_t>& GetBytes() const { return m_vecBytes; }

	bool WriteTo(const wstring& refPath) const
	{
		HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
									 FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE) {
			return false;
		}
		DWORD dwWritten = 0;
		const bool bOk =
			::WriteFile(hFile, m_vecBytes.data(), static_cast<DWORD>(m_vecBytes.size()), &dwWritten,
						nullptr) != FALSE
			&& dwWritten == m_vecBytes.size();
		::CloseHandle(hFile);
		return bOk;
	}

	private:
	vector<uint8_t> m_vecBytes;
};

bool ReadWholeSmallFile(const wstring& refPath, vector<uint8_t>* pOut)
{
	HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER tagSize{};
	bool bOk =
		::GetFileSizeEx(hFile, &tagSize) && tagSize.QuadPart > 0 && tagSize.QuadPart < (32ll << 20);
	if (bOk) {
		pOut->resize(static_cast<size_t>(tagSize.QuadPart));
		DWORD dwRead = 0;
		bOk = ::ReadFile(hFile, pOut->data(), static_cast<DWORD>(pOut->size()), &dwRead, nullptr) !=
				  FALSE
			&& dwRead == pOut->size();
	}
	::CloseHandle(hFile);
	return bOk;
}

vector<uint8_t> BuildSyntheticDb()
{
	DbWriter tagW;

	tagW.U32(0x62445345u);
	tagW.U32(0x01070014u);
	tagW.U32(0x00002505u);
	tagW.U32(2);
	tagW.U32(2);

	tagW.VLen(1);
	tagW.VLen(0);
	tagW.U8(0);
	tagW.VStr("\\\\?\\Volume{selftest-volume}");
	tagW.VStr("C:");
	tagW.VStr("");
	tagW.VStr("");
	tagW.U64(0x01D9000000000010ull);
	tagW.U64(0x12345678ull);
	tagW.U8(0);
	tagW.VLen(0);
	tagW.VLen(0);
	tagW.VLen(0);

	tagW.U32(2);
	tagW.U32(0);

	tagW.VLen(2);
	tagW.VLen(0);
	tagW.Raw("C:", 2);
	tagW.U64(0x01D9000000000002ull);
	tagW.U64(0x0005000000000005ull);
	tagW.VLen(5);
	tagW.VLen(2);
	tagW.Raw("Users", 5);
	tagW.U64(0x01D9000000000003ull);
	tagW.U64(0x0005000000000064ull);

	tagW.U32(1);
	tagW.VLen(5);
	tagW.VLen(0);
	tagW.Raw("a.txt", 5);
	tagW.U64(1234);
	tagW.U64(0x01D9000000000004ull);
	tagW.U32(0);
	tagW.VLen(9);
	tagW.VLen(5);
	tagW.Raw("readme.md", 9);
	tagW.U64(5678);
	tagW.U64(0x01D9000000000005ull);

	tagW.U32(2);
	tagW.U32(0);
	tagW.U32(1);
	tagW.U32(0);
	tagW.Zero(2 * 2 * 4);
	tagW.Zero(3 * 2 * 4);
	return tagW.GetBytes();
}

void SectionDb()
{
	Emit(L"[8] ESDb database read (Everything 1.4 format: synthetic database + optional real database)");

	wchar_t wszAryTempDir[MAX_PATH + 1] = {};
	const DWORD dwTempLen = ::GetTempPathW(MAX_PATH, wszAryTempDir);
	wstring wstrBase =
		(dwTempLen > 0 && dwTempLen < MAX_PATH) ? wstring(wszAryTempDir) : wstring(L".\\");
	if (!wstrBase.empty() && wstrBase.back() != L'\\') {
		wstrBase += L'\\';
	}
	wstrBase += L"ev_selftest_db_format_" + Fmt(L"%u", ::GetCurrentProcessId());
	const wstring wstrSyntheticPath = wstrBase + L".db";
	::DeleteFileW(wstrSyntheticPath.c_str());

	const vector<uint8_t> vecSynthetic = BuildSyntheticDb();
	bool bWrote = false;
	{
		HANDLE hFile = ::CreateFileW(wstrSyntheticPath.c_str(), GENERIC_WRITE, 0, nullptr,
									 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile != INVALID_HANDLE_VALUE) {
			DWORD dwWritten = 0;
			bWrote =
				::WriteFile(hFile, vecSynthetic.data(), static_cast<DWORD>(vecSynthetic.size()),
							&dwWritten, nullptr) != FALSE
				&& dwWritten == vecSynthetic.size();
			::CloseHandle(hFile);
		}
	}
	Check(L"synthetic ESDb written to a temporary file", bWrote && vecSynthetic.size() > 0,
		  Fmt(L"%zu B → %ls", vecSynthetic.size(), wstrSyntheticPath.c_str()));

	if (bWrote) {
		db::DbHeaderInfo tagHeader{};
		const bool bReadable = db::ReadDbHeaderInfo(wstrSyntheticPath, &tagHeader);
		Check(L"ReadDbHeaderInfo finds the 'ESDb' magic", bReadable);
		if (bReadable) {
			Check(L"  version = 0x01070014", tagHeader.version == db::kEsdbVersion,
				  Fmt(L"0x%08X", tagHeader.version));
			Check(L"  structure_flags = 0x00002505", tagHeader.structure_flags == 0x00002505u,
				  Fmt(L"0x%08X", tagHeader.structure_flags));
			Check(L"  folder_count = 2 / file_count = 2",
				  tagHeader.folder_count == 2 && tagHeader.file_count == 2,
				  Fmt(L"%u / %u", tagHeader.folder_count, tagHeader.file_count));
		}

		Index tagIndex;
		DbSaveInfo tagInfo;
		string strErr;
		const bool bLoaded = db::Load(&tagIndex, wstrSyntheticPath, &tagInfo, &strErr);
		Check(L"db::Load takes the ESDb path and loads successfully", bLoaded, Utf8ToWide(strErr));
		if (bLoaded) {
			Check(L"  entry count = 4 (synthetic root + Users + a.txt + readme.md)", tagIndex.Count() == 4,
				  Fmt(L"%zu", tagIndex.Count()));
			Check(L"  volume count = 1", tagIndex.VolumeCount() == 1, Fmt(L"%zu", tagIndex.VolumeCount()));
			const Volume* pV = tagIndex.GetVolume(0);

			const bool bVolumeOk = pV
				&& pV->root_path[0]
				&& wstring(pV->root_path) == L"C:\\"
				&& wstring(pV->mount_path) == L"\\\\?\\Volume{selftest-volume}\\"
				&& pV->serial == 0u
				&& pV->journal_id == 0x01D9000000000010ull
				&& pV->next_usn == 0x12345678ull
				&& pV->ntfs
				&& pV->mounted;
			Check(L"  volume root_path='C:\\' mount_path=GUID volume path q1=journal id q2=next_usn",
				  bVolumeOk, pV ? wstring(pV->mount_path) : L"");

			FileEntry tagE{};
			const bool bRootFound = tagIndex.FindByFrn(0, db::kEsdbRootFrn, &tagE);
			const bool bRootOk = bRootFound
				&& tagE.name
				&& tagE.path
				&& wstring(tagE.name) == L"."
				&& wstring(tagE.path) == L"C:\\"
				&& (tagE.flags & kEntryVolumeRoot) != 0
				&& (tagE.flags & kEntryDirectory) != 0;
			Check(L"  FindByFrn(5) = synthetic volume root: name='.' path='C:\\' kEntryVolumeRoot", bRootOk,
				  (bRootFound && tagE.path) ? wstring(tagE.path) : L"NOT FOUND");

			const uint64_t ullUsersFrn = 0x0005000000000064ull;
			const bool bUsersFound = tagIndex.FindByFrn(0, ullUsersFrn, &tagE);
			const bool bUsersOk =
				bUsersFound
				&& tagE.name
				&& tagE.path
				&& wstring(tagE.name) == L"Users"
				&& wstring(tagE.path) == L"C:\\Users"
				&& tagE.date_modified == 0x01D9000000000003ull
				&& (tagE.flags & kEntryDirectory) != 0
				&& (tagE.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			Check(L"  folder 'Users': real FRN, date_modified, directory bit, path = C:\\Users", bUsersOk,
				  (bUsersFound && tagE.path) ? wstring(tagE.path) : L"NOT FOUND");

			const bool bAFound = tagIndex.FindByFrn(0, db::kEsdbFileFrnBase + 0, &tagE);
			const bool bAOk = bAFound
				&& tagE.name
				&& tagE.path
				&& wstring(tagE.name) == L"a.txt"
				&& wstring(tagE.path) == L"C:\\Users\\a.txt"
				&& tagE.size == 1234
				&& tagE.date_modified == 0x01D9000000000004ull
				&& (tagE.flags & kEntryDirectory) == 0
				&& tagE.attributes == 0xFFFFFFFFu;
			Check(L"  file 'a.txt': synthetic FRN base+0, size=1234, path = C:\\Users\\a.txt", bAOk,
				  (bAFound && tagE.path) ? wstring(tagE.path) : L"NOT FOUND");

			const bool bRFound = tagIndex.FindByFrn(0, db::kEsdbFileFrnBase + 1, &tagE);
			const bool bROk = bRFound
				&& tagE.name
				&& tagE.path
				&& wstring(tagE.name) == L"readme.md"
				&& wstring(tagE.path) == L"C:\\readme.md"
				&& tagE.size == 5678
				&& tagE.date_modified == 0x01D9000000000005ull;
			Check(L"  file 'readme.md': synthetic FRN base+1, size=5678, path = C:\\readme.md", bROk,
				  (bRFound && tagE.path) ? wstring(tagE.path) : L"NOT FOUND");

			const wstring wstrBakPath = wstrSyntheticPath + L".bak";
			const wstring wstrEvdbPath = wstrSyntheticPath + L".evdb";
			::DeleteFileW(wstrBakPath.c_str());
			::DeleteFileW(wstrEvdbPath.c_str());
			string strSaveErr;
			const bool bSaved = db::Save(tagIndex, wstrSyntheticPath, tagInfo, &strSaveErr);
			Check(L"db::Save to the ESDb path: returns true (writes ESDb format, no longer rewrites .evdb)",
				  bSaved && strSaveErr.find(".evdb") == string::npos, Utf8ToWide(strSaveErr));
			Check(L"  no .evdb sidecar file was created",
				  ::GetFileAttributesW(wstrEvdbPath.c_str()) == INVALID_FILE_ATTRIBUTES,
				  wstrEvdbPath);
			db::DbHeaderInfo tagOutHeader{};
			const bool bOutHeaderOk = db::ReadDbHeaderInfo(wstrSyntheticPath, &tagOutHeader);
			Check(L"  the overwritten file is ESDb (magic 'ESDb', version 0x01070014)",
				  bOutHeaderOk && tagOutHeader.version == db::kEsdbVersion, wstrSyntheticPath);
			Check(L"  header count = 2 folder + 2 file",
				  bOutHeaderOk && tagOutHeader.folder_count == 2 && tagOutHeader.file_count == 2,
				  bOutHeaderOk ? Fmt(L"%u / %u", tagOutHeader.folder_count, tagOutHeader.file_count)
							   : L"?");
			Check(L"  <path>.bak is not created (the saver has no sidecar files)",
				  ::GetFileAttributesW(wstrBakPath.c_str()) == INVALID_FILE_ATTRIBUTES,
				  wstrBakPath);
			{
				Index tagReloaded;
				string strLoadErr;
				const bool bReok = db::Load(&tagReloaded, wstrSyntheticPath, nullptr, &strLoadErr);
				Check(L"  the written database can be read back by db::Load (4 entries: root + Users + a.txt + readme.md)",
					  bReok && tagReloaded.Count() == 4,
					  bReok ? Fmt(L"%zu", tagReloaded.Count()) : Utf8ToWide(strLoadErr));
				FileEntry tagReUsers{};
				const bool bReUsersOk =
					tagReloaded.FindByFrn(0, 0x0005000000000064ull, &tagReUsers)
					&& tagReUsers.path
					&& wstring(tagReUsers.path) == L"C:\\Users";
				Check(L"  read-back path remains C:\\Users", bReUsersOk,
					  (tagReUsers.path) ? wstring(tagReUsers.path) : L"NOT FOUND");
			}

			const wstring wstrPlainPath = wstrBase + L"_plain.db";
			::DeleteFileW(wstrPlainPath.c_str());
			string strPlainErr;
			const bool bPlainSaved = db::Save(tagIndex, wstrPlainPath, tagInfo, &strPlainErr);
			db::DbHeaderInfo tagPlainHeader{};
			Check(L"  first build (target missing) writes ESDb",
				  bPlainSaved
				&& strPlainErr.empty()
				&& db::ReadDbHeaderInfo(wstrPlainPath, &tagPlainHeader),
				  Utf8ToWide(strPlainErr));
			::DeleteFileW(wstrPlainPath.c_str());
			::DeleteFileW(wstrBakPath.c_str());
		}

		{
			const wstring wstrBrokenPath = wstrBase + L"_broken.db";
			vector<uint8_t> vecBroken = vecSynthetic;
			vecBroken.resize(vecBroken.size() - 4);
			bool bBrokenWrote = false;
			{
				HANDLE hFile = ::CreateFileW(wstrBrokenPath.c_str(), GENERIC_WRITE, 0, nullptr,
											 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (hFile != INVALID_HANDLE_VALUE) {
					DWORD dwWritten = 0;
					bBrokenWrote =
						::WriteFile(hFile, vecBroken.data(), static_cast<DWORD>(vecBroken.size()),
									&dwWritten, nullptr) != FALSE
						&& dwWritten == vecBroken.size();
					::CloseHandle(hFile);
				}
			}
			Index tagBrokenIndex;
			string strBrokenErr;
			const bool bBrokenLoaded =
				db::Load(&tagBrokenIndex, wstrBrokenPath, nullptr, &strBrokenErr);
			const string strCorruptPrefix = "Everything database is corrupt.";
			Check(L"truncated database is rejected with kCorruptText",
				  bBrokenWrote
				&& !bBrokenLoaded
				&& strBrokenErr.compare(0, strCorruptPrefix.size(), strCorruptPrefix) == 0,
				  Utf8ToWide(strBrokenErr));
			::DeleteFileW(wstrBrokenPath.c_str());
		}
	}
	::DeleteFileW(wstrSyntheticPath.c_str());

	{
		Index tagMv;
		Volume tagV0{};
		Volume tagV1{};
		tagV0.mounted = true;
		tagV0.indexable = true;
		tagV0.ntfs = true;
		wcscpy_s(tagV0.mount_path, L"\\\\?\\Volume{selftest-mv0}\\");
		wcscpy_s(tagV0.root_path, L"C:\\");
		tagV0.journal_id = 0x1111222233334444ull;
		tagV0.next_usn = 0x5555;
		tagV1.mounted = true;
		tagV1.indexable = true;
		tagV1.ntfs = true;
		wcscpy_s(tagV1.mount_path, L"\\\\?\\Volume{selftest-mv1}\\");
		wcscpy_s(tagV1.root_path, L"D:\\");
		tagV1.journal_id = 0x6666777788889999ull;
		tagV1.next_usn = 0xAAAA;
		const uint32_t ulMvV0 = tagMv.AddVolume(tagV0);
		const uint32_t ulMvV1 = tagMv.AddVolume(tagV1);
		Check(L"multi-volume: AddVolume returns 0/1", ulMvV0 == 0 && ulMvV1 == 1,
			  Fmt(L"%u/%u", ulMvV0, ulMvV1));
		EntryUpdate tagMvDir;
		tagMvDir.frn = 0x1000000000000001ull;
		tagMvDir.parent_frn = db::kEsdbRootFrn;
		tagMvDir.name = L"shared";
		tagMvDir.attributes = FILE_ATTRIBUTE_DIRECTORY;
		tagMvDir.flags = kEntryDirectory;
		tagMvDir.replace_size = true;
		tagMvDir.replace_timestamps = true;
		EntryUpdate tagMvDir1 = tagMvDir;
		tagMvDir1.frn = 0x2000000000000001ull;
		EntryUpdate tagMvFile;
		tagMvFile.frn = db::kEsdbFileFrnBase + 1;
		tagMvFile.parent_frn = 0x1000000000000001ull;
		tagMvFile.name = L"a.txt";
		tagMvFile.size = 11;
		tagMvFile.date_modified = 0x01D9000000000011ull;
		tagMvFile.replace_size = true;
		tagMvFile.replace_timestamps = true;
		EntryUpdate tagMvFile1 = tagMvFile;
		tagMvFile1.frn = db::kEsdbFileFrnBase + 2;
		tagMvFile1.parent_frn = 0x2000000000000001ull;
		tagMvFile1.name = L"b.txt";
		tagMvFile1.size = 22;
		const bool bMvAdd = tagMv.Upsert(0, tagMvDir)
			&& tagMv.Upsert(1, tagMvDir1)
			&& tagMv.Upsert(0, tagMvFile)
			&& tagMv.Upsert(1, tagMvFile1);
		Check(L"multi-volume: write 2 dirs + 2 files (one per volume)", bMvAdd && tagMv.Count() == 6,
			  Fmt(L"%llu", static_cast<unsigned long long>(tagMv.Count())));
		const wstring wstrMvPath = wstrBase + L"_mv2.db";
		::DeleteFileW(wstrMvPath.c_str());
		DbSaveInfo tagMvSaveInfo;
		string strMvSaveErr;
		const bool bMvSaved = db::Save(tagMv, wstrMvPath, tagMvSaveInfo, &strMvSaveErr);
		Check(L"multi-volume: db::Save writes ESDb successfully with no EVDB fallback",
			  bMvSaved
			&& strMvSaveErr.find(".evdb") == string::npos
			&& ::GetFileAttributesW((wstrMvPath + L".evdb").c_str()) == INVALID_FILE_ATTRIBUTES,
			  Utf8ToWide(strMvSaveErr));
		Index tagMvBack;
		DbSaveInfo tagMvBackInfo;
		string strMvLoadErr;
		const bool bMvLoaded = db::Load(&tagMvBack, wstrMvPath, &tagMvBackInfo, &strMvLoadErr);
		Check(L"multi-volume: db::Load read-back succeeded", bMvLoaded, Utf8ToWide(strMvLoadErr));
		Check(L"multi-volume: read-back volume count = 2", tagMvBack.VolumeCount() == 2,
			  Fmt(L"%u", tagMvBack.VolumeCount()));
		Check(L"multi-volume: read-back entry count = 6 (2 synthetic roots + 2 dirs + 2 files)", tagMvBack.Count() == 6,
			  Fmt(L"%llu", static_cast<unsigned long long>(tagMvBack.Count())));
		const Volume* pMv0 = tagMvBack.GetVolume(0);
		const Volume* pMv1 = tagMvBack.GetVolume(1);
		Check(L"multi-volume: volume 0 root_path = C:\\", pMv0 && wstring(pMv0->root_path) == L"C:\\");
		Check(L"multi-volume: volume 1 root_path = D:\\", pMv1 && wstring(pMv1->root_path) == L"D:\\");

		{
			vector<uint8_t> vecMv;
			bool bEncOk = false;
			if (ReadWholeSmallFile(wstrMvPath, &vecMv) && vecMv.size() > 0x40) {
				const uint32_t nMvFolders = static_cast<uint32_t>(vecMv[12]) |
											(static_cast<uint32_t>(vecMv[13]) << 8) |
											(static_cast<uint32_t>(vecMv[14]) << 16) |
											(static_cast<uint32_t>(vecMv[15]) << 24);
				uint64_t qPos = 20;
				auto rd_varint = [&]() -> uint64_t {
					uint64_t ullV = 0;
					int nShift = 0;
					while (qPos < vecMv.size()) {
						const uint8_t c = vecMv[static_cast<size_t>(qPos++)];
						ullV |= static_cast<uint64_t>(c & 0x7F) << nShift;
						if ((c & 0x80) == 0) {
							break;
						}
						nShift += 7;
					}
					return ullV;
				};
				const uint32_t nMvIdx = static_cast<uint32_t>(rd_varint());
				for (uint32_t i = 0; i < nMvIdx && qPos < vecMv.size(); ++i) {
					const uint32_t nType = static_cast<uint32_t>(rd_varint());
					++qPos;
					if (nType == 0 || nType == 3) {
						for (int s = 0; s < 4; ++s) {
							qPos += rd_varint();
						}
						qPos += 16;
					} else {
						qPos += rd_varint();
						qPos += 8;
					}
				}
				++qPos;
				for (int l = 0; l < 3; ++l) {
					const uint32_t nList = static_cast<uint32_t>(rd_varint());
					for (uint32_t k = 0; k < nList; ++k) {
						++qPos;
						qPos += rd_varint();
					}
				}
				if (qPos + 4ull * nMvFolders <= vecMv.size()) {
					bool bSeen0 = false;
					bool bSeen1 = false;
					uint32_t nRoots = 0;
					for (uint32_t i = 0; i < nMvFolders; ++i) {
						uint32_t nParent = 0;
						std::memcpy(&nParent, vecMv.data() + qPos + 4ull * i, 4);
						if (nParent >= nMvFolders) {
							++nRoots;
							if (nParent == nMvFolders) {
								bSeen0 = true;
							}
							if (nParent == nMvFolders + 1) {
								bSeen1 = true;
							}
						}
					}
					bEncOk = (nRoots == 2 && bSeen0 && bSeen1);
				}
			}
			Check(L"multi-volume: root folder parent index code = NF+0 / NF+1 (byte level)", bEncOk);
		}
		wchar_t wszMvOut[32768] = {};
		if (::GetEnvironmentVariableW(L"EV_MV_DB_OUT", wszMvOut,
									  static_cast<DWORD>(std::size(wszMvOut))) > 0)
		{
			::CopyFileW(wstrMvPath.c_str(), wszMvOut, FALSE);
		}
		::DeleteFileW(wstrMvPath.c_str());
	}

	{
		wchar_t wszMvEnv[32768] = {};
		const DWORD dwMvLen = ::GetEnvironmentVariableW(
			L"EV_ESDB_MV", wszMvEnv, static_cast<DWORD>(sizeof(wszMvEnv) / sizeof(wszMvEnv[0])));
		if (dwMvLen == 0 || dwMvLen >= sizeof(wszMvEnv) / sizeof(wszMvEnv[0])) {
			Emit(L"    [SKIP] EV_ESDB_MV is not set: skipping multi-volume real database load"
				 L" (when set, assert 2 volumes + all entries + both-volume path ownership)");
		} else {
			const wstring wstrMvReal = wszMvEnv;
			Emit(Fmt(L"    Multi-volume real database: %ls", wstrMvReal.c_str()));
			db::DbHeaderInfo tagMvHdr{};
			const bool bMvHdrOk = db::ReadDbHeaderInfo(wstrMvReal, &tagMvHdr);
			Check(L"  multi-volume database header is readable ('ESDb')", bMvHdrOk);
			Index tagMvReal;
			DbSaveInfo tagMvRealInfo;
			string strMvRealErr;
			const ULONGLONG ullMvT0 = ::GetTickCount64();
			const bool bMvRealLoaded =
				db::Load(&tagMvReal, wstrMvReal, &tagMvRealInfo, &strMvRealErr);
			const ULONGLONG ullMvMs = ::GetTickCount64() - ullMvT0;
			Emit(Fmt(L"    Multi-volume load time = %llu ms", static_cast<unsigned long long>(ullMvMs)));
			Check(L"  multi-volume real database db::Load succeeded (type 0/3 multi-index)", bMvRealLoaded,
				  Utf8ToWide(strMvRealErr));
			if (bMvRealLoaded && bMvHdrOk) {
				Check(L"  volume count = 2 (C: / E:)", tagMvReal.VolumeCount() == 2,
					  Fmt(L"%zu", tagMvReal.VolumeCount()));
				Check(L"  total entries = folder_count + file_count",
					  tagMvReal.Count() ==
						  static_cast<size_t>(tagMvHdr.folder_count) + tagMvHdr.file_count,
					  Fmt(L"%zu vs %u", tagMvReal.Count(),
						  tagMvHdr.folder_count + tagMvHdr.file_count));
				const Volume* pMv0 = tagMvReal.GetVolume(0);
				const Volume* pMv1 = tagMvReal.GetVolume(1);
				Check(L"  volume 0 root_path = C:\\", pMv0 && wstring(pMv0->root_path) == L"C:\\");
				Check(L"  volume 1 root_path = E:\\", pMv1 && wstring(pMv1->root_path) == L"E:\\");
				Check(L"  info.volumes = 2 and journal_id is preserved",
					  tagMvRealInfo.volumes.size() == 2
					&& tagMvRealInfo.volumes[0].journal_id == (pMv0 ? pMv0->journal_id : 0)
					&& tagMvRealInfo.volumes[1].journal_id == (pMv1 ? pMv1->journal_id : 0));
				uint64_t ullC = 0;
				uint64_t ullE = 0;
				tagMvReal.ForEach([&](const FileEntry& refFe) -> bool {
					if (refFe.path == nullptr) {
						return true;
					}
					const wstring wPath(refFe.path);
					if (wPath.rfind(L"C:\\", 0) == 0) {
						++ullC;
					} else if (wPath.rfind(L"E:\\", 0) == 0) {
						++ullE;
					}
					return true;
				});
				Emit(Fmt(L"    C: entries %llu / E: entries %llu", static_cast<unsigned long long>(ullC),
						 static_cast<unsigned long long>(ullE)));
				Check(L"  both volumes have entries (C: > 1000 and E: >= 1)", ullC > 1000 && ullE >= 1);
			}
		}
	}

	wchar_t wszAryEnvPath[32768] = {};
	const DWORD dwEnvLen = ::GetEnvironmentVariableW(
		L"EV_ESDB", wszAryEnvPath,
		static_cast<DWORD>(sizeof(wszAryEnvPath) / sizeof(wszAryEnvPath[0])));
	if (dwEnvLen == 0 || dwEnvLen >= sizeof(wszAryEnvPath) / sizeof(wszAryEnvPath[0])) {
		Emit(L"    [SKIP] EV_ESDB is not set: skipping real database load"
			 L" (when set, assert 233,908 folders + 1,111,328 files = 1,345,236 entries)");
		return;
	}
	const wstring wstrRealPath = wszAryEnvPath;
	Emit(Fmt(L"    Real database: %ls", wstrRealPath.c_str()));
	{
		db::DbHeaderInfo tagRh{};
		const bool bRread = db::ReadDbHeaderInfo(wstrRealPath, &tagRh);
		Check(L"  real database header is readable ('ESDb')", bRread);
		if (bRread) {
			Check(L"  version = 0x01070014", tagRh.version == db::kEsdbVersion,
				  Fmt(L"0x%08X", tagRh.version));
			Check(L"  structure_flags = 0x00002505", tagRh.structure_flags == 0x00002505u,
				  Fmt(L"0x%08X", tagRh.structure_flags));
			Check(L"  folder_count = 233,908", tagRh.folder_count == 233908u,
				  Fmt(L"%u", tagRh.folder_count));
			Check(L"  file_count = 1,111,328", tagRh.file_count == 1111328u,
				  Fmt(L"%u", tagRh.file_count));
		}
	}
	{
		Index tagRealIndex;
		DbSaveInfo tagRealInfo;
		string strRealErr;
		const ULONGLONG ullT0 = ::GetTickCount64();
		const bool bRealLoaded = db::Load(&tagRealIndex, wstrRealPath, &tagRealInfo, &strRealErr);
		const ULONGLONG ullElapsedMs = ::GetTickCount64() - ullT0;
		Emit(Fmt(L"    Load time = %llu ms", static_cast<unsigned long long>(ullElapsedMs)));
		Check(L"  real database db::Load succeeded", bRealLoaded, Utf8ToWide(strRealErr));
		if (bRealLoaded) {
			Check(L"  total entries = 233,908 + 1,111,328 = 1,345,236", tagRealIndex.Count() == 1345236u,
				  Fmt(L"%zu", tagRealIndex.Count()));
			Check(L"  volume count = 1", tagRealIndex.VolumeCount() == 1,
				  Fmt(L"%zu", tagRealIndex.VolumeCount()));
			const Volume* pRv = tagRealIndex.GetVolume(0);
			const bool bRvOk = pRv
				&& pRv->root_path[0]
				&& wstring(pRv->root_path) == L"C:\\"
				&& wstring(pRv->mount_path) ==
								   L"\\\\?\\Volume{f1419cd6-bce1-4551-be3d-611b2e52f2e5}\\"
				&& pRv->serial == 0u
				&& pRv->journal_id == 0x01DD24479DA3CC64ull
				&& pRv->next_usn == 0xDF5BDCC8ull
				&& pRv->ntfs
				&& pRv->mounted;
			Check(L"  volume root_path='C:\\' GUID volume path q1=journal id q2=NextUsn", bRvOk,
				  pRv ? wstring(pRv->mount_path) : L"");
			uint64_t ullDirs = 0;
			uint64_t ullFiles = 0;
			tagRealIndex.ForEach([&](const FileEntry& refFe) -> bool {
				if ((refFe.flags & kEntryDirectory) != 0) {
					++ullDirs;
				} else {
					++ullFiles;
				}
				return true;
			});
			Check(L"  directory count = 233,908", ullDirs == 233908u,
				  Fmt(L"%llu", static_cast<unsigned long long>(ullDirs)));
			Check(L"  file count = 1,111,328", ullFiles == 1111328u,
				  Fmt(L"%llu", static_cast<unsigned long long>(ullFiles)));

			wchar_t profile[MAX_PATH] = {};
			const DWORD dwProfileLen =
				::GetEnvironmentVariableW(L"USERPROFILE", profile,
										  static_cast<DWORD>(std::size(profile)));
			const std::wstring user_profile =
				dwProfileLen > 0 ? std::wstring(profile) : std::wstring(L"C:\\Users\\User");
			const std::wstring storybook_path =
				user_profile + L"\\Downloads\\MyOpenCode\\opencode-2\\packages\\session-ui"
							   L"\\src\\storybook";
			const std::wstring python_pyc_path =
				user_profile + L"\\AppData\\Local\\Programs\\Python\\Python314\\Lib"
							   L"\\site-packages\\setuptools\\_distutils\\__pycache__"
							   L"\\__init__.cpython-314.pyc";
			struct PathCase {
				const char* m_pKind;
				uint32_t m_ulIndex;
				uint64_t m_ullFrn;
				const wchar_t* m_pName;
				const wchar_t* m_pPath;
				uint64_t m_ullSize;
			};
			const PathCase pCases[] = {

				{"folder", 61934, 0x0001000000094CE8ull, L"c9y", L"C:\\vcpkg\\ports\\c9y", 0},
				{"folder", 200000, 0x00020000000E6D25ull, L"storybook", storybook_path.c_str(), 0},
				{"folder", 100000, 0x000100000007374Bull, L"f",
				 L"C:\\Windows\\servicing\\LCU\\Package_for_RollupFix~31bf3856ad364e35~amd64~~19041.6466.1.0\\amd64_microsoft-windows-s..edia-base.resources_31bf3856ad364e35_10.0.19041.3636_sl-si_3a3351f826f3a512\\f",
				 0},
				{"file", 0, 0x0000000100000000ull, L"#undefined-tobigint.js#",
				 L"C:\\Qt-src\\6.10.3\\Src\\qtdeclarative\\tests\\auto\\qml\\ecmascripttests\\test262\\test\\built-ins\\TypedArrays\\ctors-bigint\\object-arg\\#undefined-tobigint.js#",
				 1592},
				{"file", 50000, 0x000000010000C350ull, L"__init__.cpython-314.pyc",
				 python_pyc_path.c_str(), 545},
				{"file", 1000000, 0x00000001000F4240ull, L"tst_cursor.cpp",
				 L"C:\\Qt-src\\6.10.3\\Src\\qtbase\\tests\\auto\\wayland\\cursor\\tst_cursor.cpp",
				 6004},
				{"file", 1111327, 0x000000010010F51Full, L"\u9AD8\u94C1\u5750\u8F66\u5934.gtl.png",
				 L"C:\\ProgramData\\Tencent\\QQPinyin\\FaceImage\\image\\\u9AD8\u94C1\u5750\u8F66\u5934.gtl.png", 315},
			};
			for (const PathCase& refPc : pCases) {
				FileEntry tagFe{};
				const bool bFound = tagRealIndex.FindByFrn(0, refPc.m_ullFrn, &tagFe);
				const bool bOk =
					bFound
					&& tagFe.name
					&& tagFe.path
					&& wstring(tagFe.name) == refPc.m_pName
					&& wstring(tagFe.path) == refPc.m_pPath
					&& tagFe.size == refPc.m_ullSize;
				Check(Fmt(L"  path check [%hs %u] %ls", refPc.m_pKind, refPc.m_ulIndex, refPc.m_pPath)
						  .c_str(),
					  bOk,
					  bFound ? ((tagFe.name ? wstring(tagFe.name) : L"") + L" → " +
								(tagFe.path ? wstring(tagFe.path) : L""))
							 : wstring(L"NOT FOUND"));
			}
			FileEntry tagRootE{};
			const bool bRealRootFound = tagRealIndex.FindByFrn(0, db::kEsdbRootFrn, &tagRootE);
			Check(L"  real database volume root = C:\\ (the root folder is covered by the synthetic root; no fake C:\\C: path)",
				  bRealRootFound && tagRootE.path && wstring(tagRootE.path) == L"C:\\",
				  (bRealRootFound && tagRootE.path) ? wstring(tagRootE.path) : L"NOT FOUND");
		}
	}

	{
		wchar_t wszAryBz2[32768] = {};
		const DWORD dwBz2Len =
			::GetEnvironmentVariableW(L"EV_ESDB_BZ2", wszAryBz2,
									  static_cast<DWORD>(sizeof(wszAryBz2) / sizeof(wszAryBz2[0])));
		if (dwBz2Len == 0 || dwBz2Len >= sizeof(wszAryBz2) / sizeof(wszAryBz2[0])) {
			Emit(L"    [SKIP] EV_ESDB_BZ2 is not set: skipping bzip2-compressed database load"
				 L" (when set, assert that the decompressed load has the same entries/paths as the uncompressed database)");
		} else {
			const wstring wstrBz2Path = wszAryBz2;
			Emit(Fmt(L"    Compressed database: %ls", wstrBz2Path.c_str()));
			Index tagBzIndex;
			string strBzErr;
			const ULONGLONG ullBzT0 = ::GetTickCount64();
			const bool bBzLoaded = db::Load(&tagBzIndex, wstrBz2Path, nullptr, &strBzErr);
			const ULONGLONG ullBzMs = ::GetTickCount64() - ullBzT0;
			Emit(Fmt(L"    Decompress + load time = %llu ms", static_cast<unsigned long long>(ullBzMs)));
			Check(L"  bzip2-compressed database db::Load succeeded (built-in bzip2 decode + ESDb parse)", bBzLoaded,
				  Utf8ToWide(strBzErr));
			if (bBzLoaded) {
				Check(L"  total entries after decompression = 233,908 + 1,111,328 = 1,345,236",
					  tagBzIndex.Count() == 1345236u, Fmt(L"%zu", tagBzIndex.Count()));
				FileEntry tagBzFe{};
				const bool bBzFound = tagBzIndex.FindByFrn(0, 0x0001000000094CE8ull, &tagBzFe);
				Check(L"  spot check after decompression: folder c9y path = C:\\vcpkg\\ports\\c9y",
					  bBzFound && tagBzFe.path && wstring(tagBzFe.path) == L"C:\\vcpkg\\ports\\c9y",
					  (bBzFound && tagBzFe.path) ? wstring(tagBzFe.path) : L"NOT FOUND");
			}
		}
	}

	{
		wchar_t wszTmpDir[MAX_PATH + 1] = {};
		::GetTempPathW(MAX_PATH, wszTmpDir);
		const wstring wstrRefsDbPath = wstring(wszTmpDir) + L"ev_selftest_refs_" +
									   std::to_wstring(::GetCurrentProcessId()) + L".db";
		::DeleteFileW(wstrRefsDbPath.c_str());
		Index tagRefsIndex;
		Volume tagRefsVol{};
		std::memset(&tagRefsVol, 0, sizeof(tagRefsVol));
		CopyTo(tagRefsVol.mount_path,
			   sizeof(tagRefsVol.mount_path) / sizeof(tagRefsVol.mount_path[0]),
			   L"\\\\?\\Volume{selftest-refs}\\");
		CopyTo(tagRefsVol.root_path, sizeof(tagRefsVol.root_path) / sizeof(tagRefsVol.root_path[0]),
			   L"R:\\");
		tagRefsVol.refs = true;
		tagRefsVol.ntfs = false;
		tagRefsVol.mounted = true;
		tagRefsVol.indexable = true;
		tagRefsVol.kind = VolumeKind::kFixed;
		tagRefsVol.drive_type = DRIVE_FIXED;
		tagRefsVol.journal_id = 0x01DD00000000ABCDull;
		tagRefsVol.next_usn = 0x12345678ull;
		const uint32_t ulRefsVid = tagRefsIndex.AddVolume(tagRefsVol);
		{
			EntryUpdate tagRefsE;
			tagRefsE.frn = 0x0005000000000064ull;
			tagRefsE.parent_frn = 5;
			tagRefsE.name = L"refsdir";
			tagRefsE.attributes = FILE_ATTRIBUTE_DIRECTORY;
			tagRefsE.flags = kEntryDirectory;
			tagRefsIndex.Upsert(ulRefsVid, tagRefsE);
		}
		DbSaveInfo tagRefsInfo;
		string strRefsSaveErr;
		const bool bRefsSaved =
			db::Save(tagRefsIndex, wstrRefsDbPath, tagRefsInfo, &strRefsSaveErr);
		Check(L"  ReFS volume Index -> db::Save succeeded", bRefsSaved, Utf8ToWide(strRefsSaveErr));
		if (bRefsSaved) {

			uint8_t aHdr[2] = {0};
			HANDLE hRefs = ::CreateFileW(wstrRefsDbPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
										 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hRefs != INVALID_HANDLE_VALUE) {
				LARGE_INTEGER liPos;
				liPos.QuadPart = 0x14;
				DWORD dwRead = 0;
				::SetFilePointerEx(hRefs, liPos, nullptr, FILE_BEGIN);
				::ReadFile(hRefs, aHdr, 2, &dwRead, nullptr);
				::CloseHandle(hRefs);
			}
			Check(L"  raw volume table bytes: index_count=1, type=3 (local ReFS)",
				  aHdr[0] == 1 && aHdr[1] == 3,
				  Fmt(L"%u/%u", static_cast<unsigned>(aHdr[0]), static_cast<unsigned>(aHdr[1])));
			Index tagRefsReload;
			string strRefsLoadErr;
			const bool bRefsLoaded =
				db::Load(&tagRefsReload, wstrRefsDbPath, nullptr, &strRefsLoadErr);
			Check(L"  ReFS database can be read back (Volume.refs=true / ntfs=false)", bRefsLoaded,
				  Utf8ToWide(strRefsLoadErr));
			if (bRefsLoaded) {
				const Volume* pRefsVol = tagRefsReload.GetVolume(0);
				Check(L"  read-back volume flags: refs=true, ntfs=false, root=R:\\, journal_id preserved",
					  pRefsVol
					&& pRefsVol->refs
					&& !pRefsVol->ntfs
					&& pRefsVol->root_path[0]
					&& wstring(pRefsVol->root_path) == L"R:\\"
					&& pRefsVol->journal_id == 0x01DD00000000ABCDull,
					  pRefsVol ? VolumeDisplayName(*pRefsVol) : L"NO VOLUME");
			}
		}
		::DeleteFileW(wstrRefsDbPath.c_str());
	}

	{
		auto test_roundtrip = [&](const char* pName, const vector<uint8_t>& refIn) {
			vector<uint8_t> vecBz2;
			string strEncErr;
			const bool bEncoded =
				db::Bz2Compress(refIn.data(), refIn.size(), &vecBz2, 9, &strEncErr);
			const bool bHeadOk = bEncoded
				&& vecBz2.size() >= 4
				&& vecBz2[0] == 'B'
				&& vecBz2[1] == 'Z'
				&& vecBz2[2] == 'h'
				&& vecBz2[3] == '9';
			vector<uint8_t> vecOut;
			string strDecErr;
			const bool bDecoded =
				bEncoded && db::Bz2Decompress(vecBz2.data(), vecBz2.size(), &vecOut, 0, &strDecErr);
			const bool bEqual =
				bDecoded
				&& vecOut.size() == refIn.size()
				&& (refIn.empty()
				|| std::memcmp(vecOut.data(), refIn.data(), refIn.size()) == 0);
			Check(
				Fmt(L"  bzip2 encode round-trip [%hs] input=%zu compressed=%zu", pName, refIn.size(), vecBz2.size())
					.c_str(),
				bEncoded && bHeadOk && bDecoded && bEqual,
				bEncoded ? (bHeadOk ? Utf8ToWide(strDecErr) : L"header is not BZh9")
						 : Utf8ToWide(strEncErr));
		};
		{
			const vector<uint8_t> vecEmpty;
			test_roundtrip("empty", vecEmpty);
		}
		{
			const vector<uint8_t> vecOne = {'A'};
			test_roundtrip("one", vecOne);
		}
		{
			vector<uint8_t> vecRuns;
			vecRuns.assign(300, 'A');
			vecRuns.insert(vecRuns.end(), 70000, 'B');
			for (uint32_t b = 0; b < 256; ++b) {
				for (int r = 0; r < 300; ++r) {
					vecRuns.push_back(static_cast<uint8_t>(b));
				}
			}
			test_roundtrip("runs", vecRuns);
		}
		{
			vector<uint8_t> vecRandom(65536);
			uint32_t nState = 0x12345678u;
			for (size_t i = 0; i < vecRandom.size(); ++i) {
				nState = nState * 1664525u + 1013904223u;
				vecRandom[i] = static_cast<uint8_t>(nState >> 24);
			}
			test_roundtrip("random64k", vecRandom);
		}
	}

	{
		Volume tagFixed{};
		std::memset(&tagFixed, 0, sizeof(tagFixed));
		CopyTo(tagFixed.mount_path, sizeof(tagFixed.mount_path) / sizeof(tagFixed.mount_path[0]),
			   L"\\\\?\\Volume{selftest-refs-opt}\\");
		CopyTo(tagFixed.root_path, sizeof(tagFixed.root_path) / sizeof(tagFixed.root_path[0]),
			   L"R:\\");
		tagFixed.refs = true;
		tagFixed.mounted = true;
		tagFixed.indexable = true;
		tagFixed.kind = VolumeKind::kFixed;
		Volume tagRemovable = tagFixed;
		tagRemovable.kind = VolumeKind::kRemovable;
		VolumeEnumOptions tagOpt;
		Check(L"ReFS options default: fixed included, removable not included",
			  IsReFsVolumeIncludedByOptions(tagFixed, tagOpt)
			&& !IsReFsVolumeIncludedByOptions(tagRemovable, tagOpt));
		tagOpt.include_refs_fixed_volumes = false;
		Check(L"auto_include_fixed_refs_volumes=0 -> fixed not included",
			  !IsReFsVolumeIncludedByOptions(tagFixed, tagOpt));
		tagOpt.include_refs_removable_volumes = true;
		Check(L"auto_include_removable_refs_volumes=1 -> removable included",
			  IsReFsVolumeIncludedByOptions(tagRemovable, tagOpt));
		tagOpt.refs_volume_roots = {L"S:\\"};
		Check(L"refs_volume_roots prefix mismatch -> not included",
			  !IsReFsVolumeIncludedByOptions(tagFixed, tagOpt));
		tagOpt.refs_volume_roots = {L"R:"};
		Check(L"refs_volume_roots prefix match -> included",
			  IsReFsVolumeIncludedByOptions(tagFixed, tagOpt));
		wchar_t wszTmpDir[MAX_PATH + 1] = {};
		::GetTempPathW(MAX_PATH, wszTmpDir);
		const wstring wstrIniPath = wstring(wszTmpDir) + L"ev_selftest_refsopt_" +
									std::to_wstring(::GetCurrentProcessId()) + L".ini";
		HANDLE hIni = ::CreateFileW(wstrIniPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
									FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hIni != INVALID_HANDLE_VALUE) {
			const char kAryIniText[] = "[Everything]\r\n"
									   "auto_include_fixed_refs_volumes=0\r\n"
									   "auto_include_removable_refs_volumes=1\r\n"
									   "refs_volume_roots=\"S:\\\\\"\r\n";
			DWORD dwWroteIni = 0;
			::WriteFile(hIni, kAryIniText, sizeof(kAryIniText) - 1, &dwWroteIni, nullptr);
			::CloseHandle(hIni);
		}
		const VolumeEnumOptions tagIniOpt = LoadVolumeEnumOptionsFromIni(wstrIniPath);
		Check(L"ini refs_* parsing: fixed=0, removable=1, roots=S:\\",
			  !tagIniOpt.include_refs_fixed_volumes
			&& tagIniOpt.include_refs_removable_volumes
			&& tagIniOpt.refs_volume_roots.size() == 1
			&& tagIniOpt.refs_volume_roots[0] == L"S:\\",
			  Fmt(L"%d/%d/%zu", tagIniOpt.include_refs_fixed_volumes ? 1 : 0,
				  tagIniOpt.include_refs_removable_volumes ? 1 : 0,
				  tagIniOpt.refs_volume_roots.size()));
		::DeleteFileW(wstrIniPath.c_str());
	}

	{
		const wchar_t* pName = L"refs_v3.txt";
		const size_t nNameChars = wcslen(pName);
		const size_t nNameBytes = nNameChars * sizeof(wchar_t);
		const uint64_t ullLowFrn = 0x0005000000000064ull;
		const uint64_t ullHighFrn = 0x1122334455667788ull;
		const uint64_t ullLowParent = 5;
		ntfs::UsnRecordV3 tagV3{};
		tagV3.record_length = static_cast<uint32_t>(sizeof(ntfs::UsnRecordV3) + nNameBytes);
		tagV3.major_version = 3;
		tagV3.minor_version = 0;
		std::memcpy(tagV3.frn, &ullLowFrn, sizeof(ullLowFrn));
		std::memcpy(tagV3.frn + sizeof(ullLowFrn), &ullHighFrn, sizeof(ullHighFrn));
		std::memcpy(tagV3.parent_frn, &ullLowParent, sizeof(ullLowParent));
		tagV3.usn = 0x1234;
		tagV3.reason = USN_REASON_FILE_CREATE;
		tagV3.name_length = static_cast<uint16_t>(nNameBytes);
		tagV3.name_offset = static_cast<uint16_t>(sizeof(ntfs::UsnRecordV3));
		std::vector<uint8_t> vecBuf(sizeof(ntfs::UsnRecordV3) + nNameBytes, 0);
		std::memcpy(vecBuf.data(), &tagV3, sizeof(tagV3));
		std::memcpy(vecBuf.data() + sizeof(ntfs::UsnRecordV3), pName, nNameBytes);
		vector<ntfs::UsnRecordView> vecViews;
		ntfs::UsnParseStats tagStats{};
		string strParseErr;
		const bool bParsed = ntfs::ParseUsnBuffer(vecBuf.data(), vecBuf.size(), false, &vecViews,
												  &tagStats, &strParseErr);
		Check(L"USN V3 128-bit: parsed successfully with v3=1/v2=0",
			  bParsed && vecViews.size() == 1 && tagStats.v3 == 1 && tagStats.v2 == 0,
			  Utf8ToWide(strParseErr));
		Check(L"USN V3 folded key = low 64 bits (a non-zero high 64 does not affect frn/parent_frn)",
			  bParsed
			&& vecViews.size() == 1
			&& vecViews[0].frn == ullLowFrn
			&& vecViews[0].parent_frn == ullLowParent
			&& vecViews[0].major == 3,
			  (bParsed
			&& !vecViews.empty())
				  ? Fmt(L"%016llx", static_cast<unsigned long long>(vecViews[0].frn))
				  : L"");
		Check(L"USN V3 name parsing (length/offset use V3 fields 0x48/0x4A)",
			  bParsed
			&& vecViews.size() == 1
			&& vecViews[0].name_len == nNameChars
			&& vecViews[0].name != nullptr
			&& wstring(vecViews[0].name, vecViews[0].name_len) == pName);
	}

	{
		vector<wstring> vecPaths;
		bool bIsEfu = false;
		string strErr;
		const wstring wstrEfuText =
			L"Filename,Size,Date Modified,Date Created,Attributes\r\n"
			L"\"C:\\a\\b.txt\",123,2024-01-02 03:04:05,2024-01-01 00:00:00,A\r\n"
			L"\"C:\\x,y\\z.txt\",0,2024-01-03 00:00:00,2024-01-03 00:00:00,N\r\n"
			L"\r\n";
		Check(L"EFU text parsing: header detection + quoted CSV (paths containing commas)",
			  ParseFileListText(wstrEfuText, &vecPaths, &bIsEfu, &strErr)
			&& bIsEfu
			&& vecPaths.size() == 2
			&& vecPaths[0] == L"C:\\a\\b.txt"
			&& vecPaths[1] == L"C:\\x,y\\z.txt",
			  Utf8ToWide(strErr));
		vecPaths.clear();
		bIsEfu = true;
		const wstring wstrPlainText = L"C:\\p1.txt\r\nC:\\dir\\p2.txt\r\n\r\nC:\\p1.txt\r\n";
		Check(L"plain text parsing: one path per line, blank lines skipped, order-preserving deduplication",
			  ParseFileListText(wstrPlainText, &vecPaths, &bIsEfu, &strErr)
			&& !bIsEfu
			&& vecPaths.size() == 2
			&& vecPaths[0] == L"C:\\p1.txt"
			&& vecPaths[1] == L"C:\\dir\\p2.txt",
			  Utf8ToWide(strErr));
		wchar_t wszTmpDir[MAX_PATH + 1] = {};
		::GetTempPathW(MAX_PATH, wszTmpDir);
		const wstring wstrBase =
			wstring(wszTmpDir) + L"ev_selftest_fl_" + std::to_wstring(::GetCurrentProcessId());
		const wstring wstrEfuPath = wstrBase + L".efu";
		{
			const std::string strUtf8 = "\xEF\xBB\xBF" + WideToUtf8(wstrEfuText);
			HANDLE hEfu = ::CreateFileW(wstrEfuPath.c_str(), GENERIC_WRITE, 0, nullptr,
										CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hEfu != INVALID_HANDLE_VALUE) {
				DWORD dwWrote = 0;
				::WriteFile(hEfu, strUtf8.data(), static_cast<DWORD>(strUtf8.size()), &dwWrote,
							nullptr);
				::CloseHandle(hEfu);
			}
		}
		vecPaths.clear();
		bIsEfu = false;
		Check(L"*.efu file (UTF-8 BOM) load round-trip = 2 paths",
			  LoadFileListText(wstrEfuPath, &vecPaths, &bIsEfu, &strErr)
			&& bIsEfu
			&& vecPaths.size() == 2,
			  Utf8ToWide(strErr));
		::DeleteFileW(wstrEfuPath.c_str());
		const wstring wstrTxtPath = wstrBase + L".txt";
		{
			const wstring wstrData = L"\xFEFF" + wstrPlainText;
			HANDLE hTxt = ::CreateFileW(wstrTxtPath.c_str(), GENERIC_WRITE, 0, nullptr,
										CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hTxt != INVALID_HANDLE_VALUE) {
				DWORD dwWrote = 0;
				::WriteFile(hTxt, wstrData.data(),
							static_cast<DWORD>(wstrData.size() * sizeof(wchar_t)), &dwWrote,
							nullptr);
				::CloseHandle(hTxt);
			}
		}
		vecPaths.clear();
		bIsEfu = true;
		Check(L"plain text file (UTF-16LE BOM) load: 2 paths and not EFU",
			  LoadFileListText(wstrTxtPath, &vecPaths, &bIsEfu, &strErr)
			&& !bIsEfu
			&& vecPaths.size() == 2,
			  Utf8ToWide(strErr));
		::DeleteFileW(wstrTxtPath.c_str());
	}

	{
		const UsnApplyPlan tagCreate = PlanUsnApply(0x00000100u);
		Check(L"#69 FILE_CREATE → upsert create",
			  tagCreate.m_Action == UsnApplyAction::kUpsertCreate
			&& tagCreate.m_bUpsert
			&& !tagCreate.m_bDelete
			&& !tagCreate.m_bRename);
		const UsnApplyPlan tagDelete = PlanUsnApply(0x00000200u);
		Check(L"#69 FILE_DELETE -> remove (delete wins)",
			  tagDelete.m_Action == UsnApplyAction::kRemove && tagDelete.m_bDelete);
		const UsnApplyPlan tagDeleteOld = PlanUsnApply(0x00000200u | 0x00001000u);
		Check(L"#69 DELETE|RENAME_OLD -> DELETE wins (not mistaken for a rename)",
			  tagDeleteOld.m_Action == UsnApplyAction::kRemove);
		const UsnApplyPlan tagOld = PlanUsnApply(0x00001000u);
		Check(L"#69 RENAME_OLD alone -> record old name only",
			  tagOld.m_Action == UsnApplyAction::kRecordOldName
			&& tagOld.m_bRecordOldName
			&& !tagOld.m_bUpsert);
		const UsnApplyPlan tagBoth = PlanUsnApply(0x00001000u | 0x00002000u);
		Check(L"#69 RENAME_OLD|RENAME_NEW in the same record -> record old name first, then rename upsert",
			  tagBoth.m_bRecordOldName
			&& tagBoth.m_bUpsert
			&& tagBoth.m_bRename
			&& tagBoth.m_Action == UsnApplyAction::kUpsertRename);
		const UsnApplyPlan tagNew = PlanUsnApply(0x00002000u);
		Check(L"#69 RENAME_NEW → rename upsert", tagNew.m_bRename && tagNew.m_bUpsert);
		const UsnApplyPlan tagClose = PlanUsnApply(0x80000000u);
		Check(L"#69 CLOSE alone -> ignore", !tagClose.m_bUpsert
			&& tagClose.m_bCloseOnly
			&& tagClose.m_Action == UsnApplyAction::kIgnore);
		const UsnApplyPlan tagCloseCreate = PlanUsnApply(0x80000000u | 0x00000100u);
		Check(L"#69 CLOSE|CREATE -> upsert create (CLOSE does not swallow CREATE)",
			  tagCloseCreate.m_bUpsert && tagCloseCreate.m_Action == UsnApplyAction::kUpsertCreate);
		const UsnApplyPlan tagData = PlanUsnApply(0x00000002u);
		Check(L"#69 DATA_EXTEND -> upsert update + dataChanged",
			  tagData.m_bUpsert
			&& tagData.m_bDataChanged
			&& tagData.m_Action == UsnApplyAction::kUpsertUpdate);
	}
}

void SectionIndex()
{
	Emit(L"[6] Index container self-test (memory only, no disk writes)");
	Index tagIndex;
	Volume tagV{};
	std::memset(&tagV, 0, sizeof(tagV));
	CopyTo(tagV.mount_path, sizeof(tagV.mount_path) / sizeof(tagV.mount_path[0]),
		   L"\\\\?\\Volume{selftest}\\");
	CopyTo(tagV.root_path, sizeof(tagV.root_path) / sizeof(tagV.root_path[0]), L"C:\\");
	tagV.ntfs = true;
	tagV.bytes_per_cluster = 4096;
	const uint32_t ulVid = tagIndex.AddVolume(tagV);

	auto add = [&](uint64_t ullFrn, uint64_t ullParent, const wchar_t* lpcwszName, uint32_t ulAttrs,
				   uint64_t ullSize) {
		EntryUpdate tagE;
		tagE.frn = ullFrn;
		tagE.parent_frn = ullParent;
		tagE.name = lpcwszName;
		tagE.attributes = ulAttrs;
		tagE.size = ullSize;
		tagE.date_modified = 0x01D7000000000000ull;
		tagE.date_created = 0x01D6000000000000ull;
		tagE.flags = kEntryFromMft;
		return tagIndex.Upsert(ulVid, tagE);
	};
	add(100, 5, L"Users", FILE_ATTRIBUTE_DIRECTORY, 0);
	add(101, 100, L"Alex", FILE_ATTRIBUTE_DIRECTORY, 0);
	add(102, 101, L"file.txt", FILE_ATTRIBUTE_ARCHIVE, 1234);
	add(103, 5, L"Windows", FILE_ATTRIBUTE_DIRECTORY, 0);

	Check(L"entry count = 5 (including the volume root)", tagIndex.Count() == 5, Fmt(L"%zu", tagIndex.Count()));

	EntrySnapshot tagSnap;
	vector<EntrySnapshot> vecHits;
	tagIndex.FindByNamePrefix(L"use", &vecHits, 0);
	Check(L"FindByNamePrefix(\"use\") finds Users",
		  vecHits.size() == 1 && vecHits[0].name == L"Users" && vecHits[0].path == L"C:\\Users",
		  vecHits.empty() ? L"" : vecHits[0].path);
	vecHits.clear();
	tagIndex.FindByNamePrefix(L"USERS", &vecHits, 0);
	Check(L"FindByNamePrefix is case-insensitive", vecHits.size() == 1);
	vecHits.clear();
	tagIndex.FindByNamePrefix(L"file", &vecHits, 0);
	Check(L"deep path = C:\\Users\\Alex\\file.txt",
		  vecHits.size() == 1 && vecHits[0].path == L"C:\\Users\\Alex\\file.txt",
		  vecHits.empty() ? L"" : vecHits[0].path);

	FileEntry tagEntry{};
	const bool bFoundByFrn = tagIndex.FindByFrn(ulVid, 102, &tagEntry);
	Check(L"FindByFrn(102) found", bFoundByFrn, bFoundByFrn ? wstring(tagEntry.name) : L"");

	tagIndex.Rename(ulVid, 100, 5, L"Home");
	vecHits.clear();
	tagIndex.FindByNamePrefix(L"file", &vecHits, 0);
	Check(L"subtree path after rename = C:\\Home\\Alex\\file.txt",
		  vecHits.size() == 1 && vecHits[0].path == L"C:\\Home\\Alex\\file.txt",
		  vecHits.empty() ? L"" : vecHits[0].path);

	const size_t nBefore = tagIndex.Count();
	const bool bRemoved = tagIndex.Remove(ulVid, 101, true);
	Check(L"recursively delete the Alex directory", bRemoved && tagIndex.Count() < nBefore,
		  Fmt(L"%zu -> %zu", nBefore, tagIndex.Count()));
	Check(L"file.txt is gone", !tagIndex.FindByFrn(ulVid, 102, &tagEntry));

	{
		Index tagBulk;
		Volume tagBv{};
		std::memset(&tagBv, 0, sizeof(tagBv));
		CopyTo(tagBv.mount_path, sizeof(tagBv.mount_path) / sizeof(tagBv.mount_path[0]),
			   L"\\\\?\\Volume{bulk}\\");
		CopyTo(tagBv.root_path, sizeof(tagBv.root_path) / sizeof(tagBv.root_path[0]), L"D:\\");
		const uint32_t ulBvid = tagBulk.AddVolume(tagBv);
		tagBulk.BeginBulk();
		const wchar_t* wszAryBulkNames[] = {L"one", L"two", L"three"};
		for (int i = 0; i < 3; ++i) {
			EntryUpdate tagE;
			tagE.frn = 300 + i;
			tagE.parent_frn = 5;
			tagE.name = wszAryBulkNames[i];
			tagE.attributes = (i == 1) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
			tagE.size = 10 + i;
			tagBulk.AddBulk(ulBvid, tagE);
		}
		tagBulk.EndBulk();
		std::vector<EntrySnapshot> vecBshits;
		tagBulk.FindByNamePrefix(L"tw", &vecBshits, 0);
		Check(L"bulk import + path = D:\\two",
			  tagBulk.Count() == 4 && vecBshits.size() == 1 && vecBshits[0].path == L"D:\\two",
			  vecBshits.empty() ? L"" : vecBshits[0].path);
		const size_t nPurged = tagBulk.RemoveVolumeEntries(ulBvid);
		Check(L"RemoveVolumeEntries clears the volume (including 4 synthetic-root entries)",
			  nPurged == 4 && tagBulk.Count() == 0,
			  Fmt(L"purged=%zu left=%zu", nPurged, tagBulk.Count()));
	}

	Check(L"FoldText handles Latin-1 / Greek / Cyrillic",
		  FoldText(L"ÄÖÜ") == wstring(L"ÄÖÜ")
		&& FoldText(L"äöü") == FoldText(L"ÄÖÜ")
		&& FoldText(L"αβγ") == FoldText(L"ΑΒΓ")
		&& FoldText(L"привет") == FoldText(L"ПРИВЕТ"),
		  FoldText(L"äöü"));
}

void SectionExcludeFilter()
{
	Emit(L"[6b] Exclude-list indexing filter self-test (Options > Exclude; memory only)");
	Index tagIndex;
	Volume tagVol{};
	std::memset(&tagVol, 0, sizeof(tagVol));
	CopyTo(tagVol.mount_path, sizeof(tagVol.mount_path) / sizeof(tagVol.mount_path[0]),
		   L"\\\\?\\Volume{selftest-exclude}\\");
	CopyTo(tagVol.root_path, sizeof(tagVol.root_path) / sizeof(tagVol.root_path[0]), L"C:\\");
	tagVol.ntfs = true;
	tagVol.mounted = true;
	tagVol.indexable = true;
	tagVol.kind = VolumeKind::kFixed;
	tagVol.drive_type = DRIVE_FIXED;

	tagIndex.SetExcludeFilter({L"C:\\Windows\\Temp"}, {L"*.log", L"*.only"}, false, false, true);
	const uint32_t ulVid = tagIndex.AddVolume(tagVol);
	auto add = [&](uint64_t frn, uint64_t parent, const wchar_t* name, uint32_t attrs) {
		EntryUpdate tagE;
		tagE.frn = frn;
		tagE.parent_frn = parent;
		tagE.name = name;
		tagE.attributes = attrs;
		tagE.flags = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? kEntryDirectory : 0u;
		return tagIndex.Upsert(ulVid, tagE);
	};

	add(100, 5, L"Users", FILE_ATTRIBUTE_DIRECTORY);
	add(101, 100, L"a.txt", FILE_ATTRIBUTE_ARCHIVE);
	add(102, 5, L"Windows", FILE_ATTRIBUTE_DIRECTORY);
	add(103, 102, L"notepad.exe", FILE_ATTRIBUTE_ARCHIVE);
	add(104, 102, L"Temp", FILE_ATTRIBUTE_DIRECTORY);
	add(105, 104, L"x.tmp", FILE_ATTRIBUTE_ARCHIVE);
	add(106, 104, L"sub", FILE_ATTRIBUTE_DIRECTORY);
	add(107, 106, L"deep.bin", FILE_ATTRIBUTE_ARCHIVE);
	add(108, 102, L"debug.log", FILE_ATTRIBUTE_ARCHIVE);
	add(109, 5, L"HiddenDir", FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN);
	add(110, 109, L"h.txt", FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_HIDDEN);
	add(114, 5, L"Solo", FILE_ATTRIBUTE_DIRECTORY);
	add(115, 114, L"f.only", FILE_ATTRIBUTE_ARCHIVE);
	Check(L"  visible entries after building = 14 (13 entries + volume root) - 6 (Temp subtree 4 + debug.log + f.only) = 8",
		  tagIndex.Count() == 8, Fmt(L"%zu", tagIndex.Count()));
	{
		size_t nForEach = 0, nUnderTemp = 0;
		bool bBadFlag = false;
		tagIndex.ForEach([&](const FileEntry& refE) {
			++nForEach;
			if (refE.path && wcsstr(refE.path, L"\\Temp") != nullptr) {
				++nUnderTemp;
			}
			if ((refE.flags & 0xC0000000u) != 0) {
				bBadFlag = true;
			}
			return true;
		});
		Check(L"  ForEach visible count = 8, no excluded paths, internal flag bits not leaked",
			  nForEach == 8 && nUnderTemp == 0 && !bBadFlag, Fmt(L"%zu/%zu", nForEach, nUnderTemp));
		Check(L"  Snapshot visible count = 8", tagIndex.Snapshot().size() == 8);
		{
			vector<EntrySnapshot> vecXHits;
			Check(L"  FindByNamePrefix(\"x\") = 0 (x.tmp is excluded)",
				  tagIndex.FindByNamePrefix(L"x", &vecXHits) == 0);
		}
	}
	{
		vector<EntrySnapshot> vecHits;
		Check(L"  FindByNamePrefix(\"note\") = 1 (notepad.exe is kept)",
			  tagIndex.FindByNamePrefix(L"note", &vecHits) == 1 && vecHits.size() == 1);
		vecHits.clear();
		Check(L"  FindByNamePrefix(\"f\") = 0 (f.only is excluded by wildcard)",
			  tagIndex.FindByNamePrefix(L"f", &vecHits) == 0);
	}
	Check(L"  IsPathExcluded: C:\\Windows\\Temp matches, C:\\Windows\\Temporary does not",
		  tagIndex.IsPathExcluded(L"C:\\Windows\\Temp")
		&& tagIndex.IsPathExcluded(L"C:\\Windows\\Temp\\a\\b")
		&& !tagIndex.IsPathExcluded(L"C:\\Windows\\Temporary"));
	{
		FileEntry tagFe{};
		const bool bFound = tagIndex.FindByFrn(ulVid, 105, &tagFe);
		Check(L"  FindByFrn(excluded file) is internally searchable and the high flag bits are cleared",
			  bFound && (tagFe.flags & 0xC0000000u) == 0);
		tagFe = FileEntry{};
		const bool bSolo = tagIndex.FindByFrn(ulVid, 114, &tagFe);
		Check(L"  empty_folder uses visible children: C:\\Solo (its only child is excluded) = empty directory",
			  bSolo && tagFe.empty_folder);
	}

	tagIndex.SetExcludeFilter({L"C:\\Windows\\Temp"}, {L"*.log", L"*.only"}, true, false, true);
	Check(L"  exclude_hidden=1: HiddenDir and h.txt are excluded too -> visible count = 6", tagIndex.Count() == 6,
		  Fmt(L"%zu", tagIndex.Count()));
	tagIndex.SetExcludeFilter({L"C:\\Windows\\Temp"}, {L"*.log", L"*.only"}, false, false, true);
	Check(L"  restore exclude_hidden=0 -> visible count = 8", tagIndex.Count() == 8,
		  Fmt(L"%zu", tagIndex.Count()));

	{
		EntryUpdate tagE;
		tagE.frn = 111;
		tagE.parent_frn = 104;
		tagE.name = L"new.bin";
		tagE.attributes = FILE_ATTRIBUTE_ARCHIVE;
		tagIndex.Upsert(ulVid, tagE);
		Check(L"  incremental create inside an excluded directory -> visible count is still 8", tagIndex.Count() == 8,
			  Fmt(L"%zu", tagIndex.Count()));
	}
	tagIndex.Rename(ulVid, 104, 5, L"TempOut");
	Check(L"  directory renamed out of the excluded prefix -> 5 subtree entries become visible again (visible count = 13)", tagIndex.Count() == 13,
		  Fmt(L"%zu", tagIndex.Count()));
	{
		size_t nUnderTempOut = 0;
		tagIndex.ForEach([&](const FileEntry& refE) {
			if (refE.path && wcsstr(refE.path, L"\\TempOut") != nullptr) {
				++nUnderTempOut;
			}
			return true;
		});
		Check(L"  5 entries visible under C:\\TempOut (TempOut/x.tmp, sub, deep.bin, new.bin)",
			  nUnderTempOut == 5, Fmt(L"%zu", nUnderTempOut));
	}
	tagIndex.Remove(ulVid, 102, true);
	Check(L"  recursively delete C:\\Windows -> visible count = 11", tagIndex.Count() == 11,
		  Fmt(L"%zu", tagIndex.Count()));
	tagIndex.SetExcludeFilter({}, {}, false, false, false);
	Check(L"  exclude_list_enabled=0 -> everything visible (12)", tagIndex.Count() == 12,
		  Fmt(L"%zu", tagIndex.Count()));
}

bool IsElevated()
{
	HANDLE hToken = nullptr;
	if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
		return false;
	}
	TOKEN_ELEVATION tagElevation{};
	DWORD dwSize = sizeof(tagElevation);
	const bool bOk =
		::GetTokenInformation(hToken, TokenElevation, &tagElevation, dwSize, &dwSize) != FALSE;
	::CloseHandle(hToken);
	return bOk && tagElevation.TokenIsElevated != 0;
}

}

void SetSelfTestSink(std::function<void(const wstring&)> refSink)
{
	SinkFn() = std::move(refSink);
}

int ParserSelfTest()
{
	g_bParserOk = true;
	Emit(L"=== Index engine parser self-test (read-only, no privileges required) ===");
	SectionParser();
	Emit(g_bParserOk ? L"=== Result: PASS ===" : L"=== Result: FAIL ===");
	return g_bParserOk ? 0 : 2;
}

int SelfTest()
{
	g_bParserOk = true;
	const bool bElevated = IsElevated();

	Emit(L"=== Everything index engine self-test (analyst C / NTFS index layer) ===");
	Emit(Fmt(L"Version: %ls    Process: %ls    Admin: %ls", kAppVersion,
			 sizeof(void*) == 8 ? L"x64" : L"x86", bElevated ? L"yes" : L"no"));

	const vector<Volume> vecVolumes = EnumerateVolumes();
	SectionVolumes(vecVolumes, bElevated);

	const Volume* pTarget = nullptr;
	for (const Volume& refV : vecVolumes) {
		if (!refV.ntfs) {
			continue;
		}
		if (!pTarget) {
			pTarget = &refV;
		}
		if (refV.root_path[0] == L'C') {
			pTarget = &refV;
			break;
		}
	}

	bool bLiveSampling = false;
	if (pTarget) {
		SectionNtfs(*pTarget);
		ntfs::VolumeHandle tagHandle;
		string strErr;
		if (tagHandle.OpenPath(((*pTarget).root_path[0] ? wstring((*pTarget).root_path)
														: wstring((*pTarget).mount_path)),
							   GENERIC_READ, &strErr))
		{
			bLiveSampling = true;
			SectionUsnSample(*pTarget, &tagHandle);
			SectionMftSample(*pTarget);
		} else {
			Emit(L"[3] USN full enumeration sample (FSCTL_ENUM_USN_DATA)");
			Emit(Fmt(L"    Skipped: %ls", Utf8ToWide(strErr).c_str()));
			Emit(L"[4] $MFT sample");
			Emit(L"    Skipped: $MFT reads and USN queries both require volume read access; "
				 L"the following is a parser-layer self-test (synthetic data) with the same code path as real data.");
		}
	} else {
		Emit(L"[2] No NTFS volume found; skipping NTFS sampling");
	}

	SectionParser();
	SectionIndex();
	SectionExcludeFilter();
	SectionDb();

	Emit(L"[8] Summary");
	Emit(Fmt(L"    Volumes: %zu    Live sampling: %ls    Parser self-test: %ls", vecVolumes.size(),
			 bLiveSampling ? L"executed" : L"degraded (no volume read access)", g_bParserOk ? L"PASS" : L"FAIL"));
	Emit(Fmt(L"    Return code: %d (0=all passed 1=privilege-degraded 2=parser self-test failed)",
			 !g_bParserOk ? 2 : (bLiveSampling ? 0 : 1)));
	Emit(L"=== Done ===");
	return !g_bParserOk ? 2 : (bLiveSampling ? 0 : 1);
}

}
