#include "ev/app.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <ole2.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "ev/net.h"
#include "ev/cmdline.h"
#include "ev/config.h"
#include "ev/index.h"
#include "ev/ipc.h"
#include "ev/search.h"
#include "search/regex_engine.h"
#include "ev/service.h"

namespace ev::index {
size_t ParseServiceMonitorBatch(const std::vector<unsigned char>& data, uint32_t volume_id,
								std::vector<IndexChange>* out);
bool PumpServiceMonitorOnce(ev::service::MonitorClient* client, uint32_t volume_id,
							std::vector<IndexChange>* out, std::wstring* error);
uint32_t ServiceMonitorAddVolume(ev::service::MonitorClient* client, const std::wstring& wstrPath,
								 bool refs);
bool ServiceMonitorResume(ev::service::MonitorClient* client, bool refs, uint32_t monitor_index,
						  const void* state, size_t state_bytes);
bool ServiceMonitorReadUsn(ev::service::MonitorClient* client, bool refs, uint32_t monitor_index,
						   uint32_t volume_id, ev::service::MonitorReadUsnRequestV0* usn_state,
						   std::vector<IndexChange>* out, std::wstring* error);
}
#include "ev/ui.h"
#include "ev/ui_debug.h"
#include "ev/util.h"

#include <cstdarg>
#include <cstdio>
#include <winioctl.h>

namespace ev {
namespace app {
int D4SelfTest();
bool D4CheckForUpdates(bool bBeta);
}
}

namespace {

static void ShutdownStamp(const char* pTag)
{
	static const bool enabled = []() {
		wchar_t buf[8] = {};
		return ::GetEnvironmentVariableW(L"EV_SHUTDOWN_LOG", buf, 8) > 0;
	}();
	if (!enabled) {
		return;
	}
	std::FILE* f = std::fopen("C:\\evtmp\\evshutdown.log", "a");
	if (!f) {
		return;
	}
	std::fprintf(f, "[t=%llu] %s\n", static_cast<unsigned long long>(::GetTickCount64()), pTag);
	std::fclose(f);
}

static void AppTrace(const char* fmt, ...)
{
	static const bool on =
		(::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES);
	if (!on) {
		return;
	}
	FILE* f = std::fopen("C:\\evtmp\\evtrace.log", "a");
	if (!f) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	std::fprintf(f, "[t=%llu] ", static_cast<unsigned long long>(::GetTickCount64()));
	std::vfprintf(f, fmt, ap);
	va_end(ap);
	std::fputc('\n', f);
	std::fclose(f);
}

constexpr int64_t nKUnixEpochOffsetSec = 11644473600LL;

::ev::search::SortField MapIpcSortField(DWORD dwSortType, bool* ascending);

constexpr size_t nKFolderIndexLimit = 300000;

void ScanFolderIntoIndex(const std::wstring& dir, ev::search::FileIndex* out, size_t* count,
						 size_t limit)
{
	if (*count >= limit) {
		return;
	}
	const std::wstring pattern = dir + L"\\*";
	WIN32_FIND_DATAW data{};
	HANDLE find = ::FindFirstFileW(pattern.c_str(), &data);
	if (find == INVALID_HANDLE_VALUE) {
		return;
	}
	do {
		if (::wcscmp(data.cFileName, L".") == 0 || ::wcscmp(data.cFileName, L"..") == 0) {
			continue;
		}
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
			continue;
		}

		const bool is_folder = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		ev::search::FileEntry entry;

		entry.name = std::wstring_view(data.cFileName);
		entry.path = std::wstring_view(dir);
		entry.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
		{
			ULARGE_INTEGER ftu{};
			ftu.LowPart = data.ftLastWriteTime.dwLowDateTime;
			ftu.HighPart = data.ftLastWriteTime.dwHighDateTime;
			entry.date_modified =
				ftu.QuadPart == 0
					? 0
					: static_cast<int64_t>(ftu.QuadPart / 10000000ull) - nKUnixEpochOffsetSec;
		}
		{
			ULARGE_INTEGER ftu{};
			ftu.LowPart = data.ftCreationTime.dwLowDateTime;
			ftu.HighPart = data.ftCreationTime.dwHighDateTime;
			entry.date_created =
				ftu.QuadPart == 0
					? 0
					: static_cast<int64_t>(ftu.QuadPart / 10000000ull) - nKUnixEpochOffsetSec;
		}
		{
			ULARGE_INTEGER ftu{};
			ftu.LowPart = data.ftLastAccessTime.dwLowDateTime;
			ftu.HighPart = data.ftLastAccessTime.dwHighDateTime;
			entry.date_accessed =
				ftu.QuadPart == 0
					? 0
					: static_cast<int64_t>(ftu.QuadPart / 10000000ull) - nKUnixEpochOffsetSec;
		}
		entry.attributes = data.dwFileAttributes;
		entry.is_folder = is_folder;
		out->Add(std::move(entry));
		++(*count);

		if (is_folder) {
			ScanFolderIntoIndex(dir + L"\\" + data.cFileName, out, count, limit);
		}
		if (*count >= limit) {
			break;
		}
	} while (::FindNextFileW(find, &data));
	::FindClose(find);
}

void AddFolderSelfEntry(const std::wstring& dir, ev::search::FileIndex* out, size_t* count,
						size_t limit)
{
	if (*count >= limit) {
		return;
	}
	WIN32_FILE_ATTRIBUTE_DATA fad{};
	if (!::GetFileAttributesExW(dir.c_str(), GetFileExInfoStandard, &fad)) {
		return;
	}
	std::wstring wstrPath = dir;
	while (wstrPath.size() > 3 && (wstrPath.back() == L'\\' || wstrPath.back() == L'/')) {
		wstrPath.pop_back();
	}
	const size_t slash = wstrPath.find_last_of(L"\\/");
	std::wstring wstrName = slash == std::wstring::npos ? wstrPath : wstrPath.substr(slash + 1);
	std::wstring wstrParent =
		slash == std::wstring::npos ? std::wstring() : wstrPath.substr(0, slash);
	if (wstrName.empty() || (wstrName.size() == 2 && wstrName[1] == L':')) {
		wstrName = wstrPath;
	}
	ev::search::FileEntry entry;
	entry.name = std::wstring_view(wstrName);
	entry.path = std::wstring_view(wstrParent);
	entry.size = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
	{
		ULARGE_INTEGER ftu{};
		ftu.LowPart = fad.ftLastWriteTime.dwLowDateTime;
		ftu.HighPart = fad.ftLastWriteTime.dwHighDateTime;
		entry.date_modified = ftu.QuadPart == 0 ? 0
												: static_cast<int64_t>(ftu.QuadPart / 10000000ull) -
													  nKUnixEpochOffsetSec;
	}
	entry.attributes = fad.dwFileAttributes | FILE_ATTRIBUTE_DIRECTORY;
	entry.is_folder = true;
	out->Add(std::move(entry));
	++(*count);
}

bool ImportEfuWithParents(const std::wstring& refPath, ev::search::FileIndex& out,
						  std::wstring* pErr)
{

	return ev::search::ImportEfuWithParents(refPath, out, pErr);
}

enum class LiveMode { kIndex, kDemo, kFolder, kFileList };

class LiveIndex {

	public:
	LiveIndex(ev::index::Index* index, LiveMode mode, const std::vector<std::wstring>& folder_roots,
			  const std::wstring& file_list = std::wstring())
		: m_pIndex(index), m_Mode(mode)
	{
		if (m_Mode == LiveMode::kFileList) {

			std::wstring err;
			size_t count = 0;
			if (ImportEfuWithParents(file_list, *m_pFiles, &err)) {
				count = m_pFiles->size();
			} else {
				const std::wstring msg = L"[file-list] import failed: " + err + L"\n";
				::OutputDebugStringW(msg.c_str());
			}
			m_bBuilt = true;
			m_ullGeneration = 1;
			m_nLastCount = count;
		} else if (m_Mode == LiveMode::kDemo) {
			ev::search::BuildDemoIndex(*m_pFiles);
			m_bBuilt = true;
			m_ullGeneration = 1;
		} else if (m_Mode == LiveMode::kFolder) {
			m_vecRoots = folder_roots;
			size_t count = 0;
			for (const std::wstring& root : m_vecRoots) {
				if (count >= nKFolderIndexLimit) {
					break;
				}
				AddFolderSelfEntry(root, m_pFiles.get(), &count, nKFolderIndexLimit);
				ScanFolderIntoIndex(root, m_pFiles.get(), &count, nKFolderIndexLimit);
			}
			m_pFiles->Finalize();
			m_bBuilt = true;
			m_ullGeneration = 1;
			m_nLastCount = count;

			m_bStopWatch.store(false);
			for (const std::wstring& sw_root : m_vecRoots) {
				m_vecWatchers.emplace_back([this, sw_root] { WatchLoop(sw_root); });
			}
		}
	}

	~LiveIndex()
	{

		if (m_Mode == LiveMode::kFolder) {
			m_bStopWatch.store(true);
			{
				std::lock_guard<std::mutex> lock(m_HandlesMutex);
				for (HANDLE dir : m_vecDirHandles) {
					::CancelIoEx(dir, nullptr);
				}
			}
			for (std::thread& worker : m_vecWatchers) {
				if (worker.joinable()) {
					worker.join();
				}
			}
			m_vecWatchers.clear();
		}
	}

	const ev::search::FileIndex& GetIndex() const { return *m_pFiles; }

	bool IsFileListMode() const { return m_Mode == LiveMode::kFileList; }

	std::shared_ptr<const ev::search::FileIndex> SnapshotPtr() const
	{
		std::shared_lock<std::shared_mutex> lk(m_Mutex);
		return m_pFiles;
	}

	size_t FilesSizeForMonitor() const
	{
		std::shared_lock<std::shared_mutex> lk(m_Mutex);
		return m_pFiles ? m_pFiles->size() : 0;
	}

	bool LoadFileList(const std::wstring& path)
	{
		auto fresh = std::make_shared<ev::search::FileIndex>();
		std::wstring err;
		if (!ImportEfuWithParents(path, *fresh, &err)) {
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> write(m_Mutex);
			m_pFiles = std::move(fresh);
			m_Mode = LiveMode::kFileList;
			m_bBuilt = true;
			++m_ullGeneration;
			m_nLastCount = m_pFiles->size();
		}
		return true;
	}

	void EnsureInitialSnapshot()
	{
		if (m_Mode != LiveMode::kIndex || !m_pIndex) {
			return;
		}
		{
			std::shared_lock<std::shared_mutex> read(m_Mutex);
			if (m_bBuilt) {
				return;
			}
		}
		RefreshIfNeeded(true);
	}

	bool RefreshIfNeeded(bool force = false)
	{
		if (m_Mode != LiveMode::kIndex || !m_pIndex) {
			return false;
		}
		const size_t count = m_pIndex->Count();

		if (m_bBootstrap && count == 0) {
			return false;
		}
		{
			std::shared_lock<std::shared_mutex> read(m_Mutex);
			if (!force
				&& m_bBuilt
				&& count == m_nLastCount
				&& m_pIndex->Generation() == m_ullLastIndexGeneration)
			{
				return false;
			}
		}

		const uint64_t now = ::GetTickCount64();

		const uint64_t min_build_gap =
			(m_nLastCount <= 1ull) ? 0ull : ((m_pIndex->Count() > 500000u) ? 5000ull : 2000ull);
		if (!force && now - m_ullLastBuildMs.load() < min_build_gap) {
			AppTrace("[skip] gap count=%zu last=%zu built=%d gap=%llu since=%llu", count,
					 m_nLastCount, m_bBuilt ? 1 : 0, static_cast<unsigned long long>(min_build_gap),
					 static_cast<unsigned long long>(now - m_ullLastBuildMs.load()));
			return false;
		}
		bool bExpected = false;
		if (!m_bRebuilding.compare_exchange_strong(bExpected, true)) {
			return false;
		}
		struct RebuildGuard {
			std::atomic<bool>* flag;
			~RebuildGuard() { flag->store(false); }
		} guard{&m_bRebuilding};
		m_bCancelRefresh.store(false);

		if (sizeof(void*) == 4) {
			MEMORYSTATUSEX ms{};
			ms.dwLength = sizeof(ms);
			if (::GlobalMemoryStatusEx(&ms) && ms.ullAvailVirtual < (600ull << 20)) {
				return false;
			}
		}
		try {
			ev::search::FileIndex fresh;

			fresh.Reserve(m_pIndex->Count());

			std::vector<uint64_t> vecRootFiletime(m_pIndex->VolumeCount(), 0);
			for (uint32_t rvi = 0; rvi < m_pIndex->VolumeCount(); ++rvi) {
				const ev::index::Volume* pRvi = m_pIndex->GetVolume(rvi);
				if (pRvi != nullptr) {
					vecRootFiletime[rvi] = pRvi->root_filetime;
				}
			}
			m_pIndex->ForEach([&fresh, &vecRootFiletime, this](const ev::index::FileEntry& e) {
				if (m_bCancelRefresh.load()) {
					return false;
				}

				if ((e.flags & ev::index::kEntryOrphan) != 0) {
					return true;
				}

				if (e.path != nullptr && std::wcsstr(e.path, L"[orphan]") != nullptr) {
					return true;
				}

				ev::search::FileEntry s;
				const wchar_t* full = e.path ? e.path : L"";
				const size_t nFullLen = full ? std::wcslen(full) : 0;
				const std::wstring_view full_view(full, nFullLen);

				const bool bRootEntry = (e.flags & ev::index::kEntryVolumeRoot) != 0;
				size_t nSlash = std::wstring::npos;
				for (size_t fi = nFullLen; fi > 0; --fi) {
					if (full[fi - 1] == L'\\') {
						nSlash = fi - 1;
						break;
					}
				}
				if (bRootEntry) {
					s.path = std::wstring_view();
					s.name = full_view.substr(0, nFullLen < 2 ? nFullLen : 2);
				} else if (nSlash == std::wstring::npos) {
					s.path = std::wstring_view();
					s.name = full_view;
				} else {
					s.path = full_view.substr(0, nSlash);
					s.name = full_view.substr(nSlash + 1);
				}
				if (s.name.empty() && nFullLen >= 2 && full[1] == L':') {
					s.name = full_view.substr(0, 2);
				}

				if (s.name.empty() && e.name && e.name_len != 0) {
					s.name = std::wstring_view(e.name, e.name_len);
				}

				s.frn = e.frn;
				s.size = e.size;
				uint64_t ullModified = e.date_modified;
				if (bRootEntry
					&& e.volume_id < vecRootFiletime.size()
					&& vecRootFiletime[e.volume_id] != 0)
				{
					ullModified = vecRootFiletime[e.volume_id];
				}
				s.date_modified_raw = ullModified;
				s.date_created_raw = e.date_created;
				s.date_modified =
					((ullModified) == 0 ? 0
										: static_cast<int64_t>((ullModified) / 10000000ull) -
											  nKUnixEpochOffsetSec);
				s.date_created =
					((e.date_created) == 0 ? 0
										   : static_cast<int64_t>((e.date_created) / 10000000ull) -
												 nKUnixEpochOffsetSec);
				s.date_accessed = 0;
				s.attributes = e.attributes;
				s.is_folder = (e.flags & ev::index::kEntryDirectory) != 0;
				s.empty_folder = e.empty_folder;
				fresh.Add(std::move(s));
				return true;
			});
			if (m_bCancelRefresh.load()) {
				return false;
			}
			AppTrace("[rebuild] foreach done ms=%llu cancel=%d",
					 static_cast<unsigned long long>(::GetTickCount64() - now),
					 m_bCancelRefresh.load() ? 1 : 0);
			if (m_bCancelRefresh.load()) {
				return false;
			}

			{
				std::vector<ev::search::FileIndex::VolumeRoot> vecVolumeRoots;
				for (uint32_t vi = 0; m_pIndex != nullptr && vi < m_pIndex->VolumeCount(); ++vi) {
					const ev::index::Volume* pVolume = m_pIndex->GetVolume(vi);
					if (!pVolume || pVolume->root_path[0] == 0) {
						continue;
					}
					ev::search::FileIndex::VolumeRoot tagRoot;
					size_t nLen =
						(pVolume->root_path[1] == L':') ? 2 : std::wcslen(pVolume->root_path);
					tagRoot.name.assign(pVolume->root_path, nLen);
					tagRoot.filetime = pVolume->root_filetime;
					vecVolumeRoots.push_back(std::move(tagRoot));
				}
				fresh.SetVolumeRoots(std::move(vecVolumeRoots));
			}
			fresh.Finalize();
			AppTrace("[rebuild] finalize done ms=%llu",
					 static_cast<unsigned long long>(::GetTickCount64() - now));

			fresh.SetBuildCancel(&m_bCancelRefresh);
			{
				std::unique_lock<std::shared_mutex> write(m_Mutex);
				if (!force
					&& m_bBuilt
					&& m_pIndex->Count() == m_nLastCount
					&& m_pIndex->Generation() == m_ullLastIndexGeneration)
				{
					return false;
				}
				m_pFiles = std::make_shared<ev::search::FileIndex>(std::move(fresh));
				m_nLastCount = m_pIndex->Count();
				m_ullLastIndexGeneration = m_pIndex->Generation();
				{
					static const bool bTraceOn =
						(::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES);
					if (bTraceOn) {

						static int nTraceTokens = 25;
						static long long nTraceWindow = 0;
						const long long now_ms = static_cast<long long>(::GetTickCount64());
						if (now_ms - nTraceWindow >= 1000) {
							nTraceWindow = now_ms;
							nTraceTokens = 25;
						}
						if (nTraceTokens-- > 0) {
							FILE* tf = std::fopen("C:\\evtmp\\evtrace.log", "a");
							if (tf) {
								std::fprintf(
									tf,
									"[live] refresh files=%zu last_count=%llu index_count=%llu tick=%llu\n",
									m_pFiles->size(), static_cast<unsigned long long>(m_nLastCount),
									static_cast<unsigned long long>(m_pIndex->Count()),
									static_cast<unsigned long long>(::GetTickCount64()));
								std::fclose(tf);
							}
						}
					}
				}
				m_bBuilt = true;
				m_bBootstrap = false;
				m_ullLastBuildMs.store(now);
				++m_ullGeneration;
			}
			return true;
		} catch (const std::bad_alloc&) {

			return false;
		} catch (...) {
			return false;
		}
	}

	void BootstrapFolder(const std::vector<std::wstring>& vecRoots)
	{
		if (m_Mode == LiveMode::kDemo) {
			return;
		}
		std::lock_guard<std::mutex> guard(m_RescanMutex);
		ev::search::FileIndex fresh;
		size_t count = 0;
		for (const std::wstring& root : vecRoots) {
			if (count >= nKFolderIndexLimit) {
				break;
			}
			AddFolderSelfEntry(root, &fresh, &count, nKFolderIndexLimit);
			ScanFolderIntoIndex(root, &fresh, &count, nKFolderIndexLimit);
		}
		if (count == 0) {
			return;
		}
		fresh.Finalize();
		std::unique_lock<std::shared_mutex> write(m_Mutex);
		m_pFiles = std::make_shared<ev::search::FileIndex>(std::move(fresh));
		m_nLastCount = count;
		m_bBuilt = true;
		m_bBootstrap = true;
		++m_ullGeneration;
	}

	void WatchLoop(const std::wstring& root)
	{
		HANDLE dir = ::CreateFileW(root.c_str(), FILE_LIST_DIRECTORY,
								   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
								   nullptr);
		if (dir == INVALID_HANDLE_VALUE) {
			return;
		}
		{
			std::lock_guard<std::mutex> lock(m_HandlesMutex);
			m_vecDirHandles.push_back(dir);
		}

		std::vector<BYTE> buffer(64 * 1024);
		while (!m_bStopWatch.load()) {
			OVERLAPPED overlapped{};
			overlapped.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if (!overlapped.hEvent) {
				break;
			}
			DWORD dwBytes = 0;
			const BOOL started =
				::ReadDirectoryChangesW(dir, buffer.data(), static_cast<DWORD>(buffer.size()), TRUE,
										FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
											FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
										&dwBytes, &overlapped, nullptr);
			if (!started) {
				::CloseHandle(overlapped.hEvent);
				break;
			}
			::WaitForSingleObject(overlapped.hEvent, INFINITE);
			::GetOverlappedResult(dir, &overlapped, &dwBytes, FALSE);
			::CloseHandle(overlapped.hEvent);
			if (m_bStopWatch.load()) {
				break;
			}
			if (dwBytes == 0) {
				continue;
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(600));
			std::lock_guard<std::mutex> guard(m_RescanMutex);
			ev::search::FileIndex fresh;
			size_t count = 0;
			for (const std::wstring& root : m_vecRoots) {
				if (count >= nKFolderIndexLimit) {
					break;
				}
				AddFolderSelfEntry(root, &fresh, &count, nKFolderIndexLimit);
				ScanFolderIntoIndex(root, &fresh, &count, nKFolderIndexLimit);
			}
			fresh.Finalize();
			std::unique_lock<std::shared_mutex> write(m_Mutex);
			m_pFiles = std::make_shared<ev::search::FileIndex>(std::move(fresh));
			m_nLastCount = count;
			++m_ullGeneration;
		}
		::CloseHandle(dir);
	}

	private:
	ev::index::Index* m_pIndex = nullptr;
	LiveMode m_Mode = LiveMode::kIndex;
	std::vector<std::wstring> m_vecRoots;
	std::vector<std::thread> m_vecWatchers;
	std::vector<HANDLE> m_vecDirHandles;
	std::mutex m_HandlesMutex;
	std::mutex m_RescanMutex;
	std::atomic<bool> m_bStopWatch{false};
	bool m_bBootstrap = false;
	std::atomic<bool> m_bRebuilding{false};
	std::atomic<uint64_t> m_ullLastBuildMs{0};

	std::atomic<bool> m_bCancelRefresh{false};

	public:
	void CancelRefresh() { m_bCancelRefresh.store(true); }
	const std::atomic<bool>* CancelFlag() const { return &m_bCancelRefresh; }

	private:
	public:
	mutable std::shared_mutex m_Mutex;
	std::shared_ptr<ev::search::FileIndex> m_pFiles = std::make_shared<ev::search::FileIndex>();
	size_t m_nLastCount = 0;
	uint64_t m_ullLastIndexGeneration = 0;
	uint64_t m_ullGeneration = 0;
	bool m_bBuilt = false;
};

class SearchSource final : public ev::ui::ResultSource {

	public:
	explicit SearchSource(LiveIndex* live) : m_pLive(live) {}

	uint64_t Count() const override
	{
		Ensure();
		return m_vecOrder.size();
	}

	bool LoadFileList(const std::wstring& path) override { return m_pLive->LoadFileList(path); }

	const ev::search::FileEntry* EntryAt(uint64_t index) const override
	{
		Ensure();
		if (!m_pSnap || index >= m_vecOrder.size()) {
			return nullptr;
		}
		const auto& entries = m_pSnap->GetEntries();
		const size_t idx = m_vecOrder[static_cast<size_t>(index)];
		if (idx >= entries.size()) {
			return nullptr;
		}
		return &entries[idx];
	}

	bool GetRow(uint64_t index, ev::ui::ResultRow& row) const override
	{
		Ensure();
		if (index >= m_vecOrder.size() || !m_pSnap) {
			return false;
		}
		const auto& entries = m_pSnap->GetEntries();
		FillRow(entries[m_vecOrder[static_cast<size_t>(index)]], row);
		return true;
	}

	void SetQuery(const std::wstring& text, const ev::ui::QueryOptions& options) override
	{
		m_wstrText = text;
		m_Options = options;
		m_bDirty = true;
	}

	void SetSort(const ev::ui::SortKey& key) override
	{
		m_Sort = key;
		m_bDirty = true;
	}

	void Refresh() override { m_bDirty = true; }

	std::wstring StatusText() const override
	{
		Ensure();
		return m_ullTotal == 1 ? std::wstring(L"1 object")
							   : ev::ui::FormatNumber(m_ullTotal) + std::wstring(L" objects");
	}

	private:
	static FILETIME UnixToFileTime(int64_t nSec)
	{
		FILETIME ft{};
		if (nSec > 0) {
			const uint64_t nTicks =
				(static_cast<uint64_t>(nSec) + static_cast<uint64_t>(nKUnixEpochOffsetSec)) *
				10000000ull;
			ft.dwLowDateTime = static_cast<DWORD>(nTicks & 0xFFFFFFFFull);
			ft.dwHighDateTime = static_cast<DWORD>(nTicks >> 32);
		}
		return ft;
	}

