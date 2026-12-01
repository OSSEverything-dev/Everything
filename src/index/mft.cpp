#include "ev/index.h"
#include "ev/index_ntfs.h"

#include <winioctl.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_set>

namespace ev::index::ntfs {
namespace {

template <typename... Args> void SetError(string* pErr, const char* pWhat, Args... tagArgs)
{
	if (!pErr) {
		return;
	}
	char cAryBuf[256];
	std::snprintf(cAryBuf, sizeof(cAryBuf), pWhat, tagArgs...);
	*pErr = cAryBuf;
}

template <typename T> T ReadStruct(const uint8_t* pP, size_t len, size_t nOff)
{
	T tagV{};
	if (nOff + sizeof(T) <= len) {
		std::memcpy(&tagV, pP + nOff, sizeof(T));
	}
	return tagV;
}

bool ProfileEnabled()
{
	static const int nEnabled = []() {
		wchar_t wszAryBuf[8] = {};
		return ::GetEnvironmentVariableW(L"EV_MFT_PROFILE", wszAryBuf, 8) > 0 ? 1 : 0;
	}();
	return nEnabled != 0;
}

void ProfileLog(const char* pFmt, ...)
{
	if (!ProfileEnabled()) {
		return;
	}
	FILE* pF = std::fopen("C:\\evtmp\\evtrace.log", "a");
	if (!pF) {
		return;
	}
	va_list tagAp;
	va_start(tagAp, pFmt);
	std::fprintf(pF, "[t=%llu] [mft] ", static_cast<unsigned long long>(::GetTickCount64()));
	std::vfprintf(pF, pFmt, tagAp);
	va_end(tagAp);
	std::fputc('\n', pF);
	std::fclose(pF);
}

bool ReadMftRuns(VolumeHandle* pVolume, const vector<DataRun>& refRuns, uint32_t ulBytesPerCluster,
				 uint64_t ullVbyte, uint8_t* pDst, size_t len, size_t* pRunHint)
{
	size_t nFilled = 0;
	size_t j = pRunHint ? *pRunHint : 0;
	while (nFilled < len) {
		const uint64_t ullPos = ullVbyte + nFilled;
		const int64_t ullVcn = static_cast<int64_t>(ullPos / ulBytesPerCluster);
		while (j < refRuns.size() && ullVcn >= refRuns[j].vcn + refRuns[j].clusters) {
			++j;
		}
		if (j >= refRuns.size() || ullVcn < refRuns[j].vcn) {
			return false;
		}
		if (refRuns[j].sparse || refRuns[j].lcn < 0) {
			const size_t nLeft = static_cast<size_t>(std::min<uint64_t>(
				ulBytesPerCluster - (ullPos % ulBytesPerCluster), len - nFilled));
			std::memset(pDst + nFilled, 0, nLeft);
			nFilled += nLeft;
			continue;
		}
		const uint64_t ullInCluster = ullPos % ulBytesPerCluster;
		const uint64_t ullRunBytes = static_cast<uint64_t>(refRuns[j].clusters) * ulBytesPerCluster;
		const uint64_t ullUsed =
			static_cast<uint64_t>(ullVcn - refRuns[j].vcn) * ulBytesPerCluster + ullInCluster;
		const size_t nChunk =
			static_cast<size_t>(std::min<uint64_t>(len - nFilled, ullRunBytes - ullUsed));
		DWORD dwGot = 0;

		const uint64_t ullPhys = (static_cast<uint64_t>(refRuns[j].lcn) +
								  static_cast<uint64_t>(ullVcn - refRuns[j].vcn)) *
									 ulBytesPerCluster +
								 ullInCluster;
		if (!pVolume->ReadAt(ullPhys, pDst + nFilled, static_cast<DWORD>(nChunk), &dwGot,
							 nullptr)
			|| dwGot != nChunk)
		{
			return false;
		}
		nFilled += nChunk;
	}
	if (pRunHint) {
		*pRunHint = j;
	}
	return true;
}

bool IsInternalNtfsParentFolder(uint64_t ullParentFrn)
{
	const uint32_t ulHi16 = static_cast<uint32_t>((ullParentFrn >> 32) & 0xFFFFu);
	const uint32_t ulLo32 = static_cast<uint32_t>(ullParentFrn & 0xFFFFFFFFu);
	return ulHi16 == 0 && ulLo32 < 0x10u && ulLo32 != 5u;
}

}

bool DecodeMappingPairs(const uint8_t* pP, size_t len, vector<DataRun>* pOut, size_t nMaxRuns,
						string* pErr)
{
	if (!pOut) {
		return false;
	}
	pOut->clear();
	if (!pP || len == 0) {
		SetError(pErr, "mapping pairs: empty attribute (len=%lld)", static_cast<long long>(len));
		return false;
	}
	int64_t ullVcn = 0;
	int64_t ullLcn = 0;
	size_t i = 0;
	while (i < len) {
		const uint8_t ulHeader = pP[i];
		if (ulHeader == 0) {
			break;
		}
		const uint8_t ulLenBytes = ulHeader & 0x0F;
		const uint8_t ulOffBytes = (ulHeader >> 4) & 0x0F;
		++i;
		if (ulLenBytes == 0 || ulLenBytes > 8 || ulOffBytes > 8) {
			SetError(pErr, "mapping pairs: bad header 0x%llx at offset %lld",
					 static_cast<long long>(ulHeader), static_cast<long long>(i - 1));
			return false;
		}
		if (i + ulLenBytes + ulOffBytes > len) {
			SetError(pErr, "mapping pairs: truncated run at offset %lld",
					 static_cast<long long>(i));
			return false;
		}
		int64_t ullRunClusters = 0;
		std::memcpy(&ullRunClusters, pP + i, ulLenBytes);

		if (ulLenBytes < 8 && (pP[i + ulLenBytes - 1] & 0x80)) {
			ullRunClusters |= static_cast<int64_t>(-1) << (ulLenBytes * 8);
		}
		i += ulLenBytes;

		DataRun tagRun{};
		tagRun.vcn = ullVcn;
		if (ulOffBytes == 0) {

			tagRun.lcn = -1;
			tagRun.clusters = ullRunClusters;
			tagRun.sparse = true;
		} else {
			int64_t ullDelta = 0;
			std::memcpy(&ullDelta, pP + i, ulOffBytes);
			if (ulOffBytes < 8 && (pP[i + ulOffBytes - 1] & 0x80)) {
				ullDelta |= static_cast<int64_t>(-1) << (ulOffBytes * 8);
			}
			i += ulOffBytes;
			ullLcn += ullDelta;
			tagRun.lcn = ullLcn;
			tagRun.clusters = ullRunClusters;
			tagRun.sparse = false;
		}
		if (tagRun.clusters <= 0) {
			SetError(pErr, "mapping pairs: non-positive run length %lld at vcn %lld",
					 static_cast<long long>(tagRun.clusters), static_cast<long long>(tagRun.vcn));
			return false;
		}
		ullVcn += tagRun.clusters;
		pOut->push_back(tagRun);
		if (nMaxRuns && pOut->size() > nMaxRuns) {
			SetError(pErr, "mapping pairs: too many runs (>%lld)",
					 static_cast<long long>(nMaxRuns));
			return false;
		}
	}
	if (pOut->empty()) {
		SetError(pErr, "mapping pairs: no runs decoded (len=%lld)", static_cast<long long>(len));
		return false;
	}
	return true;
}

bool MapVcnToLcn(const vector<DataRun>& refRuns, int64_t ullVcn, int64_t* pLcn, bool* pSparse)
{
	if (pSparse) {
		*pSparse = false;
	}
	if (ullVcn < 0) {
		return false;
	}
	for (const DataRun& refR : refRuns) {
		if (ullVcn >= refR.vcn && ullVcn < refR.vcn + refR.clusters) {
			if (refR.sparse) {
				if (pSparse) {
					*pSparse = true;
				}
				if (pLcn) {
					*pLcn = -1;
				}
				return false;
			}
			if (pLcn) {
				*pLcn = refR.lcn + (ullVcn - refR.vcn);
			}
			return true;
		}
	}
	if (pLcn) {
		*pLcn = -1;
	}
	return false;
}

bool ApplyFixup(uint8_t* pRecord, size_t nRecordLen, uint32_t ulBytesPerSector, string* pErr)
{
	(void)ulBytesPerSector;
	if (!pRecord || nRecordLen < sizeof(FileRecordHeader)) {
		SetError(pErr, "invalid file record access at offset %u len %u", 0u,
				 static_cast<unsigned>(nRecordLen));
		return false;
	}
	const FileRecordHeader tagHdr = ReadStruct<FileRecordHeader>(pRecord, nRecordLen, 0);
	if (tagHdr.magic != 0x454C4946u) {
		if (pErr) {
			char cAryBuf[64];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "bad file record type %08x\n", tagHdr.magic);
			*pErr = cAryBuf;
		}
		return false;
	}

