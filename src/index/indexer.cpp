#include "ev/index.h"

#include "ev/service.h"
#include "ev/index_ntfs.h"
#include "ev/cmdline.h"
#include "ev/config.h"
#include "ev/diag.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ev::index {
namespace {

constexpr uint32_t kMinPollIntervalMs = 1000;
constexpr int kUsnWaitTimeoutMs = 30000;
constexpr uint64_t kUsnProgressMask = 0xFFF; // publish progress every 4096 entries
constexpr uint64_t kMftProgressMask = 0x3FF; // publish progress every 1024 entries

bool TraceEnabled()
{
	static const int nEnabled =
		(::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
	return nEnabled != 0;
}

void Trace(const char* pFmt, ...)
{
	if (!TraceEnabled()) {
		return;
	}
	const char* pPath = "C:\\evtmp\\evtrace.log";

	static int nTraceTokens = 25;
	static long long ullTraceWindow = 0;
	const long long ullNowMs = static_cast<long long>(::GetTickCount64());
	if (ullNowMs - ullTraceWindow >= 1000) {
		ullTraceWindow = ullNowMs;
		nTraceTokens = 25;
	}
	if (nTraceTokens-- <= 0) {
		return;
	}
	FILE* pF = std::fopen(pPath, "a");
	if (!pF) {
		return;
	}
	va_list tagAp;
	va_start(tagAp, pFmt);
	std::fprintf(pF, "[t=%llu] ", static_cast<unsigned long long>(::GetTickCount64()));
	std::vfprintf(pF, pFmt, tagAp);
	va_end(tagAp);
	std::fputc('\n', pF);
	std::fclose(pF);
}

constexpr uint64_t kFiletimeUnixEpoch = 116444736000000000ull;

uint64_t QueryRefsRootFileId(const Volume& refVol)
{
	struct FileIdInfoLocal {
		ULONGLONG m_ullVolumeSerial;
		UCHAR m_FileId[16];
	};
	const std::wstring wstrRoot =
		refVol.root_path[0] ? std::wstring(refVol.root_path) : std::wstring(refVol.mount_path);
	HANDLE hRoot =
		::CreateFileW(wstrRoot.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
					  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (hRoot == INVALID_HANDLE_VALUE) {
		return 0;
	}
	uint64_t ullId = 0;
	HMODULE hKernel = ::GetModuleHandleW(L"kernel32.dll");
	if (hKernel) {
		using PFN_GetFileInformationByHandleEx = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
		const auto pFn = reinterpret_cast<PFN_GetFileInformationByHandleEx>(
			::GetProcAddress(hKernel, "GetFileInformationByHandleEx"));
		if (pFn) {
			FileIdInfoLocal tagInfo{};

			if (pFn(hRoot, 18, &tagInfo, sizeof(tagInfo))) {
				std::memcpy(&ullId, tagInfo.m_FileId, sizeof(ullId));
			}
		}
	}
	::CloseHandle(hRoot);
	return ullId;
}

void ApplyExcludeFilterFromIni(Index* pIndex)
{
	if (!pIndex) {
		return;
	}
	const core::CommandLine tagCmd = core::CommandLine::Parse(::GetCommandLineW());
	const core::ConfigLocation tagLoc = core::ResolveConfigLocation(
		tagCmd.Value(core::SwitchId::Config), tagCmd.Value(core::SwitchId::Instance),
		tagCmd.Has(core::SwitchId::NoDb), false);
	core::IniFile tagIni;
	bool bMissing = false;
	tagIni.LoadFromFile(tagLoc.ini_path, &bMissing);

	auto split_list = [](const wstring& wstrValue, vector<wstring>* pOut) {
		auto add_item = [pOut](const wstring& wstrRaw) {
			const size_t b = wstrRaw.find_first_not_of(L" \t\r\n");
			const size_t e = wstrRaw.find_last_not_of(L" \t\r\n");
			if (b != wstring::npos) {
				pOut->push_back(wstrRaw.substr(b, e - b + 1));
			}
		};
		if (wstrValue.find(L'"') != wstring::npos) {
			size_t pos = 0;
			while (pos < wstrValue.size()) {
				const size_t open = wstrValue.find(L'"', pos);
				if (open == wstring::npos) {
					break;
				}
				const size_t close = wstrValue.find(L'"', open + 1);
				if (close == wstring::npos) {
					break;
				}

				wstring wstrItem;
				const wstring wstrRaw = wstrValue.substr(open + 1, close - open - 1);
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
			return;
		}
		size_t start = 0;
		while (start <= wstrValue.size()) {
			const size_t pos = wstrValue.find(L';', start);
			const size_t end = (pos == wstring::npos) ? wstrValue.size() : pos;
			add_item(wstrValue.substr(start, end - start));
			if (pos == wstring::npos) {
				break;
			}
			start = pos + 1;
		}
	};
	const bool bEnabled = tagIni.GetBool(L"Everything", L"exclude_list_enabled", true);
	const bool bHidden = tagIni.GetBool(L"Everything", L"exclude_hidden_files_and_folders", false);
	const bool bSystem = tagIni.GetBool(L"Everything", L"exclude_system_files_and_folders", false);
	vector<wstring> vecFolders;
	vector<wstring> vecFiles;
	split_list(tagIni.GetString(L"Everything", L"exclude_folders", L""), &vecFolders);
	split_list(tagIni.GetString(L"Everything", L"exclude_files", L""), &vecFiles);
	pIndex->SetExcludeFilter(vecFolders, vecFiles, bHidden, bSystem, bEnabled);
	Trace("[exclude] ini=%ls enabled=%d folders=%zu files=%zu hidden=%d system=%d",
		  tagLoc.ini_path.c_str(), bEnabled ? 1 : 0, vecFolders.size(), vecFiles.size(),
		  bHidden ? 1 : 0, bSystem ? 1 : 0);
}

void ApplyRefsVolumeOptionsFromIni(VolumeEnumOptions* pOpt)
{
	if (!pOpt) {
		return;
	}
	const core::CommandLine tagCmd = core::CommandLine::Parse(::GetCommandLineW());
	const core::ConfigLocation tagLoc = core::ResolveConfigLocation(
		tagCmd.Value(core::SwitchId::Config), tagCmd.Value(core::SwitchId::Instance),
		tagCmd.Has(core::SwitchId::NoDb), false);
	const VolumeEnumOptions tagIniOpt = LoadVolumeEnumOptionsFromIni(tagLoc.ini_path);
	pOpt->include_refs_fixed_volumes = tagIniOpt.include_refs_fixed_volumes;
	pOpt->include_refs_removable_volumes = tagIniOpt.include_refs_removable_volumes;
	if (!tagIniOpt.refs_volume_roots.empty()) {
		pOpt->refs_volume_roots = tagIniOpt.refs_volume_roots;
	}
}

}

struct Indexer::Impl {
	Index* m_pIndex = nullptr;
	IndexerConfig m_Config;
	std::function<void(const IndexChange&)> on_change;
	std::function<void(const IndexerStats&)> on_progress;

	std::atomic<bool> m_bStop{false};
	std::atomic<bool> m_bCancel{false};
	std::atomic<bool> m_bPaused{false};
	std::atomic<bool> m_bRebuild{false};

	std::atomic<bool> m_bSuppressChange{false};
	std::atomic<bool> m_bRunning{false};
	std::atomic<bool> m_bLoadedFromDb{false};

	HANDLE m_hStopEvent = nullptr;
	HANDLE m_hRebuildEvent = nullptr;
	std::mutex m_PauseMu;
	std::condition_variable m_PauseCv;
	std::mutex m_CbMu;

	template <typename Callback, typename... Args>
	void Notify(const Callback& callback, Args&&... args)
	{
		if (!callback) {
			return;
		}
		std::lock_guard<std::mutex> lock(m_CbMu);
		callback(std::forward<Args>(args)...);
	}

	template <typename... Args>
	void NotifyChange(Args&&... args)
	{
		Notify(on_change, std::forward<Args>(args)...);
	}

	template <typename... Args>
	void NotifyProgress(Args&&... args)
	{
		Notify(on_progress, std::forward<Args>(args)...);
	}

	std::atomic<uint64_t> m_ullObjects{0};
	std::atomic<uint64_t> m_ullDirectories{0};
	std::atomic<uint64_t> m_ullMftRecords{0};
	std::atomic<uint64_t> m_ullUsnRecords{0};
	std::atomic<uint64_t> m_ullVolumesDone{0};
	std::atomic<uint64_t> m_ullVolumesTotal{0};
	std::atomic<uint64_t> m_ullErrors{0};
	std::atomic<uint64_t> m_ullStartMs{0};
	std::mutex m_PhaseMu;
	wstring m_wstrPhase;

	vector<std::thread> m_Threads;
	std::atomic<bool> m_bStartCalled{false};
	std::thread m_Loader;

	std::thread m_Saver;
	std::atomic<bool> m_bSaveStop{false};

	std::atomic<bool> m_bBuilt{false};
	std::atomic<bool> m_bLoadingDb{false};
	std::atomic<bool> m_bFastExit{false};
	std::atomic<bool> m_bSavePending{false};
	std::mutex m_SaveMu;
	std::condition_variable m_SaveCv;
	std::atomic<uint64_t> m_ullLastSaveMs{0};

	bool BuildFromUsn(uint32_t ulVolumeId, ntfs::VolumeHandle* pHandle, const Volume& refVol,
					  string* pErr)
	{
		ntfs::UsnJournalReader tagReader(pHandle);
		ntfs::UsnJournalData tagJd{};
		bool bNoJournal = false;
		if (!tagReader.Query(&tagJd, pErr, &bNoJournal)) {
			if (bNoJournal && pErr) {
				*pErr = "USN journal is not active on this volume";
			}
			return false;
		}
		{
			std::lock_guard<std::mutex> tagSpm0(m_PhaseMu);
			m_wstrPhase = L"Full USN enumeration of " + VolumeDisplayName(refVol);
			SetBuildStatus(L"Scanning %ls...", VolumeDisplayName(refVol).c_str());
		}

		m_pIndex->RemoveVolumeEntries(ulVolumeId);
		m_pIndex->BeginBulk();

		uint64_t ullRootFrn = 5;
		if (refVol.refs) {
			const uint64_t ullRefsRoot = QueryRefsRootFileId(refVol);
			if (ullRefsRoot != 0) {
				ullRootFrn = ullRefsRoot;
			}
		}
		{
			EntryUpdate tagRoot;
			tagRoot.frn = ullRootFrn;
			tagRoot.parent_frn = ullRootFrn;
			tagRoot.name = L".";
			tagRoot.attributes = FILE_ATTRIBUTE_DIRECTORY;
			tagRoot.flags = ev::index::kEntryDirectory | ev::index::kEntryVolumeRoot;
			if (!m_pIndex->AddBulk(ulVolumeId, tagRoot)) {
				return false;
			}
		}

		uint64_t ullCount = 0, ullDirs = 0;
		const std::atomic<bool>* pCancelFlag = &m_bCancel;
		ntfs::UsnParseStats tagStats{};
		uint64_t ullNextFrn = 0;
		const bool bOk = tagReader.EnumerateAll(
			0, 0, tagJd.next_usn,
			[&](const ntfs::UsnRecordView& refR) -> bool {
				if (refR.name_len == 0) {
					return true;
				}
				EntryUpdate tagE;
				tagE.frn = refR.frn;
				tagE.parent_frn = refR.parent_frn;
				tagE.name = wstring_view(refR.name, refR.name_len);
				tagE.attributes = refR.attributes;
				tagE.flags = kEntryFromUsn;

				tagE.date_modified = refR.timestamp;
				tagE.date_created = 0;
				tagE.replace_timestamps = false;
				tagE.replace_size = false;
				if (!m_pIndex->AddBulk(ulVolumeId, tagE)) {
					return true;
				}
				++ullCount;
				if (refR.attributes & FILE_ATTRIBUTE_DIRECTORY) {
					++ullDirs;
				}
				if ((ullCount & kUsnProgressMask) == 0) {
					m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
					{
						NotifyProgress(SnapshotStats());
					}
				}
				return true;
			},
			pCancelFlag, &tagStats, &ullNextFrn, pErr);

		m_pIndex->EndBulk();
		m_ullUsnRecords.fetch_add(tagStats.records, std::memory_order_relaxed);
		m_ullDirectories.fetch_add(ullDirs, std::memory_order_relaxed);
		m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
		if (!bOk) {
			return false;
		}

		m_pIndex->SetVolumeJournalState(ulVolumeId, tagJd.journal_id,
										static_cast<uint64_t>(tagJd.next_usn));
		IndexChange c;
		c.kind = ChangeKind::kVolumeOnline;
		c.volume_id = ulVolumeId;
		c.name = VolumeDisplayName(refVol);
		{
			NotifyChange(c);
		}
		return true;
	}

	bool BuildFromMft(uint32_t ulVolumeId, const Volume& refVol, string* pErr)
	{
		ntfs::MftReader tagReader;
		if (!tagReader.OpenPath(((refVol).root_path[0] ? wstring((refVol).root_path)
													   : wstring((refVol).mount_path)),
								pErr))
		{
			return false;
		}
		{
			std::lock_guard<std::mutex> tagSpm1(m_PhaseMu);
			m_wstrPhase = L"Full $MFT scan of " + VolumeDisplayName(refVol);
			SetBuildStatus(L"Indexing %ls...", VolumeDisplayName(refVol).c_str());
		}

		m_pIndex->RemoveVolumeEntries(ulVolumeId);
		m_pIndex->BeginBulk();

		{
			EntryUpdate tagRoot;
			tagRoot.frn = 5;
			tagRoot.parent_frn = 5;
			tagRoot.name = L".";
			tagRoot.attributes = FILE_ATTRIBUTE_DIRECTORY;
			tagRoot.flags = ev::index::kEntryDirectory | ev::index::kEntryVolumeRoot;
			if (!m_pIndex->AddBulk(ulVolumeId, tagRoot)) {
				return false;
			}
		}

		uint64_t ullCount = 0, ullDirs = 0, ullScanned = 0, ullSkipped = 0;
		const bool bOk = tagReader.Enumerate(
			[&](uint64_t ullFrnIndex, const ntfs::ParsedRecord& refRec) -> bool {
				if (refRec.names.empty()) {
					return true;
				}

				if (ullFrnIndex < 16) {
					return true;
				}

				const uint64_t ullRealFrn = (static_cast<uint64_t>(refRec.sequence) << 48) |
											(ullFrnIndex & 0x0000FFFFFFFFFFFFull);
				const auto add_name = [&](const ntfs::FileNameInfo& n, uint64_t ullAl) -> bool {
					EntryUpdate tagE;
					tagE.frn = ullRealFrn;
					tagE.alias = ullAl;
					tagE.parent_frn = n.parent_frn;
					tagE.name = wstring_view(n.name);

					if (refRec.has_standard_information) {
						tagE.attributes = refRec.si.dos_flags;
						if (refRec.is_directory) {
							tagE.attributes |= FILE_ATTRIBUTE_DIRECTORY;
						}
					} else {
						tagE.attributes =
							refRec.is_directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
					}
					tagE.flags = kEntryFromMft;
					tagE.size = refRec.is_directory ? 0 : refRec.data_size;
					tagE.date_modified =
						refRec.has_standard_information ? refRec.si.modification : n.modification;
					tagE.date_created =
						refRec.has_standard_information ? refRec.si.creation : n.creation;
					tagE.replace_timestamps = true;
					tagE.replace_size = true;
					if (!m_pIndex->AddBulk(ulVolumeId, tagE)) {
						return false;
					}
					++ullCount;
					if (refRec.is_directory) {
						++ullDirs;
					}
					return true;
				};
				uint64_t ullAlias = 0;
				for (const auto& n : refRec.names) {
					if (n.name.empty()) {
						continue;
					}
					if (n.name_space == 2) {
						continue;
					}
					if (!add_name(n, ullAlias++)) {
						return true;
					}
				}
				if (ullAlias == 0) {
					for (const auto& n : refRec.names) {
						if (n.name.empty()) {
							continue;
						}
						if (!add_name(n, 0)) {
							return true;
						}
						break;
					}
				}
				if ((ullCount & kMftProgressMask) == 0) {
					m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
					{
						NotifyProgress(SnapshotStats());
					}
				}
				return true;
			},
			&m_bCancel, &ullScanned, &ullSkipped, pErr);

		m_pIndex->EndBulk();
		m_ullMftRecords.fetch_add(ullCount, std::memory_order_relaxed);
		m_ullDirectories.fetch_add(ullDirs, std::memory_order_relaxed);
		m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
		return bOk;
	}

	IndexerStats SnapshotStats()
	{
		IndexerStats tagSt;
		tagSt.running = m_bRunning.load(std::memory_order_relaxed);
		tagSt.paused = m_bPaused.load(std::memory_order_relaxed);
		tagSt.objects = m_pIndex ? m_pIndex->Count() : m_ullObjects.load(std::memory_order_relaxed);
		tagSt.directories = m_ullDirectories.load(std::memory_order_relaxed);
		tagSt.mft_records = m_ullMftRecords.load(std::memory_order_relaxed);
		tagSt.usn_records = m_ullUsnRecords.load(std::memory_order_relaxed);
		tagSt.volumes_done = m_ullVolumesDone.load(std::memory_order_relaxed);
		tagSt.volumes_total = m_ullVolumesTotal.load(std::memory_order_relaxed);
		tagSt.errors = m_ullErrors.load(std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> tagLock(m_PhaseMu);
			tagSt.phase = m_wstrPhase;
		}
		const uint64_t ullElapsed =
			::GetTickCount64() > m_ullStartMs.load(std::memory_order_relaxed)
				? ::GetTickCount64() - m_ullStartMs.load(std::memory_order_relaxed)
				: 0;
		if (ullElapsed > 0) {
			tagSt.objects_per_second = static_cast<double>(tagSt.objects) * 1000.0 / ullElapsed;
		}
		return tagSt;
	}

	struct DeltaState {
		std::unordered_map<uint64_t, wstring> renamed_from;
	};

	static bool QueryFileMetaByParent(const Index* pIndex, uint32_t ulVolumeId,
									  uint64_t ullParentFrn, const wstring& refName,
									  uint64_t* pSize, uint64_t* pMtime, uint64_t* pCtime,
									  uint32_t* pAttributes)
	{
		if (!pIndex || refName.empty()) {
			return false;
		}
		FileEntry tagParent{};
		if (!pIndex->FindByFrn(ulVolumeId, ullParentFrn, &tagParent)) {
			return false;
		}
		wstring wstrFull;
		if (tagParent.path && *tagParent.path) {
			wstrFull = tagParent.path;
			if (!wstrFull.empty() && wstrFull.back() != L'\\' && wstrFull.back() != L'/') {
				wstrFull.push_back(L'\\');
			}
			wstrFull += refName;
		} else {
			wstrFull = refName;
		}
		WIN32_FILE_ATTRIBUTE_DATA tagData{};
		if (!::GetFileAttributesExW(wstrFull.c_str(), GetFileExInfoStandard, &tagData)) {
			return false;
		}
		if (pSize) {
			*pSize = (static_cast<uint64_t>(tagData.nFileSizeHigh) << 32) | tagData.nFileSizeLow;
		}
		if (pMtime) {
			*pMtime = (static_cast<uint64_t>(tagData.ftLastWriteTime.dwHighDateTime) << 32) |
					  tagData.ftLastWriteTime.dwLowDateTime;
		}
		if (pCtime) {
			*pCtime = (static_cast<uint64_t>(tagData.ftCreationTime.dwHighDateTime) << 32) |
					  tagData.ftCreationTime.dwLowDateTime;
		}
		if (pAttributes) {
			*pAttributes = tagData.dwFileAttributes;
		}
		return true;
	}

	void ApplyRecord(uint32_t ulVolumeId, const Volume& refVol, const ntfs::UsnRecordView& refR,
					 DeltaState* pState)
	{

		if (TraceEnabled()
			&& refR.name_len == 11
			&& std::wstring_view(refR.name, refR.name_len) == L"evtrace.log")
		{
			return;
		}

		if (refR.name_len == 13
			&& std::wstring_view(refR.name, refR.name_len) == L"Everything.db")
		{
			return;
		}
		ev::diag::Applied().fetch_add(1, std::memory_order_relaxed);
		Trace("[vol%u] Apply frn=%llu reason=0x%08x name_len=%u", ulVolumeId,
			  static_cast<unsigned long long>(refR.frn), refR.reason,
			  static_cast<unsigned>(refR.name_len));
		ev::diag::LastReason().store(static_cast<int64_t>(refR.reason), std::memory_order_relaxed);
		if (refR.name_len == 0) {
			ev::diag::NoName().fetch_add(1, std::memory_order_relaxed);
			return;
		}

		const UsnApplyPlan tagPlan = PlanUsnApply(refR.reason);

		if (tagPlan.m_bDelete) {
			ev::diag::Deleted().fetch_add(1, std::memory_order_relaxed);
			Trace("[vol%u] APPLY-DELETE frn=%llu parent=%llu name_len=%u", ulVolumeId,
				  static_cast<unsigned long long>(refR.frn),
				  static_cast<unsigned long long>(refR.parent_frn),
				  static_cast<unsigned>(refR.name_len));

			pState->renamed_from.erase(refR.frn);
			bool bIsDir = false;
			uint64_t ullRemoveFrn = refR.frn;
			FileEntry tagEntry{};
			if (m_pIndex->FindByFrn(ulVolumeId, refR.frn, &tagEntry)) {
				bIsDir = (tagEntry.flags & kEntryDirectory) != 0;
			} else {

				FileEntry tagFallback{};
				if (m_pIndex->FindByParentName(ulVolumeId, refR.parent_frn,
											   wstring_view(refR.name, refR.name_len),
											   &tagFallback))
				{
					ullRemoveFrn = tagFallback.frn;
					bIsDir = (tagFallback.flags & kEntryDirectory) != 0;
				}
			}
			const bool bRemovedOk = m_pIndex->Remove(ulVolumeId, ullRemoveFrn, bIsDir);
			if (bRemovedOk) {
				ev::diag::RemoveOk().fetch_add(1, std::memory_order_relaxed);
			}
			Trace("[vol%u] APPLY-DELETE-REMOVED frn=%llu dir=%d ok=%d count=%llu", ulVolumeId,
				  static_cast<unsigned long long>(refR.frn), bIsDir ? 1 : 0, bRemovedOk ? 1 : 0,
				  static_cast<unsigned long long>(m_pIndex->Count()));
			Trace("[vol%u] Remove frn=%llu dir=%d ok=%d", ulVolumeId,
				  static_cast<unsigned long long>(refR.frn), bIsDir ? 1 : 0, bRemovedOk ? 1 : 0);
			if (bRemovedOk) {
				IndexChange c;
				c.kind = ChangeKind::kRemoved;
				c.volume_id = ulVolumeId;
				c.frn = refR.frn;
				c.parent_frn = refR.parent_frn;
				c.reason = refR.reason;
				if (!m_bSuppressChange.load(std::memory_order_relaxed)) {
					NotifyChange(c);
				}
			}
			if (!m_bSavePending.exchange(true, std::memory_order_relaxed)) {
				m_SaveCv.notify_all();
			}
			return;
		}

		if (tagPlan.m_bRecordOldName) {

			FileEntry tagOldEntry{};
			if (!m_pIndex->FindByFrn(ulVolumeId, refR.frn, &tagOldEntry)
				&& m_pIndex->FindByParentName(ulVolumeId, refR.parent_frn,
										   wstring_view(refR.name, refR.name_len), &tagOldEntry))
			{
				m_pIndex->Remove(ulVolumeId, tagOldEntry.frn,
								 (tagOldEntry.flags & kEntryDirectory) != 0);
			}
			pState->renamed_from[refR.frn] = wstring(refR.name, refR.name_len);
			if (!tagPlan.m_bUpsert) {
				return;
			}
		}

		if (tagPlan.m_bCloseOnly || !tagPlan.m_bUpsert) {
			return;
		}

		EntryUpdate tagE;
		tagE.frn = refR.frn;
		tagE.parent_frn = refR.parent_frn;
		tagE.name = wstring_view(refR.name, refR.name_len);
		tagE.attributes = refR.attributes;
		tagE.flags = kEntryFromUsn;
		tagE.date_modified = refR.timestamp;
		tagE.date_created = 0;
		tagE.replace_timestamps = false;
		tagE.replace_size = false;

		FileEntry tagExisting{};
		bool bExisted = m_pIndex->FindByFrn(ulVolumeId, refR.frn, &tagExisting);
		if (!bExisted) {

			FileEntry tagFallback{};
			if (m_pIndex->FindByParentName(ulVolumeId, refR.parent_frn,
										   wstring_view(refR.name, refR.name_len), &tagFallback))
			{
				const int64_t nOldCreated = tagFallback.date_created;
				const uint64_t ullOldSize = tagFallback.size;
				m_pIndex->Remove(ulVolumeId, tagFallback.frn,
								 (tagFallback.flags & kEntryDirectory) != 0);
				ev::diag::RemoveOk().fetch_add(1, std::memory_order_relaxed);
				std::memset(&tagExisting, 0, sizeof(tagExisting));
				tagExisting.date_created = nOldCreated;
				tagExisting.size = ullOldSize;
				bExisted = true;
			}
		}

		if (!bExisted || tagPlan.m_bDataChanged) {
			uint64_t ullQSize = 0, ullQMtime = 0, ullQCtime = 0;
			uint32_t ulQAttrs = 0;
			if (QueryFileMetaByParent(m_pIndex, ulVolumeId, refR.parent_frn,
									  wstring(refR.name, refR.name_len), &ullQSize, &ullQMtime,
									  &ullQCtime, &ulQAttrs))
			{
				tagE.size = ullQSize;
				tagE.date_modified = ullQMtime;
				tagE.date_created = ullQCtime;
				tagE.attributes = ulQAttrs;
				tagE.replace_timestamps = true;
				tagE.replace_size = true;
			}
		}
		Trace("[vol%u] ApplyDetail frn=%llu parent=%llu name=%s existed=%d count_before=%llu",
			  ulVolumeId, static_cast<unsigned long long>(refR.frn),
			  static_cast<unsigned long long>(refR.parent_frn), ev::WideToUtf8(tagE.name).c_str(),
			  bExisted ? 1 : 0, static_cast<unsigned long long>(m_pIndex->Count()));
		if (bExisted && tagPlan.m_bDataChanged) {
			tagE.date_modified = refR.timestamp;
			tagE.date_created = tagExisting.date_created;
			tagE.size = tagExisting.size;
			tagE.replace_timestamps = true;
			tagE.replace_size = true;
		}
		const bool bUpsertOk = m_pIndex->Upsert(ulVolumeId, tagE);
		Trace("[vol%u] Upsert frn=%llu ok=%d count_after=%llu", ulVolumeId,
			  static_cast<unsigned long long>(refR.frn), bUpsertOk ? 1 : 0,
			  static_cast<unsigned long long>(m_pIndex->Count()));
		if (!bUpsertOk) {
			return;
		}

		IndexChange c;
		c.volume_id = ulVolumeId;
		c.frn = refR.frn;
		c.parent_frn = refR.parent_frn;
		c.reason = refR.reason;
		c.name.assign(refR.name, refR.name_len);
		if (tagPlan.m_bRename) {
			auto tagIt = pState->renamed_from.find(refR.frn);
			if (tagIt != pState->renamed_from.end()) {
				c.old_name = tagIt->second;
				pState->renamed_from.erase(tagIt);
			}
			c.kind = ChangeKind::kRenamed;
		} else if (bExisted) {
			c.kind = ChangeKind::kUpdated;
		} else {
			c.kind = ChangeKind::kAdded;
		}
		if (!m_bSuppressChange.load(std::memory_order_relaxed)) {
			NotifyChange(c);
		}
		(void)refVol;
		if (!m_bSavePending.exchange(true, std::memory_order_relaxed)) {
			m_SaveCv.notify_all();
		}
	}

	void RunVolume(uint32_t ulVolumeId, Volume tagVol, bool bResumed)
	{
		string strErr;
		if (m_Config.read_only) {
			// A read-only instance serves the loaded database as-is and must not
			// touch the volume: no USN replay, no rebuild.  This also keeps a
			// non-elevated run (where the volume cannot be opened) out of an
			// endless "Scanning ..." state.
			m_ullVolumesDone.fetch_add(1, std::memory_order_relaxed);
			m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
			NotifyProgress(SnapshotStats());
			if (m_ullVolumesTotal.load(std::memory_order_relaxed) > 0
				&& m_ullVolumesDone.load(std::memory_order_relaxed) >=
					m_ullVolumesTotal.load(std::memory_order_relaxed))
			{
				m_bRunning.store(false, std::memory_order_relaxed);
			}
			return;
		}
		{
			std::lock_guard<std::mutex> tagSpm2(m_PhaseMu);
			m_wstrPhase = L"Opening volume " + VolumeDisplayName(tagVol);
			SetBuildStatus(L"Scanning %ls...", VolumeDisplayName(tagVol).c_str());
		}
		ntfs::VolumeHandle tagHandle;

		if (!tagHandle.OpenPath(((tagVol).root_path[0] ? wstring((tagVol).root_path)
													   : wstring((tagVol).mount_path)),
								GENERIC_READ, &strErr, true))
		{
			{
				IndexChange tagEeC;
				tagEeC.kind = ChangeKind::kError;
				tagEeC.volume_id = ulVolumeId;
				tagEeC.dwError = tagHandle.LastError();
				tagEeC.name = Utf8ToWide(strErr);
				m_ullErrors.fetch_add(1, std::memory_order_relaxed);
				NotifyChange(tagEeC);
			};

			if (!bResumed) {
				m_pIndex->RemoveVolumeEntries(ulVolumeId);
			}
			if (bResumed) {
				// The loaded database is still valid: keep serving it even though
				// this volume cannot be opened with the current privileges.
				m_bBuilt.store(true, std::memory_order_relaxed);
			}
			m_ullVolumesDone.fetch_add(1, std::memory_order_relaxed);
			if (m_ullVolumesTotal.load(std::memory_order_relaxed) > 0
				&& m_ullVolumesDone.load(std::memory_order_relaxed) >=
					m_ullVolumesTotal.load(std::memory_order_relaxed))
			{
				// Every volume is done (or failed): stop reporting a build so the
				// status bar falls back to the object count instead of sticking on
				// "Scanning ...".
				m_bRunning.store(false, std::memory_order_relaxed);
				std::lock_guard<std::mutex> tagSpm3(m_PhaseMu);
				m_wstrPhase.clear();
				SetBuildStatus(L"");
			}
			return;
		}

		ntfs::UsnJournalReader tagJournal(&tagHandle);
		ntfs::UsnJournalData tagJd{};
		bool bNoJournal = false;
		bool bHaveJournal = tagJournal.Query(&tagJd, &strErr, &bNoJournal);
		if (bHaveJournal) {
			m_pIndex->SetVolumeJournalState(ulVolumeId, tagJd.journal_id, tagVol.next_usn);
		}

		bool bBuilt = bResumed
			&& bHaveJournal
			&& tagVol.journal_id != 0
			&& tagVol.journal_id == tagJd.journal_id;

		if (bBuilt && tagVol.next_usn > static_cast<uint64_t>(tagJd.next_usn)) {
			IndexChange tagGu;
			tagGu.kind = ChangeKind::kError;
			tagGu.volume_id = ulVolumeId;
			tagGu.dwError = 0;
			tagGu.name = L"Database q2 is in the future (older build with forward slack); rebuilding fully";
			m_ullErrors.fetch_add(1, std::memory_order_relaxed);
			NotifyChange(tagGu);
			bBuilt = false;
		}

		if (m_bPaused.load(std::memory_order_relaxed)) {
			bBuilt = true;
		}
		if (!bBuilt) {

			if (tagVol.refs) {
				string strUsnErr;
				bBuilt = BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strUsnErr);
				if (!bBuilt) {
					IndexChange tagEeC;
					tagEeC.kind = ChangeKind::kError;
					tagEeC.volume_id = ulVolumeId;
					tagEeC.dwError = tagHandle.LastError();
					tagEeC.name = Utf8ToWide(strUsnErr);
					m_ullErrors.fetch_add(1, std::memory_order_relaxed);
					NotifyChange(tagEeC);
				}
			} else if (false && m_Config.use_usn_journal && bHaveJournal) {
				string strUsnErr;
				bBuilt = BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strUsnErr);
				if (!bBuilt && m_Config.mft_fallback) {
					IndexChange c;
					c.kind = ChangeKind::kError;
					c.volume_id = ulVolumeId;
					c.dwError = tagHandle.LastError();
					c.name = L"USN build failed, falling back to $MFT: " + Utf8ToWide(strUsnErr);
					{
						NotifyChange(c);
					}
					bBuilt = BuildFromMft(ulVolumeId, tagVol, &strErr);
				}
				if (!bBuilt) {
					IndexChange tagEeC;
					tagEeC.kind = ChangeKind::kError;
					tagEeC.volume_id = ulVolumeId;
					tagEeC.dwError = tagHandle.LastError();
					tagEeC.name = Utf8ToWide(strUsnErr);
					m_ullErrors.fetch_add(1, std::memory_order_relaxed);
					NotifyChange(tagEeC);
				};
			} else if (m_Config.mft_fallback) {
				bBuilt = BuildFromMft(ulVolumeId, tagVol, &strErr);
				if (!bBuilt) {
					IndexChange tagEeC;
					tagEeC.kind = ChangeKind::kError;
					tagEeC.volume_id = ulVolumeId;
					tagEeC.dwError = tagHandle.LastError();
					tagEeC.name = Utf8ToWide(strErr);
					m_ullErrors.fetch_add(1, std::memory_order_relaxed);
					NotifyChange(tagEeC);
				};
			}
			if (bBuilt) {
				IndexChange c;
				c.kind = ChangeKind::kRebuildFinished;
				c.volume_id = ulVolumeId;
				c.name = VolumeDisplayName(tagVol);
				{
					NotifyChange(c);
				}
			}
		}

		if (bBuilt) {
			m_bBuilt.store(true, std::memory_order_relaxed);

			if (!m_bSavePending.exchange(true, std::memory_order_relaxed)) {
				m_SaveCv.notify_all();
			}
		}
		m_ullVolumesDone.fetch_add(1, std::memory_order_relaxed);
		m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);
		{
			NotifyProgress(SnapshotStats());
		}

		DeltaState tagState;

		bool bCatchingUp = bResumed && bBuilt;
		bool bCatchupAny = false;
		const uint64_t ullCatchupStartMs = ::GetTickCount64();

		if (bCatchingUp) {
			m_bSuppressChange.store(true, std::memory_order_relaxed);
		}
		(void)ullCatchupStartMs;
		int64_t ullNextUsn = static_cast<int64_t>(tagVol.next_usn);
		if (bHaveJournal && ullNextUsn < tagJd.first_usn) {
			ullNextUsn = tagJd.first_usn;
		}
		uint64_t ullCurrentJournal = bHaveJournal ? tagJd.journal_id : 0;

		if (bHaveJournal && !bResumed) {
			ntfs::UsnJournalData tagAfter{};
			bool bNoAfter = false;
			string strQerr;
			if (tagJournal.Query(&tagAfter, &strQerr, &bNoAfter)) {
				ullCurrentJournal = tagAfter.journal_id;
				ullNextUsn = tagAfter.next_usn;
				m_pIndex->SetVolumeJournalState(ulVolumeId, tagAfter.journal_id,
												static_cast<uint64_t>(ullNextUsn));
			} else {
				ullNextUsn = tagJd.next_usn;
				m_pIndex->SetVolumeJournalState(ulVolumeId, tagJd.journal_id,
												static_cast<uint64_t>(ullNextUsn));
			}
		}

		auto rebuild_volume = [&](const wchar_t* lpcwszWhy) {
			IndexChange c;
			c.kind = ChangeKind::kJournalReset;
			c.volume_id = ulVolumeId;
			c.name = lpcwszWhy ? lpcwszWhy : VolumeDisplayName(tagVol);
			{
				NotifyChange(c);
			}
			m_pIndex->RemoveVolumeEntries(ulVolumeId);

			m_pIndex->Compact();
			string strRerr;

			bool bRebuilt = false;
			if (tagVol.refs) {

				bRebuilt = BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strRerr);
			} else {
				bRebuilt = BuildFromMft(ulVolumeId, tagVol, &strRerr);
				if (!bRebuilt) {
					string strUsnErr;
					bRebuilt = m_Config.use_usn_journal
						&& BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strUsnErr);
					if (!bRebuilt) {
						strRerr = strRerr.empty() ? strUsnErr : strRerr;
					}
				}
			}
			if (!bRebuilt) {
				IndexChange tagEeC;
				tagEeC.kind = ChangeKind::kError;
				tagEeC.volume_id = ulVolumeId;
				tagEeC.dwError = tagHandle.LastError();
				tagEeC.name = Utf8ToWide(strRerr);
				m_ullErrors.fetch_add(1, std::memory_order_relaxed);
				{
					NotifyChange(tagEeC);
				}
			}
			ntfs::UsnJournalData tagFresh{};
			bool bNoFresh = false;
			if (tagJournal.Query(&tagFresh, &strRerr, &bNoFresh)) {
				ullCurrentJournal = tagFresh.journal_id;
				ullNextUsn = tagFresh.next_usn;
				m_pIndex->SetVolumeJournalState(ulVolumeId, tagFresh.journal_id,
												static_cast<uint64_t>(ullNextUsn));
			}
		};

		if (bResumed && bHaveJournal) {
			const bool bJidChanged =
				tagVol.journal_id != 0 && tagJd.journal_id != tagVol.journal_id;
			const bool bJournalTruncated = static_cast<int64_t>(tagVol.next_usn) < tagJd.first_usn;
			if (bJidChanged || bJournalTruncated) {
				rebuild_volume(bJidChanged ? L"USN journal was recreated (journal id changed)"
										   : L"Database position is before the start of the USN journal; rebuilding fully");
			}
		}

		auto retry_after_read_error = [&](DWORD dwE) -> bool {
			char cAryBuf[128];
			std::snprintf(cAryBuf, sizeof(cAryBuf),
						  "ntfs monitor read error %lu retrying in 30 seconds...\n",
						  static_cast<unsigned long>(dwE));
			{
				IndexChange tagEeC;
				tagEeC.kind = ChangeKind::kError;
				tagEeC.volume_id = ulVolumeId;
				tagEeC.dwError = dwE;
				tagEeC.name = Utf8ToWide(cAryBuf);
				m_ullErrors.fetch_add(1, std::memory_order_relaxed);
				NotifyChange(tagEeC);
			};
			tagHandle.Close();

			bool bSiOk = true;
			{
				if (m_bStop.load(std::memory_order_relaxed)) {
					bSiOk = false;
				} else if (!m_hStopEvent) {
					std::this_thread::sleep_for(std::chrono::milliseconds(kUsnWaitTimeoutMs));
					bSiOk = !m_bStop.load(std::memory_order_relaxed);
				} else if (!m_hRebuildEvent) {
					::WaitForSingleObject(m_hStopEvent, kUsnWaitTimeoutMs);
					bSiOk = !m_bStop.load(std::memory_order_relaxed);
				} else {
					HANDLE pSiHandles[2] = {m_hStopEvent, m_hRebuildEvent};
					const DWORD dwSiW = ::WaitForMultipleObjects(2, pSiHandles, FALSE, kUsnWaitTimeoutMs);
					if (dwSiW == WAIT_OBJECT_0 + 1) {
						::ResetEvent(m_hRebuildEvent);
					}
					bSiOk = !m_bStop.load(std::memory_order_relaxed);
				}
			}
			if (!bSiOk) {
				return false;
			}
			string strReopenErr;
			if (!tagHandle.OpenPath(((tagVol).root_path[0] ? wstring((tagVol).root_path)
														   : wstring((tagVol).mount_path)),
									GENERIC_READ, &strReopenErr, true))
			{
				{
					IndexChange tagEeC;
					tagEeC.kind = ChangeKind::kError;
					tagEeC.volume_id = ulVolumeId;
					tagEeC.dwError = tagHandle.LastError();
					tagEeC.name = Utf8ToWide(strReopenErr);
					m_ullErrors.fetch_add(1, std::memory_order_relaxed);
					NotifyChange(tagEeC);
				};
				return true;
			}
			ntfs::UsnJournalData tagAgain{};
			bool bNoAgain = false;
			string strQerr;
			if (!tagJournal.Query(&tagAgain, &strQerr, &bNoAgain)) {
				{
					IndexChange tagEeC;
					tagEeC.kind = ChangeKind::kError;
					tagEeC.volume_id = ulVolumeId;
					tagEeC.dwError = tagHandle.LastError();
					tagEeC.name = Utf8ToWide(strQerr);
					m_ullErrors.fetch_add(1, std::memory_order_relaxed);
					NotifyChange(tagEeC);
				};
				return true;
			}
			if (tagAgain.journal_id != ullCurrentJournal) {
				rebuild_volume(L"USN journal was recreated (journal id changed)");
				return true;
			}
			if (tagAgain.first_usn > ullNextUsn) {
				ullNextUsn = tagAgain.first_usn;
			}
			return true;
		};

		while (!m_bStop.load(std::memory_order_relaxed)) {
			ev::diag::Loops().fetch_add(1, std::memory_order_relaxed);
			Trace("[vol%u] loop begin have_journal=%d paused=%d next_usn=%lld", ulVolumeId,
				  bHaveJournal ? 1 : 0, m_bPaused.load() ? 1 : 0,
				  static_cast<long long>(ullNextUsn));

			if (m_bPaused.load(std::memory_order_relaxed)) {
				std::unique_lock<std::mutex> tagLock(m_PauseMu);
				m_PauseCv.wait_for(tagLock, std::chrono::milliseconds(200), [&] {
					return !m_bPaused.load(std::memory_order_relaxed)
						|| m_bStop.load(std::memory_order_relaxed);
				});
				if (m_bStop.load(std::memory_order_relaxed)) {
					break;
				}
				continue;
			}

			if (!bHaveJournal) {

				bool bSiOk = true;
				{
					if (m_bStop.load(std::memory_order_relaxed)) {
						bSiOk = false;
					} else if (!m_hStopEvent) {
						std::this_thread::sleep_for(std::chrono::milliseconds(
							std::max<uint32_t>(m_Config.usn_poll_interval_ms, kMinPollIntervalMs)));
						bSiOk = !m_bStop.load(std::memory_order_relaxed);
					} else if (!m_hRebuildEvent) {
						::WaitForSingleObject(
							m_hStopEvent, std::max<uint32_t>(m_Config.usn_poll_interval_ms, kMinPollIntervalMs));
						bSiOk = !m_bStop.load(std::memory_order_relaxed);
					} else {
						HANDLE pSiHandles[2] = {m_hStopEvent, m_hRebuildEvent};
						const DWORD dwSiW = ::WaitForMultipleObjects(
							2, pSiHandles, FALSE,
							std::max<uint32_t>(m_Config.usn_poll_interval_ms, kMinPollIntervalMs));
						if (dwSiW == WAIT_OBJECT_0 + 1) {
							::ResetEvent(m_hRebuildEvent);
						}
						bSiOk = !m_bStop.load(std::memory_order_relaxed);
					}
				}
				if (!bSiOk) {
					break;
				}
				if (m_bRebuild.exchange(false)) {
					{
						std::lock_guard<std::mutex> tagSpm3(m_PhaseMu);
						m_wstrPhase = L"Rebuilding " + VolumeDisplayName(tagVol);
						SetBuildStatus(L"Rebuilding indexes for %ls...",
									   VolumeDisplayName(tagVol).c_str());
					}
					if (m_Config.mft_fallback) {
						BuildFromMft(ulVolumeId, tagVol, &strErr);
					}
				}
				continue;
			}

			if (m_bRebuild.exchange(false)) {
				Trace("[vol%u] REBUILD requested", ulVolumeId);
				{
					std::lock_guard<std::mutex> tagSpm3(m_PhaseMu);
					m_wstrPhase = L"Rebuilding " + VolumeDisplayName(tagVol);
				}
				string strRebuildErr;

				bool bRebuilt = false;
				if (tagVol.refs) {

					bRebuilt = BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strRebuildErr);
				} else {
					bRebuilt = BuildFromMft(ulVolumeId, tagVol, &strRebuildErr);
					if (!bRebuilt) {
						string strUsnErr;
						bRebuilt = BuildFromUsn(ulVolumeId, &tagHandle, tagVol, &strUsnErr);
						if (!bRebuilt) {
							strRebuildErr += " / USN fallback failed: " + strUsnErr;
						}
					}
				}
				Trace("[vol%u] REBUILD %s ok=%d err=%s count=%llu", ulVolumeId,
					  tagVol.refs ? "BuildFromUsn" : "BuildFromMft", bRebuilt ? 1 : 0,
					  strRebuildErr.c_str(), static_cast<unsigned long long>(m_pIndex->Count()));
				m_pIndex->SetVolumeJournalState(ulVolumeId, tagJd.journal_id,
												static_cast<uint64_t>(ullNextUsn));
			}

			ntfs::UsnJournalData tagNow{};
			bool bNoNow = false;
			if (tagJournal.Query(&tagNow, &strErr, &bNoNow)) {
				Trace("[vol%u] query jid=%llu cur=%llu first=%lld next=%lld stored_next=%lld",
					  ulVolumeId, static_cast<unsigned long long>(tagNow.journal_id),
					  static_cast<unsigned long long>(ullCurrentJournal),
					  static_cast<long long>(tagNow.first_usn),
					  static_cast<long long>(tagNow.next_usn), static_cast<long long>(ullNextUsn));
				if (tagNow.journal_id != ullCurrentJournal) {
					Trace("[vol%u] JID MISMATCH -> rebuild_volume", ulVolumeId);
					rebuild_volume(L"USN journal was recreated (journal id changed)");
					continue;
				}
				if (tagNow.first_usn > ullNextUsn) {

					ullNextUsn = tagNow.first_usn;
					{
						IndexChange tagEeC;
						tagEeC.kind = ChangeKind::kError;
						tagEeC.volume_id = ulVolumeId;
						tagEeC.dwError = 0;
						tagEeC.name = L"USN journal was truncated; continuing from FirstUsn (deletion records may be lost)";
						m_ullErrors.fetch_add(1, std::memory_order_relaxed);
						NotifyChange(tagEeC);
					};
				}
			} else if (!bNoNow) {

				Trace("[vol%u] query FAILED err=%s", ulVolumeId, strErr.c_str());
				if (!retry_after_read_error(tagHandle.LastError())) {
					break;
				}
				continue;
			} else {
				bHaveJournal = false;
				continue;
			}

			ntfs::UsnParseStats tagStats{};
			string strReadErr;
			int64_t ullNewNext = ullNextUsn;
			Trace("[vol%u] ReadDelta start usn=%lld", ulVolumeId,
				  static_cast<long long>(ullNextUsn));
			const bool bOk = tagJournal.ReadDelta(
				ullNextUsn, ullCurrentJournal,
				[&](const ntfs::UsnRecordView& refR) -> bool {
					if (m_bStop.load(std::memory_order_relaxed)) {
						return false;
					}
					ApplyRecord(ulVolumeId, tagVol, refR, &tagState);
					return true;
				},
				&m_bCancel, &tagStats, &ullNewNext, &strReadErr);
			if (!bOk) {
				const DWORD dwE = tagHandle.LastError();

				if (dwE == ERROR_JOURNAL_NOT_ACTIVE
					|| dwE == ERROR_JOURNAL_DELETE_IN_PROGRESS
					|| dwE == ERROR_JOURNAL_ENTRY_DELETED)
				{
					rebuild_volume(L"USN journal unavailable or recreated");
					continue;
				}

				ntfs::UsnJournalData tagRecheck{};
				bool bNoRecheck = false;
				string strRecheckErr;
				if (tagJournal.Query(&tagRecheck, &strRecheckErr, &bNoRecheck)) {
					if (tagRecheck.journal_id != ullCurrentJournal) {
						rebuild_volume(L"USN journal was recreated (journal id changed)");
						continue;
					}
				} else if (bNoRecheck) {
					bHaveJournal = false;
					continue;
				}
				if (!retry_after_read_error(dwE)) {
					break;
				}
				continue;
			}
			Trace("[vol%u] ReadDelta done ok=%d records=%llu new_next=%lld", ulVolumeId,
				  bOk ? 1 : 0, static_cast<unsigned long long>(tagStats.records),
				  static_cast<long long>(ullNewNext));
			m_ullUsnRecords.fetch_add(tagStats.records, std::memory_order_relaxed);
			if (bCatchingUp) {

				if (tagStats.records > 0) {
					bCatchupAny = true;
				}
				if (tagStats.records == 0) {
					bCatchingUp = false;
					m_bSuppressChange.store(false, std::memory_order_relaxed);
					if (bCatchupAny) {
					IndexChange tagCc;
						tagCc.kind = ChangeKind::kRebuildFinished;
						tagCc.volume_id = ulVolumeId;
						tagCc.name = L"Applying incremental changes";
						NotifyChange(tagCc);
					}
				}
			}
			if (ullNewNext > ullNextUsn) {
				ullNextUsn = ullNewNext;
				m_pIndex->SetVolumeJournalState(ulVolumeId, ullCurrentJournal,
												static_cast<uint64_t>(ullNextUsn));
			}
			m_ullObjects.store(m_pIndex->Count(), std::memory_order_relaxed);

			if (tagStats.records == 0) {
				std::this_thread::sleep_for(std::chrono::milliseconds(
					std::max<uint32_t>(m_Config.usn_poll_interval_ms, 200)));
			}
			if (tagStats.records) {
				{
					NotifyProgress(SnapshotStats());
				}
			}
		}
	}
};