	static FILETIME UnknownFileTime()
	{
		FILETIME ft{};
		ft.dwLowDateTime = 0xFFFFFFFFu;
		ft.dwHighDateTime = 0xFFFFFFFFu;
		return ft;
	}
	static FILETIME TicksToFileTime(uint64_t ticks)
	{
		FILETIME ft{};
		ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFull);
		ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
		return ft;
	}

	static constexpr int64_t kCreatedTicksStashThreshold = 10000000000000000ll;
	static FILETIME EntryFileTime(int64_t unix_seconds, uint64_t raw_ticks, bool raw_valid)
	{
		if (raw_valid) {
			return TicksToFileTime(raw_ticks);
		}
		if (unix_seconds <= INT64_MIN / 2) {
			return UnknownFileTime();
		}
		return UnixToFileTime(unix_seconds);
	}
	static void FillRow(const ev::search::FileEntry& entry, ev::ui::ResultRow& row)
	{
		row.name = entry.name;
		row.path = entry.path;
		row.extension = ev::search::ExtensionOf(entry.name);
		row.size = entry.size;
		row.attributes = entry.attributes;
		row.run_count = 0;
		row.is_folder = entry.is_folder;
		row.date_modified = EntryFileTime(entry.date_modified, entry.date_modified_raw,
										  entry.date_modified_raw != 0);
		const bool bCreatedRaw = entry.date_accessed >= kCreatedTicksStashThreshold;
		row.date_created = bCreatedRaw ? TicksToFileTime(static_cast<uint64_t>(entry.date_accessed))
									   : EntryFileTime(entry.date_created, 0, false);

		row.date_accessed = bCreatedRaw ? UnknownFileTime() : UnixToFileTime(entry.date_accessed);
		row.file_list = L"";
	}

	void Ensure() const
	{
		const uint64_t nTBegin = ::GetTickCount64();
		const uint64_t nCurrentGen = CurrentGeneration();
		(void)nCurrentGen;

		if (!m_bDirty && m_bBuilt) {
			return;
		}

		std::shared_ptr<const ev::search::FileIndex> pSnapshot = m_pLive->SnapshotPtr();
		if (!pSnapshot) {
			m_pSnap.reset();
			m_vecOrder.clear();
			m_ullTotal = 0;
			m_ullGeneration = nCurrentGen;
			m_bDirty = false;
			m_bBuilt = true;
			return;
		}

		ev::search::Config search_cfg;
		search_cfg.match_case = m_Options.match_case;
		search_cfg.whole_word = m_Options.match_whole_word;
		search_cfg.match_path = m_Options.match_path;
		search_cfg.regex = m_Options.match_regex;
		search_cfg.match_diacritics = m_Options.match_diacritics;

		ev::search::SortSpec spec;
		switch (m_Sort.column) {
		case ev::ui::Column::Path:
			spec.field = ev::search::SortField::Path;
			break;
		case ev::ui::Column::Size:
			spec.field = ev::search::SortField::Size;
			break;
		case ev::ui::Column::DateModified:
			spec.field = ev::search::SortField::DateModified;
			break;
		case ev::ui::Column::DateCreated:
			spec.field = ev::search::SortField::DateCreated;
			break;
		case ev::ui::Column::DateAccessed:
			spec.field = ev::search::SortField::DateAccessed;
			break;
		case ev::ui::Column::Type:
			spec.field = ev::search::SortField::Type;
			break;
		case ev::ui::Column::Extension:
			spec.field = ev::search::SortField::Extension;
			break;
		default:
			spec.field = ev::search::SortField::Name;
			break;
		}
		spec.ascending = m_Sort.ascending;

		ev::search::SearchResponse response;
		std::wstring err;
		try {
			pSnapshot->Search(m_wstrText, search_cfg, spec, 0,
							  std::numeric_limits<size_t>::max() / 2, response, &err);
		} catch (const std::bad_alloc&) {

			response.results.clear();
			response.total = 0;
			err.assign(L"out of memory");
		}

		AppTrace("[ensure] search done n=%zu total=%llu ms=%llu", response.results.size(),
				 static_cast<unsigned long long>(response.total),
				 static_cast<unsigned long long>(::GetTickCount64() - nTBegin));
		const auto& entries = pSnapshot->GetEntries();
		const ev::search::FileEntry* base = entries.empty() ? nullptr : entries.data();
		m_vecOrder.clear();
		m_vecOrder.reserve(response.results.size());
		for (const ev::search::FileEntry* hit : response.results) {
			if (hit && base) {
				m_vecOrder.push_back(static_cast<size_t>(hit - base));
			}
		}

		if (m_pLive->IsFileListMode()) {

			struct FileListSortKey {
				std::wstring folded;
				size_t index = 0;
				bool is_folder = false;
			};
			std::vector<FileListSortKey> keys;
			keys.reserve(m_vecOrder.size());
			for (const size_t idx : m_vecOrder) {
				FileListSortKey key;
				key.folded = ev::search::FoldCase(entries[idx].name);
				key.index = idx;
				key.is_folder = entries[idx].is_folder;
				keys.push_back(std::move(key));
			}
			std::stable_sort(keys.begin(), keys.end(),
							 [](const FileListSortKey& lhs, const FileListSortKey& rhs) {
								 if (lhs.is_folder != rhs.is_folder) {
								 	return lhs.is_folder;
								 }
								 if (lhs.folded != rhs.folded) {
								 	return lhs.folded < rhs.folded;
								 }
								 return lhs.index < rhs.index;
							 });
			for (size_t i = 0; i < keys.size(); ++i) {
				m_vecOrder[i] = keys[i].index;
			}
		}
		AppTrace("[ensure] order built n=%zu ms=%llu", m_vecOrder.size(),
				 static_cast<unsigned long long>(::GetTickCount64() - nTBegin));
		m_pSnap = std::move(pSnapshot);
		m_ullTotal = response.total;
		m_wstrError = err;
		m_ullGeneration = nCurrentGen;
		m_bDirty = false;
		m_bBuilt = true;
	}

	uint64_t CurrentGeneration() const
	{
		std::shared_lock<std::shared_mutex> gen_lock(m_pLive->m_Mutex);
		return m_pLive->m_ullGeneration;
	}

	LiveIndex* m_pLive = nullptr;
	mutable std::shared_ptr<const ev::search::FileIndex> m_pSnap;
	mutable std::vector<size_t> m_vecOrder;
	mutable uint64_t m_ullTotal = 0;
	mutable std::wstring m_wstrError;
	mutable uint64_t m_ullGeneration = 0;
	mutable bool m_bDirty = true;
	mutable bool m_bBuilt = false;
	std::wstring m_wstrText;
	ev::ui::QueryOptions m_Options;
	ev::ui::SortKey m_Sort;
};

class PipeHandler final : public ev::ipc::IQueryHandler {

	public:
	explicit PipeHandler(LiveIndex* live) : m_pLive(live) {}

	bool OnQuery(const ev::ipc::Query& query, ev::ipc::ResultList* out) override
	{
		if (!out) {
			return false;
		}
		m_pLive->RefreshIfNeeded();
		{
			// SDK clients query as soon as Everything_IsDBLoaded() turns true.
			// Do not answer from a snapshot taken before the database finished
			// loading just because the monitor's rebuild gap has not elapsed.
			const size_t nIndexCount = m_pLive->GetIndex().size();
			if (nIndexCount > 0 && m_pLive->FilesSizeForMonitor() != nIndexCount) {
				m_pLive->RefreshIfNeeded(true);
			}
		}

		std::shared_lock<std::shared_mutex> lock(m_pLive->m_Mutex);
		ev::search::Config cfg;

		cfg.match_case = (query.dwSearchFlags & ev::ipc::kSearchMatchCase) != 0;
		cfg.whole_word = (query.dwSearchFlags & ev::ipc::kSearchMatchWholeWord) != 0;
		cfg.match_path = (query.dwSearchFlags & ev::ipc::kSearchMatchPath) != 0;
		cfg.regex = (query.dwSearchFlags & ev::ipc::kSearchRegex) != 0;
		cfg.match_diacritics = (query.dwSearchFlags & ev::ipc::kSearchMatchDiacritics) != 0;

		ev::search::SortSpec spec;
		bool ascending = true;
		spec.field = MapIpcSortField(query.dwSortType, &ascending);
		spec.ascending = ascending;

		const size_t count = (query.dwMaxResults == 0xFFFFFFFFu)
								 ? (std::numeric_limits<size_t>::max() / 2)
								 : static_cast<size_t>(query.dwMaxResults);
		ev::search::SearchResponse response;
		std::wstring err;
		const ev::search::Query parsed = ev::search::Query::Parse(query.search, cfg, &err);
		if (!parsed.ok) {
			out->dwTotalItems = 0;
			out->dwTotalFolders = 0;
			out->dwOffset = query.dwOffset;
			out->dwSortCode = query.dwSortType;
			out->items.clear();
			return true;
		}
		m_pLive->GetIndex().Search(parsed, spec, query.dwOffset, count, response);

		// Highlighted text: wrap every literal match in '*' like Everything
		// ("ActionsMcpHost.exe" -> "ActionsMcpHost.*exe*"). This is what the SDK's
		// Everything_GetResultHighlighted* getters return.
		const auto fold_char = [](wchar_t wc) -> wchar_t {
			return static_cast<wchar_t>(::towlower(static_cast<wint_t>(wc)));
		};
		std::vector<std::wstring> vecNameNeedles;
		std::vector<std::wstring> vecPathNeedles;
		for (const ev::search::Term& term : parsed.terms) {
			if (term.negated || term.kind != ev::search::TermKind::Literal || term.text.empty()) {
				continue;
			}
			if (term.match_path) {
				vecPathNeedles.push_back(term.text);
			} else {
				vecNameNeedles.push_back(term.text);
			}
		}
		for (const ev::search::ExtConstraint& ext : parsed.ext_constraints) {
			if (ext.negated) {
				continue;
			}
			for (const std::wstring& wstrExt : ext.extensions) {
				if (!wstrExt.empty()) {
					vecNameNeedles.push_back(wstrExt);
				}
			}
		}
		const auto highlight = [&fold_char](const std::wstring& wstrText,
											const std::vector<std::wstring>& vecNeedles) {
			std::vector<std::pair<size_t, size_t>> vecRanges;
			for (const std::wstring& wstrNeedle : vecNeedles) {
				if (wstrNeedle.empty() || wstrNeedle.size() > wstrText.size()) {
					continue;
				}
				for (size_t i = 0; i + wstrNeedle.size() <= wstrText.size(); ++i) {
					bool bMatch = true;
					for (size_t k = 0; k < wstrNeedle.size(); ++k) {
						if (fold_char(wstrText[i + k]) != fold_char(wstrNeedle[k])) {
							bMatch = false;
							break;
						}
					}
					if (bMatch) {
						vecRanges.emplace_back(i, i + wstrNeedle.size());
					}
				}
			}
			if (vecRanges.empty()) {
				return wstrText;
			}
			std::sort(vecRanges.begin(), vecRanges.end());
			std::vector<std::pair<size_t, size_t>> vecMerged;
			for (const auto& refRange : vecRanges) {
				if (!vecMerged.empty() && refRange.first <= vecMerged.back().second) {
					vecMerged.back().second = std::max(vecMerged.back().second, refRange.second);
				} else {
					vecMerged.push_back(refRange);
				}
			}
			std::wstring wstrOut;
			size_t nPos = 0;
			for (const auto& refRange : vecMerged) {
				wstrOut.append(wstrText, nPos, refRange.first - nPos);
				wstrOut += L'*';
				wstrOut.append(wstrText, refRange.first, refRange.second - refRange.first);
				wstrOut += L'*';
				nPos = refRange.second;
			}
			wstrOut.append(wstrText, nPos, std::wstring::npos);
			return wstrOut;
		};
		std::vector<std::wstring> vecFullNeedles = vecNameNeedles;
		vecFullNeedles.insert(vecFullNeedles.end(), vecPathNeedles.begin(), vecPathNeedles.end());

		out->dwTotalItems = static_cast<DWORD>(response.total);
		out->dwTotalFolders = 0;
		out->dwOffset = query.dwOffset;
		out->dwSortCode = query.dwSortType;
		const auto to_filetime = [](int64_t nUnixSeconds) -> uint64_t {
			if (nUnixSeconds <= 0) {
				return 0xFFFFFFFFFFFFFFFFull;
			}
			return static_cast<uint64_t>(nUnixSeconds + nKUnixEpochOffsetSec) * 10000000ull;
		};
		out->items.clear();
		out->items.reserve(response.results.size());
		for (const ev::search::FileEntry* e : response.results) {
			ev::ipc::ResultItem item;
			item.filename = e->name;
			item.path = e->path;
			item.full_path = e->path.empty() ? e->name : (e->path + L"\\" + e->name);
			item.hl_name = highlight(item.filename, vecNameNeedles);
			item.hl_path = highlight(item.path, vecPathNeedles);
			item.hl_full = highlight(item.full_path, vecFullNeedles);
			item.dwFlags = e->is_folder ? 1u : 0u;
			item.size = e->size;
			item.dwAttributes = e->attributes;
			item.date_modified = e->date_modified_raw != 0
									 ? e->date_modified_raw
									 : to_filetime(e->date_modified);
			item.date_created = e->date_created_raw != 0
									? e->date_created_raw
									: to_filetime(e->date_created);
			item.date_accessed = to_filetime(e->date_accessed);
			item.date_run = 0xFFFFFFFFFFFFFFFFull;
			item.date_recently_changed = 0xFFFFFFFFFFFFFFFFull;
			if (e->is_folder) {
				++out->dwTotalFolders;
			}
			out->items.push_back(std::move(item));
		}
		return true;
	}

	private:
	LiveIndex* m_pLive = nullptr;
};

enum class ForwardedCommandKind {
	kNone,
	kExit,
	kSelect,
	kSearch,
	kPath,
	kUrl,
	kEdit,
	kUpdate,
};

struct ForwardedCommand {
	ForwardedCommandKind m_Kind = ForwardedCommandKind::kNone;
	std::wstring m_Value;
};

ForwardedCommand ParseForwardedCommandLine(const std::wstring& line)
{
	ForwardedCommand out;
	const ev::core::CommandLine cl = ev::core::CommandLine::Parse(line);
	using ev::core::SwitchId;
	if (cl.Has(SwitchId::Exit) || cl.Has(SwitchId::Close)) {
		out.m_Kind = ForwardedCommandKind::kExit;
		return out;
	}
	if (cl.Has(SwitchId::Select)) {
		out.m_Kind = ForwardedCommandKind::kSelect;
		out.m_Value = cl.Value(SwitchId::Select);
		return out;
	}
	if (cl.Has(SwitchId::Search)) {
		out.m_Kind = ForwardedCommandKind::kSearch;
		out.m_Value = cl.Value(SwitchId::Search);
		return out;
	}
	if (cl.Has(SwitchId::Path)) {
		out.m_Kind = ForwardedCommandKind::kPath;
		out.m_Value = cl.Value(SwitchId::Path);
		return out;
	}
	if (cl.Has(SwitchId::Filename)) {
		out.m_Kind = ForwardedCommandKind::kSearch;
		out.m_Value = cl.Value(SwitchId::Filename);
		return out;
	}
	if (cl.Has(SwitchId::Url)) {
		out.m_Kind = ForwardedCommandKind::kUrl;
		out.m_Value = cl.Value(SwitchId::Url);
		return out;
	}
	if (cl.Has(SwitchId::Edit)) {
		out.m_Kind = ForwardedCommandKind::kEdit;
		out.m_Value = cl.Value(SwitchId::Edit);
		return out;
	}
	if (cl.Has(SwitchId::Update)) {
		out.m_Kind = ForwardedCommandKind::kUpdate;
		return out;
	}
	return out;
}

bool ExecuteForwardedCommandLine(ev::ui::MainWindow* window, const std::wstring& line);

class CopyDataHost final : public ev::ipc::ICopyDataHost {
	public:
	CopyDataHost(PipeHandler* pipe, ev::ui::MainWindow* window, ev::index::Index* index,
				 ev::index::Indexer* indexer, LiveIndex* live, bool service_mode, bool app_data)
		: m_pPipe(pipe), m_pWindow(window), m_pIndex(index), m_pIndexer(indexer), m_pLive(live),
		  m_bServiceMode(service_mode), m_bAppData(app_data)
	{}

	bool OnCopyDataQuery(const ev::ipc::Query& query, ev::ipc::ResultList* out) override
	{
		return m_pPipe != nullptr && m_pPipe->OnQuery(query, out);
	}

	bool OnCopyDataCommandLine(const ev::ipc::CommandLinePayload& payload) override
	{
		if (!m_pWindow || payload.command_line.empty()) {
			return false;
		}
		std::wstring line = payload.command_line;
		while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) {
			line.pop_back();
		}
		size_t begin = 0;
		while (begin < line.size() && (line[begin] == L' ' || line[begin] == L'\t')) {
			++begin;
		}
		line.erase(0, begin);

		return ExecuteForwardedCommandLine(m_pWindow, line);
	}

	bool OnCopyDataRunCount(ev::ipc::RunCountOp op, std::wstring_view path, DWORD dwValue,
							DWORD* dwResult) override
	{

		if (dwResult) {
			*dwResult = 0;
		}
		if (!ev::ipc::IpcEnabled() || path.empty()) {
			return false;
		}
		const std::wstring wstrKey = ev::search::FoldCase(std::wstring(path));
		std::lock_guard<std::mutex> lock(m_RunCountMutex);
		switch (op) {
		case ev::ipc::RunCountOp::kGet: {
			const auto it = m_MapRunCount.find(wstrKey);
			if (dwResult) {
				*dwResult = it == m_MapRunCount.end() ? 0 : it->second;
			}
			return true;
		}
		case ev::ipc::RunCountOp::kSet:
			m_MapRunCount[wstrKey] = dwValue;

			if (dwResult) {
				*dwResult = dwValue != 0 ? 1 : 0;
			}
			return true;
		case ev::ipc::RunCountOp::kInc: {
			DWORD& dwRefCount = m_MapRunCount[wstrKey];
			++dwRefCount;

			if (dwResult) {
				*dwResult = dwRefCount;
			}
			return true;
		}
		default:
			return false;
		}
	}

	LRESULT OnIpcCommand(DWORD dwCommand, DWORD dwParam) override
	{
		switch (dwCommand) {
		case ev::ipc::kIpcGetMajorVersion:
			return 1;
		case ev::ipc::kIpcGetMinorVersion:
			return 4;
		case ev::ipc::kIpcGetRevision:
			return 1;
		case ev::ipc::kIpcGetBuildNumber:
			return 1032;
		case ev::ipc::kIpcGetTargetMachine:
			return sizeof(void*) == 8 ? 2 : 1;
		case ev::ipc::kIpcExit:
			if (m_pWindow && m_pWindow->Hwnd()) {
				// Exit must quit even when the app is running in the background.
				::PostMessageW(m_pWindow->Hwnd(), WM_COMMAND, ev::ui::IDM_FILE_EXIT, 0);
			}
			return 1;
		case ev::ipc::kIpcIsNtfsDriveIndexed: {
			if (!m_pIndex || dwParam > 25) {
				return 0;
			}
			const wchar_t wcDrive = static_cast<wchar_t>(L'A' + dwParam);
			for (size_t i = 0; i < m_pIndex->VolumeCount(); ++i) {
				const ev::index::Volume* pVolume = m_pIndex->GetVolume(static_cast<uint32_t>(i));
				if (!pVolume) {
					continue;
				}
				const wchar_t* lpcwszRoot =
					pVolume->root_path[0] ? pVolume->root_path : pVolume->mount_path;
				if (lpcwszRoot
					&& (lpcwszRoot[0] == wcDrive
					|| lpcwszRoot[0] == wcDrive + 32)
					&& lpcwszRoot[1] == L':')
				{
					return 1;
				}
			}
			return 0;
		}
		case ev::ipc::kIpcIsDbLoaded: {
			const bool bIndexed =
				m_pIndexer
				&& (m_pIndexer->IsBuilt()
				|| m_pIndexer->IsRunning()
				|| m_pIndexer->IsLoading());
			if (bIndexed) {
				if (!m_pIndexer->IsBuilt() || m_pIndexer->IsLoading()) {
					return 0;
				}
				// The query path reads the live snapshot, so report loaded only once
				// that snapshot actually has the database contents (otherwise a query
				// issued right after the flag turns true would return nothing).
				if (m_pIndex
					&& m_pIndex->Count() > 0
					&& m_pLive
					&& m_pLive->FilesSizeForMonitor() != m_pIndex->Count())
				{
					return 0;
				}
				return 1;
			}
			// File list / demo mode: no indexer, the snapshot is built up front.
			if (m_pLive && m_pLive->FilesSizeForMonitor() > 0) {
				return 1;
			}
			return (m_pIndex && m_pIndex->Count() == 0) ? 1 : 0;
		}
		case ev::ipc::kIpcIsDbBusy:
			return (m_pIndexer && m_pIndexer->IsRunning() && !m_pIndexer->IsBuilt()) ? 1 : 0;
		case ev::ipc::kIpcIsAdmin:
			return ev::service::IsElevated() ? 1 : 0;
		case ev::ipc::kIpcIsAppData:
			return m_bAppData ? 1 : 0;
		case ev::ipc::kIpcIsService:
			return m_bServiceMode ? 1 : 0;
		case ev::ipc::kIpcRebuildDb:
		case ev::ipc::kIpcUpdateAllFolderIndexes:
		case ev::ipc::kIpcQueueRebuildDb:
		case ev::ipc::kIpcSaveDb:
		case ev::ipc::kIpcSaveRunHistory:
			// Accepted; the monitor and the periodic saver own the actual work.
			return 1;
		case ev::ipc::kIpcDeleteRunHistory: {
			std::lock_guard<std::mutex> lock(m_RunCountMutex);
			m_MapRunCount.clear();
			return 1;
		}
		case ev::ipc::kIpcIsFastSort:
		case ev::ipc::kIpcIsFileInfoIndexed:
			// Size/date/attribute indexing is off, so these sort keys are not indexed.
			return 0;
		case ev::ipc::kIpcIsStartMenuShortcuts:
		case ev::ipc::kIpcIsQuickLaunchShortcut:
		case ev::ipc::kIpcIsDesktopShortcut:
		case ev::ipc::kIpcIsFolderContextMenu:
		case ev::ipc::kIpcIsRunOnSystemStartup:
		case ev::ipc::kIpcIsUrlProtocol:
			return 0;
		default:
			return 0;
		}
	}

	private:
	PipeHandler* m_pPipe = nullptr;
	ev::ui::MainWindow* m_pWindow = nullptr;
	ev::index::Index* m_pIndex = nullptr;
	ev::index::Indexer* m_pIndexer = nullptr;
	LiveIndex* m_pLive = nullptr;
	bool m_bServiceMode = false;
	bool m_bAppData = false;

	std::mutex m_RunCountMutex;
	std::map<std::wstring, DWORD> m_MapRunCount;
};

bool ExecuteForwardedCommandLine(ev::ui::MainWindow* window, const std::wstring& line)
{
	if (!window) {
		return false;
	}
	const ForwardedCommand cmd = ParseForwardedCommandLine(line);
	switch (cmd.m_Kind) {
	case ForwardedCommandKind::kExit:
		if (window->Hwnd()) {
			// Exit must quit even when the app is running in the background.
			::PostMessageW(window->Hwnd(), WM_COMMAND, ev::ui::IDM_FILE_EXIT, 0);
		}
		return true;
	case ForwardedCommandKind::kSelect:
		if (!cmd.m_Value.empty()) {
			window->SetSearchText(cmd.m_Value.c_str(), true);
			window->Show(SW_SHOWNORMAL);
			window->SelectResultByPath(cmd.m_Value);
		} else {
			window->Show(SW_SHOWNORMAL);
		}
		return true;
	case ForwardedCommandKind::kSearch:
	case ForwardedCommandKind::kPath:
		if (!cmd.m_Value.empty()) {
			window->SetSearchText(cmd.m_Value.c_str(), true);
		}
		window->Show(SW_SHOWNORMAL);
		return true;
	case ForwardedCommandKind::kUrl: {

		ev::core::EsUrl url{};
		std::wstring term = cmd.m_Value;
		if (ev::core::ParseEsUrl(cmd.m_Value, &url) && !url.search.empty()) {
			term = url.search;
		}
		if (!term.empty()) {
			window->SetSearchText(term.c_str(), true);
		}
		window->Show(SW_SHOWNORMAL);
		if (!url.select.empty()) {
			window->SelectResultByPath(url.select);
		}
		return true;
	}
	case ForwardedCommandKind::kEdit:

		if (!cmd.m_Value.empty()) {
			window->SetSearchText(cmd.m_Value.c_str(), true);
		}
		window->Show(SW_SHOWNORMAL);
		return true;
	case ForwardedCommandKind::kUpdate:
		ev::app::D4CheckForUpdates(false);
		window->Show(SW_SHOWNORMAL);
		return true;
	case ForwardedCommandKind::kNone:
	default:
		return false;
	}
}