	if (tagHdr.usa_count <= 1) {
		return true;
	}
	const size_t nUsaOff = tagHdr.usa_offset;
	const size_t nUsaBytes = static_cast<size_t>(tagHdr.usa_count) * 2;
	if (nUsaOff + nUsaBytes > nRecordLen) {
		SetError(pErr, "invalid file record access at offset %u len %u",
				 static_cast<unsigned>(nUsaOff), static_cast<unsigned>(nUsaBytes));
		return false;
	}

	const uint16_t ulUsn = ReadStruct<uint16_t>(pRecord, nRecordLen, nUsaOff);
	const size_t nSectors = static_cast<size_t>(tagHdr.usa_count) - 1;
	for (size_t i = 1; i <= nSectors; ++i) {
		const size_t nTail = i * 512 - 2;
		if (nTail + 2 > nRecordLen) {
			SetError(pErr, "invalid file record access at offset %u len %u",
					 static_cast<unsigned>(nTail), 2u);
			return false;
		}
		const uint16_t ulCurrent = ReadStruct<uint16_t>(pRecord, nRecordLen, nTail);
		if (ulCurrent != ulUsn) {
			char cAryBuf[64];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "bad US %x != %x\n", ulCurrent, ulUsn);
			if (pErr) {
				*pErr = cAryBuf;
			}
			return false;
		}
		const uint16_t ulReplacement = ReadStruct<uint16_t>(pRecord, nRecordLen, nUsaOff + i * 2);
		std::memcpy(pRecord + nTail, &ulReplacement, sizeof(ulReplacement));
	}
	return true;
}