Indexer::Indexer(Index* pIndex) : m_pImpl(std::make_unique<Impl>())
{
	m_pImpl->m_pIndex = pIndex;
}

Indexer::~Indexer()
{
	Stop();
}

bool Indexer::Start(const IndexerConfig& refConfig,
					std::function<void(const IndexChange&)> refOnChange)
{
	if (!m_pImpl->m_pIndex) {
		return false;
	}
	if (m_pImpl->m_bStartCalled.exchange(true)) {
		return false;
	}
	m_pImpl->m_Loader = std::thread([this, refConfig, refOnChange]() mutable {
		try {
			if (!StartSync(refConfig, refOnChange)) {
				m_pImpl->m_bRunning.store(false);
			}
		} catch (const std::bad_alloc&) {

			if (m_pImpl->m_pIndex) {
				m_pImpl->m_pIndex->Clear();
			}
			m_pImpl->m_bRunning.store(false);
		} catch (...) {
			if (m_pImpl->m_pIndex) {
				m_pImpl->m_pIndex->Clear();
			}
			m_pImpl->m_bRunning.store(false);
		}
	});
	return true;
}

bool Indexer::StartSync(const IndexerConfig& refConfig,
						std::function<void(const IndexChange&)> refOnChange)
{
	if (!m_pImpl->m_pIndex) {
		return false;
	}
	if (m_pImpl->m_bRunning.load()) {
		return false;
	}

	m_pImpl->m_Config = refConfig;
	m_pImpl->on_change = std::move(refOnChange);

	ApplyExcludeFilterFromIni(m_pImpl->m_pIndex);
	m_pImpl->m_bStop.store(false);
	m_pImpl->m_bCancel.store(false);
	m_pImpl->m_bPaused.store(refConfig.monitor_pause, std::memory_order_relaxed);
	m_pImpl->m_bRebuild.store(false);
	m_pImpl->m_ullErrors.store(0);
	m_pImpl->m_ullMftRecords.store(0);
	m_pImpl->m_ullUsnRecords.store(0);
	m_pImpl->m_ullVolumesDone.store(0);
	m_pImpl->m_ullStartMs.store(::GetTickCount64());
	m_pImpl->m_hStopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	m_pImpl->m_hRebuildEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
	{
		std::lock_guard<std::mutex> tagSpm10(m_pImpl->m_PhaseMu);
		m_pImpl->m_wstrPhase = L"Enumerating volumes";
		if (GetBuildStatusText().empty()) {
			SetBuildStatus(refConfig.db_path.empty() ? L"Scanning..." : L"Loading database...");
		}
	}

	vector<Volume> vecVolumes;
	bool bResumed = false;
	// Marks the database restore window. The UI uses this to avoid publishing a
	// partial snapshot (and to keep a progress message in the status bar).
	m_pImpl->m_bLoadingDb.store(!refConfig.db_path.empty(), std::memory_order_relaxed);
	if (!refConfig.db_path.empty()) {
		DbSaveInfo tagInfo;
		string strDbErr;
		if (db::Load(m_pImpl->m_pIndex, refConfig.db_path, &tagInfo, &strDbErr)) {
			bResumed = true;
			m_pImpl->m_bLoadedFromDb.store(true);
			for (uint32_t i = 0; i < m_pImpl->m_pIndex->VolumeCount(); ++i) {
				const Volume* pV = m_pImpl->m_pIndex->GetVolume(i);
				if (pV) {
					vecVolumes.push_back(*pV);
				}
			}
			{
				std::lock_guard<std::mutex> tagSpm11(m_pImpl->m_PhaseMu);
				m_pImpl->m_wstrPhase = L"Restoring from database";
				SetBuildStatus(L"Updating database...");
			}

			{
				IndexChange tagDbc;
				tagDbc.kind = ChangeKind::kRebuildFinished;
				tagDbc.name = L"Restoring from database";
				m_pImpl->NotifyChange(tagDbc);
			}
		} else {

			if (strDbErr != "no db file") {
				IndexChange c;
				c.kind = ChangeKind::kError;
				c.name = L"Database load failed, falling back to a full rebuild: " + Utf8ToWide(strDbErr);
				{
					m_pImpl->NotifyChange(c);
				}
			}
			m_pImpl->m_pIndex->Clear();
		}
	}
	m_pImpl->m_bLoadingDb.store(false, std::memory_order_relaxed);

	if (!bResumed) {
		VolumeEnumOptions tagVolOpt = refConfig.volumes;
		ApplyRefsVolumeOptionsFromIni(&tagVolOpt);
		vecVolumes = EnumerateVolumes(tagVolOpt);
		for (Volume refV : vecVolumes) {
			if (!refV.indexable) {
				continue;
			}

			refV.root_filetime = 0;
			WIN32_FILE_ATTRIBUTE_DATA tagFad{};
			if (refV.root_path[0] != 0
				&& ::GetFileAttributesExW(refV.root_path, GetFileExInfoStandard, &tagFad))
			{
				ULARGE_INTEGER ullFad{};
				ullFad.LowPart = tagFad.ftLastWriteTime.dwLowDateTime;
				ullFad.HighPart = tagFad.ftLastWriteTime.dwHighDateTime;
				refV.root_filetime = ullFad.QuadPart;
			}
			m_pImpl->m_pIndex->AddVolume(refV);
		}

		vecVolumes.clear();
		for (uint32_t i = 0; i < m_pImpl->m_pIndex->VolumeCount(); ++i) {
			const Volume* pV = m_pImpl->m_pIndex->GetVolume(i);
			if (pV) {
				vecVolumes.push_back(*pV);
			}
		}
	}

	m_pImpl->m_ullVolumesTotal.store(vecVolumes.size());
	m_pImpl->m_bRunning.store(true);

	if (!m_pImpl->m_Config.db_path.empty()) {
		m_pImpl->m_bSaveStop.store(false, std::memory_order_relaxed);
		Impl* pImplPtr = m_pImpl.get();
		m_pImpl->m_Saver = std::thread([pImplPtr]() {
			for (;;) {
				{
					std::unique_lock<std::mutex> tagLock(pImplPtr->m_SaveMu);
					pImplPtr->m_SaveCv.wait_for(tagLock, std::chrono::seconds(10), [pImplPtr]() {
						return pImplPtr->m_bSaveStop.load() || pImplPtr->m_bSavePending.load();
					});
				}
				if (pImplPtr->m_bSaveStop.load()) {
					return;
				}
				if (!pImplPtr->m_bSavePending.load()) {
					continue;
				}

				const bool bFirstSave =
					pImplPtr->m_ullLastSaveMs.load(std::memory_order_relaxed) == 0;
				if (!bFirstSave) {
					for (int nQuiet = 0; nQuiet < 20; ++nQuiet) {
						if (pImplPtr->m_bSaveStop.load()) {
							return;
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(250));
						if (!pImplPtr->m_bSavePending.load()) {
							break;
						}
					}
				}

				const uint64_t ullLast = pImplPtr->m_ullLastSaveMs.load(std::memory_order_relaxed);
				if (ullLast != 0) {
					for (int nWait = 0; nWait < kUsnWaitTimeoutMs; nWait += 100) {
						if (pImplPtr->m_bSaveStop.load()) {
							return;
						}
						if (::GetTickCount64() - ullLast >= kUsnWaitTimeoutMs) {
							break;
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(100));
					}
				}
				if (!pImplPtr->m_pIndex || pImplPtr->m_pIndex->VolumeCount() == 0) {
					continue;
				}
				pImplPtr->m_bSavePending.store(false, std::memory_order_relaxed);
				DbSaveInfo tagInfo;
				tagInfo.build_filetime = 0;
				string strErr;
				if (!pImplPtr->m_Config.read_only) {
					db::Save(*pImplPtr->m_pIndex, pImplPtr->m_Config.db_path, tagInfo, &strErr);
				}
				pImplPtr->m_ullLastSaveMs.store(::GetTickCount64(), std::memory_order_relaxed);
			}
		});
	}

	for (uint32_t i = 0; i < vecVolumes.size(); ++i) {
		if (!vecVolumes[i].ntfs && !vecVolumes[i].refs) {
			m_pImpl->m_ullVolumesDone.fetch_add(1);
			continue;
		}
		const Volume tagV = vecVolumes[i];
		m_pImpl->m_Threads.emplace_back([tagImpl = m_pImpl.get(), i, tagV, bResumed]() {
			try {
				tagImpl->RunVolume(i, tagV, bResumed);
			} catch (const std::bad_alloc&) {
				tagImpl->m_ullErrors.fetch_add(1, std::memory_order_relaxed);
				tagImpl->m_bRunning.store(false);
			} catch (...) {
				tagImpl->m_ullErrors.fetch_add(1, std::memory_order_relaxed);
				tagImpl->m_bRunning.store(false);
			}
		});
	}

	if (m_pImpl->m_Threads.empty()) {
		m_pImpl->m_bRunning.store(false);
		{
			std::lock_guard<std::mutex> tagSpm12(m_pImpl->m_PhaseMu);
			m_pImpl->m_wstrPhase = L"No indexable NTFS volumes";
			SetBuildStatus(L"");
		}
		return false;
	}
	return true;
}