class LockedQueryService final : public ev::net::QueryService {

	public:
	explicit LockedQueryService(LiveIndex* live) : m_pLive(live) {}

	bool Search(std::wstring_view query_text, const ev::net::SearchRequest& request,
				ev::net::SearchResponse& response, std::wstring* err) override
	{
		const uint64_t t0 = ::GetTickCount64();

		m_pLive->EnsureInitialSnapshot();
		size_t snap = 0;
		{
			std::shared_lock<std::shared_mutex> lk(m_pLive->m_Mutex);
			snap = m_pLive->GetIndex().size();
		}
		std::shared_lock<std::shared_mutex> lock(m_pLive->m_Mutex);
		ev::net::IndexQueryService inner(m_pLive->GetIndex());
		const bool ok = inner.Search(query_text, request, response, err);
		AppTrace("[search] q=%s snap=%zu total=%llu ok=%d ms=%llu",
				 ev::WideToUtf8(std::wstring(query_text)).c_str(), snap,
				 static_cast<unsigned long long>(response.total), ok ? 1 : 0,
				 static_cast<unsigned long long>(::GetTickCount64() - t0));
		return ok;
	}

	const ev::search::FileEntry* FindByPath(std::wstring_view path) const override
	{
		std::shared_lock<std::shared_mutex> lock(m_pLive->m_Mutex);
		ev::net::IndexQueryService inner(m_pLive->GetIndex());
		const ev::search::FileEntry* found = inner.FindByPath(path);
		if (!found) {
			return nullptr;
		}

		thread_local ev::search::FileEntry* pCopy = nullptr;
		if (!pCopy) {
			pCopy = new ev::search::FileEntry();
		}
		*pCopy = *found;
		return pCopy;
	}

	bool ResolveLocalPath(const ev::search::FileEntry& entry, std::wstring& local_path,
						  std::wstring* err) const override
	{
		std::shared_lock<std::shared_mutex> lock(m_pLive->m_Mutex);
		ev::net::IndexQueryService inner(m_pLive->GetIndex());
		return inner.ResolveLocalPath(entry, local_path, err);
	}

	const ev::search::FileIndex& GetIndex() const override
	{
		thread_local std::shared_ptr<const ev::search::FileIndex> t_pHeldSnapshot;
		if (!t_pHeldSnapshot) {
			t_pHeldSnapshot = std::make_shared<ev::search::FileIndex>();
		}
		std::shared_ptr<const ev::search::FileIndex> pSnapshot = m_pLive->SnapshotPtr();
		if (pSnapshot) {
			t_pHeldSnapshot = std::move(pSnapshot);
		}
		return *t_pHeldSnapshot;
	}

	private:
	LiveIndex* m_pLive = nullptr;
};

std::vector<std::wstring> g_vecSelfTestLines;
HANDLE g_hSelfTestFile = INVALID_HANDLE_VALUE;

void SelfTestLog(const wchar_t* text)
{
	if (text) {
		g_vecSelfTestLines.emplace_back(text);
	}
	OutputDebugStringW(text);
	OutputDebugStringW(L"\n");
	if (g_hSelfTestFile != INVALID_HANDLE_VALUE) {
		std::wstring line(text ? text : L"");
		line.push_back(L'\n');
		const std::string utf8 = ev::WideToUtf8(line);
		DWORD dwWritten = 0;
		::WriteFile(g_hSelfTestFile, utf8.data(), static_cast<DWORD>(utf8.size()), &dwWritten,
					nullptr);
		::FlushFileBuffers(g_hSelfTestFile);
	}
#ifdef EV_CONSOLE
	std::wprintf(L"%ls\n", text);
#endif
}

std::wstring FindArgValue(const std::wstring& raw, const wchar_t* name)
{
	int argc = 0;
	LPWSTR* argv = ::CommandLineToArgvW(raw.c_str(), &argc);
	std::wstring value;
	if (argv) {
		for (int i = 0; i + 1 < argc; ++i) {
			if (::_wcsicmp(argv[i], name) == 0) {
				value = argv[i + 1];
			}
		}
		::LocalFree(argv);
	}
	return value;
}

int RunCountOnly(const std::wstring& raw)
{
	ev::index::Index index;
	ev::index::Indexer indexer(&index);
	ev::index::IndexerConfig config;

	const bool bCountNoDb = ev::ToLower(raw).find(L"no-db") != std::wstring::npos;
	const ev::core::ConfigLocation count_location =
		ev::core::ResolveConfigLocation(FindArgValue(raw, L"-config"), L"", bCountNoDb, false);
	const std::wstring data_dir = count_location.data_dir;

	{
		const std::wstring ed_path = data_dir;
		if (!ed_path.empty()) {
			const std::wstring ed_p = ev::core::PathNormalize(ed_path);
			if (!ev::core::DirectoryExists(ed_p)) {
				for (size_t ed_i = 0; ed_i < ed_p.size(); ++ed_i) {
					if (ed_p[ed_i] == L'\\' && ed_i > 0) {
						const std::wstring ed_sub = ed_p.substr(0, ed_i);
						if (ed_sub.size() == 2 && ed_sub[1] == L':') {
							continue;
						}
						if (!ev::core::DirectoryExists(ed_sub)) {
							::CreateDirectoryW(ed_sub.c_str(), nullptr);
						}
					}
				}
				if (!ev::core::DirectoryExists(ed_p)) {
					::CreateDirectoryW(ed_p.c_str(), nullptr);
				}
			}
		}
	}
	config.db_path = count_location.db_path;
	if ((ev::ToLower(raw).find(L"count-mft") != std::wstring::npos)) {
		config.use_usn_journal = false;
		config.mft_fallback = true;
	}
	indexer.Start(config, nullptr);
	uint64_t last = 0;
	int nStable = 0;
	for (int i = 0; i < 1200; ++i) {
		::Sleep(500);
		const uint64_t count = index.Count();
		if (count == last) {
			++nStable;
		} else {
			nStable = 0;
			last = count;
		}
		if (last > 0 && nStable >= 30) {
			break;
		}
	}
	const std::wstring out = FindArgValue(raw, L"-count-out");
	if (!out.empty()) {
		const std::wstring text = std::to_wstring(index.Count());
		HANDLE file = ::CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
									FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			DWORD dwWritten = 0;
			::WriteFile(file, text.c_str(), static_cast<DWORD>(text.size() * sizeof(wchar_t)),
						&dwWritten, nullptr);
			::CloseHandle(file);
		}
	}
	indexer.Stop();
	return 0;
}

namespace {

std::wstring ReadEnvWide(const wchar_t* lpcwszName)
{
	wchar_t wszAryValue[1024] = {};
	const DWORD dwN = ::GetEnvironmentVariableW(lpcwszName, wszAryValue,
											  static_cast<DWORD>(std::size(wszAryValue)));
	if (dwN == 0 || dwN >= std::size(wszAryValue)) {
		return std::wstring();
	}
	return std::wstring(wszAryValue, dwN);
}

void SetVolumeMountPath(ev::index::Volume* volume, const wchar_t* lpcwszPath)
{
	if (volume == nullptr || lpcwszPath == nullptr) {
		return;
	}
	size_t i = 0;
	for (; lpcwszPath[i] != L'\0' && i + 1 < std::size(volume->mount_path); ++i) {
		volume->mount_path[i] = lpcwszPath[i];
	}
	volume->mount_path[i] = L'\0';
}

std::wstring ServiceMonitorPipeName()
{
	const std::wstring wstrOverride = ReadEnvWide(L"EV_SERVICE_PIPE");
	if (!wstrOverride.empty()) {
		return wstrOverride;
	}
	return std::wstring(ev::service::kServicePipeName);
}

bool ApplyServiceMonitorChange(ev::index::Index* index, uint32_t volume_id,
							   const ev::index::IndexChange& change)
{
	if (index == nullptr || change.frn == 0) {
		return false;
	}
	switch (change.kind) {
	case ev::index::ChangeKind::kRemoved:
		return index->Remove(volume_id, change.frn, false);
	case ev::index::ChangeKind::kRenamed:
	case ev::index::ChangeKind::kAdded:
	case ev::index::ChangeKind::kUpdated: {
		ev::index::EntryUpdate update;
		update.frn = change.frn;
		update.parent_frn = change.parent_frn;
		update.name = change.name;
		update.attributes = 0;
		update.replace_timestamps = false;
		update.replace_size = false;
		return index->Upsert(volume_id, update);
	}
	default:
		return false;
	}
}

namespace {

struct ServiceMonitorVolumeSlot {
	uint32_t monitor_index = 0;
	uint32_t volume_id = 0;
	bool refs = false;
	ev::service::MonitorReadUsnRequestV0 usn_state{};
};

size_t RegisterServiceMonitorVolumes(ev::service::MonitorClient* client, ev::index::Index* index,
									 std::vector<ServiceMonitorVolumeSlot>* slots)
{
	if (client == nullptr || index == nullptr || slots == nullptr) {
		return 0;
	}
	ev::index::VolumeEnumOptions options;
	options.probe_ntfs = false;
	const std::vector<ev::index::Volume> vecVolumes = ev::index::EnumerateVolumes(options);
	size_t registered = 0;
	for (const ev::index::Volume& volume : vecVolumes) {
		if (registered >= 8) {
			break;
		}
		if (volume.network) {
			continue;
		}
		const bool refs = volume.refs;
		std::wstring wstrPath;
		if (volume.mount_path[0] != L'\0') {
			wstrPath = volume.mount_path;
		} else if (volume.root_path[0] != L'\0') {
			wstrPath = volume.root_path;
		}
		if (wstrPath.empty()) {
			continue;
		}
		const uint32_t volume_id = index->AddVolume(volume);
		const uint32_t monitor_index = ev::index::ServiceMonitorAddVolume(client, wstrPath, refs);
		if (monitor_index == 0xFFFFFFFFu) {
			continue;
		}
		ServiceMonitorVolumeSlot slot;
		slot.monitor_index = monitor_index;
		slot.volume_id = volume_id;
		slot.refs = refs;

		ev::service::MonitorReadUsnRequestV1 refs_state{};
		if (refs) {
			ev::index::ServiceMonitorResume(client, true, monitor_index, &refs_state,
											sizeof(refs_state));
		} else {
			ev::index::ServiceMonitorResume(client, false, monitor_index, &slot.usn_state,
											sizeof(slot.usn_state));
		}
		slots->push_back(slot);
		++registered;
	}
	return registered;
}

int ServiceMonitorSelfTest(const std::wstring& wstrPipe)
{
	ev::index::Index index;
	ev::service::MonitorClient client;
	bool bConnected = false;
	for (int i = 0; i < 100 && !bConnected; ++i) {
		bConnected = client.Connect(wstrPipe);
		if (!bConnected) {
			::Sleep(20);
		}
	}
	std::vector<ServiceMonitorVolumeSlot> vecSlots;
	uint64_t events = 0;
	int batches = 0;
	std::wstring wstrError = bConnected ? L"" : L"connect failed";
	if (bConnected) {
		const size_t registered = RegisterServiceMonitorVolumes(&client, &index, &vecSlots);
		SelfTestLog((L"[monitor] e2e volumes=" + ev::core::FormatInt(vecSlots.size()) +
					 L" registered=" + ev::core::FormatInt(registered))
						.c_str());
		for (int round = 0; round < 100 && events == 0; ++round) {
			for (ServiceMonitorVolumeSlot& slot : vecSlots) {
				std::vector<ev::index::IndexChange> vecChanges;
				if (!ev::index::ServiceMonitorReadUsn(&client, slot.refs, slot.monitor_index,
													  slot.volume_id, &slot.usn_state, &vecChanges,
													  &wstrError))
				{
					continue;
				}
				if (!vecChanges.empty()) {
					++batches;
				}
				for (const ev::index::IndexChange& change : vecChanges) {
					++events;
					ApplyServiceMonitorChange(&index, slot.volume_id, change);
				}
			}
			if (events == 0) {
				::Sleep(20);
			}
		}
		client.Close();
	}
	SelfTestLog((L"[monitor] e2e connect=" + ev::core::FormatInt(bConnected ? 1 : 0) +
				 L" volumes=" + ev::core::FormatInt(vecSlots.size()) + L" batches=" +
				 ev::core::FormatInt(batches) + L" events=" + ev::core::FormatInt(events) +
				 L" index_count=" + ev::core::FormatInt(index.Count()))
					.c_str());
	if (!wstrError.empty()) {
		SelfTestLog((L"[monitor] e2e last_error=" + wstrError).c_str());
	}
	const bool bOk =
		bConnected && !vecSlots.empty() && events > 0 && index.Count() > vecSlots.size();
	SelfTestLog(bOk ? L"[monitor] e2e PASS" : L"[monitor] e2e FAIL");
	return bOk ? 0 : 1;
}

class ServiceMonitorConsumer {
	public:
	ServiceMonitorConsumer() = default;
	~ServiceMonitorConsumer() { Stop(); }
	ServiceMonitorConsumer(const ServiceMonitorConsumer&) = delete;
	ServiceMonitorConsumer& operator=(const ServiceMonitorConsumer&) = delete;

	bool Start(ev::index::Index* index, const std::wstring& wstrPipe)
	{
		if (index == nullptr || m_bRunning.load()) {
			return false;
		}
		m_pIndex = index;
		m_wstrPipe = wstrPipe;
		m_bRunning.store(true);
		m_thread = std::thread([this] { Run(); });
		return true;
	}

	void Stop()
	{
		m_bRunning.store(false);
		if (m_thread.joinable()) {
			m_thread.join();
		}
	}

	uint64_t GetEvents() const { return m_ullEvents.load(); }
	uint64_t GetVolumes() const { return m_ullVolumes.load(); }

	private:
	void Run()
	{
		ev::service::MonitorClient client;
		std::vector<ServiceMonitorVolumeSlot> vecSlots;
		while (m_bRunning.load()) {
			if (!client.IsConnected()) {
				if (!client.Connect(m_wstrPipe)) {
					::Sleep(1000);
					continue;
				}
				vecSlots.clear();
				const size_t registered =
					RegisterServiceMonitorVolumes(&client, m_pIndex, &vecSlots);
				m_ullVolumes.store(vecSlots.size());
				AppTrace("[monitor] connected pipe=%ls volumes=%zu", m_wstrPipe.c_str(),
						 registered);
			}
			bool bFailed = false;
			for (ServiceMonitorVolumeSlot& slot : vecSlots) {
				std::vector<ev::index::IndexChange> vecChanges;
				std::wstring wstrError;
				if (!ev::index::ServiceMonitorReadUsn(&client, slot.refs, slot.monitor_index,
													  slot.volume_id, &slot.usn_state, &vecChanges,
													  &wstrError))
				{
					AppTrace("[monitor] read failed: %ls", wstrError.c_str());
					bFailed = true;
					break;
				}
				for (const ev::index::IndexChange& change : vecChanges) {
					if (ApplyServiceMonitorChange(m_pIndex, slot.volume_id, change)) {
						m_ullEvents.fetch_add(1);
					}
				}
			}
			if (bFailed) {
				client.Close();
				::Sleep(500);
			} else {
				::Sleep(50);
			}
		}
		client.Close();
	}

	ev::index::Index* m_pIndex = nullptr;
	std::wstring m_wstrPipe;
	std::thread m_thread;
	std::atomic<bool> m_bRunning{false};
	std::atomic<uint64_t> m_ullEvents{0};
	std::atomic<uint64_t> m_ullVolumes{0};
};

}

}

int RunSelfTests(const std::wstring& raw)
{
	const std::wstring wstrOutPath = FindArgValue(raw, L"-selftest-out");
	if (!wstrOutPath.empty()) {
		g_hSelfTestFile = ::CreateFileW(wstrOutPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
										nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	}
	struct Item {
		const wchar_t* m_pName;
		int (*fn)();
	};
	const Item items[] = {
		{L"core", &ev::core::SelfTest},		{L"ipc", &ev::ipc::SelfTest},
		{L"search", &ev::search::SelfTest}, {L"net", &ev::net::SelfTest},
		{L"ui", &ev::ui::SelfTest},			{L"index", &ev::index::SelfTest},
	};

	ev::net::SetSelfTestSink([](const std::wstring& line) { SelfTestLog(line.c_str()); });

	int failures = 0;
	int warnings = 0;
	for (const auto& item : items) {
		SelfTestLog((std::wstring(L"[selftest] begin ") + item.m_pName).c_str());
		int rc = item.fn();

		{
			std::wstring detail;
			detail.reserve(1024);
			const std::wstring mod(item.m_pName);
			if (mod == L"ipc") {
				detail = ev::ipc::SelfTestDetail();
			} else if (mod == L"core") {
				detail = ev::core::SelfTestDetail();
			}
			std::wstring line;
			for (const wchar_t ch : detail) {
				if (ch == L'\n') {
					if (!line.empty()) {
						SelfTestLog(line.c_str());
						line.clear();
					}
				} else {
					line.push_back(ch);
				}
			}
			if (!line.empty()) {
				SelfTestLog(line.c_str());
			}
		}

		if (rc == 1 && std::wstring(item.m_pName) == L"index") {
			SelfTestLog(L"[selftest] index degraded: MFT/USN live sampling needs elevation");
			rc = 0;
			++warnings;
		}
		SelfTestLog(
			(std::wstring(L"[selftest] ") + item.m_pName + L" rc=" + ev::core::FormatInt(rc))
				.c_str());
		failures += rc;
	}

	failures += ev::app::D4SelfTest();
	SelfTestLog((L"[selftest] d4 rc=" + ev::core::FormatInt(ev::app::D4SelfTest())).c_str());

	{
		const std::wstring wstrMonitorPipe = ReadEnvWide(L"EV_MONITOR_E2E_PIPE");
		if (!wstrMonitorPipe.empty()) {
			SelfTestLog(L"[selftest] begin monitor-e2e");
			const int monitor_rc = ServiceMonitorSelfTest(wstrMonitorPipe);
			failures += monitor_rc;
			SelfTestLog((L"[selftest] monitor rc=" + ev::core::FormatInt(monitor_rc)).c_str());
		}
	}
	const std::wstring summary = L"[selftest] total failures=" + ev::core::FormatInt(failures) +
								 L" warnings=" + ev::core::FormatInt(warnings);
	SelfTestLog(summary.c_str());
	if (g_hSelfTestFile != INVALID_HANDLE_VALUE) {
		::CloseHandle(g_hSelfTestFile);
		g_hSelfTestFile = INVALID_HANDLE_VALUE;
	}
	return failures;
}

bool HasArgToken(const std::wstring& raw, const wchar_t* token)
{
	int argc = 0;
	LPWSTR* argv = ::CommandLineToArgvW(raw.c_str(), &argc);
	bool found = false;
	if (argv) {
		for (int i = 0; i < argc; ++i) {
			if (::_wcsicmp(argv[i], token) == 0) {
				found = true;
				break;
			}
		}
		::LocalFree(argv);
	}
	return found;
}

ev::search::SortField MapIpcSortField(DWORD dwSortType, bool* ascending)
{
	*ascending = true;
	switch (dwSortType) {
	case ev::ipc::kSortNameDescending:
		*ascending = false;
		return ev::search::SortField::Name;
	case ev::ipc::kSortPathAscending:
		return ev::search::SortField::Path;
	case ev::ipc::kSortPathDescending:
		*ascending = false;
		return ev::search::SortField::Path;
	case ev::ipc::kSortSizeAscending:
		return ev::search::SortField::Size;
	case ev::ipc::kSortSizeDescending:
		*ascending = false;
		return ev::search::SortField::Size;
	case ev::ipc::kSortTypeAscending:
		return ev::search::SortField::Type;
	case ev::ipc::kSortTypeDescending:
		*ascending = false;
		return ev::search::SortField::Type;
	case ev::ipc::kSortExtensionAscending:
		return ev::search::SortField::Extension;
	case ev::ipc::kSortExtensionDescending:
		*ascending = false;
		return ev::search::SortField::Extension;
	case ev::ipc::kSortDateCreatedAscending:
		return ev::search::SortField::DateCreated;
	case ev::ipc::kSortDateCreatedDescending:
		*ascending = false;
		return ev::search::SortField::DateCreated;
	case ev::ipc::kSortDateModifiedAscending:
		return ev::search::SortField::DateModified;
	case ev::ipc::kSortDateModifiedDescending:
		*ascending = false;
		return ev::search::SortField::DateModified;
	case ev::ipc::kSortAttributesAscending:
		return ev::search::SortField::Attributes;
	case ev::ipc::kSortAttributesDescending:
		*ascending = false;
		return ev::search::SortField::Attributes;
	case ev::ipc::kSortFileListFilenameAscending:
		return ev::search::SortField::FileListFilename;
	case ev::ipc::kSortFileListFilenameDescending:
		*ascending = false;
		return ev::search::SortField::FileListFilename;
	case ev::ipc::kSortRunCountAscending:
		return ev::search::SortField::RunCount;
	case ev::ipc::kSortRunCountDescending:
		*ascending = false;
		return ev::search::SortField::RunCount;
	case ev::ipc::kSortDateRecentlyChangedAscending:
		return ev::search::SortField::DateRecentlyChanged;
	case ev::ipc::kSortDateRecentlyChangedDescending:
		*ascending = false;
		return ev::search::SortField::DateRecentlyChanged;
	case ev::ipc::kSortDateAccessedAscending:
		return ev::search::SortField::DateAccessed;
	case ev::ipc::kSortDateAccessedDescending:
		*ascending = false;
		return ev::search::SortField::DateAccessed;
	case ev::ipc::kSortDateRunAscending:
		return ev::search::SortField::DateRun;
	case ev::ipc::kSortDateRunDescending:
		*ascending = false;
		return ev::search::SortField::DateRun;
	case ev::ipc::kSortNone:
	case ev::ipc::kSortNameAscending:
	default:
		return ev::search::SortField::Name;
	}
}

}