bool ParseFileRecord(const uint8_t* pRecord, size_t nRecordLen, uint64_t ullFrn, ParsedRecord* pOut,
					 string* pErr)
{
	if (!pRecord || !pOut) {
		return false;
	}
	*pOut = ParsedRecord{};
	if (nRecordLen < sizeof(FileRecordHeader)) {
		SetError(pErr, "record 0x%llx: too small (%lld)", static_cast<long long>(ullFrn),
				 static_cast<long long>(nRecordLen));
		return false;
	}
	const FileRecordHeader tagHdr = ReadStruct<FileRecordHeader>(pRecord, nRecordLen, 0);
	if (tagHdr.magic != 0x454C4946u) {

		if (pErr) {
			char cAryBuf[64];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "bad file record type %08x\n", tagHdr.magic);
			*pErr = cAryBuf;
		}
		return false;
	}
	if (tagHdr.bytes_in_use < sizeof(FileRecordHeader) || tagHdr.bytes_in_use > nRecordLen) {
		SetError(pErr, "record 0x%llx: bad bytes_in_use %lld", static_cast<long long>(ullFrn),
				 static_cast<long long>(tagHdr.bytes_in_use));
		return false;
	}
	if (tagHdr.attrs_offset < sizeof(FileRecordHeader)
		|| tagHdr.attrs_offset >= tagHdr.bytes_in_use)
	{
		SetError(pErr, "record 0x%llx: bad attrs_offset %lld", static_cast<long long>(ullFrn),
				 static_cast<long long>(tagHdr.attrs_offset));
		return false;
	}

	pOut->valid = true;
	pOut->frn = ullFrn;
	pOut->sequence = tagHdr.sequence;
	pOut->flags = tagHdr.flags;
	pOut->bytes_in_use = tagHdr.bytes_in_use;
	pOut->bytes_allocated = tagHdr.bytes_allocated;
	pOut->base_frn = tagHdr.base_frn;
	pOut->in_use = (tagHdr.flags & kRecordFlagInUse) != 0;
	pOut->is_directory = (tagHdr.flags & kRecordFlagDirectory) != 0;
	pOut->is_extension = (tagHdr.base_frn != 0) || ((tagHdr.flags & kRecordFlagExtension) != 0);

	const size_t nLimit = std::min<size_t>(tagHdr.bytes_in_use, nRecordLen);
	size_t nOffset = tagHdr.attrs_offset;
	while (nOffset + sizeof(AttrHeader) <= nLimit) {
		const AttrHeader tagAttr = ReadStruct<AttrHeader>(pRecord, nLimit, nOffset);
		if (tagAttr.type == kAttrEnd) {
			break;
		}
		if (tagAttr.length < sizeof(AttrHeader) || nOffset + tagAttr.length > nLimit) {
			SetError(pErr, "record 0x%llx: attribute length %lld overflows at 0x%llx",
					 static_cast<long long>(ullFrn), static_cast<long long>(tagAttr.length),
					 static_cast<long long>(nOffset));
			return false;
		}
		++pOut->attr_count;
		const uint8_t* pBody = pRecord + nOffset;
		const bool bResident = tagAttr.non_resident == 0;

		switch (tagAttr.type) {
		case kAttrStandardInformation: {
			if (bResident) {
				const AttrResident tagRes = ReadStruct<AttrResident>(pBody, tagAttr.length, 0);
				if (tagRes.value_length >= sizeof(StandardInformation)
					&& tagRes.value_offset + sizeof(StandardInformation) <= tagAttr.length)
				{
					pOut->si =
						ReadStruct<StandardInformation>(pBody, tagAttr.length, tagRes.value_offset);
					pOut->has_standard_information = true;
				}
			}
			break;
		}
		case kAttrFileName: {
			if (!bResident) {
				break;
			}
			const AttrResident tagRes = ReadStruct<AttrResident>(pBody, tagAttr.length, 0);
			if (tagRes.value_length < sizeof(FileNameAttr)
				|| tagRes.value_offset + sizeof(FileNameAttr) > tagAttr.length)
			{
				break;
			}
			const FileNameAttr tagFn =
				ReadStruct<FileNameAttr>(pBody, tagAttr.length, tagRes.value_offset);
			const size_t nNameChars = tagFn.name_length;
			const size_t nNameOff =
				static_cast<size_t>(tagRes.value_offset) + offsetof(FileNameAttr, name_length) + 2;
			if (nNameOff + nNameChars * 2 > tagAttr.length) {

				break;
			}

			if (tagFn.name_space != 0 && tagFn.name_space != 1 && tagFn.name_space != 3) {
				break;
			}

			if (IsInternalNtfsParentFolder(tagFn.parent_frn)) {
				break;
			}
			FileNameInfo tagInfo{};
			tagInfo.parent_frn = tagFn.parent_frn;
			tagInfo.name_space = tagFn.name_space;
			tagInfo.flags = tagFn.flags;
			tagInfo.allocated_size = tagFn.allocated_size;
			tagInfo.real_size = tagFn.real_size;
			tagInfo.creation = tagFn.creation;
			tagInfo.modification = tagFn.modification;
			tagInfo.mft_change = tagFn.mft_change;
			tagInfo.last_access = tagFn.last_access;
			tagInfo.name.assign(reinterpret_cast<const wchar_t*>(pBody + nNameOff), nNameChars);
			pOut->names.push_back(std::move(tagInfo));
			break;
		}
		case kAttrData: {
			if (tagAttr.name_length != 0) {
				break;
			}
			if (bResident) {
				const AttrResident tagRes = ReadStruct<AttrResident>(pBody, tagAttr.length, 0);
				pOut->has_data = true;
				pOut->data_resident = true;
				pOut->data_size = tagRes.value_length;
			} else {
				const AttrNonResident tagNr = ReadStruct<AttrNonResident>(pBody, tagAttr.length, 0);
				pOut->has_data = true;
				pOut->data_resident = false;
				pOut->data_size = tagNr.file_size;
			}
			break;
		}
		case kAttrAttributeList: {
			if (!bResident) {
				break;
			}
			const AttrResident tagRes = ReadStruct<AttrResident>(pBody, tagAttr.length, 0);
			size_t nPos = tagRes.value_offset;
			const size_t nEnd = std::min<size_t>(
				static_cast<size_t>(tagRes.value_offset) + tagRes.value_length, tagAttr.length);
			while (nPos + sizeof(AttrListEntry) <= nEnd) {
				const AttrListEntry tagE = ReadStruct<AttrListEntry>(pBody, nEnd, nPos);
				if (tagE.length < sizeof(AttrListEntry) || nPos + tagE.length > nEnd) {
					break;
				}
				if (tagE.type == kAttrFileName && tagE.frn != 0) {

					if (std::find(pOut->attr_list_name_frns.begin(),
								  pOut->attr_list_name_frns.end(),
								  tagE.frn) == pOut->attr_list_name_frns.end())
					{
						pOut->attr_list_name_frns.push_back(tagE.frn);
					}
				}
				nPos += tagE.length;
			}
			break;
		}
		default:
			break;
		}
		nOffset += tagAttr.length;
	}
	return true;
}