void Indexer::SetMonitorPaused(bool paused)
{
	if (!m_pImpl) {
		return;
	}
	m_pImpl->m_bPaused.store(paused, std::memory_order_relaxed);
	{
		std::lock_guard<std::mutex> tagLock(m_pImpl->m_PauseMu);
	}
	m_pImpl->m_PauseCv.notify_all();
}

bool Indexer::MonitorPaused() const
{
	return m_pImpl && m_pImpl->m_bPaused.load(std::memory_order_relaxed);
}

void Indexer::SetFastExit(bool enable)
{
	if (m_pImpl) {
		m_pImpl->m_bFastExit.store(enable, std::memory_order_relaxed);
	}
}

bool Indexer::IsBuilt() const
{
	return m_pImpl && m_pImpl->m_bBuilt.load(std::memory_order_relaxed);
}

bool Indexer::IsRunning() const
{
	return m_pImpl && m_pImpl->m_bRunning.load(std::memory_order_relaxed);
}

bool Indexer::IsLoading() const
{
	return m_pImpl && m_pImpl->m_bLoadingDb.load(std::memory_order_relaxed);
}

void Indexer::Stop()
{
	if (!m_pImpl) {
		return;
	}
	Trace("[stop] begin");

	const bool bHadPending = m_pImpl->m_bSavePending.exchange(false);
	const uint64_t ullSaveMsAtStop = m_pImpl->m_ullLastSaveMs.load();

	const bool bFastExit = m_pImpl->m_bFastExit.load(std::memory_order_relaxed);

	const ULONGLONG ullJoinDeadline = ::GetTickCount64() + 950ull;
	const auto tagJoin = [bFastExit, ullJoinDeadline](std::thread& refThread) {
		if (!refThread.joinable()) {
			return;
		}
		if (!bFastExit) {
			refThread.join();
			return;
		}
		const ULONGLONG ullNow = ::GetTickCount64();
		const DWORD dwWait =
			ullNow < ullJoinDeadline ? static_cast<DWORD>(ullJoinDeadline - ullNow) : 0;
		const DWORD dwR =
			::WaitForSingleObject(reinterpret_cast<HANDLE>(refThread.native_handle()), dwWait);
		if (dwR == WAIT_OBJECT_0) {
			refThread.join();
		} else {
			refThread.detach();
		}
	};
	if (m_pImpl->m_Saver.joinable()) {
		m_pImpl->m_bSaveStop.store(true);
		m_pImpl->m_SaveCv.notify_all();
		tagJoin(m_pImpl->m_Saver);
	}
	m_pImpl->m_bStop.store(true);
	m_pImpl->m_bCancel.store(true);
	if (m_pImpl->m_hStopEvent) {
		::SetEvent(m_pImpl->m_hStopEvent);
	}
	{
		std::lock_guard<std::mutex> tagLock(m_pImpl->m_PauseMu);
		m_pImpl->m_bPaused.store(false);
	}
	m_pImpl->m_PauseCv.notify_all();

	if (m_pImpl->m_Loader.joinable()) {
		tagJoin(m_pImpl->m_Loader);
	}
	Trace("[stop] loader joined");
	for (size_t nTi = 0; nTi < m_pImpl->m_Threads.size(); ++nTi) {
		if (m_pImpl->m_Threads[nTi].joinable()) {
			Trace("[stop] join thread %zu begin", nTi);
			tagJoin(m_pImpl->m_Threads[nTi]);
			Trace("[stop] join thread %zu done", nTi);
		}
	}
	m_pImpl->m_Threads.clear();
	m_pImpl->m_bRunning.store(false);

	Trace("[stop] threads joined");

	const uint64_t ullLastSave = m_pImpl->m_ullLastSaveMs.load();
	const bool bSavedDuringStop = ullLastSave != 0 && ullLastSave != ullSaveMsAtStop;
	const bool bSavedRecently = ullLastSave != 0 && ::GetTickCount64() - ullLastSave < 2000ull;
	const bool bSkipSyncSave = bSavedDuringStop || bSavedRecently;
	if (bHadPending && bSkipSyncSave) {
		Trace("[stop] skip duplicate save (last=%llu)",
			  static_cast<unsigned long long>(ullLastSave));
	}
	const bool bBuildComplete = m_pImpl->m_bBuilt.load(std::memory_order_relaxed);
	if (!bBuildComplete && bHadPending) {
		Trace("[stop] skip sync save: initial build not complete (G3 exit bound)");
	}
	if (bBuildComplete
		&& !m_pImpl->m_Config.db_path.empty()
		&& !m_pImpl->m_Config.read_only
		&& m_pImpl->m_pIndex
		&& m_pImpl->m_pIndex->VolumeCount() > 0
		&& bHadPending
		&& !bSkipSyncSave)
	{

		const ULONGLONG ullSaveBudget = bFastExit ? 120ull : 1000ull;
		Trace("[stop] db save begin (bounded %llu ms)",
			  static_cast<unsigned long long>(ullSaveBudget));
		DbSaveInfo tagInfo;
		tagInfo.build_filetime = 0;
		string strErr;
		std::atomic<bool> tagDone{false};
		std::atomic<bool> tagOk{false};
		std::thread tagSaveThread([&]() {
			const bool bOk =
				db::Save(*m_pImpl->m_pIndex, m_pImpl->m_Config.db_path, tagInfo, &strErr);
			tagOk.store(bOk, std::memory_order_relaxed);
			tagDone.store(true, std::memory_order_relaxed);
		});
		const ULONGLONG ullSaveStart = ::GetTickCount64();
		while (!tagDone.load(std::memory_order_relaxed)
			&& ::GetTickCount64() - ullSaveStart < ullSaveBudget)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		if (tagDone.load(std::memory_order_relaxed)) {
			tagSaveThread.join();
			if (tagOk.load(std::memory_order_relaxed)) {
				m_pImpl->m_ullLastSaveMs.store(::GetTickCount64(), std::memory_order_relaxed);
				Trace("[stop] db save done (%llu ms)",
					  static_cast<unsigned long long>(::GetTickCount64() - ullSaveStart));
			} else {
				Trace("[stop] db save failed: %s", strErr.c_str());
			}
		} else {

			tagSaveThread.detach();
			Trace("[stop] db save abandoned after 1000ms (next start will rebuild/catch up)");
		}
	}
	Trace("[stop] db save done");
	if (m_pImpl->m_hStopEvent) {
		::CloseHandle(m_pImpl->m_hStopEvent);
		m_pImpl->m_hStopEvent = nullptr;
	}
	if (m_pImpl->m_hRebuildEvent) {
		::CloseHandle(m_pImpl->m_hRebuildEvent);
		m_pImpl->m_hRebuildEvent = nullptr;
	}
}

