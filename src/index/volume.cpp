#include "ev/index.h"
#include "ev/index_ntfs.h"
#include "ev/config.h"

#include <winioctl.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>

namespace ev::index {
namespace {

template <size_t N> void CopyWide(wchar_t (&refDst)[N], wstring_view wstrViewSrc)
{
	const size_t n = std::min(wstrViewSrc.size(), N - 1);
	if (n) {
		std::memcpy(refDst, wstrViewSrc.data(), n * sizeof(wchar_t));
	}
	refDst[n] = L'\0';
}

bool GetVolumeMounts(const wstring& refVolumePath, vector<wstring>* pOut)
{
	pOut->clear();
	DWORD dwNeed = 0;
	wchar_t wszArySmall[2] = {0};
	::SetLastError(ERROR_SUCCESS);
	if (::GetVolumePathNamesForVolumeNameW(refVolumePath.c_str(), wszArySmall, 2, &dwNeed)
		|| ::GetLastError() == ERROR_MORE_DATA)
	{
		if (dwNeed <= 2) {
			return true;
		}
		vector<wchar_t> vecBuf(dwNeed + 2, L'\0');
		if (::GetVolumePathNamesForVolumeNameW(refVolumePath.c_str(), vecBuf.data(), dwNeed + 2,
											   &dwNeed))
		{
			const wchar_t* lpcwszP = vecBuf.data();
			while (*lpcwszP) {
				pOut->emplace_back(lpcwszP);
				lpcwszP += wcslen(lpcwszP) + 1;
			}
			return true;
		}
	}

	return false;
}

}

wstring FormatWin32Error(DWORD dwErr)
{
	wstring wstrText;
	wchar_t* pBuf = nullptr;
	const DWORD dwN = ::FormatMessageW(
		FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr, dwErr, 0, reinterpret_cast<wchar_t*>(&pBuf), 0, nullptr);
	if (dwN && pBuf) {
		wstrText.assign(pBuf, dwN);
		::LocalFree(pBuf);
	}
	while (!wstrText.empty()
		&& (wstrText.back() == L'\r'
		|| wstrText.back() == L'\n'
		|| wstrText.back() == L' '))
	{
		wstrText.pop_back();
	}
	if (wstrText.empty()) {
		wstrText = L"unknown error";
	}
	wchar_t wszArySuffix[24];
	std::swprintf(wszArySuffix, 24, L" (%lu)", static_cast<unsigned long>(dwErr));
	return wstrText + wszArySuffix;
}

namespace ntfs {

VolumeHandle::~VolumeHandle()
{
	Close();
}

bool IsVolumeMounted(HANDLE hH)
{
	DWORD dwBytes = 0;
	if (::DeviceIoControl(hH, 0x00090028u, nullptr, 0, nullptr, 0, &dwBytes, nullptr)) {
		return true;
	}
	return ::GetLastError() == ERROR_INVALID_FUNCTION;
}

bool VolumeHandle::OpenPath(const wstring& refPath, DWORD dwAccess, string* pErr, bool bOverlapped)
{
	Close();

	m_wstrPath = refPath;
	if (!m_wstrPath.empty()) {
		if (m_wstrPath.size() >= 4 && m_wstrPath.compare(0, 4, L"\\\\.\\") == 0) {
			while (m_wstrPath.size() > 1
				&& (m_wstrPath.back() == L'\\'
				|| m_wstrPath.back() == L'/'))
			{
				m_wstrPath.pop_back();
			}
		} else if (m_wstrPath.size() >= 4 && m_wstrPath.compare(0, 4, L"\\\\?\\") == 0) {

		} else if (m_wstrPath.size() >= 2 && m_wstrPath[1] == L':') {
			wchar_t wszAryDevBuf[16];
			std::swprintf(wszAryDevBuf, 16, L"\\\\.\\%c:", m_wstrPath[0]);
			m_wstrPath = wszAryDevBuf;
		}
	}
	if (m_wstrPath.empty()) {
		m_dwLastError = ERROR_INVALID_PARAMETER;
		m_strLastErrorText = "empty volume path";
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	const DWORD dwFlags = bOverlapped ? FILE_FLAG_OVERLAPPED : 0;
	m_hHandle = ::CreateFileW(m_wstrPath.c_str(), dwAccess, FILE_SHARE_READ | FILE_SHARE_WRITE,
							  nullptr, OPEN_EXISTING, dwFlags, nullptr);
	if (m_hHandle == INVALID_HANDLE_VALUE) {
		m_dwLastError = ::GetLastError();
		char cAryBuf[512];
		std::snprintf(cAryBuf, sizeof(cAryBuf),
					  "CreateFileW(): GetLastError(): %lu: Failed to open volume %s\n",
					  static_cast<unsigned long>(m_dwLastError), WideToUtf8(m_wstrPath).c_str());
		m_strLastErrorText = cAryBuf;
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}

	const bool bDevicePath =
		m_wstrPath.compare(0, 8, L"\\\\?\\volu") == 0 || m_wstrPath.compare(0, 4, L"\\\\.\\") == 0;
	if (bDevicePath && !IsVolumeMounted(m_hHandle)) {
		m_dwLastError = ::GetLastError();
		char cAryBuf[512];
		std::snprintf(cAryBuf, sizeof(cAryBuf), "volume %s is locked or not mounted.\n",
					  WideToUtf8(m_wstrPath).c_str());
		m_strLastErrorText = cAryBuf;
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		::CloseHandle(m_hHandle);
		m_hHandle = INVALID_HANDLE_VALUE;
		return false;
	}
	m_bOverlapped = bOverlapped;
	if (m_bOverlapped) {
		m_hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!m_hEvent) {
			m_dwLastError = ::GetLastError();
			m_strLastErrorText = "CreateEventW(): " + WideToUtf8(FormatWin32Error(m_dwLastError));
			if (pErr) {
				*pErr = m_strLastErrorText;
			}
			::CloseHandle(m_hHandle);
			m_hHandle = INVALID_HANDLE_VALUE;
			return false;
		}
	}
	m_dwLastError = 0;
	m_strLastErrorText.clear();
	return true;
}

void VolumeHandle::Close()
{
	if (m_hHandle != INVALID_HANDLE_VALUE) {
		::CloseHandle(m_hHandle);
		m_hHandle = INVALID_HANDLE_VALUE;
	}
	if (m_hEvent) {
		::CloseHandle(m_hEvent);
		m_hEvent = nullptr;
	}
	m_bOverlapped = false;
}

bool VolumeHandle::Ioctl(DWORD dwCode, const char* pOp, const void* pIn, DWORD dwInLen, void* pOut,
						 DWORD dwOutLen, DWORD* dwPBytes, string* pErr, DWORD dwWaitMs)
{
	std::lock_guard<std::mutex> tagLock(m_IoMu);
	auto fail = [&](DWORD dwE) {
		m_dwLastError = dwE;
		char cAryCodeText[16];
		std::snprintf(cAryCodeText, sizeof(cAryCodeText), "0x%08lX",
					  static_cast<unsigned long>(dwCode));
		m_strLastErrorText = "DeviceIoControl(" + WideToUtf8(m_wstrPath) + "," + (pOp ? pOp : "?") +
							 "," + cAryCodeText + "): " + WideToUtf8(FormatWin32Error(dwE));
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	};
	if (m_hHandle == INVALID_HANDLE_VALUE) {
		m_dwLastError = ERROR_INVALID_HANDLE;
		m_strLastErrorText = "Ioctl: volume handle is not open";
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	if (!m_bOverlapped) {
		DWORD dwReturned = 0;
		::SetLastError(ERROR_SUCCESS);
		const BOOL bOk = ::DeviceIoControl(m_hHandle, dwCode, const_cast<void*>(pIn), dwInLen, pOut,
										   dwOutLen, &dwReturned, nullptr);
		if (!bOk) {
			return fail(::GetLastError());
		}
		m_dwLastError = 0;
		m_strLastErrorText.clear();
		if (dwPBytes) {
			*dwPBytes = dwReturned;
		}
		return true;
	}

	if (!m_hEvent) {
		m_dwLastError = ERROR_INVALID_HANDLE;
		m_strLastErrorText = "Ioctl: overlapped volume handle has no event";
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	::ResetEvent(m_hEvent);
	OVERLAPPED tagOv{};
	tagOv.hEvent = m_hEvent;
	DWORD dwReturned = 0;
	::SetLastError(ERROR_SUCCESS);
	BOOL bOk = ::DeviceIoControl(m_hHandle, dwCode, const_cast<void*>(pIn), dwInLen, pOut, dwOutLen,
								 &dwReturned, &tagOv);
	DWORD dwLast = ::GetLastError();
	if (!bOk && dwLast == ERROR_IO_PENDING) {
		const DWORD dwW = ::WaitForSingleObject(m_hEvent, dwWaitMs);
		if (dwW == WAIT_TIMEOUT) {
			::CancelIoEx(m_hHandle, &tagOv);
			::WaitForSingleObject(m_hEvent, INFINITE);
			DWORD dwIgnored = 0;
			::GetOverlappedResult(m_hHandle, &tagOv, &dwIgnored, FALSE);

			m_dwLastError = ERROR_OPERATION_ABORTED;
			m_strLastErrorText = "DeviceIoControl: wait timeout (";
			m_strLastErrorText += (pOp ? pOp : "?");
			m_strLastErrorText += ")";
			if (pErr) {
				*pErr = m_strLastErrorText;
			}
			return false;
		}
		if (dwW != WAIT_OBJECT_0) {
			return fail(::GetLastError());
		}
		DWORD dwTransferred = 0;
		if (!::GetOverlappedResult(m_hHandle, &tagOv, &dwTransferred, FALSE)) {
			return fail(::GetLastError());
		}
		dwReturned = dwTransferred;
		bOk = TRUE;
	} else if (!bOk) {
		return fail(dwLast);
	} else {

		DWORD dwTransferred = 0;
		if (::GetOverlappedResult(m_hHandle, &tagOv, &dwTransferred, FALSE)) {
			dwReturned = dwTransferred;
		}
	}
	m_dwLastError = 0;
	m_strLastErrorText.clear();
	if (dwPBytes) {
		*dwPBytes = dwReturned;
	}
	return true;
}

bool VolumeHandle::ReadAt(uint64_t ullOffset, void* pBuf, DWORD dwLen, DWORD* dwPGot, string* pErr)
{

	std::lock_guard<std::mutex> tagLock(m_IoMu);
	if (m_hHandle == INVALID_HANDLE_VALUE) {
		m_dwLastError = ERROR_INVALID_HANDLE;
		m_strLastErrorText = "ReadAt: volume handle is not open";
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	if (m_bOverlapped) {

		if (!m_hEvent) {
			m_dwLastError = ERROR_INVALID_HANDLE;
			m_strLastErrorText = "ReadAt: overlapped volume handle has no event";
			if (pErr) {
				*pErr = m_strLastErrorText;
			}
			return false;
		}
		::ResetEvent(m_hEvent);
		OVERLAPPED tagOv{};
		tagOv.hEvent = m_hEvent;
		tagOv.Offset = static_cast<DWORD>(ullOffset & 0xFFFFFFFFull);
		tagOv.OffsetHigh = static_cast<DWORD>(ullOffset >> 32);
		DWORD dwGotOv = 0;
		::SetLastError(ERROR_SUCCESS);
		BOOL bOkOv = ::ReadFile(m_hHandle, pBuf, dwLen, &dwGotOv, &tagOv);
		const DWORD dwErrOv = ::GetLastError();
		if (!bOkOv && dwErrOv == ERROR_IO_PENDING) {
			if (::WaitForSingleObject(m_hEvent, INFINITE) != WAIT_OBJECT_0) {
				m_dwLastError = ::GetLastError();
				m_strLastErrorText = "ReadAt: wait failed";
				if (pErr) {
					*pErr = m_strLastErrorText;
				}
				return false;
			}
			if (!::GetOverlappedResult(m_hHandle, &tagOv, &dwGotOv, FALSE)) {
				m_dwLastError = ::GetLastError();
				m_strLastErrorText = "ReadAt: GetOverlappedResult";
				if (pErr) {
					*pErr = m_strLastErrorText;
				}
				return false;
			}
		} else if (!bOkOv) {
			m_dwLastError = dwErrOv;
			m_strLastErrorText = "ReadFile(overlapped)";
			if (pErr) {
				*pErr = m_strLastErrorText;
			}
			return false;
		}
		if (dwPGot) {
			*dwPGot = dwGotOv;
		}
		m_dwLastError = 0;
		m_strLastErrorText.clear();
		return true;
	}
	LARGE_INTEGER tagPos;
	tagPos.QuadPart = static_cast<LONGLONG>(ullOffset);
	if (!::SetFilePointerEx(m_hHandle, tagPos, nullptr, FILE_BEGIN)) {
		m_dwLastError = ::GetLastError();
		m_strLastErrorText = "SetFilePointerEx(0x" + std::to_string(ullOffset) +
							 "): " + WideToUtf8(FormatWin32Error(m_dwLastError));
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	DWORD dwRead = 0;
	if (!::ReadFile(m_hHandle, pBuf, dwLen, &dwRead, nullptr)) {
		m_dwLastError = ::GetLastError();
		m_strLastErrorText = "ReadFile(offset=0x" + std::to_string(ullOffset) +
							 ", len=" + std::to_string(dwLen) +
							 "): " + WideToUtf8(FormatWin32Error(m_dwLastError));
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	if (dwPGot) {
		*dwPGot = dwRead;
	}
	return true;
}

bool VolumeHandle::QueryNtfsVolumeData(NtfsVolumeData* pOut, string* pErr)
{
	if (!pOut) {
		return false;
	}
	DWORD dwBytes = 0;
	if (!Ioctl(kFsctlGetNtfsVolumeData, "FSCTL_GET_NTFS_VOLUME_DATA", nullptr, 0, pOut,
			   sizeof(*pOut), &dwBytes, pErr))
	{
		return false;
	}
	if (dwBytes < sizeof(*pOut) - 8) {
		m_dwLastError = ERROR_INVALID_DATA;
		m_strLastErrorText = "FSCTL_GET_NTFS_VOLUME_DATA returned " + std::to_string(dwBytes) +
							 " bytes, expected " + std::to_string(sizeof(*pOut));
		if (pErr) {
			*pErr = m_strLastErrorText;
		}
		return false;
	}
	return true;
}

bool VolumeHandle::QueryUsnJournal(UsnJournalData* pOut, string* pErr, bool* pNoJournal)
{
	if (pNoJournal) {
		*pNoJournal = false;
	}
	if (!pOut) {
		return false;
	}
	DWORD dwBytes = 0;
	UsnJournalData tagData{};
	::SetLastError(ERROR_SUCCESS);
	if (Ioctl(kFsctlQueryUsnJournal, "FSCTL_QUERY_USN_JOURNAL", nullptr, 0, &tagData, 56, &dwBytes,
			  nullptr))
	{
		*pOut = tagData;
		return true;
	}
	const DWORD dwE = m_dwLastError;

	if (dwE == ERROR_JOURNAL_DELETE_IN_PROGRESS || dwE == ERROR_JOURNAL_NOT_ACTIVE) {
		if (pNoJournal) {
			*pNoJournal = true;
		}
		if (pErr) {
			pErr->clear();
		}
		return false;
	}
	if (pErr) {
		*pErr = m_strLastErrorText;
	}
	return false;
}

}

bool IsRefsFileSystem(wstring_view wstrFsName)
{
	if (wstrFsName.size() != 4) {
		return false;
	}
	return ::_wcsnicmp(wstrFsName.data(), L"ReFS", 4) == 0;
}

VolumeEnumOptions LoadVolumeEnumOptionsFromIni(const wstring& ini_path)
{
	VolumeEnumOptions tagOpt;
	core::IniFile tagIni;
	bool bMissing = false;
	if (!tagIni.LoadFromFile(ini_path, &bMissing)) {
		return tagOpt;
	}
	tagOpt.include_refs_fixed_volumes = tagIni.GetBool(
		L"Everything", L"auto_include_fixed_refs_volumes", tagOpt.include_refs_fixed_volumes);
	tagOpt.include_refs_removable_volumes =
		tagIni.GetBool(L"Everything", L"auto_include_removable_refs_volumes",
					   tagOpt.include_refs_removable_volumes);

	const wstring wstrRoots = tagIni.GetString(L"Everything", L"refs_volume_roots", L"");
	auto add_item = [&](const wstring& wstrRaw) {
		const size_t b = wstrRaw.find_first_not_of(L" \t\r\n");
		const size_t e = wstrRaw.find_last_not_of(L" \t\r\n");
		if (b != wstring::npos) {
			tagOpt.refs_volume_roots.push_back(wstrRaw.substr(b, e - b + 1));
		}
	};
	if (wstrRoots.find(L'"') != wstring::npos) {
		size_t pos = 0;
		while (pos < wstrRoots.size()) {
			const size_t open = wstrRoots.find(L'"', pos);
			if (open == wstring::npos) {
				break;
			}
			const size_t close = wstrRoots.find(L'"', open + 1);
			if (close == wstring::npos) {
				break;
			}
			wstring wstrItem;
			const wstring wstrRaw = wstrRoots.substr(open + 1, close - open - 1);
			for (size_t k = 0; k < wstrRaw.size(); ++k) {
				if (wstrRaw[k] == L'\\' && k + 1 < wstrRaw.size()) {
					++k;
					wstrItem.push_back(wstrRaw[k]);
				} else {
					wstrItem.push_back(wstrRaw[k]);
				}
			}
			add_item(wstrItem);
			pos = close + 1;
		}
	} else {
		size_t start = 0;
		while (start <= wstrRoots.size()) {
			const size_t pos = wstrRoots.find(L';', start);
			const size_t end = (pos == wstring::npos) ? wstrRoots.size() : pos;
			add_item(wstrRoots.substr(start, end - start));
			if (pos == wstring::npos) {
				break;
			}
			start = pos + 1;
		}
	}
	return tagOpt;
}

bool IsReFsVolumeIncludedByOptions(const Volume& refV, const VolumeEnumOptions& refOpt)
{
	if (!refV.refs) {
		return true;
	}
	if (refV.kind == VolumeKind::kFixed && !refOpt.include_refs_fixed_volumes) {
		return false;
	}
	if (refV.kind == VolumeKind::kRemovable && !refOpt.include_refs_removable_volumes) {
		return false;
	}
	if (refOpt.refs_volume_roots.empty()) {
		return true;
	}
	wstring wstrRoot = refV.root_path[0] ? wstring(refV.root_path) : wstring(refV.mount_path);
	for (const wstring& wstrPrefix : refOpt.refs_volume_roots) {
		if (wstrPrefix.empty() || wstrRoot.size() < wstrPrefix.size()) {
			continue;
		}
		if (::_wcsnicmp(wstrRoot.c_str(), wstrPrefix.c_str(), wstrPrefix.size()) == 0) {
			return true;
		}
	}
	return false;
}

wstring VolumeDisplayName(const Volume& refV)
{
	wstring wstrName;
	if (refV.root_path[0]) {
		wstrName = refV.root_path;
		if (!wstrName.empty() && wstrName.back() == L'\\') {
			wstrName.pop_back();
		}
	} else {
		wstrName = refV.mount_path;
	}
	wstrName += L" (";

	wstrName += refV.refs ? L"ReFS" : (refV.ntfs ? L"NTFS" : L"non-NTFS");
	wstrName += L", ";

	switch (refV.kind) {
	case VolumeKind::kFixed:
		wstrName += L"fixed";
		break;
	case VolumeKind::kRemovable:
		wstrName += L"removable";
		break;
	case VolumeKind::kNetwork:
		wstrName += L"network";
		break;
	case VolumeKind::kCdRom:
		wstrName += L"cdrom";
		break;
	case VolumeKind::kRam:
		wstrName += L"ram";
		break;
	case VolumeKind::kOther:
		wstrName += L"other";
		break;
	default:
		wstrName += L"unknown";
		break;
	}
	wstrName += L")";
	return wstrName;
}

vector<Volume> EnumerateVolumes(const VolumeEnumOptions& refOpt)
{
	vector<Volume> vecResult;

	wchar_t wszAryVolumeName[MAX_PATH + 1] = {0};
	HANDLE hFind = ::FindFirstVolumeW(wszAryVolumeName, static_cast<DWORD>(MAX_PATH + 1));
	if (hFind == INVALID_HANDLE_VALUE) {
		return vecResult;
	}

	do {
		Volume tagV{};
		std::memset(&tagV, 0, sizeof(tagV));
		CopyWide(tagV.mount_path, wszAryVolumeName);

		vector<wstring> wstrMounts;
		GetVolumeMounts(wszAryVolumeName, &wstrMounts);

		wstring wstrBest;
		for (const auto& refM : wstrMounts) {
			if (!(refM.size() >= 2 && refM[1] == L':' && (refM.size() == 2 || refM[2] == L'\\'))) {
				continue;
			}
			if (wstrBest.empty() || refM.size() < wstrBest.size()) {
				wstrBest = refM;
			}
		}
		if (wstrBest.empty() && !wstrMounts.empty()) {
			wstrBest = wstrMounts.front();
		}
		CopyWide(tagV.root_path, wstrBest);
		tagV.mounted = !wstrMounts.empty();

		const wstring wstrProbePath = !wstrBest.empty() ? wstrBest : wstring(wszAryVolumeName);
		UINT nDriveType = ::GetDriveTypeW(wstrProbePath.c_str());
		tagV.drive_type = nDriveType;
		switch (nDriveType) {
		case DRIVE_FIXED:
			tagV.kind = VolumeKind::kFixed;
			break;
		case DRIVE_REMOVABLE:
			tagV.kind = VolumeKind::kRemovable;
			break;
		case DRIVE_REMOTE:
			tagV.kind = VolumeKind::kNetwork;
			break;
		case DRIVE_CDROM:
			tagV.kind = VolumeKind::kCdRom;
			break;
		case DRIVE_RAMDISK:
			tagV.kind = VolumeKind::kRam;
			break;
		default:
			tagV.kind = VolumeKind::kOther;
			break;
		}
		tagV.removable = (nDriveType == DRIVE_REMOVABLE);
		tagV.network = (nDriveType == DRIVE_REMOTE);

		{
			wchar_t wszAryFsName[MAX_PATH + 1] = {0};
			DWORD dwMntSerial = 0, dwMaxComponent = 0, dwFsFlags = 0;
			if (::GetVolumeInformationW(wstrProbePath.c_str(), nullptr, 0, &dwMntSerial,
										&dwMaxComponent, &dwFsFlags, wszAryFsName, MAX_PATH))
			{
				tagV.serial = dwMntSerial;
				tagV.ntfs = ::_wcsicmp(wszAryFsName, L"NTFS") == 0;
				tagV.refs = IsRefsFileSystem(wszAryFsName);
			}
			ULARGE_INTEGER tagFreeForCaller{}, tagTotal{}, tagTotalFree{};
			if (::GetDiskFreeSpaceExW(wstrProbePath.c_str(), &tagFreeForCaller, &tagTotal,
									  &tagTotalFree))
			{
				tagV.total_bytes = tagTotal.QuadPart;
				tagV.free_bytes = tagTotalFree.QuadPart;
			}
			DWORD dwSectorsPerCluster = 0, dwBytesPerSector = 0, dwFreeClusters = 0,
				  dwTotalClusters = 0;
			if (::GetDiskFreeSpaceW(wstrProbePath.c_str(), &dwSectorsPerCluster, &dwBytesPerSector,
									&dwFreeClusters, &dwTotalClusters))
			{
				tagV.bytes_per_sector = dwBytesPerSector;
				tagV.bytes_per_cluster = dwSectorsPerCluster * dwBytesPerSector;
			}
		}

		tagV.bytes_per_record = 1024;
		if (refOpt.probe_ntfs && (tagV.ntfs || tagV.refs)) {
			ntfs::VolumeHandle tagHandle;
			string strOpenErr;
			if (tagHandle.OpenPath(wstrProbePath, GENERIC_READ, &strOpenErr)) {
				if (tagV.ntfs) {
					ntfs::NtfsVolumeData tagNv{};
					string strIoctlErr;
					if (tagHandle.QueryNtfsVolumeData(&tagNv, &strIoctlErr)) {
						if (tagNv.bytes_per_sector) {
							tagV.bytes_per_sector = tagNv.bytes_per_sector;
						}
						if (tagNv.bytes_per_cluster) {
							tagV.bytes_per_cluster = tagNv.bytes_per_cluster;
						}
						if (tagNv.bytes_per_record) {
							tagV.bytes_per_record = tagNv.bytes_per_record;
						}
						if (tagNv.total_clusters && tagNv.bytes_per_cluster) {
							tagV.total_bytes = tagNv.total_clusters * tagNv.bytes_per_cluster;
						}
						if (tagNv.serial) {
							tagV.serial = tagNv.serial;
						}
						tagV.sector_probe_error = 0;
					} else {
						tagV.sector_probe_error = tagHandle.LastError();
					}
				}
				ntfs::UsnJournalData tagUj{};
				bool bNoJournal = false;
				string strUsnErr;
				if (tagHandle.QueryUsnJournal(&tagUj, &strUsnErr, &bNoJournal)) {
					tagV.journal_enabled = true;
					tagV.journal_id = tagUj.journal_id;
					tagV.first_usn = tagUj.first_usn;
					tagV.next_usn = static_cast<uint64_t>(tagUj.next_usn);
				} else if (bNoJournal) {
					tagV.journal_enabled = false;
				} else if (!tagV.sector_probe_error) {
					tagV.sector_probe_error = tagHandle.LastError();
				}
			} else {
				tagV.sector_probe_error = tagHandle.LastError();
			}
		}

		tagV.indexable = tagV.mounted
			&& (tagV.ntfs
			|| tagV.refs)
			&& !tagV.network
			&& (tagV.kind == VolumeKind::kFixed
			|| (refOpt.include_removable
			&& tagV.kind == VolumeKind::kRemovable));

		if (tagV.refs && !IsReFsVolumeIncludedByOptions(tagV, refOpt)) {
			continue;
		}
		if (tagV.ntfs && !refOpt.include_ntfs) {
			continue;
		}

		if (tagV.network && !refOpt.include_network) {
			continue;
		}
		if (tagV.kind == VolumeKind::kCdRom && !refOpt.include_cdrom) {
			continue;
		}
		if (tagV.kind == VolumeKind::kRemovable && !refOpt.include_removable) {
			continue;
		}

		vecResult.push_back(tagV);
	} while (::FindNextVolumeW(hFind, wszAryVolumeName, static_cast<DWORD>(MAX_PATH + 1)));

	::FindVolumeClose(hFind);

	std::stable_sort(vecResult.begin(), vecResult.end(),
					 [](const Volume& refA, const Volume& refB) {
						 const bool bAd = refA.root_path[0] != 0, bBd = refB.root_path[0] != 0;
						 if (bAd != bBd) {
						 	return bAd;
						 }
						 return wcscmp(refA.root_path, refB.root_path) < 0;
					 });
	return vecResult;
}

namespace ntfs {}

}