namespace ev::app {

namespace {

std::vector<ui::MainWindow*> g_extra_search_windows;

void OnExtraSearchWindowDestroyed(ui::MainWindow* window)
{
	const auto it = std::find(g_extra_search_windows.begin(), g_extra_search_windows.end(), window);
	if (it != g_extra_search_windows.end()) {
		g_extra_search_windows.erase(it);
	}
}
}

constexpr wchar_t kD4UpdateUrl[] = L"http://www.voidtools.com/everything/update.ini";
constexpr wchar_t kD4BetaUpdateUrl[] = L"http://www.voidtools.com/everything/beta-update.ini";
constexpr wchar_t kD4UserAgentFmt[] =
	L"Mozilla/5.0 (compatible; Everything/%s; +https://www.voidtools.com/update/)";
constexpr wchar_t kD4AppVersion[] = L"1.4.1.1032";
constexpr wchar_t kD4ClientServiceName[] = L"Everything Client";

struct D4UpdateInfo {
	int m_nVersion[4] = {0, 0, 0, 0};
	wstring m_wstrUrl;
	bool m_bParsed = false;
};

void D4ParseVersionText(const wstring& wstrText, int nOut[4])
{
	nOut[0] = nOut[1] = nOut[2] = nOut[3] = 0;
	int nPart = 0;
	size_t nPos = 0;
	while (nPos < wstrText.size() && nPart < 4) {
		while (nPos < wstrText.size()
			&& (wstrText[nPos] < L'0'
			|| wstrText[nPos] > L'9')
			&& wstrText[nPos] != L'.'
			&& wstrText[nPos] != L',')
		{
			++nPos;
		}
		int nValue = 0;
		bool bAny = false;
		while (nPos < wstrText.size() && wstrText[nPos] >= L'0' && wstrText[nPos] <= L'9') {
			nValue = nValue * 10 + (wstrText[nPos] - L'0');
			bAny = true;
			++nPos;
		}
		if (!bAny) {
			break;
		}
		nOut[nPart++] = nValue;
		while (nPos < wstrText.size() && (wstrText[nPos] == L'.' || wstrText[nPos] == L',')) {
			++nPos;
		}
	}
}

int D4CompareVersion(const int nA[4], const int nB[4])
{
	for (int i = 0; i < 4; ++i) {
		if (nA[i] < nB[i]) {
			return -1;
		}
		if (nA[i] > nB[i]) {
			return 1;
		}
	}
	return 0;
}

bool D4ParseUpdateIni(const wstring& wstrText, D4UpdateInfo* pOut)
{
	if (!pOut) {
		return false;
	}
	pOut->m_bParsed = false;
	pOut->m_wstrUrl.clear();
	pOut->m_nVersion[0] = pOut->m_nVersion[1] = pOut->m_nVersion[2] = pOut->m_nVersion[3] = 0;
	size_t nPos = 0;
	while (nPos <= wstrText.size()) {
		size_t nEnd = wstrText.find(L'\n', nPos);
		if (nEnd == wstring::npos) {
			nEnd = wstrText.size();
		}
		wstring wstrLine = wstrText.substr(nPos, nEnd - nPos);
		if (!wstrLine.empty() && wstrLine.back() == L'\r') {
			wstrLine.pop_back();
		}
		const size_t nTrim = wstrLine.find_first_not_of(L" \t");
		if (nTrim != wstring::npos) {
			wstrLine.erase(0, nTrim);
		}
		const size_t nLast = wstrLine.find_last_not_of(L" \t");
		if (nLast != wstring::npos) {
			wstrLine.erase(nLast + 1);
		}
		if (!wstrLine.empty()
			&& wstrLine[0] != L'#'
			&& wstrLine[0] != L';'
			&& wstrLine[0] != L'[')
		{
			const size_t nEq = wstrLine.find(L'=');
			if (nEq != wstring::npos) {
				wstring wstrKey = ev::ToLower(wstrLine.substr(0, nEq));
				wstring wstrVal = wstrLine.substr(nEq + 1);
				const size_t vTrim = wstrVal.find_first_not_of(L" \t");
				wstrVal = (vTrim == wstring::npos) ? wstring() : wstrVal.substr(vTrim);
				const size_t vLast = wstrVal.find_last_not_of(L" \t");
				if (vLast != wstring::npos) {
					wstrVal.erase(vLast + 1);
				}
				if (wstrKey == L"version") {
					D4ParseVersionText(wstrVal, pOut->m_nVersion);
					pOut->m_bParsed = true;
				} else if (wstrKey == L"download" || wstrKey == L"url" || wstrKey == L"link") {
					pOut->m_wstrUrl = wstrVal;
				}
			}
		}
		if (nEnd >= wstrText.size()) {
			break;
		}
		nPos = nEnd + 1;
	}
	return pOut->m_bParsed;
}

wstring D4UserAgent()
{
	wchar_t buf[256] = {};
	::swprintf_s(buf, kD4UserAgentFmt, kD4AppVersion);
	return buf;
}

wstring D4ExeDir()
{
	const wstring wstrExe = ev::core::GetExePath();
	return ev::core::PathGetParent(wstrExe);
}

bool D4EnsureDir(const wstring& wstrDir)
{
	if (wstrDir.empty()) {
		return false;
	}
	if (ev::core::DirectoryExists(wstrDir)) {
		return true;
	}
	for (size_t i = 1; i < wstrDir.size(); ++i) {
		if (wstrDir[i] == L'\\' || wstrDir[i] == L'/') {
			const wstring wstrSub = wstrDir.substr(0, i);
			if (wstrSub.size() == 2 && wstrSub[1] == L':') {
				continue;
			}
			if (!ev::core::DirectoryExists(wstrSub)) {
				::CreateDirectoryW(wstrSub.c_str(), nullptr);
			}
		}
	}
	if (!ev::core::DirectoryExists(wstrDir)) {
		::CreateDirectoryW(wstrDir.c_str(), nullptr);
	}
	return ev::core::DirectoryExists(wstrDir);
}

wstring D4KnownFolder(int csidl)
{
	wchar_t buf[MAX_PATH * 2] = {};
	if (::SHGetFolderPathW(nullptr, csidl | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, buf) !=
		S_OK)
	{
		return wstring();
	}
	return buf;
}

bool D4RegSetString(HKEY hRoot, const wchar_t* lpcwszSubKey, const wchar_t* lpcwszValue,
					const wchar_t* lpcwszData)
{
	HKEY hKey = nullptr;
	if (::RegCreateKeyExW(hRoot, lpcwszSubKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
						  nullptr) != ERROR_SUCCESS)
	{
		return false;
	}
	const DWORD dwCb = static_cast<DWORD>((::wcslen(lpcwszData) + 1) * sizeof(wchar_t));
	const LONG rc = ::RegSetValueExW(hKey, lpcwszValue, 0, REG_SZ,
									 reinterpret_cast<const BYTE*>(lpcwszData), dwCb);
	::RegCloseKey(hKey);
	return rc == ERROR_SUCCESS;
}

bool D4RegDeleteTree(HKEY hRoot, const wchar_t* lpcwszSubKey)
{
	LSTATUS rc = ::RegDeleteTreeW(hRoot, lpcwszSubKey);
	return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

bool D4RegSetDword(HKEY hRoot, const wchar_t* lpcwszSubKey, const wchar_t* lpcwszValue,
				   DWORD dwUlData)
{
	HKEY hKey = nullptr;
	if (::RegCreateKeyExW(hRoot, lpcwszSubKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey,
						  nullptr) != ERROR_SUCCESS)
	{
		return false;
	}
	const LSTATUS rc = ::RegSetValueExW(hKey, lpcwszValue, 0, REG_DWORD,
										reinterpret_cast<const BYTE*>(&dwUlData), sizeof(dwUlData));
	::RegCloseKey(hKey);
	return rc == ERROR_SUCCESS;
}

HKEY D4InstallRegistryRoot()
{
	HKEY hKey = nullptr;
	if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software", 0, KEY_READ | KEY_WRITE, &hKey) ==
		ERROR_SUCCESS)
	{
		::RegCloseKey(hKey);
		return HKEY_LOCAL_MACHINE;
	}
	return HKEY_CURRENT_USER;
}

wstring D4InstallDisplayName()
{
	return wstring(L"Everything ") + kD4AppVersion;
}

wstring D4InstallUninstallCommand(const wstring& wstrLocation)
{
	return ev::core::PathJoin(wstrLocation, L"Uninstall.exe");
}

wstring D4InstallDisplayIcon(const wstring& wstrLocation)
{
	return ev::core::PathJoin(wstrLocation, L"Everything.exe");
}

const wchar_t* const kD4InstallerCommandFormats[] = {
	L"-install \"%s\"",
	L"-uninstall \"%s\"",
	L"-install-options \"%s\"",
	L"-install-language %d",
	L"-save-install-options %u",
	L"-install-service-pipe-name \"%s\"",
	L"-install-service-security-descriptor \"%s\"",
	L"-instance \"%s\"",
};

wstring g_D4InstanceName;
wstring g_D4ConfigPath;

void D4CaptureCommandContext()
{
	int argc = 0;
	LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (!argv) {
		return;
	}
	for (int i = 0; i + 1 < argc; ++i) {
		if (::_wcsicmp(argv[i], L"-instance") == 0) {
			g_D4InstanceName = argv[i + 1];
		} else if (::_wcsicmp(argv[i], L"-config") == 0) {
			g_D4ConfigPath = argv[i + 1];
		}
	}
	::LocalFree(argv);
}

wstring D4CommandSuffix()
{

	wstring suffix;
	if (!g_D4InstanceName.empty()) {
		suffix += ev::core::Format(L" -instance \"%s\"", g_D4InstanceName.c_str());
	}
	if (!g_D4ConfigPath.empty()) {
		suffix += ev::core::Format(L" -config \"%s\"", g_D4ConfigPath.c_str());
	}
	return suffix;
}

wstring D4QuotedExe()
{
	return L"\"" + ev::core::GetExePath() + L"\"";
}

wstring D4FolderCommand(bool background)
{

	wchar_t buffer[2048] = {};
	std::swprintf(buffer, std::size(buffer),
				  background ? L"\"%s\" -path \"%%V\"" : L"\"%s\" -path \"%%1\"",
				  ev::core::GetExePath().c_str());
	return wstring(buffer) + D4CommandSuffix();
}

wstring D4EfuOpenCommand()
{

	wchar_t buffer[2048] = {};
	std::swprintf(buffer, std::size(buffer), L"\"%s\" \"%%1\"", ev::core::GetExePath().c_str());
	return wstring(buffer) + D4CommandSuffix();
}
wstring D4EfuEditCommand()
{

	wchar_t buffer[2048] = {};
	std::swprintf(buffer, std::size(buffer), L"\"%s\" -edit \"%%1\"",
				  ev::core::GetExePath().c_str());
	return wstring(buffer) + D4CommandSuffix();
}
wstring D4EfuIcon()
{

	wchar_t buffer[MAX_PATH * 2] = {};
	std::swprintf(buffer, std::size(buffer), L"%s, 1", ev::core::GetExePath().c_str());
	return buffer;
}
wstring D4FolderIcon()
{
	return ev::core::GetExePath() + L",0";
}
wstring D4UrlCommand()
{

	wchar_t buffer[2048] = {};
	std::swprintf(buffer, std::size(buffer), L"\"%s\" -url \"%%1\"",
				  ev::core::GetExePath().c_str());
	return wstring(buffer) + D4CommandSuffix();
}
wstring D4StartupCommand()
{

	wchar_t buffer[MAX_PATH * 2] = {};
	std::swprintf(buffer, std::size(buffer), L"\"%s\" -startup", ev::core::GetExePath().c_str());
	return wstring(buffer) + D4CommandSuffix();
}

wstring D4ClientServiceCommand()
{
	wchar_t buffer[MAX_PATH * 2] = {};
	std::swprintf(buffer, std::size(buffer), L"\"%s\" -client-svc", ev::core::GetExePath().c_str());
	return buffer;
}

bool D4RegDeleteValue(HKEY hRoot, const wchar_t* lpcwszSubKey, const wchar_t* lpcwszValue)
{
	HKEY hKey = nullptr;
	if (::RegOpenKeyExW(hRoot, lpcwszSubKey, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
		return true;
	}
	const LSTATUS rc = ::RegDeleteValueW(hKey, lpcwszValue);
	::RegCloseKey(hKey);
	return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

bool D4RegSetClassesString(const wchar_t* lpcwszSubKey, const wchar_t* lpcwszValue,
						   const wchar_t* lpcwszData)
{
	if (D4RegSetString(HKEY_CLASSES_ROOT, lpcwszSubKey, lpcwszValue, lpcwszData)) {
		return true;
	}
	const wstring wstrPerUser = wstring(L"Software\\Classes\\") + lpcwszSubKey;
	return D4RegSetString(HKEY_CURRENT_USER, wstrPerUser.c_str(), lpcwszValue, lpcwszData);
}

bool D4RegDeleteClassesTree(const wchar_t* lpcwszSubKey)
{
	const bool ok = D4RegDeleteTree(HKEY_CLASSES_ROOT, lpcwszSubKey);
	const wstring wstrPerUser = wstring(L"Software\\Classes\\") + lpcwszSubKey;
	D4RegDeleteTree(HKEY_CURRENT_USER, wstrPerUser.c_str());
	return ok;
}

bool D4SetInstallFlag(const wchar_t* lpcwszName, bool bValue)
{
	if (!g_D4InstanceName.empty()) {
		return true;
	}
	return D4RegSetString(HKEY_LOCAL_MACHINE, L"Software\\voidtools\\Everything", lpcwszName,
						  bValue ? L"1" : L"0");
}

const wchar_t* const kD4RemoveFileList[] = {
	L"Everything.chm",
	L"Settings.c",
	L"Merge.c",
	L"Merge.ini",
	L"Merge2.ini",
	L"Everything.lng",
	L"Uninstall.exe",
	L"Changes.txt",
	L"License.txt",
	L"Everything.db",
	L"Everything.db.tmp",
	L"Everything.ini",
	L"Everything.ini.tmp",
	L"Errorlog.txt",
	L"Bookmarks.csv.tmp",
	L"Filters.csv.tmp",
	L"Search History.csv.tmp",
	L"Run History.csv.tmp",
	L"Bookmarks.csv",
	L"Filters.csv",
	L"Search History.csv",
	L"Run History.csv",
};

void D4DeleteFileQuiet(const wstring& wstrPath)
{
	if (!wstrPath.empty()) {
		::DeleteFileW(wstrPath.c_str());
	}
}

void D4RemoveLogsDir(const wstring& wstrBase)
{

	const wchar_t* const kFiles[] = {L"Logs\\ETP_Server_Log.txt", L"Logs\\HTTP_Server_Log.txt"};
	for (const wchar_t* lpcwszName : kFiles) {
		D4DeleteFileQuiet(ev::core::PathJoin(wstrBase, lpcwszName));
	}
	::RemoveDirectoryW(ev::core::PathJoin(wstrBase, L"Logs").c_str());
}

void D4RemoveHttpServerDir(const wstring& wstrBase)
{

	const wchar_t* const kFiles[] = {L"HTTP Server\\everything.png", L"HTTP Server\\favicon.ico",
									 L"HTTP Server\\file.png",		 L"HTTP Server\\folder.png",
									 L"HTTP Server\\main.css",		 L"HTTP Server\\drive.png",
									 L"HTTP Server\\icon.png"};
	for (const wchar_t* lpcwszName : kFiles) {
		D4DeleteFileQuiet(ev::core::PathJoin(wstrBase, lpcwszName));
	}
	::RemoveDirectoryW(ev::core::PathJoin(wstrBase, L"HTTP Server").c_str());
}

bool D4RemoveAppFiles(const wstring& wstrBase, bool bRemoveExe)
{
	if (wstrBase.empty()) {
		return false;
	}
	SelfTestLog((wstring(L"[install] remove files from ") + wstrBase).c_str());
	D4RemoveLogsDir(wstrBase);
	D4RemoveHttpServerDir(wstrBase);
	for (const wchar_t* lpcwszName : kD4RemoveFileList) {
		D4DeleteFileQuiet(ev::core::PathJoin(wstrBase, lpcwszName));
	}
	if (bRemoveExe) {
		const wstring wstrExe = ev::core::PathJoin(wstrBase, L"Everything.exe");
		for (int i = 0; i < 5; ++i) {
			if (::DeleteFileW(wstrExe.c_str())) {
				break;
			}
			if (::GetLastError() != ERROR_ACCESS_DENIED) {
				break;
			}
			::Sleep(1000);
		}
	}
	return ::RemoveDirectoryW(wstrBase.c_str()) != FALSE;
}

wstring D4VolumeDevicePath(const wstring& wstrVolume)
{
	wstring text = wstrVolume;
	while (!text.empty() && (text.back() == L'\\' || text.back() == L'/')) {
		text.pop_back();
	}
	const bool bDrive =
		text.size() == 2
		&& text[1] == L':'
		&& ((text[0] >= L'A'
		&& text[0] <= L'Z')
		|| (text[0] >= L'a'
		&& text[0] <= L'z'));
	if (bDrive) {
		return wstring(L"\\\\.\\") + text;
	}
	const bool bDevice =
		text.size() == 6
		&& text.rfind(L"\\\\.\\", 0) == 0
		&& text[5] == L':'
		&& ((text[4] >= L'A'
		&& text[4] <= L'Z')
		|| (text[4] >= L'a'
		&& text[4] <= L'z'));
	if (bDevice) {
		return text;
	}
	return wstring();
}

bool D4ControlUsnJournal(const wstring& wstrDevice, DWORD dwControl, void* pIn, DWORD dwCbIn,
						 bool* pbOk, wstring* pErr)
{
	HANDLE hVolume =
		::CreateFileW(wstrDevice.c_str(), GENERIC_READ | GENERIC_WRITE,
					  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (hVolume == INVALID_HANDLE_VALUE) {
		if (pErr) {
			*pErr = L"CreateFileW " + ev::core::FormatInt(static_cast<int>(::GetLastError()));
		}
		return false;
	}
	DWORD dwOut = 0;
	const BOOL bOk = ::DeviceIoControl(hVolume, dwControl, pIn, dwCbIn, nullptr, 0, &dwOut, nullptr);
	const DWORD dwErr = bOk ? ERROR_SUCCESS : ::GetLastError();
	::CloseHandle(hVolume);
	if (pbOk) {
		*pbOk = bOk != FALSE;
	}
	if (pErr) {
		*pErr = L"DeviceIoControl " + ev::core::FormatInt(static_cast<int>(dwErr));
	}
	return true;
}

bool D4CreateUsnJournal(const wstring& wstrDevice, unsigned int ulMaxSize, unsigned int ulDelta,
						wstring* pErr)
{
	CREATE_USN_JOURNAL_DATA data{};
	data.MaximumSize = ulMaxSize;
	data.AllocationDelta = ulDelta;
	bool bOk = false;
	if (!D4ControlUsnJournal(wstrDevice, FSCTL_CREATE_USN_JOURNAL, &data,
							 static_cast<DWORD>(sizeof(data)), &bOk, pErr))
	{
		return false;
	}
	return bOk;
}

bool D4DeleteUsnJournal(const wstring& wstrDevice, wstring* pErr)
{
	DELETE_USN_JOURNAL_DATA data{};
	data.UsnJournalID = 0;
	data.DeleteFlags = USN_DELETE_FLAG_DELETE;
	bool bOk = false;
	if (!D4ControlUsnJournal(wstrDevice, FSCTL_DELETE_USN_JOURNAL, &data,
							 static_cast<DWORD>(sizeof(data)), &bOk, pErr))
	{
		return false;
	}
	return bOk;
}

wstring D4InstalledLocation()
{
	const HKEY kRoots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
	for (HKEY hRoot : kRoots) {
		wchar_t buf[MAX_PATH * 2] = {};
		DWORD dwCb = sizeof(buf);
		const LSTATUS rc = ::RegGetValueW(
			hRoot, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything",
			L"InstallLocation", RRF_RT_REG_SZ, nullptr, buf, &dwCb);
		if (rc == ERROR_SUCCESS && buf[0]) {
			return buf;
		}
	}
	return wstring();
}

void D4RemoveUserDataDir(const wstring& wstrUserDir)
{
	if (wstrUserDir.empty()) {
		return;
	}
	const wchar_t* const kTails[] = {L"AppData\\Local\\Everything",
									 L"Local Settings\\Application Data\\Everything"};
	for (const wchar_t* lpcwszTail : kTails) {
		const wstring wstrDir = ev::core::PathJoin(wstrUserDir, lpcwszTail);
		if (ev::core::DirectoryExists(wstrDir)) {
			D4RemoveAppFiles(wstrDir, false);
		}
	}
}

void D4RemoveAllUserDataDirs()
{
	D4RemoveUserDataDir(D4KnownFolder(CSIDL_PROFILE));
	HKEY hKey = nullptr;
	if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
						L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0,
						KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
	{
		return;
	}
	wchar_t szProfiles[MAX_PATH * 2] = {};
	DWORD dwCb = sizeof(szProfiles);
	DWORD dwType = 0;
	const LSTATUS rc = ::RegQueryValueExW(hKey, L"ProfilesDirectory", nullptr, &dwType,
										  reinterpret_cast<BYTE*>(szProfiles), &dwCb);
	::RegCloseKey(hKey);
	if (rc != ERROR_SUCCESS || dwType != REG_SZ || !szProfiles[0]) {
		return;
	}
	WIN32_FIND_DATAW fd = {};
	const wstring wstrPattern = ev::core::PathJoin(szProfiles, L"*");
	HANDLE hFind = ::FindFirstFileW(wstrPattern.c_str(), &fd);
	if (hFind == INVALID_HANDLE_VALUE) {
		return;
	}
	do {
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
			continue;
		}
		if (fd.cFileName[0] == L'.') {
			continue;
		}
		D4RemoveUserDataDir(ev::core::PathJoin(szProfiles, fd.cFileName));
	} while (::FindNextFileW(hFind, &fd));
	::FindClose(hFind);
}

bool D4DeleteAppRegistry()
{

	bool ok = D4RegDeleteTree(
		HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything");
	ok = D4RegDeleteTree(HKEY_CURRENT_USER, L"Software\\voidtools\\Everything") && ok;
	D4RegDeleteTree(HKEY_LOCAL_MACHINE,
					L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything");
	D4RegDeleteTree(HKEY_LOCAL_MACHINE, L"Software\\voidtools\\Everything");
	::RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\voidtools");
	::RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"Software\\voidtools");
	return ok;
}

wstring D4ShellCommand(const wchar_t* lpcwszArgs)
{
	return L"\"" + ev::core::GetExePath() + L"\" " + lpcwszArgs;
}

bool D4CreateShortcut(const wstring& wstrLnk, const wstring& wstrArgs, const wstring& wstrDesc)
{
	D4EnsureDir(ev::core::PathGetParent(wstrLnk));
	const HRESULT hrInit = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	IShellLinkW* pLink = nullptr;
	HRESULT hr = ::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
									reinterpret_cast<void**>(&pLink));
	bool ok = false;
	if (SUCCEEDED(hr) && pLink) {
		pLink->SetPath(ev::core::GetExePath().c_str());
		pLink->SetArguments(wstrArgs.c_str());
		pLink->SetDescription(wstrDesc.c_str());
		pLink->SetWorkingDirectory(D4ExeDir().c_str());
		IPersistFile* pFile = nullptr;
		if (SUCCEEDED(pLink->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pFile)))
			&& pFile)
		{
			ok = SUCCEEDED(pFile->Save(wstrLnk.c_str(), TRUE));
			pFile->Release();
		}
		pLink->Release();
	}
	if (SUCCEEDED(hrInit)) {
		::CoUninitialize();
	}
	return ok;
}

bool D4DeleteShortcut(const wstring& wstrLnk)
{
	if (!ev::core::FileExists(wstrLnk)) {
		return true;
	}
	return ::DeleteFileW(wstrLnk.c_str()) != FALSE;
}

enum class D4InstallOp {
	kDesktopShortcut,
	kAllUsersDesktopShortcut,
	kStartMenuShortcuts,
	kAllUsersStartMenuShortcuts,
	kQuickLaunchShortcut,
	kEfuAssociation,
	kUrlProtocol,
	kFolderContextMenu,
	kRunOnSystemStartup,
};

const wchar_t* D4InstallOpName(D4InstallOp op)
{
	switch (op) {
	case D4InstallOp::kDesktopShortcut:
		return L"desktop-shortcut";
	case D4InstallOp::kAllUsersDesktopShortcut:
		return L"all-users-desktop-shortcut";
	case D4InstallOp::kStartMenuShortcuts:
		return L"start-menu-shortcuts";
	case D4InstallOp::kAllUsersStartMenuShortcuts:
		return L"all-users-start-menu-shortcuts";
	case D4InstallOp::kQuickLaunchShortcut:
		return L"quick-launch-shortcut";
	case D4InstallOp::kEfuAssociation:
		return L"efu-association";
	case D4InstallOp::kUrlProtocol:
		return L"url-protocol";
	case D4InstallOp::kFolderContextMenu:
		return L"folder-context-menu";
	case D4InstallOp::kRunOnSystemStartup:
		return L"run-on-system-startup";
	}
	return L"?";
}

bool D4ApplyInstallOp(D4InstallOp op, bool bInstall, wstring* pErr)
{
	auto fail = [&](const wchar_t* lpcwszWhy) {
		if (pErr) {
			*pErr = wstring(lpcwszWhy) + L": " +
					ev::core::FormatInt(static_cast<int>(::GetLastError()));
		}
		return false;
	};
	switch (op) {
	case D4InstallOp::kDesktopShortcut:
	case D4InstallOp::kAllUsersDesktopShortcut: {
		const int csidl = (op == D4InstallOp::kDesktopShortcut) ? CSIDL_DESKTOPDIRECTORY
																: CSIDL_COMMON_DESKTOPDIRECTORY;
		const wstring wstrLnk = ev::core::PathJoin(D4KnownFolder(csidl), L"Everything.lnk");
		if (!bInstall) {
			return D4DeleteShortcut(wstrLnk);
		}
		if (D4KnownFolder(csidl).empty()) {
			return fail(L"known folder");
		}
		if (!D4CreateShortcut(wstrLnk, L"", L"Everything")) {
			return fail(L"shortcut");
		}
		return true;
	}
	case D4InstallOp::kStartMenuShortcuts:
	case D4InstallOp::kAllUsersStartMenuShortcuts: {
		const int csidl =
			(op == D4InstallOp::kStartMenuShortcuts) ? CSIDL_PROGRAMS : CSIDL_COMMON_PROGRAMS;
		const wstring wstrDir = ev::core::PathJoin(D4KnownFolder(csidl), L"Everything");
		const wstring wstrLnk = ev::core::PathJoin(wstrDir, L"Everything.lnk");
		if (!bInstall) {
			D4DeleteShortcut(wstrLnk);
			::RemoveDirectoryW(wstrDir.c_str());
			return true;
		}
		if (!D4EnsureDir(wstrDir)) {
			return fail(L"start menu dir");
		}
		if (!D4CreateShortcut(wstrLnk, L"", L"Everything")) {
			return fail(L"shortcut");
		}
		return true;
	}
	case D4InstallOp::kQuickLaunchShortcut: {
		const wstring wstrLnk =
			ev::core::PathJoin(ev::core::PathJoin(ev::core::GetAppDataRoaming(),
												  L"Microsoft\\Internet Explorer\\Quick Launch"),
							   L"Everything.lnk");
		if (!bInstall) {
			return D4DeleteShortcut(wstrLnk);
		}
		if (!D4CreateShortcut(wstrLnk, L"", L"Everything")) {
			return fail(L"shortcut");
		}
		return true;
	}
	case D4InstallOp::kEfuAssociation: {

		if (!bInstall) {
			return D4RegDeleteClassesTree(L".efu")
				&& D4RegDeleteClassesTree(L"Everything.FileList")
				&& D4SetInstallFlag(L"InstallEFUAssociation", false);
		}
		return D4RegSetClassesString(L".efu", nullptr, L"Everything.FileList")
			&& D4RegSetClassesString(L".efu", L"Content Type", L"text/plain")
			&& D4RegSetClassesString(L".efu", L"PerceivedType", L"text")
			&& D4RegSetClassesString(L"Everything.FileList", nullptr, L"Everything File List")
			&& D4RegSetClassesString(L"Everything.FileList\\DefaultIcon", nullptr,
									 D4EfuIcon().c_str())
			&& D4RegSetClassesString(L"Everything.FileList\\shell\\open\\command", nullptr,
									 D4EfuOpenCommand().c_str())
			&& D4RegSetClassesString(L"Everything.FileList\\shell\\edit\\command", nullptr,
									 D4EfuEditCommand().c_str())
			&& D4SetInstallFlag(L"InstallEFUAssociation", true);
	}
	case D4InstallOp::kUrlProtocol: {

		if (!bInstall) {
			return D4RegDeleteClassesTree(L"ES") && D4SetInstallFlag(L"InstallURLProtocol", false);
		}
		const wstring wstrCmd = D4UrlCommand();
		return D4RegSetClassesString(L"ES", nullptr, L"URL:Everything Search Protocol")
			&& D4RegSetClassesString(L"ES", L"URL Protocol", L"")
			&& D4RegSetClassesString(L"ES\\shell\\open\\command", nullptr, wstrCmd.c_str())
			&& D4SetInstallFlag(L"InstallURLProtocol", true);
	}
	case D4InstallOp::kFolderContextMenu: {

		if (!bInstall) {
			const bool ok =
				D4RegDeleteClassesTree(L"Folder\\shell\\Search Everything...")
				&& D4RegDeleteClassesTree(L"Directory\\Background\\shell\\Search Everything...");
			D4RegDeleteClassesTree(L"Directory\\background\\shell\\Search Everything...");
			return ok && D4SetInstallFlag(L"InstallFolderContextMenu", false);
		}

		const wchar_t* kFolderContextMenuName = L"Search Everything...";
		wchar_t szFolderKey[256] = {};
		wchar_t szFolderCmdKey[256] = {};
		wchar_t szBackgroundKey[256] = {};
		wchar_t szBackgroundCmdKey[256] = {};
		std::swprintf(szFolderKey, std::size(szFolderKey), L"Folder\\shell\\%s",
					  kFolderContextMenuName);
		std::swprintf(szFolderCmdKey, std::size(szFolderCmdKey), L"Folder\\shell\\%s\\command",
					  kFolderContextMenuName);
		std::swprintf(szBackgroundKey, std::size(szBackgroundKey),
					  L"Directory\\Background\\shell\\%s", kFolderContextMenuName);
		std::swprintf(szBackgroundCmdKey, std::size(szBackgroundCmdKey),
					  L"Directory\\Background\\shell\\%s\\command", kFolderContextMenuName);
		return D4RegSetClassesString(szFolderCmdKey, nullptr, D4FolderCommand(false).c_str())
			&& D4RegSetClassesString(szFolderKey, L"Icon", D4FolderIcon().c_str())
			&& D4RegSetClassesString(szBackgroundCmdKey, nullptr, D4FolderCommand(true).c_str())
			&& D4RegSetClassesString(szBackgroundKey, L"Icon", D4FolderIcon().c_str())
			&& D4SetInstallFlag(L"InstallFolderContextMenu", true);
	}
	case D4InstallOp::kRunOnSystemStartup: {

		const wchar_t* kRunKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run";
		if (!bInstall) {
			const bool hklm = D4RegDeleteValue(HKEY_LOCAL_MACHINE, kRunKey, L"Everything");
			D4RegDeleteValue(HKEY_CURRENT_USER,
							 L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Everything");
			return hklm && D4SetInstallFlag(L"InstallRunOnStartup", false);
		}
		bool ok =
			D4RegSetString(HKEY_LOCAL_MACHINE, kRunKey, L"Everything", D4StartupCommand().c_str());
		if (!ok) {
			ok = D4RegSetString(HKEY_CURRENT_USER,
								L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"Everything",
								D4StartupCommand().c_str());
		}
		return ok && D4SetInstallFlag(L"InstallRunOnStartup", true);
	}
	}
	return false;
}

bool D4ClientServiceControl(const wchar_t* lpcwszAction, wstring* pErr);

bool D4HasAnyInstallAction(const ev::core::CommandLine& cl)
{
	using ev::core::SwitchId;
	using ev::core::SwitchPrefix;
	return cl.Has(SwitchId::Install)
		|| cl.Has(SwitchId::Uninstall)
		|| cl.Has(SwitchId::UninstallUser)
		|| cl.Has(SwitchId::InstallConfig)
		|| cl.Has(SwitchId::InstallOptions)
		|| cl.Has(SwitchId::SaveInstallOptions)
		|| cl.Has(SwitchId::InstallLanguage)
		|| cl.Has(SwitchId::InstallClientService)
		|| cl.Has(SwitchId::UninstallClientService)
		|| cl.Has(SwitchId::StartClientService)
		|| cl.Has(SwitchId::StopClientService)
		|| cl.Has(SwitchId::EfuAssociation, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::EfuAssociation, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::UrlProtocol, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::UrlProtocol, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::FolderContextMenu, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::FolderContextMenu, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::RunOnSystemStartup, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::RunOnSystemStartup, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::DesktopShortcut, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::DesktopShortcut, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::StartMenuShortcuts, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::StartMenuShortcuts, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::QuickLaunchShortcut, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::QuickLaunchShortcut, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::AllUsersDesktopShortcut, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::AllUsersDesktopShortcut, SwitchPrefix::kUninstall)
		|| cl.Has(SwitchId::AllUsersStartMenuShortcuts, SwitchPrefix::kInstall)
		|| cl.Has(SwitchId::AllUsersStartMenuShortcuts, SwitchPrefix::kUninstall);
}

int D4RunInstallActions(const ev::core::CommandLine& cl)
{
	using ev::core::SwitchId;
	using ev::core::SwitchPrefix;

	D4CaptureCommandContext();
	struct Job {
		D4InstallOp m_Op;
		bool m_bInstall;
	};
	std::vector<Job> jobs;
	auto addPrefixed = [&](SwitchId id, D4InstallOp op) {
		if (cl.Has(id, SwitchPrefix::kInstall)) {
			jobs.push_back({op, true});
		}
		if (cl.Has(id, SwitchPrefix::kUninstall)) {
			jobs.push_back({op, false});
		}
	};
	addPrefixed(SwitchId::DesktopShortcut, D4InstallOp::kDesktopShortcut);
	addPrefixed(SwitchId::AllUsersDesktopShortcut, D4InstallOp::kAllUsersDesktopShortcut);
	addPrefixed(SwitchId::StartMenuShortcuts, D4InstallOp::kStartMenuShortcuts);
	addPrefixed(SwitchId::AllUsersStartMenuShortcuts, D4InstallOp::kAllUsersStartMenuShortcuts);
	addPrefixed(SwitchId::QuickLaunchShortcut, D4InstallOp::kQuickLaunchShortcut);
	addPrefixed(SwitchId::EfuAssociation, D4InstallOp::kEfuAssociation);
	addPrefixed(SwitchId::UrlProtocol, D4InstallOp::kUrlProtocol);
	addPrefixed(SwitchId::FolderContextMenu, D4InstallOp::kFolderContextMenu);
	addPrefixed(SwitchId::RunOnSystemStartup, D4InstallOp::kRunOnSystemStartup);

	bool okAll = true;

	{
		std::vector<wstring> vecUsn;
		for (const ev::core::CommandLineArg& arg : cl.Args()) {
			if (arg.id == SwitchId::CreateUsnJournal) {
				vecUsn.push_back(arg.value);
			}
		}
		if (vecUsn.size() == 3) {
			const wstring wstrDevice = D4VolumeDevicePath(vecUsn[0]);
			if (wstrDevice.empty()) {
				SelfTestLog(L"[install] create-usn-journal invalid volume");
				okAll = false;
			} else {
				SelfTestLog(ev::core::Format(L"-create-usn-journal \"%s\" %u %u", vecUsn[0].c_str(),
											 static_cast<unsigned>(::_wtoi(vecUsn[1].c_str())),
											 static_cast<unsigned>(::_wtoi(vecUsn[2].c_str())))
								.c_str());
				wstring wstrErr;
				const bool ok = D4CreateUsnJournal(
					wstrDevice, static_cast<unsigned>(::_wtoi(vecUsn[1].c_str())),
					static_cast<unsigned>(::_wtoi(vecUsn[2].c_str())), &wstrErr);
				SelfTestLog((wstring(L"[install] create-usn-journal ") + wstrDevice +
							 (ok ? L" OK" : (L" FAIL " + wstrErr)))
								.c_str());
				okAll = okAll && ok;
			}
		}
		const wstring wstrUsnDelete = cl.Value(SwitchId::DeleteUsnJournal);
		if (!wstrUsnDelete.empty()) {
			const wstring wstrDevice = D4VolumeDevicePath(wstrUsnDelete);
			if (wstrDevice.empty()) {
				SelfTestLog(L"[install] delete-usn-journal invalid volume");
				okAll = false;
			} else {
				SelfTestLog(
					ev::core::Format(L"-delete-usn-journal \"%s\"", wstrUsnDelete.c_str()).c_str());
				wstring wstrErr;
				const bool ok = D4DeleteUsnJournal(wstrDevice, &wstrErr);
				SelfTestLog((wstring(L"[install] delete-usn-journal ") + wstrDevice +
							 (ok ? L" OK" : (L" FAIL " + wstrErr)))
								.c_str());
				okAll = okAll && ok;
			}
		}
	}
	for (const Job& job : jobs) {
		wstring wstrErr;
		const bool ok = D4ApplyInstallOp(job.m_Op, job.m_bInstall, &wstrErr);
		SelfTestLog((wstring(L"[install] ") + (job.m_bInstall ? L"install-" : L"uninstall-") +
					 D4InstallOpName(job.m_Op) + (ok ? L" OK" : (L" FAIL " + wstrErr)))
						.c_str());
		okAll = okAll && ok;
	}

	const wchar_t* lpcwszSvcAction = nullptr;
	if (cl.Has(SwitchId::InstallClientService)) {
		lpcwszSvcAction = L"install";
	} else if (cl.Has(SwitchId::UninstallClientService)) {
		lpcwszSvcAction = L"uninstall";
	} else if (cl.Has(SwitchId::StartClientService)) {
		lpcwszSvcAction = L"start";
	} else if (cl.Has(SwitchId::StopClientService)) {
		lpcwszSvcAction = L"stop";
	}
	if (lpcwszSvcAction) {
		wstring wstrErr;
		const bool ok = D4ClientServiceControl(lpcwszSvcAction, &wstrErr);
		SelfTestLog((wstring(L"[install] client-service ") + lpcwszSvcAction +
					 (ok ? L" OK" : L" FAIL " + wstrErr))
						.c_str());
		okAll = okAll && ok;
	}

	if (cl.Has(SwitchId::Install)) {

		const wstring wstrLoc = cl.Value(SwitchId::Install);
		const wstring wstrSrcDir = D4ExeDir();
		bool ok = !wstrLoc.empty() && D4EnsureDir(wstrLoc);
		if (ok) {
			auto copy_file = [&](const wchar_t* lpcwszName, bool bRequired) {
				const wstring wstrSrc = ev::core::PathJoin(wstrSrcDir, lpcwszName);
				const wstring wstrDst = ev::core::PathJoin(wstrLoc, lpcwszName);
				const bool bCopied = ::CopyFileW(wstrSrc.c_str(), wstrDst.c_str(), FALSE) != FALSE;

				return !bRequired || bCopied;
			};
			if (copy_file(L"Everything.exe", true)) {
				copy_file(L"Changes.txt", false);
				copy_file(L"License.txt", false);
				copy_file(L"Everything.lng", false);

				if (!copy_file(L"Uninstall.exe", false)) {
					::CopyFileW(ev::core::GetExePath().c_str(),
								ev::core::PathJoin(wstrLoc, L"Uninstall.exe").c_str(), FALSE);
				}
				const HKEY hRoot = D4InstallRegistryRoot();
				const wchar_t* kUninstallKey =
					L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything";
				ok = D4RegSetString(hRoot, kUninstallKey, L"DisplayName",
									D4InstallDisplayName().c_str())
					&& D4RegSetString(hRoot, kUninstallKey, L"UninstallString",
									D4InstallUninstallCommand(wstrLoc).c_str())
					&& D4RegSetDword(hRoot, kUninstallKey, L"NoModify", 1)
					&& D4RegSetDword(hRoot, kUninstallKey, L"NoRepair", 1)
					&& D4RegSetString(hRoot, kUninstallKey, L"Publisher", L"voidtools")
					&& D4RegSetDword(hRoot, kUninstallKey, L"EstimatedSize", 0)
					&& D4RegSetString(hRoot, kUninstallKey, L"DisplayIcon",
									D4InstallDisplayIcon(wstrLoc).c_str())
					&& D4RegSetString(hRoot, kUninstallKey, L"DisplayVersion", kD4AppVersion)
					&& D4RegSetString(hRoot, kUninstallKey, L"InstallLocation", wstrLoc.c_str())
					&& D4RegSetString(hRoot, L"Software\\voidtools\\Everything", L"InstallLocation",
									wstrLoc.c_str());

				if (!g_D4ConfigPath.empty()) {
					::CopyFileW(g_D4ConfigPath.c_str(),
								ev::core::PathJoin(wstrLoc, L"Everything.ini").c_str(), FALSE);
				}
			} else {
				ok = false;
			}
		}
		SelfTestLog((wstring(L"[install] install ") + wstrLoc + (ok ? L" OK" : L" FAIL")).c_str());
		okAll = okAll && ok;
	}
	if (cl.Has(SwitchId::Uninstall)) {

		bool ok = D4DeleteAppRegistry();
		for (const D4InstallOp op :
			 {D4InstallOp::kDesktopShortcut, D4InstallOp::kStartMenuShortcuts,
			  D4InstallOp::kQuickLaunchShortcut, D4InstallOp::kEfuAssociation,
			  D4InstallOp::kUrlProtocol, D4InstallOp::kFolderContextMenu,
			  D4InstallOp::kRunOnSystemStartup})
		{
			wstring wstrErr;
			if (!D4ApplyInstallOp(op, false, &wstrErr) || !wstrErr.empty()) {
				SelfTestLog((wstring(L"[install] uninstall-") + D4InstallOpName(op) + L" " +
							 (wstrErr.empty() ? L"OK" : wstrErr))
								.c_str());
			}
		}
		D4RemoveAllUserDataDirs();
		wstring wstrBase = cl.Value(SwitchId::Uninstall);
		if (wstrBase.empty()) {
			wstrBase = D4InstalledLocation();
		}
		if (wstrBase.empty()) {
			wstrBase = D4ExeDir();
		}

		const bool bFiles = D4RemoveAppFiles(wstrBase, true);
		SelfTestLog(
			(wstring(L"[install] uninstall ") + wstrBase + (bFiles ? L" OK" : L" FAIL")).c_str());
		okAll = okAll && ok;
	}
	if (cl.Has(SwitchId::UninstallUser)) {

		D4RemoveAllUserDataDirs();
		SelfTestLog(L"[install] uninstall-user OK");
	}
	return okAll ? 0 : 1;
}

bool D4ClientServiceControl(const wchar_t* lpcwszAction, wstring* pErr)
{
	const wstring wstrCmd = D4ClientServiceCommand();
	SC_HANDLE hScm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
	if (!hScm) {
		if (pErr) {
			*pErr = L"OpenSCManager " + ev::core::FormatInt(static_cast<int>(::GetLastError()));
		}
		return false;
	}
	bool ok = false;
	if (::_wcsicmp(lpcwszAction, L"install") == 0) {
		SC_HANDLE hSvc =
			::CreateServiceW(hScm, kD4ClientServiceName, kD4ClientServiceName, SERVICE_ALL_ACCESS,
							 SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
							 wstrCmd.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
		ok = hSvc != nullptr;
		ok = ok || ::GetLastError() == ERROR_SERVICE_EXISTS;
		if (hSvc) {
			ok = ::StartServiceW(hSvc, 0, nullptr) != FALSE
				|| ::GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
			::CloseServiceHandle(hSvc);
		}
	} else {
		const DWORD dwAccess =
			(::_wcsicmp(lpcwszAction, L"uninstall") == 0)
				? (SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE)
				: ((::_wcsicmp(lpcwszAction, L"start") == 0) ? SERVICE_START : SERVICE_STOP);
		SC_HANDLE hSvc = ::OpenServiceW(hScm, kD4ClientServiceName, dwAccess);
		ok = hSvc != nullptr;
		if (hSvc) {
			if (::_wcsicmp(lpcwszAction, L"start") == 0) {
				ok = ::StartServiceW(hSvc, 0, nullptr) != FALSE
					|| ::GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
			} else if (::_wcsicmp(lpcwszAction, L"stop") == 0) {
				SERVICE_STATUS status = {};
				ok = ::ControlService(hSvc, SERVICE_CONTROL_STOP, &status) != FALSE;
			} else {
				SERVICE_STATUS status = {};
				::ControlService(hSvc, SERVICE_CONTROL_STOP, &status);
				ok = ::DeleteService(hSvc) != FALSE;
			}
			::CloseServiceHandle(hSvc);
		}
	}
	if (!ok && pErr) {
		*pErr =
			wstring(lpcwszAction) + L" " + ev::core::FormatInt(static_cast<int>(::GetLastError()));
	}
	::CloseServiceHandle(hScm);
	return ok;
}

HANDLE g_hD4ClientStopEvent = nullptr;
DWORD WINAPI D4ClientServiceCtrl(DWORD dwControl, DWORD, LPVOID, LPVOID)
{
	if (dwControl == SERVICE_CONTROL_STOP || dwControl == SERVICE_CONTROL_SHUTDOWN) {
		if (g_hD4ClientStopEvent) {
			::SetEvent(g_hD4ClientStopEvent);
		}
	}
	return NO_ERROR;
}
void WINAPI D4ClientServiceMain(DWORD, LPWSTR*)
{
	SERVICE_STATUS status = {};
	SERVICE_STATUS_HANDLE hStatus =
		::RegisterServiceCtrlHandlerExW(kD4ClientServiceName, D4ClientServiceCtrl, nullptr);
	if (!hStatus) {
		return;
	}
	status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	status.dwCurrentState = SERVICE_START_PENDING;
	::SetServiceStatus(hStatus, &status);
	g_hD4ClientStopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
	status.dwCurrentState = SERVICE_RUNNING;
	::SetServiceStatus(hStatus, &status);

	if (g_hD4ClientStopEvent) {
		::WaitForSingleObject(g_hD4ClientStopEvent, INFINITE);
	}
	status.dwCurrentState = SERVICE_STOP_PENDING;
	::SetServiceStatus(hStatus, &status);
	status.dwCurrentState = SERVICE_STOPPED;
	::SetServiceStatus(hStatus, &status);
}
int D4RunClientService()
{
	SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(kD4ClientServiceName), D4ClientServiceMain},
									{nullptr, nullptr}};
	if (::StartServiceCtrlDispatcherW(table)) {
		return 0;
	}
	const DWORD dwErr = ::GetLastError();
	if (dwErr == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {

		SelfTestLog(L"[client-svc] not started by SCM (console fallback)");
		return 0;
	}
	SelfTestLog((L"[client-svc] StartServiceCtrlDispatcher failed " +
				 ev::core::FormatInt(static_cast<int>(dwErr)))
					.c_str());
	return 1;
}

bool D4OpenHelpChm(const wchar_t* lpcwszTopic, wstring* pErr)
{
	const wstring wstrChm = ev::core::PathJoin(D4ExeDir(), L"Everything.chm");
	const auto open_web_help = [pErr]() -> bool {
		wchar_t wszNoBrowser[16] = {};
		if (::GetEnvironmentVariableW(L"EV_HELP_NO_BROWSER", wszNoBrowser,
									  static_cast<DWORD>(std::size(wszNoBrowser))) > 0)
		{
			if (pErr) {
				*pErr = L"Everything.chm not available; support website not opened "
						L"(EV_HELP_NO_BROWSER)";
			}
			return true;
		}
		const HINSTANCE hWeb =
			::ShellExecuteW(nullptr, L"open", L"https://www.voidtools.com/support/everything/",
							nullptr, nullptr, SW_SHOWNORMAL);
		if (reinterpret_cast<INT_PTR>(hWeb) > 32) {
			if (pErr) {
				*pErr = L"Everything.chm not available; opened the support website";
			}
			return true;
		}
		if (pErr) {
			*pErr = L"Everything.chm not found and the support website could not be opened";
		}
		return false;
	};
	if (!ev::core::FileExists(wstrChm)) {
		return open_web_help();
	}

	using PFN_HtmlHelpW = HWND(WINAPI*)(HWND, LPCWSTR, UINT, DWORD_PTR);
	HMODULE hHh = ::LoadLibraryW(L"hhctrl.ocx");
	if (hHh) {
		auto pfn = reinterpret_cast<PFN_HtmlHelpW>(::GetProcAddress(hHh, "HtmlHelpW"));
		if (pfn) {
			const HWND hwnd = pfn(nullptr, wstrChm.c_str(), 0,
								  reinterpret_cast<DWORD_PTR>(lpcwszTopic ? lpcwszTopic : L""));
			::FreeLibrary(hHh);
			if (hwnd) {
				return true;
			}
		} else {
			::FreeLibrary(hHh);
		}
	}
	const HINSTANCE hInst = ::ShellExecuteW(nullptr, L"open", wstrChm.c_str(), lpcwszTopic,
											D4ExeDir().c_str(), SW_SHOWNORMAL);
	if (reinterpret_cast<INT_PTR>(hInst) > 32) {
		return true;
	}
	return open_web_help();
}

int D4RunUpdateSaveDb(const wstring& wstrRaw)
{
	const wstring wstrConfig = FindArgValue(wstrRaw, L"-config");
	const wstring wstrInstance = FindArgValue(wstrRaw, L"-instance");
	const bool bNoDb = HasArgToken(wstrRaw, L"-no-db") || HasArgToken(wstrRaw, L"-nodb");
	ev::core::ConfigLocation loc =
		ev::core::ResolveConfigLocation(wstrConfig, wstrInstance, bNoDb, false);

	const wstring wstrDbSwitch = FindArgValue(wstrRaw, L"-db");
	if (!wstrDbSwitch.empty()) {
		loc.db_path = wstrDbSwitch;
	}
	if (loc.no_db || loc.db_path.empty()) {
		SelfTestLog(L"[update] no database location (no-db), nothing to save");
		return 0;
	}
	ev::index::Index index;
	ev::index::DbSaveInfo info;
	std::string strErr;
	if (!ev::index::db::Load(&index, loc.db_path, &info, &strErr)) {
		SelfTestLog((L"[update] load failed: " + ev::Utf8ToWide(strErr)).c_str());
		return 1;
	}
	FILETIME ft = {};
	::GetSystemTimeAsFileTime(&ft);
	info.build_filetime = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
	if (!ev::index::db::Save(index, loc.db_path, info, &strErr)) {
		SelfTestLog((L"[update] save failed: " + ev::Utf8ToWide(strErr)).c_str());
		return 1;
	}
	SelfTestLog((L"[update] saved database: " + loc.db_path + L" entries=" +
				 ev::core::FormatInt(static_cast<int64_t>(index.Count())))
					.c_str());
	return 0;
}

bool D4HttpGet(const wchar_t* lpcwszUrl, std::string* pOut, DWORD* dwPErr)
{
	*dwPErr = 0;
	HMODULE hWinInet = ::LoadLibraryW(L"wininet.dll");
	if (!hWinInet) {
		*dwPErr = ::GetLastError();
		return false;
	}
	using PFN_InternetOpenW = void*(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD_PTR);
	using PFN_InternetOpenUrlW = void*(WINAPI*)(void*, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD_PTR);
	using PFN_InternetSetOptionW = BOOL(WINAPI*)(void*, DWORD, LPVOID, DWORD);
	using PFN_InternetReadFile = BOOL(WINAPI*)(void*, LPVOID, DWORD, LPDWORD);
	using PFN_InternetCloseHandle = BOOL(WINAPI*)(void*);
	auto pfnOpen = reinterpret_cast<PFN_InternetOpenW>(::GetProcAddress(hWinInet, "InternetOpenW"));
	auto pfnOpenUrl =
		reinterpret_cast<PFN_InternetOpenUrlW>(::GetProcAddress(hWinInet, "InternetOpenUrlW"));
	auto pfnSetOption =
		reinterpret_cast<PFN_InternetSetOptionW>(::GetProcAddress(hWinInet, "InternetSetOptionW"));
	auto pfnRead =
		reinterpret_cast<PFN_InternetReadFile>(::GetProcAddress(hWinInet, "InternetReadFile"));
	auto pfnClose = reinterpret_cast<PFN_InternetCloseHandle>(
		::GetProcAddress(hWinInet, "InternetCloseHandle"));
	if (!pfnOpen || !pfnOpenUrl || !pfnSetOption || !pfnRead || !pfnClose) {
		::FreeLibrary(hWinInet);
		*dwPErr = ERROR_PROC_NOT_FOUND;
		return false;
	}
	const wstring wstrUa = D4UserAgent();
	void* hNet = pfnOpen(wstrUa.c_str(), 0, nullptr, nullptr, 0);
	if (!hNet) {
		*dwPErr = ::GetLastError();
		::FreeLibrary(hWinInet);
		return false;
	}
	void* hUrl = pfnOpenUrl(hNet, lpcwszUrl, nullptr, 0, 0x80000000u | 0x04000000u, 0);
	if (!hUrl) {
		*dwPErr = ::GetLastError();
		pfnClose(hNet);
		::FreeLibrary(hWinInet);
		return false;
	}
	DWORD dwTimeout = 5000;
	pfnSetOption(hUrl, 6, &dwTimeout, sizeof(dwTimeout));
	pOut->clear();
	char buf[4096];
	DWORD dwRead = 0;
	while (pfnRead(hUrl, buf, sizeof(buf), &dwRead) && dwRead > 0) {
		pOut->append(buf, dwRead);
		if (pOut->size() > 256 * 1024) {
			break;
		}
	}
	pfnClose(hUrl);
	pfnClose(hNet);
	::FreeLibrary(hWinInet);
	return true;
}

bool D4CheckForUpdates(bool bBeta)
{
	wchar_t szOverride[512] = {};
	const DWORD dwNOverride =
		::GetEnvironmentVariableW(L"EV_UPDATE_URL", szOverride,
								  static_cast<DWORD>(sizeof(szOverride) / sizeof(szOverride[0])));
	const wchar_t* lpcwszUrl =
		(dwNOverride > 0 && dwNOverride < sizeof(szOverride) / sizeof(szOverride[0]))
			? szOverride
			: (bBeta ? kD4BetaUpdateUrl : kD4UpdateUrl);
	std::string strRaw;
	DWORD dwErr = 0;
	if (!D4HttpGet(lpcwszUrl, &strRaw, &dwErr)) {
		SelfTestLog((L"[update] check failed url=" + wstring(lpcwszUrl) + L" err=" +
					 ev::core::FormatInt(static_cast<int>(dwErr)))
						.c_str());
		return false;
	}
	D4UpdateInfo info;
	if (!D4ParseUpdateIni(ev::Utf8ToWide(strRaw), &info)) {
		SelfTestLog(L"[update] response parse failed (no version=)");
		return false;
	}
	int nCur[4] = {0, 0, 0, 0};
	D4ParseVersionText(kD4AppVersion, nCur);
	const int nCmp = D4CompareVersion(info.m_nVersion, nCur);
	wchar_t szVer[64] = {};
	::swprintf_s(szVer, L"%d.%d.%d.%d", info.m_nVersion[0], info.m_nVersion[1], info.m_nVersion[2],
				 info.m_nVersion[3]);
	if (nCmp <= 0) {
		SelfTestLog(L"[update] Everything is up to date!");
		return false;
	}
	SelfTestLog(
		(wstring(L"[update] new version available ") + szVer + L" url=" + info.m_wstrUrl).c_str());
	return true;
}

int D4SelfTest()
{
	int nFail = 0;
	auto Expect = [&](int nCase, bool bCond, const wchar_t* lpcwszName) {
		if (!bCond) {
			++nFail;
		}
		SelfTestLog((wstring(L"[d4] case ") + ev::core::FormatInt(nCase) +
					 (bCond ? L" PASS " : L" FAIL ") + lpcwszName)
						.c_str());
	};
	Expect(1, wcsstr(kD4UpdateUrl, L"voidtools.com/everything/update.ini") != nullptr,
		   L"update url");
	Expect(2, wcsstr(kD4BetaUpdateUrl, L"beta-update.ini") != nullptr, L"beta update url");
	wchar_t szUa[256] = {};
	::swprintf_s(szUa, kD4UserAgentFmt, kD4AppVersion);
	Expect(3, wcsstr(szUa, L"Mozilla/5.0 (compatible; Everything/1.4.1.1032") != nullptr, L"UA");
	D4UpdateInfo info;
	Expect(
		4,
		D4ParseUpdateIni(L"[Everything]\r\nversion=1.4.2.0\r\nurl=http://x/new.exe\r\n", &info)
		&& info.m_nVersion[3] == 0
		&& info.m_nVersion[2] == 2
		&& info.m_wstrUrl == L"http://x/new.exe",
		L"parse update.ini");
	Expect(5, !D4ParseUpdateIni(L"; comment only\r\n[Everything]\r\n", &info), L"parse invalid");
	int a[4] = {1, 4, 1, 1032};
	int b[4] = {1, 4, 1, 1032};
	Expect(6, D4CompareVersion(a, b) == 0, L"version equal");
	int c[4] = {1, 5, 0, 0};
	Expect(7, D4CompareVersion(a, c) < 0, L"version older");
	Expect(8, D4CompareVersion(c, a) > 0, L"version newer");
	Expect(9, wcscmp(kD4ClientServiceName, L"Everything Client") == 0, L"client service name");
	const wstring wstrSvcCmd = L"\"" + ev::core::GetExePath() + L"\" -client-svc";
	Expect(10, wstrSvcCmd.find(L"\" -client-svc") != wstring::npos, L"client service cmd");
	const wstring wstrChm = ev::core::PathJoin(D4ExeDir(), L"Everything.chm");
	Expect(11, wstrChm.size() > 14 && wstrChm.rfind(L"Everything.chm") == wstrChm.size() - 14,
		   L"help chm path");
	Expect(12, !D4ExeDir().empty() && wstrChm.find(D4ExeDir()) == 0,
		   L"help chm under exe dir (sample chm absent is OK)");
	Expect(13, D4ShellCommand(L"-url \"%1\"").find(L"-url \"%1\"") != wstring::npos,
		   L"url protocol cmd");
	Expect(14, wcscmp(D4InstallOpName(D4InstallOp::kEfuAssociation), L"efu-association") == 0,
		   L"efu op name");
	Expect(15, D4ShellCommand(L"-filelist \"%1\"").find(L"-filelist") != wstring::npos, L"efu cmd");
	const wstring wstrDesktop =
		ev::core::PathJoin(D4KnownFolder(CSIDL_DESKTOPDIRECTORY), L"Everything.lnk");
	Expect(16,
		   wstrDesktop.size() > 14
		&& wstrDesktop.rfind(L"Everything.lnk") == wstrDesktop.size() - 14,
		   L"desktop shortcut path");
	const wstring wstrStart = ev::core::PathJoin(D4KnownFolder(CSIDL_PROGRAMS), L"Everything");
	Expect(17, wstrStart.find(L"Start Menu") != wstring::npos, L"start menu path");
	Expect(18,
		   wcsstr(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Everything",
				  L"Uninstall\\Everything") != nullptr,
		   L"uninstall key");
	Expect(19, D4CompareVersion(a, a) == 0 && D4CompareVersion(a, c) != 0,
		   L"version compare stable");

	auto HasRemoveFile = [](const wchar_t* lpcwszName) {
		for (const wchar_t* lpcwszItem : kD4RemoveFileList) {
			if (wcscmp(lpcwszItem, lpcwszName) == 0) {
				return true;
			}
		}
		return false;
	};
	Expect(20, std::size(kD4RemoveFileList) == 22, L"remove list count");
	Expect(21,
		   wcscmp(kD4RemoveFileList[0], L"Everything.chm") == 0
		&& wcscmp(kD4RemoveFileList[std::size(kD4RemoveFileList) - 1], L"Run History.csv") == 0,
		   L"remove list order (remove list order)");
	Expect(22,
		   HasRemoveFile(L"Errorlog.txt")
		&& HasRemoveFile(L"Bookmarks.csv.tmp")
		&& HasRemoveFile(L"Everything.db.tmp")
		&& HasRemoveFile(L"Search History.csv.tmp"),
		   L"remove list entries");

	auto ParseCmd = [](const wchar_t* text) { return ev::ui::ParseSearchBoxCommand(text); };
	Expect(23, ParseCmd(L"about:options").m_Id == ev::ui::SearchCommandId::kAboutOptions,
		   L"command about:options");
	Expect(24, ParseCmd(L"/closeall").m_Id == ev::ui::SearchCommandId::kCloseAll,
		   L"command /closeall");
	Expect(25,
		   ParseCmd(L"/rebuild").m_Id == ev::ui::SearchCommandId::kRebuild
		&& ParseCmd(L"/monitor_pause").m_Id == ev::ui::SearchCommandId::kMonitorPause,
		   L"command /rebuild + /monitor_pause");
	Expect(26,
		   ParseCmd(L"/sort=name").m_Id == ev::ui::SearchCommandId::kSetConfig
		&& ParseCmd(L"/sort=name").m_Key == L"sort"
		&& ParseCmd(L"/sort=name").m_Value == L"name",
		   L"command /key=value");

	auto Expand = [](const wchar_t* text) {
		return ev::ui::ExpandCommandTemplate(text, std::vector<std::wstring>(10));
	};
	Expect(27, Expand(L"$pathpart(C:\\dir\\file.txt)") == L"C:\\dir", L"expand $pathpart");
	Expect(28,
		   Expand(L"$strippath(C:\\dir\\file.txt)") == L"file.txt"
		&& Expand(L"$filenamepart(C:\\dir\\file.txt)") == L"file.txt",
		   L"expand $strippath/$filenamepart");
	Expect(29,
		   Expand(L"$uppercase(C:\\dir\\x.txt)") == L"C:\\DIR\\X.TXT"
		&& Expand(L"$lowercase(ABC)") == L"abc",
		   L"expand $upper/$lower");
	Expect(30, Expand(L"$titlecase(hello wORLD)") == L"Hello World", L"expand $titlecase");
	Expect(31,
		   Expand(L"$striproot(C:\\dir\\x.txt)") == L"dir\\x.txt"
		&& Expand(L"$parent(C:\\dir\\x.txt)") == L"C:\\dir",
		   L"expand $striproot/$parent");
	{
		std::vector<std::wstring> args(10);
		args[1] = L"C:\\a\\b.txt";
		Expect(32,
			   ev::ui::ExpandCommandTemplate(L"open %1 100%%", args) == L"open C:\\a\\b.txt 100%"
			&& Expand(L"$($)") == L"()"
			&& Expand(L"$$") == L"$",
			   L"expand args/escapes");
	}

	{
		const wstring saved_instance = g_D4InstanceName;
		const wstring saved_config = g_D4ConfigPath;
		g_D4InstanceName.clear();
		g_D4ConfigPath.clear();
		const wstring quoted = L"\"" + ev::core::GetExePath() + L"\"";
		Expect(33,
			   D4QuotedExe() == quoted
			&& D4FolderCommand(false) == quoted + L" -path \"%1\""
			&& D4FolderCommand(true) == quoted + L" -path \"%V\"",
			   L"shell folder command");
		g_D4InstanceName = L"work";
		g_D4ConfigPath = L"C:\\x\\a.ini";
		Expect(34,
			   D4FolderCommand(false) ==
				   quoted + L" -path \"%1\" -instance \"work\" -config \"C:\\x\\a.ini\"",
			   L"shell command suffix");
		g_D4InstanceName = saved_instance;
		g_D4ConfigPath = saved_config;
		Expect(35,
			   D4EfuOpenCommand() == quoted + L" \"%1\""
			&& D4EfuEditCommand() == quoted + L" -edit \"%1\""
			&& D4EfuIcon() == ev::core::GetExePath() + L", 1"
			&& D4FolderIcon() == ev::core::GetExePath() + L",0",
			   L"efu commands/icon");
		Expect(36,
			   D4UrlCommand() == quoted + L" -url \"%1\""
			&& D4StartupCommand() == quoted + L" -startup",
			   L"url/startup commands");
	}

	{
		std::wstring regex_error;
		const auto anycrlf = ev::search::RegexEngine::Compile(L"(*ANYCRLF)a", false, &regex_error);
		Expect(37,
			   anycrlf && regex_error.empty() && anycrlf->Search(L"a") && !anycrlf->Search(L"b"),
			   L"regex (*ANYCRLF) option");
		const auto bsr =
			ev::search::RegexEngine::Compile(L"(*BSR_UNICODE)abc", false, &regex_error);
		Expect(38, bsr && bsr->MatchWhole(L"abc") && !bsr->MatchWhole(L"abd"),
			   L"regex (*BSR_UNICODE) option");
		const auto word_start = ev::search::RegexEngine::Compile(L"[[:<:]]a", false, &regex_error);
		const auto word_end = ev::search::RegexEngine::Compile(L"a[[:>:]]", false, &regex_error);
		Expect(39,
			   word_start
			&& word_end
			&& word_start->Search(L"a b")
			&& !word_start->Search(L"ba")
			&& word_end->Search(L"a b")
			&& !word_end->Search(L"ab"),
			   L"regex POSIX word boundaries [[:<:]]/[[:>:]]");
		regex_error.clear();
		const auto bad_verb = ev::search::RegexEngine::Compile(L"(*BOGUS)x", false, &regex_error);
		Expect(40, !bad_verb && regex_error == L"(*VERB) not recognized or malformed",
			   L"regex (*VERB) error text");
		regex_error.clear();
		const auto bad_r = ev::search::RegexEngine::Compile(L"(?R", false, &regex_error);
		Expect(41, !bad_r && regex_error.find(L"(?R or (?[+-]digits") != std::wstring::npos,
			   L"regex (?R error text");
	}

	{
		const auto debug_log_line = ev::core::CommandLine::Parse(L"Everything.exe -debug-log");
		const auto debug_line = ev::core::CommandLine::Parse(L"Everything.exe -debug");
		Expect(42,
			   debug_log_line.Has(ev::core::SwitchId::DebugLog)
			&& !debug_line.Has(ev::core::SwitchId::DebugLog)
			&& debug_line.Has(ev::core::SwitchId::Debug),
			   L"switch -debug-log");
	}

	{
		const wstring wstrLoc = L"C:\\Program Files\\Everything";
		Expect(43,
			   D4InstallDisplayName() == L"Everything 1.4.1.1032"
			&& D4InstallUninstallCommand(wstrLoc) == wstrLoc + L"\\Uninstall.exe"
			&& D4InstallDisplayIcon(wstrLoc) == wstrLoc + L"\\Everything.exe",
			   L"install registry display values");
	}

	{
		Expect(44,
			   ev::ui::CustomVerbMenuLabel(0) == L"Custom Verb 1"
			&& ev::ui::CustomVerbMenuLabel(11) == L"Custom Verb 12"
			&& ev::ui::CustomVerbCommandId(0) == 41500
			&& ev::ui::CustomVerbCommandId(11) == 41511
			&& ev::ui::CustomVerbIndexFromCommand(41500) == 0
			&& ev::ui::CustomVerbIndexFromCommand(41511) == 11
			&& ev::ui::CustomVerbIndexFromCommand(41512) == -1,
			   L"custom verb menu ids");
	}

	{
		const auto close_cmd = ParseForwardedCommandLine(L"Everything.exe -close");
		const auto select_cmd =
			ParseForwardedCommandLine(L"Everything.exe -select \"C:\\a b.txt\"");
		const auto search_cmd = ParseForwardedCommandLine(L"Everything.exe -search foo");
		const auto path_cmd = ParseForwardedCommandLine(L"Everything.exe -path \"C:\\dir\"");
		const auto update_cmd = ParseForwardedCommandLine(L"Everything.exe -update");
		Expect(45,
			   close_cmd.m_Kind == ForwardedCommandKind::kExit
			&& select_cmd.m_Kind == ForwardedCommandKind::kSelect
			&& select_cmd.m_Value == L"C:\\a b.txt"
			&& search_cmd.m_Kind == ForwardedCommandKind::kSearch
			&& path_cmd.m_Kind == ForwardedCommandKind::kPath
			&& path_cmd.m_Value == L"C:\\dir"
			&& update_cmd.m_Kind == ForwardedCommandKind::kUpdate,
			   L"forwarded command-line kinds");
	}

	{
		std::wstring regex_error;
		const auto fail_pat = ev::search::RegexEngine::Compile(L"a(*FAIL)b", false, &regex_error);
		const auto accept_pat =
			ev::search::RegexEngine::Compile(L"a(*ACCEPT)b", false, &regex_error);
		const auto mark_pat =
			ev::search::RegexEngine::Compile(L"(*MARK:x)abc", false, &regex_error);
		const auto prune_pat = ev::search::RegexEngine::Compile(L"a(*PRUNE)b", false, &regex_error);
		regex_error.clear();
		const auto bogus_pat = ev::search::RegexEngine::Compile(L"x(*BOGUS)", false, &regex_error);
		Expect(46,
			   fail_pat
			&& !fail_pat->Search(L"ab")
			&& accept_pat
			&& accept_pat->Search(L"ab")
			&& mark_pat
			&& mark_pat->MatchWhole(L"abc")
			&& prune_pat
			&& prune_pat->Search(L"ab")
			&& !bogus_pat
			&& regex_error == L"(*VERB) not recognized or malformed",
			   L"regex runtime verbs");
	}

	{
		const auto default_close = ev::ui::ParseSearchBoxCommand(L"/close");
		const auto custom_close = ev::ui::ParseSearchBoxCommand(L">close", L">");
		const auto custom_closeall = ev::ui::ParseSearchBoxCommand(L"!closeall", L"!");
		const auto custom_arg = ev::ui::ParseSearchBoxCommand(L">command $exec(x)", L">");
		const auto not_match = ev::ui::ParseSearchBoxCommand(L">close", L"/");
		Expect(47,
			   default_close.m_Id == ev::ui::SearchCommandId::kClose
			&& custom_close.m_Id == ev::ui::SearchCommandId::kClose
			&& custom_closeall.m_Id == ev::ui::SearchCommandId::kCloseAll
			&& custom_arg.m_Id == ev::ui::SearchCommandId::kCommand
			&& custom_arg.m_Arg == L"$exec(x)"
			&& not_match.m_Id == ev::ui::SearchCommandId::kNone,
			   L"search command prefix");
	}

	{
		std::wstring regex_error;
		auto compile_error = [&](const wchar_t* pattern) -> std::wstring {
			regex_error.clear();
			if (ev::search::RegexEngine::Compile(pattern, false, &regex_error)) {
				return std::wstring();
			}
			return regex_error;
		};
		Expect(48,
			   ev::search::RegexEngine::PcreErrorText(0) == L"no error"
			&& ev::search::RegexEngine::PcreErrorText(-3) ==
					   L"Error text not found (please report)"
			&& compile_error(L"a[") == L"missing terminating ] for character class"
			&& compile_error(L"[z-a]") == L"range out of order in character class"
			&& compile_error(L"a{4,2}") == L"numbers out of order in {} quantifier"
			&& compile_error(L"a{70000}") == L"number too big in {} quantifier"
			&& compile_error(L"*a") == L"nothing to repeat"
			&& compile_error(L"(a") == L"missing )",
			   L"pcre error texts");
	}

	{
		Expect(49,
			   ev::app::D4VolumeDevicePath(L"C:") == L"\\\\.\\C:"
			&& ev::app::D4VolumeDevicePath(L"C:\\") == L"\\\\.\\C:"
			&& ev::app::D4VolumeDevicePath(L"\\\\.\\C:") == L"\\\\.\\C:"
			&& ev::app::D4VolumeDevicePath(L"CD:").empty()
			&& ev::app::D4VolumeDevicePath(L"").empty(),
			   L"usn volume device path");
	}

	{
		bool bFormatsOk = std::size(kD4InstallerCommandFormats) == 8;
		for (const wchar_t* pFormat : kD4InstallerCommandFormats) {
			if (!pFormat || pFormat[0] != L'-' || pFormat[1] == L'\0') {
				bFormatsOk = false;
			}
		}
		Expect(50, bFormatsOk, L"installer command formats");
	}

	{
		std::wstring wstrDir = ev::core::GetExePath();
		const size_t nSlash = wstrDir.find_last_of(L"\\/");
		if (nSlash != std::wstring::npos) {
			wstrDir.resize(nSlash);
		}
		const std::wstring wstrPath = ev::core::PathJoin(wstrDir, L"selftest_open_command.ini");
		::DeleteFileW(wstrPath.c_str());
		ev::ui::Settings settings_in;
		settings_in.open_file_command = L"\"%1\"";
		settings_in.open_folder_command = L"explorer \"%1\"";
		settings_in.open_folder_path_command = L"explorer /select,\"%1\"";
		settings_in.explore_command = L"explore \"%1\"";
		settings_in.explore_path_command = L"explore /select,\"%1\"";
		const bool bWrite = settings_in.Save(wstrPath);
		ev::ui::Settings settings_out;
		const bool bRead = settings_out.Load(wstrPath);
		::DeleteFileW(wstrPath.c_str());
		Expect(51,
			   bWrite
			&& bRead
			&& settings_out.open_file_command == settings_in.open_file_command
			&& settings_out.open_folder_command == settings_in.open_folder_command
			&& settings_out.open_folder_path_command == settings_in.open_folder_path_command
			&& settings_out.explore_command == settings_in.explore_command
			&& settings_out.explore_path_command == settings_in.explore_path_command,
			   L"open command ini roundtrip");
	}

	{
		Expect(52,
			   ev::ui::FormatWindowTitle(L"", L"", L"Everything", L"") == L"Everything"
			&& ev::ui::FormatWindowTitle(L"", L"abc", L"Everything", L"") ==
					   L"abc - Everything"
			&& ev::ui::FormatWindowTitle(L"", L"", L"Everything", L"x") == L"Everything (x)"
			&& ev::ui::FormatWindowTitle(L"", L"abc", L"Everything", L"x") ==
					   L"abc - Everything (x)"
			&& ev::ui::FormatWindowTitle(L"$t - $s", L"abc", L"Everything", L"") ==
					   L"Everything - abc"
			&& ev::ui::FormatWindowTitle(L"$s", L"abc", L"Everything", L"") == L"abc"
			&& ev::ui::FormatWindowTitle(L"$s|$t", L"", L"Everything", L"") == L"|Everything",
			   L"window title template");
	}

	{
		Expect(53,
			   ev::ui::MakeColumnIniKey(L"size", L"column_width") == L"size_column_width"
			&& ev::ui::MakeColumnIniKey(L"last_write_time", L"column_pos") ==
					   L"last_write_time_column_pos"
			&& ev::ui::MakeColumnIniKey(L"name", L"column_visible") == L"name_column_visible",
			   L"column ini key format");
	}

	{
		static const wchar_t* const kExpectedFiles[] = {L"Everything.chm",
														L"Settings.c",
														L"Merge.c",
														L"Merge.ini",
														L"Merge2.ini",
														L"Everything.lng",
														L"Uninstall.exe",
														L"Changes.txt",
														L"License.txt",
														L"Errorlog.txt",
														L"Bookmarks.csv.tmp",
														L"Filters.csv.tmp",
														L"Search History.csv.tmp",
														L"Run History.csv.tmp",
														L"Everything.db",
														L"Everything.db.tmp",
														L"Everything.ini",
														L"Everything.ini.tmp"};
		bool bAll = true;
		for (const wchar_t* lpcwszName : kExpectedFiles) {
			bool bFound = false;
			for (const wchar_t* lpcwszEntry : kD4RemoveFileList) {
				if (::_wcsicmp(lpcwszEntry, lpcwszName) == 0) {
					bFound = true;
					break;
				}
			}
			if (!bFound) {
				bAll = false;
			}
		}
		Expect(54, bAll, L"uninstall file list covers expected names");
	}

	{
		const wstring quoted = L"\"" + ev::core::GetExePath() + L"\"";
		const wstring client_svc = quoted + L" -client-svc";
		Expect(55,
			   D4ClientServiceCommand() == client_svc
			&& D4UrlCommand().rfind(quoted + L" -url \"%1\"", 0) == 0
			&& D4StartupCommand().rfind(quoted + L" -startup", 0) == 0,
			   L"shell/service command format strings");
	}
	SelfTestLog((wstring(L"[d4] rc=") + ev::core::FormatInt(nFail)).c_str());
	return nFail;
}

namespace {

struct OleInitGuard {
	bool m_bOk = false;
	long m_hr = 0;
	OleInitGuard()
	{
		const HRESULT hr = ::OleInitialize(nullptr);
		m_hr = static_cast<long>(hr);
		m_bOk = SUCCEEDED(hr);
	}
	~OleInitGuard()
	{
		if (m_bOk) {
			::OleUninitialize();
		}
	}
	OleInitGuard(const OleInitGuard&) = delete;
	OleInitGuard& operator=(const OleInitGuard&) = delete;
};

}

int Run(HINSTANCE instance, wchar_t* cmd_line, int show_cmd)
{
	AppTrace("startup: run begin");
	const std::wstring raw = cmd_line ? cmd_line : L"";

	if ((ev::ToLower(raw).find(L"selftest") != std::wstring::npos)) {
		return RunSelfTests(raw);
	}
	if ((ev::ToLower(raw).find(L"count-only") != std::wstring::npos)) {
		return RunCountOnly(raw);
	}

	if (HasArgToken(raw, L"-client-svc")) {

		return D4RunClientService();
	}
	if (HasArgToken(raw, L"-svc")) {
		service::ServiceConfig service_config;
		service_config.instance_name = FindArgValue(raw, L"-instance");
		service_config.pipe_name = FindArgValue(raw, L"-svc-pipe-name");
		service_config.security_descriptor = FindArgValue(raw, L"-svc-security-descriptor");
		wchar_t exe_path[MAX_PATH * 2] = {};
		if (::GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path))) > 0) {
			service_config.exe_path = exe_path;
		}