MftReader::~MftReader()
{
	Close();
}

void MftReader::Close()
{
	m_vecRuns.clear();
	m_vecResidentMft.clear();
	m_bMftDataResident = false;
	m_bValid = false;
	m_Volume.Close();
}

bool MftReader::OpenPath(const wstring& refVolumePath, string* pErr)
{
	const ULONGLONG ullProfT0 = ProfileEnabled() ? ::GetTickCount64() : 0;
	Close();
	if (!m_Volume.OpenPath(refVolumePath, GENERIC_READ, pErr)) {
		return false;
	}
	if (!m_Volume.QueryNtfsVolumeData(&m_Vol, pErr)) {
		m_Volume.Close();
		return false;
	}

	if (m_Vol.bytes_per_sector == 0) {
		if (pErr) {
			*pErr = "invalid bytes_per_sector 0\n";
		}
		m_Volume.Close();
		return false;
	}

	m_ulSectorSize = m_Vol.bytes_per_sector;
	if (m_ulSectorSize < kMinSectorSize || m_ulSectorSize > kMaxSectorSize) {
		m_ulSectorSize = 512;
	} else if (m_ulSectorSize & (m_ulSectorSize - 1)) {
		m_ulSectorSize = 512;
	}
	if (m_ulSectorSize != m_Vol.bytes_per_sector) {
		char cAryBuf[64];
		std::snprintf(cAryBuf, sizeof(cAryBuf), "bad sector size %u\n", m_Vol.bytes_per_sector);
		if (pErr) {
			*pErr = cAryBuf;
		}
		m_Volume.Close();
		return false;
	}
	if (m_Vol.bytes_per_cluster == 0) {
		if (pErr) {
			*pErr = "FSCTL_GET_NTFS_VOLUME_DATA: BytesPerCluster is 0";
		}
		m_Volume.Close();
		return false;
	}

	uint32_t ulRecordSize = m_Vol.bytes_per_record;
	if (ulRecordSize < kMinRecordSize
		|| ulRecordSize > kMaxRecordSize
		|| (ulRecordSize & (ulRecordSize - 1)))
	{
		const int32_t tagCpr = static_cast<int32_t>(m_Vol.clusters_per_record);
		if (tagCpr > 0) {
			ulRecordSize = static_cast<uint32_t>(tagCpr) * m_Vol.bytes_per_cluster;
		} else if (tagCpr < 0 && -tagCpr < 32) {
			ulRecordSize = 1u << (-tagCpr);
		}
	}
	if (ulRecordSize < kMinRecordSize || ulRecordSize > kMaxRecordSize) {
		char cAryBuf[128];
		std::snprintf(cAryBuf, sizeof(cAryBuf), "bad MFT record length %u (bytes_per_record=%u)",
					  ulRecordSize, m_Vol.bytes_per_record);
		if (pErr) {
			*pErr = cAryBuf;
		}
		m_Volume.Close();
		return false;
	}
	m_ulRecordSize = ulRecordSize;

	if (!LoadMftDataRuns(pErr)) {
		m_Volume.Close();
		return false;
	}
	m_bValid = true;
	if (ullProfT0) {
		ProfileLog("open done ms=%llu rec_size=%u cluster=%u mft_valid=%llu records=%llu runs=%zu",
				   static_cast<unsigned long long>(::GetTickCount64() - ullProfT0), m_ulRecordSize,
				   m_Vol.bytes_per_cluster,
				   static_cast<unsigned long long>(m_Vol.mft_valid_data_length),
				   static_cast<unsigned long long>(RecordCount()), m_vecRuns.size());
	}
	return true;
}

uint64_t MftReader::RecordCount() const
{
	if (m_ulRecordSize == 0) {
		return 0;
	}
	return m_Vol.mft_valid_data_length / m_ulRecordSize;
}