size_t ParseServiceMonitorBatch(const std::vector<unsigned char>& data, uint32_t volume_id,
								std::vector<IndexChange>* out)
{
	if (out == nullptr || data.empty()) {
		return 0;
	}
	size_t offset = 0;
	size_t count = 0;
	while (offset < data.size()) {
		const unsigned char* p = data.data() + offset;
		const size_t remaining = data.size() - offset;
		uint64_t frn = 0;
		uint64_t parent_frn = 0;
		uint32_t reason = 0;
		uint32_t attributes = 0;
		size_t name_chars = 0;
		size_t header_bytes = 0;

		if (remaining >= sizeof(ev::service::MonitorNtfsChangeHeader)) {
			const auto* h = reinterpret_cast<const ev::service::MonitorNtfsChangeHeader*>(p);
			const size_t chars = h->name_chars;
			if (chars <= remaining / sizeof(wchar_t)
				&& sizeof(*h) + chars * sizeof(wchar_t) <= remaining
				&& h->record_length >= sizeof(*h))
			{
				header_bytes = sizeof(*h);
				frn = h->file_reference;
				parent_frn = h->parent_file_reference;
				reason = h->reason;
				attributes = h->file_attributes;
				name_chars = chars;
			}
		}
		if (header_bytes == 0 && remaining >= sizeof(ev::service::MonitorRefsChangeHeader)) {
			const auto* h = reinterpret_cast<const ev::service::MonitorRefsChangeHeader*>(p);
			const size_t chars = h->name_chars;
			if (chars <= remaining / sizeof(wchar_t)
				&& sizeof(*h) + chars * sizeof(wchar_t) <= remaining)
			{
				header_bytes = sizeof(*h);
				std::memcpy(&frn, h->file_id, sizeof(frn));
				std::memcpy(&parent_frn, h->parent_file_id, sizeof(parent_frn));
				reason = h->reason;
				attributes = h->file_attributes;
				name_chars = chars;
			}
		}
		if (header_bytes == 0) {
			break;
		}
		IndexChange change;
		if (reason & USN_REASON_FILE_DELETE) {
			change.kind = ChangeKind::kRemoved;
		} else if (reason & USN_REASON_RENAME_NEW_NAME) {
			change.kind = ChangeKind::kRenamed;
		} else if (reason & USN_REASON_FILE_CREATE) {
			change.kind = ChangeKind::kAdded;
		} else {
			change.kind = ChangeKind::kUpdated;
		}
		change.volume_id = volume_id;
		change.frn = frn;
		change.parent_frn = parent_frn;
		change.reason = reason;
		change.name.assign(reinterpret_cast<const wchar_t*>(p + header_bytes), name_chars);
		if (out) {
			out->push_back(std::move(change));
		}
		offset += header_bytes + name_chars * sizeof(wchar_t);
		++count;
	}
	return count;
}