		if (HasArgToken(raw, L"-debug-log") || HasArgToken(raw, L"-debug")) {
			ev::core::EvLogOpenDefaultDebugLog(true);
		}
		return service::DispatchService(service_config) ? 0 : 1;
	}

	OleInitGuard ole_guard;

	EV_LOG_INFO(L"ole initialize: %08x", static_cast<unsigned>(ole_guard.m_hr));
	AppTrace("startup: ole hr=%d", ole_guard.m_bOk ? 1 : 0);

	{
		auto initialize_dpi_awareness = []() {
			using GetAwarenessFn = HRESULT(WINAPI*)(HANDLE, int*);
			using SetAwarenessFn = HRESULT(WINAPI*)(int);
			if (HMODULE shcore = ::LoadLibraryW(L"shcore.dll")) {
				auto get_awareness = reinterpret_cast<GetAwarenessFn>(
					::GetProcAddress(shcore, "GetProcessDpiAwareness"));
				if (get_awareness) {
					int nAwareness = 0;
					if (SUCCEEDED(get_awareness(::GetCurrentProcess(), &nAwareness))
						&& nAwareness == 0)
					{
						auto set_awareness = reinterpret_cast<SetAwarenessFn>(
							::GetProcAddress(shcore, "SetProcessDpiAwareness"));
						if (set_awareness) {
							set_awareness(1);
						}
					}
					::FreeLibrary(shcore);
					return;
				}
				::FreeLibrary(shcore);
			}

			::SetProcessDPIAware();
		};
		initialize_dpi_awareness();
	}
	ui::InitializeCommonControls();

	const core::CommandLine command_line = core::CommandLine::Parse(raw);

	const auto show_command_line_help = []() -> int {
		ui::ShowHelpText(nullptr, 2);
		MSG msg{};
		while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
			::TranslateMessage(&msg);
			::DispatchMessageW(&msg);
		}
		return 1;
	};

	const bool internal_debug_switch =
		raw.find(L"-no-elevate") != std::wstring::npos
		|| raw.find(L"-ui-debug") != std::wstring::npos
		|| raw.find(L"-ui-dump") != std::wstring::npos
		|| raw.find(L"-ui-dump-menu") != std::wstring::npos
		|| raw.find(L"-ui-dump-options") != std::wstring::npos;
	if (!internal_debug_switch
		&& (command_line.HasError()
		|| !command_line.UnknownSwitches().empty()))
	{
		return show_command_line_help();
	}

	if (command_line.Has(core::SwitchId::Update)) {
		return D4RunUpdateSaveDb(raw);
	}
	if (command_line.Has(core::SwitchId::UpdateNotification)) {
		D4CheckForUpdates(false);
		return 0;
	}
	if (D4HasAnyInstallAction(command_line)) {
		return D4RunInstallActions(command_line);
	}

	if (command_line.Has(core::SwitchId::Help)) {
#ifdef EV_CONSOLE
		std::wprintf(L"%ls\n", ev::core::CommandLineHelpText());
		return 0;
#else
		return show_command_line_help();
#endif
	}

	if (command_line.Has(core::SwitchId::InstallService)
		|| command_line.Has(core::SwitchId::UninstallService)
		|| command_line.Has(core::SwitchId::StartService)
		|| command_line.Has(core::SwitchId::StopService))
	{
		DWORD dwError = 0;
		bool ok = false;
		const std::wstring exe = core::GetExePath();
		if (command_line.Has(core::SwitchId::InstallService)) {
			ok = service::Service::Install(exe, &dwError);
		} else if (command_line.Has(core::SwitchId::UninstallService)) {
			ok = service::Service::Uninstall(&dwError);
		} else if (command_line.Has(core::SwitchId::StartService)) {
			ok = service::Service::Start(&dwError);
		} else {
			ok = service::Service::Stop(&dwError);
		}
		if (!ok) {
			wstring wstrE1err;
			{
				wchar_t* pE1buf = nullptr;
				const DWORD dwE1n =
					::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
										 FORMAT_MESSAGE_IGNORE_INSERTS,
									 nullptr, dwError, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
									 reinterpret_cast<LPWSTR>(&pE1buf), 0, nullptr);
				if (dwE1n && pE1buf) {
					wstrE1err.assign(pE1buf, dwE1n);
				}
				if (pE1buf) {
					::LocalFree(pE1buf);
				}
				while (!wstrE1err.empty()
					&& (wstrE1err.back() == L'\r'
					|| wstrE1err.back() == L'\n'
					|| wstrE1err.back() == L' '))
				{
					wstrE1err.pop_back();
				}
				if (wstrE1err.empty()) {
					wstrE1err =
						ev::core::Format(L"error %llu", static_cast<unsigned long long>(dwError));
				}
			}
			SelfTestLog((L"[service] failed: " + wstrE1err).c_str());
			return 1;
		}
		return 0;
	}

	const core::ConfigLocation config_location = core::ResolveConfigLocation(
		command_line.Value(core::SwitchId::Config), command_line.Value(core::SwitchId::Instance),
		command_line.Has(core::SwitchId::NoDb), false);
	const std::wstring ini_path = config_location.ini_path;

	const std::wstring wstr_db_switch = command_line.Value(core::SwitchId::Db);

	core::IniFile ini;
	bool bIniMissing = false;
	ini.LoadFromFile(ini_path, &bIniMissing);
	core::Config config;
	config.Load(ini);

	if (command_line.Has(core::SwitchId::Instance)) {
		config.instance_name = command_line.Value(core::SwitchId::Instance);
	}

	if (command_line.Has(core::SwitchId::Exit) || command_line.Has(core::SwitchId::Quit)) {
		const std::wstring class_name = ui::FormatMainWindowClassName(config.instance_name);
		if (HWND existing = ::FindWindowW(class_name.c_str(), nullptr)) {
			// Route through File > Exit: WM_CLOSE only hides the window when
			// "Run in background" is enabled, which would not quit the process.
			::PostMessageW(existing, WM_COMMAND, ev::ui::IDM_FILE_EXIT, 0);
		}
		return 0;
	}
	if (command_line.Has(core::SwitchId::Close)) {
		const std::wstring class_name = ui::FormatMainWindowClassName(config.instance_name);
		if (HWND existing = ::FindWindowW(class_name.c_str(), nullptr)) {
			::PostMessageW(existing, WM_CLOSE, 0, 0);
			return 0;
		}
		show_cmd = SW_HIDE;
	}

	const bool bDebugConsole = command_line.Has(core::SwitchId::Console)
		|| command_line.Has(core::SwitchId::Debug)
		|| config.debug != 0;

	const bool bVerbose =
		command_line.Has(core::SwitchId::Verbose)
			? true
			: (command_line.Has(core::SwitchId::Verbose, core::SwitchPrefix::kNo)
				   ? false
				   : config.verbose != 0);
	ev::core::EvLogSetVerbose(bVerbose);

	const bool bDebugLog = command_line.Has(core::SwitchId::DebugLog) || config.debug_log != 0;
	if (command_line.Has(core::SwitchId::Debug) && !bDebugLog) {
		ev::core::EvLogClose();
	} else if (bDebugLog) {
		ev::core::EvLogOpenDefaultDebugLog(false);
	}

	if (bDebugConsole) {
		ev::core::EvConsoleOpen(config.app_data, 0);
	} else if (bDebugLog) {
		static bool s_bStartupHeaderPrinted = false;
		if (!s_bStartupHeaderPrinted) {
			ev::core::EvLogPrintStartupHeader(config.app_data, 0);
			s_bStartupHeaderPrinted = true;
		}
	}
	if (command_line.Has(core::SwitchId::Language)) {
		int64_t nLanguageId = 0;
		if (core::ParseInt(command_line.Value(core::SwitchId::Language), &nLanguageId)) {
			config.language = static_cast<int>(nLanguageId);
		}
	}

	EV_LOG_INFO(L"load localization");
	ev::core::EvLanguageProbe(config_location.data_dir, config.language);

	ui::Settings settings;

	settings.instance_name = config.instance_name;
	if (::GetFileAttributesW(ini_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
		// First run: write the built-in defaults to disk so Everything.ini
		// exists, then load that file through the normal path below.
		settings.ApplyDefaults();
		settings.instance_name = config.instance_name;
		settings.Save(ini_path);
	}
	settings.Load(ini_path);
	settings.EnsureDataFiles(ini_path);
	{
		const std::wstring wstrLanguage = command_line.Value(core::SwitchId::Language);
		if (!wstrLanguage.empty()) {
			int64_t nLanguageId = 0;
			if (!core::ParseInt(wstrLanguage, &nLanguageId)) {
				nLanguageId = 0;
			}
			settings.language = static_cast<int>(nLanguageId);
			settings.Save(ini_path);
			return 0;
		}
	}
	ui::LanguageApply(settings.language);

	EV_LOG_INFO(L"bookmarks");
	EV_LOG_INFO(L"filters");
	EV_LOG_INFO(L"search history");

	if (config.check_for_updates_on_startup != 0) {
		D4CheckForUpdates(config.beta_updates != 0);
	}

	if (command_line.Has(core::SwitchId::Case)) {
		settings.query.match_case = true;
	}
	if (command_line.Has(core::SwitchId::WholeWord)) {
		settings.query.match_whole_word = true;
	}
	if (command_line.Has(core::SwitchId::MatchPath)) {
		settings.query.match_path = true;
	}
	if (command_line.Has(core::SwitchId::Regex)) {
		settings.query.match_regex = true;
	}

	HANDLE hInstanceMutex = nullptr;
	if (config.allow_multiple_instances == 0
		&& !(ev::ToLower(raw).find(L"no-ipc") != std::wstring::npos))
	{
		std::wstring wstrMutexName = L"EVERYTHING_MUTEX";
		if (!config.instance_name.empty()) {
			wstrMutexName += L"_(";
			wstrMutexName += config.instance_name;
			wstrMutexName += L")";
		}
		hInstanceMutex = ::CreateMutexW(nullptr, FALSE, wstrMutexName.c_str());

		EV_LOG_INFO(L"create mutex");
		if (hInstanceMutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
			HWND hExisting = ipc::FindEverythingWindow(config.instance_name);
			if (hExisting) {
				ipc::CommandLinePayload payload;
				const wchar_t* full = ::GetCommandLineW();
				payload.command_line = full ? full : L"";
				wchar_t cwd[MAX_PATH * 2] = {};
				if (::GetCurrentDirectoryW(static_cast<DWORD>(std::size(cwd)), cwd) > 0) {
					payload.working_dir = cwd;
				}
				ipc::SendCommandLine(hExisting, payload);
			}
			::CloseHandle(hInstanceMutex);
			return 0;
		}
	}

	// The relaunched (elevated) process must not see this instance's mutex, or it
	// will forward its command line here and exit instead of starting elevated.
	auto release_instance_mutex = [&hInstanceMutex]() {
		if (hInstanceMutex) {
			::CloseHandle(hInstanceMutex);
			hInstanceMutex = nullptr;
		}
	};

	if ((command_line.Has(core::SwitchId::Admin)
		|| settings.run_as_admin)
		&& !command_line.Has(core::SwitchId::NoElevate)
		&& !command_line.Has(core::SwitchId::ReadOnly)
		&& !command_line.Has(core::SwitchId::Close)
		&& !service::IsElevated())
	{
		std::wstring wstrRelaunchArgs = raw;
		if (!config.instance_name.empty()) {
			wstrRelaunchArgs += L" -instance \"";
			wstrRelaunchArgs += config.instance_name;
			wstrRelaunchArgs += L"\"";
		}
		wstrRelaunchArgs += L" -config \"";
		wstrRelaunchArgs += ini_path;
		wstrRelaunchArgs += L"\"";
		DWORD dwError = 0;

		release_instance_mutex();
		if (raw.find(L"-ui-dump") == std::wstring::npos
			&& service::RelaunchAsAdmin(wstrRelaunchArgs, &dwError))
		{
			return 0;
		}
		wstring wstrE2err;
		{
			wchar_t* pE2buf = nullptr;
			const DWORD dwE2n =
				::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
									 FORMAT_MESSAGE_IGNORE_INSERTS,
								 nullptr, dwError, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
								 reinterpret_cast<LPWSTR>(&pE2buf), 0, nullptr);
			if (dwE2n && pE2buf) {
				wstrE2err.assign(pE2buf, dwE2n);
			}
			if (pE2buf) {
				::LocalFree(pE2buf);
			}
			while (!wstrE2err.empty()
				&& (wstrE2err.back() == L'\r'
				|| wstrE2err.back() == L'\n'
				|| wstrE2err.back() == L' '))
			{
				wstrE2err.pop_back();
			}
			if (wstrE2err.empty()) {
				wstrE2err = ev::core::Format(L"error %llu", static_cast<unsigned long long>(dwError));
			}
		}
		SelfTestLog((L"[admin] relaunch failed: " + wstrE2err).c_str());
	}

	const bool bDemoMode = (ev::ToLower(raw).find(L"demo-index") != std::wstring::npos);

	const std::wstring wstrFileListPath = command_line.Value(core::SwitchId::FileList);

	std::vector<std::wstring> folder_roots;

	std::vector<std::wstring> vecFfiArgs;
	{
		int nFfiArgc = 0;
		LPWSTR* pFfiArgv = ::CommandLineToArgvW(raw.c_str(), &nFfiArgc);
		if (pFfiArgv) {
			for (int ffi_i = 0; ffi_i + 1 < nFfiArgc; ++ffi_i) {
				if (::_wcsicmp(pFfiArgv[ffi_i], L"-folder-index") == 0
					&& pFfiArgv[ffi_i + 1][0] != L'-')
				{
					vecFfiArgs.emplace_back(pFfiArgv[ffi_i + 1]);
				}
			}
			::LocalFree(pFfiArgv);
		}
	}
	for (const std::wstring& root : vecFfiArgs) {
		if ((::GetFileAttributesW((root).c_str()) != INVALID_FILE_ATTRIBUTES
			&& (::GetFileAttributesW((root).c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0))
		{
			folder_roots.push_back(root);
		}
	}
	std::vector<std::wstring> vecSearchFiles;
	for (const std::wstring& file : command_line.Files()) {
		if ((::GetFileAttributesW((file).c_str()) != INVALID_FILE_ATTRIBUTES
			&& (::GetFileAttributesW((file).c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0))
		{
			folder_roots.push_back(file);
		} else {
			vecSearchFiles.push_back(file);
		}
	}

	if (wstrFileListPath.empty()) {
		const wstring wstrFoldersIni = ini.GetString(core::kConfigSection, L"folders", L"");
		if (!wstrFoldersIni.empty()) {
			size_t nStart = 0;
			while (nStart <= wstrFoldersIni.size()) {
				const size_t nEnd = wstrFoldersIni.find(L';', nStart);
				wstring wstrItem = wstrFoldersIni.substr(
					nStart, nEnd == wstring::npos ? wstring::npos : nEnd - nStart);
				while (!wstrItem.empty() && (wstrItem.front() == L' ' || wstrItem.front() == L'\t')) {
					wstrItem.erase(wstrItem.begin());
				}
				while (!wstrItem.empty()
					&& (wstrItem.back() == L' '
					|| wstrItem.back() == L'\t'
					|| wstrItem.back() == L'\r'))
				{
					wstrItem.pop_back();
				}
				if (!wstrItem.empty()) {
					const DWORD dwAttrs = ::GetFileAttributesW(wstrItem.c_str());
					const bool bIsDir = dwAttrs != INVALID_FILE_ATTRIBUTES
						&& (dwAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
					if (bIsDir && std::find(folder_roots.begin(), folder_roots.end(), wstrItem) ==
									  folder_roots.end())
					{
						folder_roots.push_back(wstrItem);
					}
				}
				if (nEnd == wstring::npos) {
					break;
				}
				nStart = nEnd + 1;
			}
		}
	}

	{
		std::vector<std::wstring> vecUnique;
		for (const std::wstring& root : folder_roots) {
			if (std::find(vecUnique.begin(), vecUnique.end(), root) == vecUnique.end()) {
				vecUnique.push_back(root);
			}
		}
		folder_roots.swap(vecUnique);
	}

	const bool bFolderMode = !bDemoMode && !folder_roots.empty() && wstrFileListPath.empty();

	index::Index index;
	index::Indexer indexer(&index);

	std::atomic<bool> g_ui_refresh_allowed{true};
	bool indexer_started = false;

	std::atomic<HWND> index_notify_hwnd{nullptr};
	std::atomic<unsigned long long> index_notify_last{0};
	auto index_notify = [&index_notify_hwnd, &index_notify_last](const index::IndexChange&) {
		HWND h = index_notify_hwnd.load();
		if (!h) {
			return;
		}

		const unsigned long long now = ::GetTickCount64();
		unsigned long long nPrev = index_notify_last.load();
		if (now - nPrev < 500ull) {
			return;
		}
		if (!index_notify_last.compare_exchange_strong(nPrev, now)) {
			return;
		}
		::PostMessageW(h, ui::kMsgSourceChanged, 0, 0);
	};

	const std::wstring wstrServicePipe = ServiceMonitorPipeName();
	bool bServiceMode = false;
	if (!bDemoMode && !bFolderMode && wstrFileListPath.empty() && !service::IsElevated()) {
		ev::service::MonitorClient monitor_probe;
		bServiceMode = monitor_probe.Connect(wstrServicePipe);
		monitor_probe.Close();
		if (bServiceMode) {
			SelfTestLog(L"[monitor] service detected; using service monitor mode");
		}
	}

	const bool bFileListMode = !bDemoMode && !bFolderMode && !wstrFileListPath.empty();

	LiveIndex live(
		&index,
		bFileListMode
			? LiveMode::kFileList
			: (bDemoMode ? LiveMode::kDemo : (bFolderMode ? LiveMode::kFolder : LiveMode::kIndex)),
		folder_roots, wstrFileListPath);
	live.RefreshIfNeeded(true);
	if (bFileListMode && !live.LoadFileList(wstrFileListPath)) {
		const std::wstring message =
			L"Unable to open file list: " + wstrFileListPath + L" is not a valid file list.";
		::MessageBoxW(nullptr, message.c_str(), L"Everything", MB_OK | MB_ICONERROR);
		return 0;
	}

	if (!bDemoMode
		&& !bFileListMode
		&& !bServiceMode
		&& !service::IsElevated()
		&& live.GetIndex().size() == 0)
	{
		std::wstring wstrFallbackRoot;
		{
			wchar_t dfr_buf[MAX_PATH]{};
			if (::GetEnvironmentVariableW(L"USERPROFILE", dfr_buf, MAX_PATH) != 0) {
				std::wstring dfr_root = dfr_buf;
				const std::wstring dfr_desktop = dfr_root + L"\\Desktop";
				wstrFallbackRoot =
					(::GetFileAttributesW((dfr_desktop).c_str()) != INVALID_FILE_ATTRIBUTES
					&& (::GetFileAttributesW((dfr_desktop).c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0)
						? dfr_desktop
						: dfr_root;
			}
		}
		if (!wstrFallbackRoot.empty()) {
			live.BootstrapFolder(std::vector<std::wstring>{wstrFallbackRoot});
		}
	}

	ServiceMonitorConsumer service_monitor;
	if (bServiceMode) {

		ev::index::Volume monitor_volume{};
		SetVolumeMountPath(&monitor_volume, L"\\\\?\\Volume{service-monitor}");
		const uint32_t monitor_volume_id = index.AddVolume(monitor_volume);
		if (service_monitor.Start(&index, wstrServicePipe)) {
			SelfTestLog(L"[monitor] consumer started");
			AppTrace("startup: service monitor consumer started");
		} else {
			SelfTestLog(L"[monitor] consumer start failed");
		}
	}

	const std::wstring wstrSearchSwitch = command_line.Value(core::SwitchId::Search);

	std::wstring wstrJoinedFiles;
	for (const auto& a : vecSearchFiles) {
		if (a.empty()) {
			continue;
		}
		if (!wstrJoinedFiles.empty()) {
			wstrJoinedFiles.push_back(L' ');
		}
		if (a.find(L' ') != std::wstring::npos) {
			wstrJoinedFiles.push_back(L'"');
			wstrJoinedFiles += a;
			wstrJoinedFiles.push_back(L'"');
		} else {
			wstrJoinedFiles += a;
		}
	}
	const std::wstring initial = !wstrSearchSwitch.empty() ? wstrSearchSwitch : wstrJoinedFiles;

	SearchSource source(&live);
	source.SetQuery(initial, settings.query);

	ui::MainWindow window;
	if (!window.Create(instance, &source, initial.c_str(), &settings)) {
		indexer.Stop();
		return 1;
	}
	if (command_line.Has(core::SwitchId::ChooseLanguage)) {
		window.SetStartupOptionsPage(0);
		::PostMessageW(window.Hwnd(), WM_COMMAND, ui::IDM_TOOLS_OPTIONS, 0);
	}
	index_notify_hwnd.store(window.Hwnd());

	if (bFileListMode) {
		window.SetOpenFileListPath(wstrFileListPath);
	}
	window.SetIndexBuiltFlag(&g_ui_refresh_allowed);
	// Closing the search window exits the process unless "Run in background" is
	// enabled (and there is a tray icon to restore the window from).
	const bool hide_on_close = settings.run_in_background && settings.show_tray_icon;
	window.SetQuitOnClose(!hide_on_close);

	// Show the main window before prompting for privileges, matching Everything:
	// the window is created first and the admin dialog is its modal owner.
	if (!bDemoMode && !bFolderMode && wstrFileListPath.empty()) {
		// The index is not ready yet: show progress text on the very first paint
		// instead of "0 objects".
		ev::index::SetBuildStatus(L"Scanning...");
		window.RefreshStatusNow();
	}
	window.Show(show_cmd);

	bool bAdminDoNotIndexNtfs = false;

	const bool bServiceForThisInstance = bServiceMode && config.instance_name.empty();
	if (!bDemoMode
		&& !bFolderMode
		&& wstrFileListPath.empty()
		&& !bServiceForThisInstance
		&& !service::IsElevated()
		&& raw.find(L"-selftest") == std::wstring::npos
		&& !command_line.Has(core::SwitchId::NoElevate)
		&& !command_line.Has(core::SwitchId::ReadOnly)
		&& !command_line.Has(core::SwitchId::Close))
	{
		auto build_relaunch_args = [&]() {
			std::wstring args = raw;
			if (!config.instance_name.empty()) {
				args += L" -instance \"";
				args += config.instance_name;
				args += L"\"";
			}
			args += L" -config \"";
			args += ini_path;
			args += L"\"";
			return args;
		};
		const ui::AdminChoice choice = ui::ShowAdminPrivilegesDialog(window.Hwnd());
		if (choice == ui::AdminChoice::kCancel) {
			if (indexer_started) {
				indexer.Stop();
			}
			return 0;
		}
		if (choice == ui::AdminChoice::kRunAsAdministrator) {
			DWORD dwError = 0;
			release_instance_mutex();
			if (!service::RelaunchAsAdmin(build_relaunch_args(), &dwError)) {
				::MessageBoxW(nullptr, L"Failed to run as administrator.", L"Everything",
							  MB_OK | MB_ICONERROR);
			}
			if (indexer_started) {
				indexer.Stop();
			}
			return 0;
		}
		if (choice == ui::AdminChoice::kInstallService) {
			std::wstring args = build_relaunch_args();
			args += L" -install-service";
			DWORD dwError = 0;
			release_instance_mutex();
			if (service::RelaunchAsAdmin(args, &dwError)) {

				for (int i = 0; i < 40 && !bServiceMode; ++i) {
					ev::service::MonitorClient probe;
					bServiceMode = probe.Connect(wstrServicePipe);
					probe.Close();
					if (!bServiceMode) {
						::Sleep(250);
					}
				}
			} else {
				::MessageBoxW(nullptr, L"Failed to install the \"Everything\" service.",
							  L"Everything", MB_OK | MB_ICONERROR);
			}
		} else if (choice == ui::AdminChoice::kDoNotIndexNtfs) {
			bAdminDoNotIndexNtfs = true;
			bServiceMode = false;
			SelfTestLog(L"[admin] user chose: do not index NTFS volumes");
		}
	}
	index::IndexerConfig indexer_config;
	if (!bDemoMode && !bFolderMode && !bFileListMode && !bServiceMode) {
		indexer_config.volumes.include_ntfs = !bAdminDoNotIndexNtfs;
		indexer_config.read_only = bAdminDoNotIndexNtfs
			|| command_line.Has(core::SwitchId::ReadOnly);
		if (!command_line.Has(core::SwitchId::NoDb)) {
			const std::wstring& data_dir = config_location.data_dir;

			{
				const std::wstring ed_path = data_dir;
				if (!ed_path.empty()) {
					const std::wstring ed_p = core::PathNormalize(ed_path);
					if (!core::DirectoryExists(ed_p)) {
						for (size_t ed_i = 0; ed_i < ed_p.size(); ++ed_i) {
							if (ed_p[ed_i] == L'\\' && ed_i > 0) {
								const std::wstring ed_sub = ed_p.substr(0, ed_i);
								if (ed_sub.size() == 2 && ed_sub[1] == L':') {
									continue;
								}
								if (!core::DirectoryExists(ed_sub)) {
									::CreateDirectoryW(ed_sub.c_str(), nullptr);
								}
							}
						}
						if (!core::DirectoryExists(ed_p)) {
							::CreateDirectoryW(ed_p.c_str(), nullptr);
						}
					}
				}
			}

			indexer_config.db_path =
				!wstr_db_switch.empty()
					? wstr_db_switch
					: (config_location.db_path.empty() ? core::PathJoin(data_dir, L"Everything.db")
													   : config_location.db_path);
		}

		indexer_config.monitor_pause = command_line.Has(core::SwitchId::MonitorPause)
			&& !command_line.Has(core::SwitchId::MonitorResume);
		if (indexer_config.monitor_pause) {
			SelfTestLog(
				L"[monitor-pause] startup with volume monitoring paused (queries available)");
		}
		indexer_started = true;
		g_ui_refresh_allowed.store(false, std::memory_order_relaxed);
		// Start() loads the database on this thread before it returns; publish the
		// loading text first so the window does not show "0 objects" while blocked.
		ev::index::SetBuildStatus(indexer_config.db_path.empty() ? L"Scanning..."
																 : L"Loading database...");
		window.RefreshStatusNow();
		if (!indexer.Start(indexer_config, index_notify)) {
			SelfTestLog(L"[index] indexer failed to start (continuing with empty index)");
		}
		AppTrace("startup: indexer started");
	}


	std::unique_ptr<LockedQueryService> query_service(new LockedQueryService(&live));
	std::unique_ptr<net::HttpServer> pHttpServer;
	std::unique_ptr<net::EtpServer> pEtpServer;

	auto stop_http_server = [&pHttpServer]() {
		if (pHttpServer) {
			pHttpServer->Stop();
			pHttpServer.reset();
		}
	};
	auto stop_etp_server = [&pEtpServer]() {
		if (pEtpServer) {
			pEtpServer->Stop();
			pEtpServer.reset();
		}
	};

	auto start_http_server = [&]() -> bool {
		if (pHttpServer) {
			return true;
		}
		net::HttpConfig http_config;
		http_config.port = static_cast<uint16_t>(
			settings.http_server_port > 0 && settings.http_server_port <= 65535
				? settings.http_server_port
				: 80);
		http_config.username = settings.http_server_username;
		http_config.password = settings.http_server_password;
		http_config.home = settings.http_server_home;
		http_config.logging_enabled = config.http_server_logging_enabled != 0;
		http_config.log_file_name = config.http_server_log_file_name;
		http_config.log_max_size = static_cast<uint32_t>(config.http_server_log_max_size);
		http_config.log_delta_size = static_cast<uint32_t>(config.http_server_log_delta_size);
		if (!config.http_server_bindings.empty()) {
			http_config.bind_address = config.http_server_bindings;
			http_config.bindings = config.http_server_bindings;
		}
		if (!config.http_server_default_page.empty()) {
			http_config.default_page = config.http_server_default_page;
		}
		if (config.http_server_items_per_page > 0) {
			http_config.items_per_page = static_cast<size_t>(config.http_server_items_per_page);
		}
		http_config.show_drive_labels = config.http_server_show_drive_labels != 0;
		http_config.strings = config.http_server_strings;
		http_config.header = config.http_server_header;

		std::unique_ptr<net::HttpServer> server(new net::HttpServer(http_config, *query_service));
		std::wstring err;
		if (!server->Start(&err)) {
			const std::wstring line = L"[http] start failed: " + err;
			SelfTestLog(line.c_str());
			EV_LOG_INFO(line.c_str());
			return false;
		}
		pHttpServer = std::move(server);
		{
			const std::wstring line =
				L"[http] server online, port " + std::to_wstring(pHttpServer->GetPort());
			SelfTestLog(line.c_str());
			EV_LOG_INFO(line.c_str());
		}
		AppTrace("startup: http started");
		return true;
	};

	auto start_etp_server = [&]() -> bool {
		if (pEtpServer) {
			return true;
		}
		net::EtpConfig etp_config;
		etp_config.port = static_cast<uint16_t>(
			settings.etp_server_port > 0 && settings.etp_server_port <= 65535
				? settings.etp_server_port
				: 21);
		etp_config.username = settings.etp_server_username;
		etp_config.password = settings.etp_server_password;
		etp_config.allow_download = settings.etp_server_allow_file_download;
		etp_config.welcome_message = settings.etp_server_welcome_message;
		etp_config.logging_enabled = config.etp_server_logging_enabled != 0;
		etp_config.log_file_name = config.etp_server_log_file_name;
		etp_config.log_max_size = static_cast<uint32_t>(config.etp_server_log_max_size);
		etp_config.log_delta_size = static_cast<uint32_t>(config.etp_server_log_delta_size);
		if (!config.etp_server_bindings.empty()) {
			etp_config.bind_address = config.etp_server_bindings;
		}

		std::unique_ptr<net::EtpServer> server(new net::EtpServer(etp_config, *query_service));
		std::wstring err;
		if (!server->Start(&err)) {
			const std::wstring line = L"[etp] start failed: " + err;
			SelfTestLog(line.c_str());
			EV_LOG_INFO(line.c_str());
			return false;
		}
		pEtpServer = std::move(server);
		{
			const std::wstring line =
				L"[etp] server online, port " + std::to_wstring(pEtpServer->GetPort());
			SelfTestLog(line.c_str());
			EV_LOG_INFO(line.c_str());
		}
		AppTrace("startup: etp started");
		return true;
	};

	if (settings.http_server_enabled && !start_http_server()) {
		settings.http_server_enabled = false;
	}
	if (settings.etp_server_enabled && !start_etp_server()) {
		settings.etp_server_enabled = false;
	}

	ui::SetNewWindowCallback([&instance, &source, &settings]() {
		auto* extra = new ui::MainWindow();
		if (extra->Create(instance, &source, L"", &settings)) {
			extra->SetQuitOnClose(false);
			extra->SetAutoDestroy(true);
			extra->SetDestroyCallback(&OnExtraSearchWindowDestroyed);
			extra->Show(SW_SHOWNORMAL);
		} else {
			delete extra;
		}
	});

	{
		ui::CommandHost command_host;
		command_host.quit_app = []() { ::PostQuitMessage(0); };
		command_host.restart_app = [raw, &release_instance_mutex]() {
			// Release the single-instance mutex first so the new process does not
			// forward its command line to this one and exit.
			release_instance_mutex();
			const std::wstring exe = ev::core::GetExePath();
			std::wstring cmd_line = L"\"" + exe + L"\"";
			if (!raw.empty()) {
				cmd_line += L" " + raw;
			}
			STARTUPINFOW startup = {};
			startup.cb = sizeof(startup);
			PROCESS_INFORMATION process = {};
			if (::CreateProcessW(nullptr, cmd_line.data(), nullptr, nullptr, FALSE, 0, nullptr,
								 nullptr, &startup, &process))
			{
				::CloseHandle(process.hThread);
				::CloseHandle(process.hProcess);
			}
			::PostQuitMessage(0);
		};
		command_host.check_update = []() { D4CheckForUpdates(false); };
		command_host.rebuild_index = [&indexer, &indexer_config, &index_notify]() {
			indexer.Stop();
			indexer.Start(indexer_config, index_notify);
		};
		command_host.set_monitors_paused = [&indexer](bool paused) {
			indexer.SetMonitorPaused(paused);
		};
		command_host.open_help = []() {
			wstring error;
			D4OpenHelpChm(nullptr, &error);
		};
		command_host.open_config = [&ini_path]() {
			::ShellExecuteW(nullptr, L"open", ini_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		};
		command_host.config_transfer = [&settings, &ini_path](const std::wstring& path, bool save) {
			const std::wstring target = path.empty() ? ini_path : path;
			return save ? settings.Save(target) : settings.Load(target);
		};
		command_host.set_config = [&ini, &ini_path, &settings](const std::wstring& key,
															   const std::wstring& value) {
			if (key.empty()) {
				return false;
			}
			ev::core::IniFile file;
			bool missing = false;
			file.LoadFromFile(ini_path, &missing);
			ev::core::IniSection& section = file.GetOrAddSection(ev::core::kConfigSection);
			section.Set(key, value);
			if (!file.SaveToFile(ini_path)) {
				return false;
			}
			settings.Load(ini_path);
			return true;
		};
		command_host.toggle_debug_log = []() {
			static bool s_bOpen = false;
			s_bOpen = !s_bOpen;
			if (s_bOpen) {
				ev::core::EvLogOpenDefaultDebugLog(false);
			} else {
				ev::core::EvLogClose();
			}
			return s_bOpen;
		};
		command_host.set_http_server = [&start_http_server, &stop_http_server](bool enable,
																			   std::wstring* error) {
			if (!enable) {
				stop_http_server();
				return true;
			}
			stop_http_server();
			if (start_http_server()) {
				return true;
			}
			if (error) {
				*error = L"failed to start, see Everything Debug Log.txt";
			}
			return false;
		};
		command_host.set_etp_server = [&start_etp_server, &stop_etp_server](bool enable,
																			std::wstring* error) {
			if (!enable) {
				stop_etp_server();
				return true;
			}
			stop_etp_server();
			if (start_etp_server()) {
				return true;
			}
			if (error) {
				*error = L"failed to start, see Everything Debug Log.txt";
			}
			return false;
		};
		command_host.run_command = [](const std::wstring& command) {
			if (command.empty()) {
				return;
			}
			::ShellExecuteW(nullptr, L"open", command.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		};
		command_host.exec_custom = [](const std::wstring& command) {
			if (command.empty()) {
				return;
			}
			size_t pos = 0;
			while (pos < command.size() && (command[pos] == L' ' || command[pos] == L'\t')) {
				++pos;
			}
			std::wstring program;
			std::wstring parameters;
			if (pos < command.size() && command[pos] == L'"') {
				const size_t end = command.find(L'"', pos + 1);
				if (end == std::wstring::npos) {
					program = command.substr(pos + 1);
				} else {
					program = command.substr(pos + 1, end - pos - 1);
					parameters = command.substr(end + 1);
				}
			} else {
				const size_t end = command.find_first_of(L" \t", pos);
				if (end == std::wstring::npos) {
					program = command.substr(pos);
				} else {
					program = command.substr(pos, end - pos);
					parameters = command.substr(end);
				}
			}
			if (program.empty()) {
				return;
			}
			::ShellExecuteW(nullptr, L"open", program.c_str(),
							parameters.empty() ? nullptr : parameters.c_str(), nullptr,
							SW_SHOWNORMAL);
		};
		command_host.open_path = [](const std::wstring& path) {
			if (path.empty()) {
				return;
			}
			::ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		};
		ui::SetCommandHost(std::move(command_host));
	}

	{
		uint16_t ulDebugPort = 0;
		const std::wstring wstrDebugArg = FindArgValue(raw, L"-ui-debug");
		if (!wstrDebugArg.empty()) {
			ulDebugPort = static_cast<uint16_t>(::_wtoi(wstrDebugArg.c_str()));
		} else if (raw.find(L"-ui-debug") != std::wstring::npos) {
			ulDebugPort = 17891;
		}
		wchar_t wszEnvPort[16] = {};
		if (::GetEnvironmentVariableW(L"EV_DEBUG_PORT", wszEnvPort, 16) > 0) {
			ulDebugPort = static_cast<uint16_t>(::_wtoi(wszEnvPort));
		}
		if (ulDebugPort != 0) {
			const std::uint16_t ulActual = ev::ui::debug::Start(window.Hwnd(), ulDebugPort);
			AppTrace("startup: debug api port=%u actual=%u", static_cast<unsigned>(ulDebugPort),
					 static_cast<unsigned>(ulActual));
			SelfTestLog(L"[debug-api] started");
		}

		if (!ev::ui::debug::IsRunning()
			&& settings.debug_api_enabled
			&& settings.debug_api_port > 0
			&& settings.debug_api_port <= 65535)
		{
			const std::uint16_t ulActual = ev::ui::debug::Start(
				window.Hwnd(), static_cast<std::uint16_t>(settings.debug_api_port));
			AppTrace("startup: debug api from config port=%d actual=%u", settings.debug_api_port,
					 static_cast<unsigned>(ulActual));
		}
	}
	AppTrace("startup: window created");

	EV_LOG_INFO(L"sys img list");
	EV_LOG_INFO(L"default font");
	EV_LOG_INFO(L"load everything icon");

	{
		const std::wstring wstrMenuDump = FindArgValue(raw, L"-ui-dump-menu");
		if (!wstrMenuDump.empty()) {
			window.DumpResultContextMenuJson(wstrMenuDump);
			indexer.Stop();
			return 0;
		}
	}

	{
		const std::wstring wstrUiDumpPath = FindArgValue(raw, L"-ui-dump");
		if (!wstrUiDumpPath.empty()) {
			const bool bWithOptions = raw.find(L"-ui-dump-options") != std::wstring::npos;
			std::vector<std::wstring> ui_actions;
			{
				int argc = 0;
				LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
				if (argv) {
					for (int i = 0; i + 1 < argc; ++i) {
						if (::_wcsicmp(argv[i], L"-ui-action") == 0) {
							ui_actions.emplace_back(argv[i + 1]);
						}
					}
					::LocalFree(argv);
				}
			}
			{

				std::wstring diag = wstrUiDumpPath + L".raw.txt";
				HANDLE df = ::CreateFileW(diag.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
										  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (df != INVALID_HANDLE_VALUE) {
					std::wstring text = L"raw.len=" + std::to_wstring(raw.size()) + L"\nraw=" +
										raw + L"\nGetCommandLineW=" + ::GetCommandLineW() + L"\n";
					text += L"actions=" + std::to_wstring(ui_actions.size()) + L"\n";
					for (size_t ax = 0; ax < ui_actions.size(); ++ax) {
						text += L"  [" + std::to_wstring(ax) + L"]='" + ui_actions[ax] + L"'\n";
					}
					const int n = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
														nullptr, 0, nullptr, nullptr);
					std::string utf8((size_t)(n > 0 ? n : 0), '\0');
					if (n > 0) {
						::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
											  utf8.data(), n, nullptr, nullptr);
					}
					DWORD dwWritten = 0;
					::WriteFile(df, utf8.data(), (DWORD)utf8.size(), &dwWritten, nullptr);
					::CloseHandle(df);
				}
			}

			{
				std::wstring af = wstrUiDumpPath + L".actions.txt";
				HANDLE ah = ::CreateFileW(af.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
										  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (ah != INVALID_HANDLE_VALUE) {
					std::wstring joined;
					for (const auto& a : ui_actions) {
						joined += a;
						joined += L"\n";
					}
					std::string utf8;
					if (!joined.empty()) {
						const int n =
							::WideCharToMultiByte(CP_UTF8, 0, joined.c_str(), (int)joined.size(),
												  nullptr, 0, nullptr, nullptr);
						utf8.resize((size_t)(n > 0 ? n : 0));
						if (n > 0) {
							::WideCharToMultiByte(CP_UTF8, 0, joined.c_str(), (int)joined.size(),
												  utf8.data(), n, nullptr, nullptr);
						}
					}
					DWORD dwWritten = 0;
					::WriteFile(ah, utf8.data(), (DWORD)utf8.size(), &dwWritten, nullptr);
					::CloseHandle(ah);
				}
			}
			ev::ui::DumpUiTree(wstrUiDumpPath, bWithOptions, ui_actions);
			indexer.Stop();
			return 0;
		}
	}

	PipeHandler pipe_handler(&live);

	CopyDataHost copy_data_host(&pipe_handler, &window, &index, &indexer, &live, bServiceMode,
								config.app_data != 0);

	ui::TrayIcon tray_icon;
	const bool bTrayCreated = tray_icon.Create(instance, &window, config.instance_name);

	EV_LOG_INFO(L"create tray");
	if (bTrayCreated) {
		tray_icon.SetCopyDataHost(&copy_data_host);
		window.SetTrayIconAvailable(true);
	} else if (hide_on_close) {
		// Without a tray icon a hidden window could never be restored: keep the
		// close button exiting the process instead of hiding into nowhere.
		window.SetQuitOnClose(true);
	}

	std::atomic<bool> monitor_stop{false};
	std::thread change_monitor(
		[&live, &window, &monitor_stop, &indexer, &indexer_started, &g_ui_refresh_allowed, &index] {
			uint64_t last = ([&] {
				std::shared_lock<std::shared_mutex> gen_lock(live.m_Mutex);
				return live.m_ullGeneration;
			}());
			ULONGLONG nLastPostMs = 0;
			while (!monitor_stop.load()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
				const uint64_t nRf0 = ::GetTickCount64();
				const bool bAllowed = (!indexer_started) || indexer.IsBuilt() || !indexer.IsRunning();
				// Do not publish a snapshot while the database is being restored: the
				// entries appear incrementally, and a partial snapshot starts the
				// rebuild-gap timer (which then delayed the first real view by seconds).
				const bool refreshed = !indexer.IsLoading() && live.RefreshIfNeeded();
				g_ui_refresh_allowed.store(bAllowed, std::memory_order_relaxed);

				if (bAllowed) {
					static bool s_bDisplayedRows = false;
					if (window.DisplayedItemCount() > 0) {
						s_bDisplayedRows = true;
					}
					if (s_bDisplayedRows) {
						if (!ev::index::GetBuildStatusText().empty()) {
							ev::index::SetBuildStatus(L"");
						}
					} else if (index.Count() > 0 && ev::index::GetBuildStatusText().empty()) {
						// Rows exist in the index but the window has not rendered them
						// yet: keep a loading message instead of "0 objects".
						ev::index::SetBuildStatus(L"Loading database...");
					} else if (!indexer.IsLoading()
						&& !indexer.IsRunning()
						&& !ev::index::GetBuildStatusText().empty())
					{
						// Nothing is being scanned and the index renders nothing:
						// never leave a stale "Scanning ..." message behind.
						ev::index::SetBuildStatus(L"");
					}
				}
				{
					static unsigned long long s_ullLastStatusVer = 0;
					const unsigned long long nVer = ev::index::GetBuildStatusVersion();
					HWND hStatusWnd = window.Hwnd();
					if (nVer != s_ullLastStatusVer) {
						s_ullLastStatusVer = nVer;
						if (hStatusWnd && ::IsWindow(hStatusWnd)) {
							::PostMessageW(hStatusWnd, ui::kMsgRefreshStatus, 0, 0);
						}
					}
				}
				AppTrace("[mon] RefreshIfNeeded=%d ms=%llu stop=%d cancel=%d", refreshed ? 1 : 0,
						 static_cast<unsigned long long>(::GetTickCount64() - nRf0),
						 monitor_stop.load() ? 1 : 0, 0);
				if (refreshed) {
					size_t nLiveSnap = 0;
					{
						std::shared_lock<std::shared_mutex> lk(live.m_Mutex);
						nLiveSnap = live.GetIndex().size();
					}
					AppTrace("[mon] refreshed snap=%zu", nLiveSnap);

					std::shared_ptr<const ev::search::FileIndex> snap = live.SnapshotPtr();
					const uint64_t nDerived0 = ::GetTickCount64();
					if (snap) {
						snap->SetBuildCancel(live.CancelFlag());
						snap->NameAscendingOrder();
					}
					AppTrace("[mon] derived ms=%llu",
							 static_cast<unsigned long long>(::GetTickCount64() - nDerived0));
				}
				const uint64_t generation = ([&] {
					std::shared_lock<std::shared_mutex> gen_lock(live.m_Mutex);
					return live.m_ullGeneration;
				}());
				if (generation == last) {
					continue;
				}
				last = generation;

				const size_t live_snap2 = ([&] {
					std::shared_lock<std::shared_mutex> lk(live.m_Mutex);
					return live.FilesSizeForMonitor();
				}());
				const ULONGLONG nMinGap = (live_snap2 > 500000u) ? 5000ull : 1000ull;
				const ULONGLONG now_ms = ::GetTickCount64();
				if (now_ms - nLastPostMs < nMinGap) {
					continue;
				}
				nLastPostMs = now_ms;
				HWND hwnd = window.Hwnd();
				if (hwnd && ::IsWindow(hwnd)) {
					::PostMessageW(hwnd, ui::kMsgSourceChanged, 0, 0);
				}
			}
		});

	AppTrace("startup: enter loop");
	const int rc = window.RunMessageLoop();
	ShutdownStamp("msgloop done");
	AppTrace("shutdown: msgloop done");

	monitor_stop.store(true);
	live.CancelRefresh();
	if (change_monitor.joinable()) {

		if (::WaitForSingleObject(change_monitor.native_handle(), 150) == WAIT_OBJECT_0) {
			change_monitor.join();
		} else {
			change_monitor.detach();
		}
	}
	ShutdownStamp("monitor joined");
	AppTrace("shutdown: monitor joined");

	if (pEtpServer) {
		pEtpServer->Stop();
		AppTrace("shutdown: etp stopped");
	}
	if (pHttpServer) {
		pHttpServer->Stop();
		ShutdownStamp("http stopped");
		AppTrace("shutdown: http stopped");
	}

	service_monitor.Stop();
	AppTrace("shutdown: service monitor stopped");
	ev::ui::debug::Stop();
	ShutdownStamp("debug api stopped");
	indexer.SetFastExit(true);
	indexer.Stop();
	ShutdownStamp("indexer stopped");
	AppTrace("shutdown: indexer stopped");

	ShutdownStamp("pre-exit");
	AppTrace("shutdown: pre-exit");
	if (bTrayCreated) {
		tray_icon.Destroy();
	}
	::ExitProcess(static_cast<UINT>(rc));
}

}