bool MftReader::LoadMftDataRuns(string* pErr)
{

	m_vecRecordBuf.assign(m_ulRecordSize, 0);
	const uint64_t ullMftOffset = m_Vol.mft_start_lcn * m_Vol.bytes_per_cluster;
	DWORD dwGot = 0;
	if (!m_Volume.ReadAt(ullMftOffset, m_vecRecordBuf.data(), m_ulRecordSize, &dwGot, pErr)) {
		return false;
	}
	if (dwGot < m_ulRecordSize) {
		if (pErr) {
			*pErr = "read $MFT record 0: short read " + std::to_string(dwGot);
		}
		return false;
	}
	if (!ApplyFixup(m_vecRecordBuf.data(), m_vecRecordBuf.size(), m_ulSectorSize, pErr)) {
		return false;
	}
	ParsedRecord tagRec;
	if (!ParseFileRecord(m_vecRecordBuf.data(), m_vecRecordBuf.size(), 0, &tagRec, pErr)) {
		return false;
	}
	if (!tagRec.in_use) {
		if (pErr) {
			*pErr = "$MFT record 0 is not in use";
		}
		return false;
	}

	struct ExtentItem {
		uint64_t frn = 0;
		int64_t lowest_vcn = 0;
	};
	vector<ExtentItem> vecPending;
	std::unordered_set<uint64_t> setVisited;
	setVisited.insert(0);
	bool bHaveData = false;

	const auto collect_from_record = [&](const uint8_t* pRec, size_t nRecSize) -> void {
		size_t nOff = ReadStruct<FileRecordHeader>(pRec, nRecSize, 0).attrs_offset;
		while (nOff + sizeof(AttrHeader) <= nRecSize) {
			const AttrHeader tagAttr = ReadStruct<AttrHeader>(pRec, nRecSize, nOff);
			if (tagAttr.type == kAttrEnd) {
				break;
			}
			if (tagAttr.length < sizeof(AttrHeader) || nOff + tagAttr.length > nRecSize) {
				break;
			}
			if (tagAttr.type == kAttrData && tagAttr.name_length == 0) {
				if (tagAttr.non_resident == 0) {
					const AttrResident tagRes =
						ReadStruct<AttrResident>(pRec + nOff, tagAttr.length, 0);
					if (tagRes.value_offset + tagRes.value_length <= tagAttr.length) {
						m_vecResidentMft.assign(pRec + nOff + tagRes.value_offset,
												pRec + nOff + tagRes.value_offset +
													tagRes.value_length);
						m_bMftDataResident = true;
						bHaveData = true;
					}
				} else {
					const AttrNonResident tagNr =
						ReadStruct<AttrNonResident>(pRec + nOff, tagAttr.length, 0);
					if (tagNr.mapping_pairs_offset < tagAttr.length) {
						vector<DataRun> vecRuns;
						string strRunErr;
						if (DecodeMappingPairs(pRec + nOff + tagNr.mapping_pairs_offset,
											   tagAttr.length - tagNr.mapping_pairs_offset,
											   &vecRuns, 1u << 20, &strRunErr))
						{

							const int64_t llBase =
								tagNr.lowest_vcn > 0x7FFFFFFFll ? 0 : tagNr.lowest_vcn;
							for (DataRun& refRun : vecRuns) {
								refRun.vcn += llBase;
							}
							if (m_vecRuns.empty() && llBase == 0) {
								m_vecRuns = vecRuns;
								bHaveData = true;
							} else {
								m_vecRuns.insert(m_vecRuns.end(), vecRuns.begin(), vecRuns.end());
								bHaveData = true;
							}
						} else if (pErr && m_vecRuns.empty()) {
							*pErr = "decode $MFT $DATA runs: " + strRunErr;
						}
					}
				}
			} else if (tagAttr.type == kAttrAttributeList) {
				vector<uint8_t> vecList;
				if (tagAttr.non_resident == 0) {
					const AttrResident tagRes =
						ReadStruct<AttrResident>(pRec + nOff, tagAttr.length, 0);
					const size_t nBegin = static_cast<size_t>(tagRes.value_offset);
					const size_t nEnd =
						std::min<size_t>(nBegin + tagRes.value_length, tagAttr.length);
					if (nEnd > nBegin) {
						vecList.assign(pRec + nOff + nBegin, pRec + nOff + nEnd);
					}
				} else {
					const AttrNonResident tagNr =
						ReadStruct<AttrNonResident>(pRec + nOff, tagAttr.length, 0);
					if (tagNr.mapping_pairs_offset < tagAttr.length
						&& tagNr.file_size > 0
						&& tagNr.file_size <= (4u << 20))
					{
						vector<DataRun> vecListRuns;
						string strListErr;
						if (DecodeMappingPairs(pRec + nOff + tagNr.mapping_pairs_offset,
											   tagAttr.length - tagNr.mapping_pairs_offset,
											   &vecListRuns, 1u << 20, &strListErr))
						{
							const int64_t llBase =
								tagNr.lowest_vcn > 0x7FFFFFFFll ? 0 : tagNr.lowest_vcn;
							for (DataRun& refRun : vecListRuns) {
								refRun.vcn += llBase;
							}
							vecList.resize(static_cast<size_t>(tagNr.file_size));
							size_t nHint = 0;
							if (!ReadMftRuns(&m_Volume, vecListRuns, m_Vol.bytes_per_cluster, 0,
											 vecList.data(), vecList.size(), &nHint))
							{
								vecList.clear();
							}
						}
					}
				}

				size_t nPos = 0;
				while (nPos + sizeof(AttrListEntry) <= vecList.size()) {
					const AttrListEntry tagE =
						ReadStruct<AttrListEntry>(vecList.data(), vecList.size(), nPos);
					if (tagE.length < sizeof(AttrListEntry) || nPos + tagE.length > vecList.size()) {
						break;
					}
					if (tagE.type == kAttrData && tagE.frn != 0) {
						ExtentItem tagItem;
						tagItem.frn = tagE.frn & 0x0000FFFFFFFFFFFFull;
						tagItem.lowest_vcn = tagE.lowest_vcn > 0x7FFFFFFFll ? 0 : tagE.lowest_vcn;
						if (!setVisited.count(tagItem.frn)) {
							setVisited.insert(tagItem.frn);
							vecPending.push_back(tagItem);
						}
					}
					nPos += tagE.length;
				}
			}
			nOff += tagAttr.length;
		}
	};

	collect_from_record(m_vecRecordBuf.data(),
						std::min<size_t>(tagRec.bytes_in_use, m_vecRecordBuf.size()));

	for (size_t nPass = 0; nPass < 16 && !vecPending.empty(); ++nPass) {
		bool bProgress = false;
		vector<ExtentItem> vecRemain;
		for (const ExtentItem& refItem : vecPending) {
			vector<uint8_t> vecBuf;
			if (!ReadRecord(refItem.frn, &vecBuf, nullptr)) {
				vecRemain.push_back(refItem);
				continue;
			}
			if (!ApplyFixup(vecBuf.data(), vecBuf.size(), m_ulSectorSize, nullptr)) {
				continue;
			}
			ParsedRecord tagExt;
			if (!ParseFileRecord(vecBuf.data(), vecBuf.size(), refItem.frn, &tagExt, nullptr)) {
				continue;
			}
			collect_from_record(vecBuf.data(), vecBuf.size());
			bProgress = true;
		}
		vecPending.swap(vecRemain);
		if (!bProgress) {
			break;
		}
	}
	if (!bHaveData) {
		if (pErr) {
			*pErr = "$MFT record 0 has no unnamed $DATA attribute";
		}
		return false;
	}
	std::sort(m_vecRuns.begin(), m_vecRuns.end(),
			  [](const DataRun& refA, const DataRun& refB) { return refA.vcn < refB.vcn; });

	vector<DataRun> vecDedup;
	vecDedup.reserve(m_vecRuns.size());
	for (const DataRun& refRun : m_vecRuns) {
		if (!vecDedup.empty() && refRun.vcn <= vecDedup.back().vcn) {
			continue;
		}
		vecDedup.push_back(refRun);
	}
	m_vecRuns.swap(vecDedup);
	return true;
}