bool PumpServiceMonitorOnce(ev::service::MonitorClient* client, uint32_t volume_id,
							std::vector<IndexChange>* out, std::wstring* error)
{
	if (client == nullptr || !client->IsConnected()) {
		if (error) {
			*error = L"monitor client not connected";
		}
		return false;
	}
	ev::service::MonitorRequest start;
	start.dwCommand = 0x14;
	start.data.assign(sizeof(uint32_t), 0);
	ev::service::MonitorReply reply;
	if (!client->Call(start, &reply)) {
		if (error) {
			*error = L"cmd 0x14 call failed";
		}
		return false;
	}
	if (reply.dwStatus != 0) {
		if (error) {
			*error = L"cmd 0x14 status=" + std::to_wstring(reply.dwStatus);
		}
		return false;
	}
	for (int i = 0; i < 64; ++i) {
		ev::service::MonitorRequest poll;
		poll.dwCommand = 0x15;
		ev::service::MonitorReply batch;
		if (!client->Call(poll, &batch)) {
			if (error) {
				*error = L"cmd 0x15 call failed";
			}
			return false;
		}
		if (batch.dwStatus != 0) {
			if (error) {
				*error = L"cmd 0x15 status=" + std::to_wstring(batch.dwStatus);
			}
			return false;
		}
		if (batch.data.empty()) {
			break;
		}
		ParseServiceMonitorBatch(batch.data, volume_id, out);
	}
	return true;
}