bool MftReader::ReadRecord(uint64_t ullFrn, vector<uint8_t>* pBuf, string* pErr)
{
	if (!m_bValid) {
		if (pErr) {
			*pErr = "MftReader: not open";
		}
		return false;
	}
	pBuf->assign(m_ulRecordSize, 0);
	if (m_bMftDataResident) {
		const size_t nOff = static_cast<size_t>(ullFrn) * m_ulRecordSize;
		if (nOff + m_ulRecordSize > m_vecResidentMft.size()) {
			if (pErr) {
				*pErr = "resident $MFT: record " + std::to_string(ullFrn) + " out of range";
			}
			return false;
		}
		std::memcpy(pBuf->data(), m_vecResidentMft.data() + nOff, m_ulRecordSize);
		return ApplyFixup(pBuf->data(), pBuf->size(), m_ulSectorSize, pErr);
	}

	const uint64_t ullByteOffset = ullFrn * m_ulRecordSize;
	const uint32_t ulCluster = m_Vol.bytes_per_cluster;

	size_t nCopied = 0;
	while (nCopied < m_ulRecordSize) {
		const uint64_t ullPos = ullByteOffset + nCopied;
		const int64_t ullVcn = static_cast<int64_t>(ullPos / ulCluster);
		const uint32_t ulInCluster = static_cast<uint32_t>(ullPos % ulCluster);
		const uint32_t ulChunk = std::min<uint32_t>(
			ulCluster - ulInCluster, static_cast<uint32_t>(m_ulRecordSize - nCopied));
		int64_t ullLcn = -1;
		bool bSparse = false;
		if (!MapVcnToLcn(m_vecRuns, ullVcn, &ullLcn, &bSparse) || bSparse) {
			++m_ullSparseRecords;
			if (pErr) {
				*pErr = "record " + std::to_string(ullFrn) + ": vcn " + std::to_string(ullVcn) +
						(bSparse ? " is sparse" : " is not mapped by $MFT $DATA runs");
			}
			return false;
		}
		const uint64_t ullPhys = static_cast<uint64_t>(ullLcn) * ulCluster + ulInCluster;
		DWORD dwGot = 0;
		if (!m_Volume.ReadAt(ullPhys, pBuf->data() + nCopied, ulChunk, &dwGot, pErr)) {
			return false;
		}
		if (dwGot < ulChunk) {
			if (pErr) {
				*pErr = "record " + std::to_string(ullFrn) + ": short read";
			}
			return false;
		}
		nCopied += ulChunk;
	}
	return ApplyFixup(pBuf->data(), pBuf->size(), m_ulSectorSize, pErr);
}

bool MftReader::ReadRecordParsed(uint64_t ullFrn, ParsedRecord* pOut, string* pErr)
{
	vector<uint8_t> vecBuf;
	if (!ReadRecord(ullFrn, &vecBuf, pErr)) {
		return false;
	}
	return ParseFileRecord(vecBuf.data(), vecBuf.size(), ullFrn, pOut, pErr);
}

bool MftReader::ReadRecordViaIoctl(uint64_t ullFrn, vector<uint8_t>* pBuf, string* pErr)
{
	NtfsFileRecordInput tagIn{};
	tagIn.frn = ullFrn;
	const DWORD dwOutSize = static_cast<DWORD>(sizeof(NtfsFileRecordOutput) + kMaxRecordSize);
	vector<uint8_t> vecOut(dwOutSize, 0);
	DWORD dwBytes = 0;
	if (!m_Volume.Ioctl(kFsctlGetNtfsFileRecord, "FSCTL_GET_NTFS_FILE_RECORD", &tagIn,
						sizeof(tagIn), vecOut.data(), dwOutSize, &dwBytes, pErr))
	{

		if (pErr) {
			char cAryBuf[80];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "FSCTL_GET_NTFS_FILE_RECORD failed %u\n",
						  static_cast<unsigned>(m_Volume.LastError()));
			*pErr = cAryBuf;
		}
		return false;
	}
	if (dwBytes < sizeof(NtfsFileRecordOutput)) {

		if (pErr) {
			char cAryBuf[80];
			std::snprintf(cAryBuf, sizeof(cAryBuf), "FSCTL_GET_NTFS_FILE_RECORD failed %u\n",
						  static_cast<unsigned>(ERROR_INVALID_DATA));
			*pErr = cAryBuf;
		}
		return false;
	}
	const NtfsFileRecordOutput tagHdr =
		ReadStruct<NtfsFileRecordOutput>(vecOut.data(), vecOut.size(), 0);
	if (tagHdr.frn != ullFrn) {
		if (pErr) {
			*pErr = "FSCTL_GET_NTFS_FILE_RECORD: frn mismatch";
		}
		return false;
	}
	if (tagHdr.length < kMinRecordSize
		|| tagHdr.length > kMaxRecordSize
		|| sizeof(NtfsFileRecordOutput) + tagHdr.length > dwBytes)
	{
		if (pErr) {
			*pErr =
				"FSCTL_GET_NTFS_FILE_RECORD: bad record length " + std::to_string(tagHdr.length);
		}
		return false;
	}
	pBuf->assign(tagHdr.length, 0);
	std::memcpy(pBuf->data(), vecOut.data() + offsetof(NtfsFileRecordOutput, data), tagHdr.length);
	return ApplyFixup(pBuf->data(), pBuf->size(), m_ulSectorSize, pErr);
}