namespace {

void AppendRaw(std::vector<unsigned char>* out, const void* data, size_t size)
{
	const auto* p = static_cast<const unsigned char*>(data);
	out->insert(out->end(), p, p + size);
}

size_t ParseUsnRecordBatch(const std::vector<unsigned char>& data, uint32_t volume_id,
						   std::vector<IndexChange>* out, uint64_t* next_usn)
{
	if (next_usn != nullptr) {
		*next_usn = 0;
	}
	if (out == nullptr || data.size() < sizeof(USN) + sizeof(USN_RECORD_V2)) {
		return 0;
	}
	USN next = 0;
	std::memcpy(&next, data.data(), sizeof(next));
	if (next_usn != nullptr) {
		*next_usn = next;
	}
	size_t offset = sizeof(USN);
	size_t count = 0;
	while (offset + sizeof(USN_RECORD_V2) <= data.size()) {
		const auto* rec = reinterpret_cast<const USN_RECORD_V2*>(data.data() + offset);
		if (rec->RecordLength < sizeof(USN_RECORD_V2) || offset + rec->RecordLength > data.size()) {
			break;
		}
		if (static_cast<DWORD>(rec->FileNameOffset) + rec->FileNameLength > rec->RecordLength) {
			break;
		}
		IndexChange change;
		if (rec->Reason & USN_REASON_FILE_DELETE) {
			change.kind = ChangeKind::kRemoved;
		} else if (rec->Reason & USN_REASON_RENAME_NEW_NAME) {
			change.kind = ChangeKind::kRenamed;
		} else if (rec->Reason & USN_REASON_FILE_CREATE) {
			change.kind = ChangeKind::kAdded;
		} else {
			change.kind = ChangeKind::kUpdated;
		}
		change.volume_id = volume_id;
		change.frn = rec->FileReferenceNumber;
		change.parent_frn = rec->ParentFileReferenceNumber;
		change.reason = rec->Reason;
		const wchar_t* name =
			reinterpret_cast<const wchar_t*>(data.data() + offset + rec->FileNameOffset);
		change.name.assign(name, rec->FileNameLength / sizeof(wchar_t));
		out->push_back(std::move(change));
		offset += rec->RecordLength;
		++count;
	}
	return count;
}

}

uint32_t ServiceMonitorAddVolume(ev::service::MonitorClient* client, const std::wstring& wstrPath,
								 bool refs)
{
	if (client == nullptr || !client->IsConnected() || wstrPath.empty()) {
		return 0xFFFFFFFFu;
	}
	ev::service::MonitorRequest request;
	request.dwCommand = refs ? 0x40 : 0x20;
	std::vector<unsigned char> payload;
	AppendRaw(&payload, wstrPath.c_str(), (wstrPath.size() + 1) * sizeof(wchar_t));
	payload.resize(payload.size() + (refs ? 0x30 : 0x28), 0);
	request.data = std::move(payload);
	ev::service::MonitorReply reply;
	if (!client->Call(request, &reply) || reply.dwStatus != 0 || reply.data.size() < sizeof(uint32_t)) {
		return 0xFFFFFFFFu;
	}
	uint32_t index = 0;
	std::memcpy(&index, reply.data.data(), sizeof(index));
	return index;
}

bool ServiceMonitorResume(ev::service::MonitorClient* client, bool refs, uint32_t monitor_index,
						  const void* state, size_t state_bytes)
{
	if (client == nullptr || !client->IsConnected() || state == nullptr) {
		return false;
	}
	ev::service::MonitorRequest request;
	request.dwCommand = refs ? 0x41 : 0x21;
	std::vector<unsigned char> payload(sizeof(uint32_t) * 2, 0);
	std::memcpy(payload.data(), &monitor_index, sizeof(monitor_index));
	AppendRaw(&payload, state, state_bytes);
	request.data = std::move(payload);
	ev::service::MonitorReply reply;
	return client->Call(request, &reply) && reply.dwStatus == 0;
}