bool MftReader::CollectNames(uint64_t ullFrn, ParsedRecord* pRec, string* pErr)
{
	if (!pRec) {
		return false;
	}
	if (pRec->attr_list_name_frns.empty()) {
		return true;
	}
	std::unordered_set<uint64_t> vecVisited;
	vecVisited.insert(ullFrn);
	size_t nBudget = 32;
	for (size_t i = 0; i < pRec->attr_list_name_frns.size() && nBudget; ++i) {
		const uint64_t ullExtFrn = pRec->attr_list_name_frns[i];
		if (!vecVisited.insert(ullExtFrn).second) {
			continue;
		}
		--nBudget;
		vector<uint8_t> vecBuf;
		if (!ReadRecord(ullExtFrn, &vecBuf, nullptr)) {
			continue;
		}
		ParsedRecord tagExt;
		if (!ParseFileRecord(vecBuf.data(), vecBuf.size(), ullExtFrn, &tagExt, nullptr)) {
			continue;
		}
		for (auto& refName : tagExt.names) {
			const bool bDup =
				std::any_of(pRec->names.begin(), pRec->names.end(), [&](const FileNameInfo& n) {
					return n.parent_frn == refName.parent_frn && n.name == refName.name;
				});
			if (!bDup) {
				pRec->names.push_back(std::move(refName));
			}
		}
	}
	(void)pErr;
	return true;
}