bool ServiceMonitorReadUsn(ev::service::MonitorClient* client, bool refs, uint32_t monitor_index,
						   uint32_t volume_id, ev::service::MonitorReadUsnRequestV0* usn_state,
						   std::vector<IndexChange>* out, std::wstring* error)
{
	if (client == nullptr || usn_state == nullptr || !client->IsConnected()) {
		return false;
	}
	ev::service::MonitorRequest request;
	request.dwCommand = refs ? 0x42 : 0x22;
	std::vector<unsigned char> payload(sizeof(uint32_t) * 2, 0);
	std::memcpy(payload.data(), &monitor_index, sizeof(monitor_index));
	if (refs) {
		ev::service::MonitorReadUsnRequestV1 request_v1{};
		request_v1.v0 = *usn_state;
		AppendRaw(&payload, &request_v1, sizeof(request_v1));
	} else {
		AppendRaw(&payload, usn_state, sizeof(*usn_state));
	}
	request.data = std::move(payload);
	ev::service::MonitorReply reply;
	if (!client->Call(request, &reply)) {
		if (error) {
			*error = L"cmd 0x22/0x42 call failed";
		}
		return false;
	}
	if (reply.dwStatus != 0) {
		if (error) {
			*error = L"cmd 0x22/0x42 status=" + std::to_wstring(reply.dwStatus);
		}
		return false;
	}
	uint64_t next_usn = 0;
	ParseUsnRecordBatch(reply.data, volume_id, out, &next_usn);
	if (next_usn != 0) {
		usn_state->start_usn = next_usn;
	}
	return true;
}

namespace {

bool ReadFileAllBytes(const wstring& path, vector<uint8_t>* out, string* err)
{
	HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
							 FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		if (err) {
			*err = "filelist: open failed";
		}
		return false;
	}
	LARGE_INTEGER liSize{};
	if (!::GetFileSizeEx(h, &liSize) || liSize.QuadPart < 0 || liSize.QuadPart > (1ll << 30)) {
		::CloseHandle(h);
		if (err) {
			*err = "filelist: bad size";
		}
		return false;
	}
	out->assign(static_cast<size_t>(liSize.QuadPart), 0);
	DWORD dwGot = 0;
	const bool bOk = out->empty()
		|| (::ReadFile(h, out->data(), static_cast<DWORD>(out->size()),
												 &dwGot, nullptr)
		&& dwGot == out->size());
	::CloseHandle(h);
	if (!bOk && err) {
		*err = "filelist: read failed";
	}
	return bOk;
}

bool DecodeFileListBytes(const vector<uint8_t>& refBytes, wstring* pOut, string* pErr)
{
	pOut->clear();
	if (refBytes.size() >= 2 && refBytes[0] == 0xFF && refBytes[1] == 0xFE) {
		pOut->assign(reinterpret_cast<const wchar_t*>(refBytes.data() + 2),
					 (refBytes.size() - 2) / sizeof(wchar_t));
		return true;
	}
	size_t nOffset = 0;
	if (refBytes.size() >= 3 && refBytes[0] == 0xEF && refBytes[1] == 0xBB && refBytes[2] == 0xBF) {
		nOffset = 3;
	}
	const int nBytes = static_cast<int>(refBytes.size() - nOffset);
	if (nBytes <= 0) {
		return true;
	}
	const char* pSrc = reinterpret_cast<const char*>(refBytes.data() + nOffset);
	const UINT nCodePage =
		(::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pSrc, nBytes, nullptr, 0) > 0)
			? CP_UTF8
			: CP_ACP;
	const int nWide = ::MultiByteToWideChar(nCodePage, 0, pSrc, nBytes, nullptr, 0);
	if (nWide <= 0) {
		if (pErr) {
			*pErr = "filelist: decode failed";
		}
		return false;
	}
	pOut->resize(static_cast<size_t>(nWide));
	::MultiByteToWideChar(nCodePage, 0, pSrc, nBytes, &(*pOut)[0], nWide);
	return true;
}

bool ParseFileListImpl(wstring_view text, vector<wstring>* pPaths, bool* pIsEfu, string* pErr)
{
	if (!pPaths) {
		return false;
	}
	pPaths->clear();
	if (pIsEfu) {
		*pIsEfu = false;
	}
	std::unordered_set<wstring> setSeen;
	size_t pos = 0;
	bool bFirstLine = true;
	while (pos <= text.size()) {
		size_t nEol = text.find(L'\n', pos);
		if (nEol == wstring_view::npos) {
			nEol = text.size();
		}
		wstring_view line = text.substr(pos, nEol - pos);
		if (!line.empty() && line.back() == L'\r') {
			line.remove_suffix(1);
		}
		const size_t nBeg = line.find_first_not_of(L" \t");
		const size_t nEnd = line.find_last_not_of(L" \t");
		const wstring_view trimmed =
			(nBeg == wstring_view::npos) ? wstring_view() : line.substr(nBeg, nEnd - nBeg + 1);
		if (trimmed.empty()) {
			if (nEol >= text.size()) {
				break;
			}
			pos = nEol + 1;
			continue;
		}
		if (bFirstLine) {
			bFirstLine = false;

			if (trimmed.size() >= 8
				&& ::_wcsnicmp(trimmed.data(), L"Filename", 8) == 0
				&& (trimmed.size() == 8
				|| trimmed[8] == L','))
			{
				if (pIsEfu) {
					*pIsEfu = true;
				}
				if (nEol >= text.size()) {
					break;
				}
				pos = nEol + 1;
				continue;
			}
		}
		wstring wstrPath;
		if (pIsEfu && *pIsEfu) {
			size_t i = 0;
			if (i < trimmed.size() && trimmed[i] == L'"') {
				++i;
				bool bClosed = false;
				while (i < trimmed.size()) {
					if (trimmed[i] == L'"') {
						if (i + 1 < trimmed.size() && trimmed[i + 1] == L'"') {
							wstrPath.push_back(L'"');
							i += 2;
							continue;
						}
						bClosed = true;
						++i;
						break;
					}
					wstrPath.push_back(trimmed[i]);
					++i;
				}
				if (!bClosed) {
					if (pErr) {
						*pErr = "filelist: unterminated quote";
					}
					return false;
				}
			} else {
				while (i < trimmed.size() && trimmed[i] != L',') {
					wstrPath.push_back(trimmed[i]);
					++i;
				}
			}
		} else {
			wstrPath.assign(trimmed);
		}
		const size_t b = wstrPath.find_first_not_of(L" \t");
		const size_t e = wstrPath.find_last_not_of(L" \t");
		if (b == wstring::npos) {
			if (nEol >= text.size()) {
				break;
			}
			pos = nEol + 1;
			continue;
		}
		wstrPath = wstrPath.substr(b, e - b + 1);
		if (!wstrPath.empty() && setSeen.insert(wstrPath).second) {
			pPaths->push_back(std::move(wstrPath));
		}
		if (nEol >= text.size()) {
			break;
		}
		pos = nEol + 1;
	}
	return true;
}

}

bool ParseFileListText(wstring_view text, vector<wstring>* paths, bool* is_efu, string* err)
{
	if (err) {
		err->clear();
	}
	return ParseFileListImpl(text, paths, is_efu, err);
}

bool LoadFileListText(const wstring& path, vector<wstring>* paths, bool* is_efu, string* err)
{
	if (err) {
		err->clear();
	}
	vector<uint8_t> vecBytes;
	if (!ReadFileAllBytes(path, &vecBytes, err)) {
		return false;
	}
	wstring wstrText;
	if (!DecodeFileListBytes(vecBytes, &wstrText, err)) {
		return false;
	}
	return ParseFileListImpl(wstrText, paths, is_efu, err);
}

UsnApplyPlan PlanUsnApply(uint32_t ulReason)
{
	UsnApplyPlan tagPlan;
	tagPlan.m_bDelete = (ulReason & 0x00000200u) != 0;
	tagPlan.m_bRecordOldName = (ulReason & 0x00001000u) != 0;
	const bool bRenameNew = (ulReason & 0x00002000u) != 0;
	const bool bCreated = (ulReason & 0x00000100u) != 0;
	const bool bClose = (ulReason & 0x80000000u) != 0;
	tagPlan.m_bDataChanged = (ulReason & (0x00000001u | 0x00000004u | 0x00000008u)) != 0;
	if (tagPlan.m_bDelete) {
		tagPlan.m_Action = UsnApplyAction::kRemove;
		return tagPlan;
	}
	if (tagPlan.m_bRecordOldName && !bRenameNew) {
		tagPlan.m_Action = UsnApplyAction::kRecordOldName;
		return tagPlan;
	}

	tagPlan.m_bUpsert =
		bRenameNew || bCreated || tagPlan.m_bDataChanged || (ulReason & 0x7FFFCCFFu) != 0;
	tagPlan.m_bRename = bRenameNew;
	tagPlan.m_bCloseOnly = bClose && !tagPlan.m_bUpsert;
	if (!tagPlan.m_bUpsert) {
		tagPlan.m_Action = UsnApplyAction::kIgnore;
		return tagPlan;
	}
	tagPlan.m_Action =
		bRenameNew ? UsnApplyAction::kUpsertRename
				   : (bCreated ? UsnApplyAction::kUpsertCreate : UsnApplyAction::kUpsertUpdate);
	return tagPlan;
}

IndexerStats Indexer::Stats() const
{
	if (!m_pImpl) {
		return IndexerStats{};
	}
	return m_pImpl->SnapshotStats();
}
}