bool MftReader::Enumerate(const std::function<bool(uint64_t, const ParsedRecord&)>& refCb,
						  const std::atomic<bool>* pCancel, uint64_t* pScanned, uint64_t* pSkipped,
						  string* pErr)
{
	if (!m_bValid) {
		if (pErr) {
			*pErr = "MftReader::Enumerate: not open";
		}
		return false;
	}
	const uint64_t ullCount = RecordCount();
	uint64_t ullOk = 0, ullSkip = 0;
	const ULONGLONG ullProfT0 = ProfileEnabled() ? ::GetTickCount64() : 0;

	{
		wchar_t wszAryVerifyEnv[8] = {};
		if (::GetEnvironmentVariableW(L"EV_MFT_VERIFY_READ", wszAryVerifyEnv, 8) > 0) {
			constexpr size_t nKVerifyWindow = 4u << 20;
			const uint64_t ullTotalBytes = ullCount * m_ulRecordSize;
			vector<uint8_t> vecBulk(nKVerifyWindow), vecPerCluster(nKVerifyWindow);
			uint64_t ullDone = 0, ullBadWindows = 0, ullFirstBad = ~0ull;
			size_t nHint = 0;
			while (ullDone < ullTotalBytes) {
				const size_t nWant = static_cast<size_t>(
					std::min<uint64_t>(nKVerifyWindow, ullTotalBytes - ullDone));
				if (!ReadMftRuns(&m_Volume, m_vecRuns, m_Vol.bytes_per_cluster, ullDone,
								 vecBulk.data(), nWant, &nHint))
				{
					ProfileLog("verify: bulk read failed at vbyte=%llu",
							   static_cast<unsigned long long>(ullDone));
					break;
				}
				size_t nFilled = 0;
				while (nFilled < nWant) {
					const uint64_t ullPos = ullDone + nFilled;
					const int64_t ullVcn = static_cast<int64_t>(ullPos / m_Vol.bytes_per_cluster);
					int64_t ullLcn = -1;
					bool bSparse = false;
					if (!MapVcnToLcn(m_vecRuns, ullVcn, &ullLcn, &bSparse) || bSparse) {
						const size_t nLeft = static_cast<size_t>(std::min<uint64_t>(
							m_Vol.bytes_per_cluster - (ullPos % m_Vol.bytes_per_cluster),
							nWant - nFilled));
						std::memset(vecPerCluster.data() + nFilled, 0, nLeft);
						nFilled += nLeft;
						continue;
					}
					const uint64_t ullInCluster = ullPos % m_Vol.bytes_per_cluster;
					const size_t nChunk = static_cast<size_t>(std::min<uint64_t>(
						m_Vol.bytes_per_cluster - ullInCluster, nWant - nFilled));
					DWORD dwGot = 0;
					const uint64_t ullPhys =
						static_cast<uint64_t>(ullLcn) * m_Vol.bytes_per_cluster + ullInCluster;
					if (!m_Volume.ReadAt(ullPhys, vecPerCluster.data() + nFilled,
										 static_cast<DWORD>(nChunk), &dwGot, nullptr)
						|| dwGot != nChunk)
					{
						std::memset(vecPerCluster.data() + nFilled, 0, nChunk);
					}
					nFilled += nChunk;
				}
				if (std::memcmp(vecBulk.data(), vecPerCluster.data(), nWant) != 0) {
					++ullBadWindows;
					if (ullFirstBad == ~0ull) {
						ullFirstBad = ullDone;
					}
				}
				ullDone += nWant;
			}
			ProfileLog("verify bulk-vs-cluster windows=%llu bad=%llu first_bad_vbyte=%llu",
					   static_cast<unsigned long long>(ullTotalBytes / nKVerifyWindow),
					   static_cast<unsigned long long>(ullBadWindows),
					   static_cast<unsigned long long>(ullFirstBad));
		}
	}
	size_t nProfExtRecs = 0;

	struct ExtInfo {
		std::vector<FileNameInfo> m_vecNames;
		uint64_t m_ullDataSize = 0;
	};
	std::unordered_map<uint64_t, ExtInfo> vecExtNames;

	const auto stream = [&](bool bCountSkips, bool bExtensionOnly,
							const std::function<bool(uint64_t, ParsedRecord&)>& refVisit) -> void {
		constexpr size_t nKWindow = 4u << 20;
		const uint64_t ullTotalBytes = ullCount * m_ulRecordSize;
		vector<uint8_t> vecBuf(nKWindow);
		uint64_t ullDoneBytes = 0;
		size_t nReadHint = 0;
		while (ullDoneBytes < ullTotalBytes) {
			if (pCancel && pCancel->load(std::memory_order_relaxed)) {
				return;
			}
			size_t nWant =
				static_cast<size_t>(std::min<uint64_t>(nKWindow, ullTotalBytes - ullDoneBytes));

			if (!ReadMftRuns(&m_Volume, m_vecRuns, m_Vol.bytes_per_cluster, ullDoneBytes,
							 vecBuf.data(), nWant, &nReadHint))
			{
				std::memset(vecBuf.data(), 0, nWant);
			}
			const uint64_t ullBaseFrn = ullDoneBytes / m_ulRecordSize;
			const size_t nRecords = static_cast<size_t>(nWant / m_ulRecordSize);
			for (size_t k = 0; k < nRecords; ++k) {
				const uint64_t ullFrn = ullBaseFrn + k;
				if (ullFrn >= ullCount) {
					break;
				}

				if (ullFrn < 0x10 && ullFrn != 0x05) {
					continue;
				}
				uint8_t* pRecord = vecBuf.data() + k * m_ulRecordSize;
				if (bExtensionOnly) {
					uint32_t ulMagic = 0;
					std::memcpy(&ulMagic, pRecord, 4);
					if (ulMagic != 0x454C4946u) {
						continue;
					}
					uint64_t ullBaseField = 0;
					std::memcpy(&ullBaseField, pRecord + 0x20, 8);
					if ((ullBaseField & 0x0000FFFFFFFFFFFFull) == 0) {
						continue;
					}
				}
				if (!ApplyFixup(pRecord, m_ulRecordSize, m_ulSectorSize, nullptr)) {
					if (bCountSkips) {
						++ullSkip;
					}
					continue;
				}
				ParsedRecord tagRec;
				if (!ParseFileRecord(pRecord, m_ulRecordSize, ullFrn, &tagRec, nullptr)) {
					if (bCountSkips) {
						++ullSkip;
					}
					continue;
				}
				if (!tagRec.in_use) {
					if (bCountSkips) {
						++ullSkip;
					}
					continue;
				}
				if (!refVisit(ullFrn, tagRec)) {
					return;
				}
			}
			ullDoneBytes += nWant;
		}
	};

	const ULONGLONG ullProfTPass1 = ProfileEnabled() ? ::GetTickCount64() : 0;
	stream(false, true, [&](uint64_t ullFrn, ParsedRecord& refRec) -> bool {
		(void)ullFrn;
		if (!refRec.is_extension || refRec.base_frn == 0) {
			return true;
		}
		++nProfExtRecs;
		const uint64_t ullBase = refRec.base_frn & 0x0000FFFFFFFFFFFFull;
		ExtInfo& refDst = vecExtNames[ullBase];

		if (refRec.has_data && !refRec.is_directory && refRec.data_size > refDst.m_ullDataSize) {
			refDst.m_ullDataSize = refRec.data_size;
		}
		for (const auto& n : refRec.names) {
			if (n.name.empty()) {
				continue;
			}
			const bool bDup = std::any_of(
				refDst.m_vecNames.begin(), refDst.m_vecNames.end(), [&](const FileNameInfo& refX) {
					return refX.parent_frn == n.parent_frn && refX.name == n.name;
				});
			if (!bDup) {
				refDst.m_vecNames.push_back(n);
			}
		}
		return true;
	});

	const ULONGLONG ullProfTPass2 = ProfileEnabled() ? ::GetTickCount64() : 0;
	if (ullProfT0) {
		ProfileLog("pass1(ext-scan) ms=%llu ext_recs=%zu ext_map=%zu records=%llu",
				   static_cast<unsigned long long>(ullProfTPass2 - ullProfTPass1), nProfExtRecs,
				   vecExtNames.size(), static_cast<unsigned long long>(ullCount));
	}
	stream(true, false, [&](uint64_t ullFrn, ParsedRecord& refRec) -> bool {
		if (refRec.is_extension) {
			return true;
		}
		auto tagIt = vecExtNames.find(ullFrn);
		if (tagIt != vecExtNames.end()) {
			if (!refRec.is_directory && tagIt->second.m_ullDataSize > refRec.data_size) {
				refRec.data_size = tagIt->second.m_ullDataSize;
			}
			for (const auto& n : tagIt->second.m_vecNames) {
				const bool bDup = std::any_of(
					refRec.names.begin(), refRec.names.end(), [&](const FileNameInfo& refX) {
						return refX.parent_frn == n.parent_frn && refX.name == n.name;
					});
				if (!bDup) {
					refRec.names.push_back(n);
				}
			}
			vecExtNames.erase(tagIt);
		}
		CollectNames(ullFrn, &refRec, nullptr);
		++ullOk;
		if (refCb && !refCb(ullFrn, refRec)) {
			return false;
		}
		return true;
	});

	if (ullProfT0) {
		const ULONGLONG ullTEnd = ::GetTickCount64();
		ProfileLog(
			"pass2(base+insert) ms=%llu ok=%llu skip=%llu leftover_ext=%zu total_enum_ms=%llu",
			static_cast<unsigned long long>(ullTEnd - ullProfTPass2),
			static_cast<unsigned long long>(ullOk), static_cast<unsigned long long>(ullSkip),
			vecExtNames.size(), static_cast<unsigned long long>(ullTEnd - ullProfT0));
	}
	if (pScanned) {
		*pScanned = ullOk;
	}
	if (pSkipped) {
		*pSkipped = ullSkip;
	}
	return true;
}

}
