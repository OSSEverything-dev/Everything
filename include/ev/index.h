#pragma once
#ifndef INDEX_HF28C594DE3E7F7F0A094F53515D51C55
#define INDEX_HF28C594DE3E7F7F0A094F53515D51C55

#include <atomic>
#include <cstdarg>
#include <cwchar>
#include <mutex>
#include <string>

#include "ev/common.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ev::index {

wstring FormatWin32Error(DWORD dwErr);

enum class VolumeKind : uint32_t {
	kUnknown = 0,
	kFixed,
	kRemovable,
	kNetwork,
	kCdRom,
	kRam,
	kOther,
};

struct Volume {
	wchar_t mount_path[64];
	uint64_t total_bytes;
	uint32_t bytes_per_cluster;
	uint64_t journal_id;
	bool ntfs;

	wchar_t root_path[16];
	uint32_t serial;
	uint32_t bytes_per_sector;
	uint32_t bytes_per_record;
	uint64_t free_bytes;
	uint64_t next_usn;
	int64_t first_usn;
	uint32_t drive_type;
	VolumeKind kind;
	bool removable;
	bool network;
	bool mounted;
	bool journal_enabled;
	bool indexable;
	uint32_t sector_probe_error;

	bool refs;

	uint64_t root_filetime;
	uint64_t root_frn;
};

struct VolumeEnumOptions {
	bool include_removable = true;
	bool include_cdrom = false;
	bool include_network = false;

	bool include_ntfs = true;

	bool probe_ntfs = true;

	bool include_refs_fixed_volumes = true;
	bool include_refs_removable_volumes = false;

	vector<wstring> refs_volume_roots;
};

vector<Volume> EnumerateVolumes(const VolumeEnumOptions& opt = {});

wstring VolumeDisplayName(const Volume& v);
const wchar_t* VolumeKindName(VolumeKind k);

bool IsRefsFileSystem(wstring_view fs_name);

VolumeEnumOptions LoadVolumeEnumOptionsFromIni(const wstring& ini_path);

bool IsReFsVolumeIncludedByOptions(const Volume& v, const VolumeEnumOptions& opt);

bool LoadFileListText(const wstring& path, vector<wstring>* paths, bool* is_efu, string* err);

bool ParseFileListText(wstring_view text, vector<wstring>* paths, bool* is_efu, string* err);

enum EntryFlags : uint32_t {
	kEntryNone = 0,
	kEntryDirectory = 1u << 0,
	kEntryVolumeRoot = 1u << 1,
	kEntryOrphan = 1u << 2,
	kEntryFromUsn = 1u << 3,
	kEntryFromMft = 1u << 4,
	kEntryHidden = 1u << 5,
};

struct FileEntry {
	uint64_t frn;
	uint64_t parent_frn;
	wchar_t* name;
	uint32_t name_len;
	uint32_t flags;
	uint64_t size;
	uint64_t date_modified;
	uint64_t date_created;
	uint32_t attributes;

	wchar_t* path;
	uint32_t volume_id;
	uint64_t alias = 0;
	bool empty_folder = false;
};

struct EntrySnapshot {
	uint64_t frn = 0;
	uint64_t parent_frn = 0;
	wstring name;
	wstring path;
	uint32_t flags = 0;
	uint64_t size = 0;
	uint64_t date_modified = 0;
	uint64_t date_created = 0;
	uint32_t attributes = 0;
	uint32_t volume_id = 0;
	bool empty_folder = false;
};

struct IndexStats {
	uint64_t entries = 0;
	uint64_t directories = 0;
	uint64_t files = 0;
	uint64_t orphaned = 0;
	uint64_t volumes = 0;
	uint64_t name_chars = 0;
	uint64_t path_chars = 0;
	uint64_t memory_bytes = 0;
	uint64_t btree_depth = 1;
};

struct EntryUpdate {
	uint64_t frn = 0;
	uint64_t alias = 0;
	uint64_t parent_frn = 0;
	wstring_view name;
	uint32_t attributes = 0;
	uint64_t size = 0;
	uint64_t date_modified = 0;
	uint64_t date_created = 0;
	uint32_t flags = 0;

	bool replace_timestamps = true;
	bool replace_size = true;
};

struct EntryKey {
	uint32_t volume_id = 0;
	uint64_t frn = 0;
	uint64_t alias = 0;
	bool operator==(const EntryKey& o) const
	{
		return volume_id == o.volume_id && frn == o.frn && alias == o.alias;
	}
};

struct EntryKeyHash {

	size_t operator()(const EntryKey& k) const noexcept
	{
		uint64_t h = k.frn ^ (static_cast<uint64_t>(k.volume_id) * 0x9E3779B97F4A7C15ull) ^
					 (k.alias * 0xD6E8FEB86659FD93ull);
		h ^= h >> 33;
		h *= 0xff51afd7ed558ccdull;
		h ^= h >> 33;
		return static_cast<size_t>(h);
	}
};

wchar_t FoldChar(wchar_t c);
wstring FoldText(wstring_view s);
bool FoldLess(wstring_view a, wstring_view b);

class Index {
	public:
	Index();
	~Index();
	Index(const Index&) = delete;
	Index& operator=(const Index&) = delete;

	uint32_t AddVolume(const Volume& v);
	const Volume* GetVolume(uint32_t volume_id) const;

	bool SetVolumeJournalState(uint32_t volume_id, uint64_t journal_id, uint64_t next_usn);
	size_t VolumeCount() const;

	bool Upsert(uint32_t volume_id, const EntryUpdate& e);

	bool Remove(uint32_t volume_id, uint64_t frn, bool recursive);

	size_t RemoveVolumeEntries(uint32_t volume_id);

	bool Rename(uint32_t volume_id, uint64_t frn, uint64_t new_parent, wstring_view new_name);

	bool FindByFrn(uint32_t volume_id, uint64_t frn, FileEntry* out) const;

	void EnableParentNameLookup();
	bool FindByParentName(uint32_t volume_id, uint64_t parent_frn, wstring_view name,
						  FileEntry* out) const;

	size_t FindByNamePrefix(wstring_view prefix, vector<EntrySnapshot>* out,
							size_t limit = 0) const;

	void ForEach(const std::function<bool(const FileEntry&)>& fn) const;

	vector<EntrySnapshot> Snapshot() const;
	size_t Count() const;

	uint64_t Generation() const;

	void BeginBulk();
	bool AddBulk(uint32_t volume_id, const EntryUpdate& e);
	void EndBulk();

	void Clear();

	void Compact();

	void SetExcludeFilter(const vector<wstring>& exclude_folders,
						  const vector<wstring>& exclude_files, bool exclude_hidden,
						  bool exclude_system, bool enabled);

	bool IsPathExcluded(wstring_view full_path) const;

	void Search(const struct SearchRequest& request, vector<struct Result>& results);

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
};

struct SearchRequest {
	wstring query;
	wstring path_filter;
	bool match_case = false;
	bool match_whole_word = false;
	bool match_path = false;
	bool regex = false;
	bool ignore_diacritics = false;
	bool files_only = false;
	bool folders_only = false;
	uint32_t max_results = 0;
};

struct Result {
	wstring name;
	wstring path;
	uint64_t frn = 0;
	uint64_t parent_frn = 0;
	uint64_t size = 0;
	uint64_t date_modified = 0;
	uint64_t date_created = 0;
	uint32_t attributes = 0;
	uint32_t volume_id = 0;
};

struct DbMeta {
	uint32_t volume_id = 0;
	uint32_t serial = 0;
	uint32_t bytes_per_cluster = 0;
	uint32_t bytes_per_record = 0;
	uint64_t journal_id = 0;
	int64_t next_usn = 0;
	uint64_t total_bytes = 0;
	wstring mount_path;
	wstring root_path;
};

struct DbSaveInfo {
	vector<DbMeta> volumes;
	uint64_t build_filetime = 0;
};

namespace db {

constexpr char kMagic[4] = {'E', 'V', 'D', 'B'};
constexpr uint16_t kVersion = 5;
constexpr uint16_t kHeaderSize = 96;

uint32_t Crc32(const void* data, size_t len, uint32_t seed = 0);

bool Bz2Decompress(const uint8_t* in, size_t in_size, std::vector<uint8_t>* out,
				   size_t max_out_bytes, string* err);

bool Bz2Compress(const uint8_t* in, size_t in_size, std::vector<uint8_t>* out, int level,
				 string* err);

bool Save(const Index& index, const wstring& path, const DbSaveInfo& info, string* err);

bool Load(Index* index, const wstring& path, DbSaveInfo* info, string* err);

struct DbHeaderInfo {
	uint32_t version = 0;
	uint32_t structure_flags = 0;
	uint32_t folder_count = 0;
	uint32_t file_count = 0;
};

constexpr uint32_t kEsdbMagic = 0x62445345;
constexpr uint32_t kEsdbVersion = 0x01070014;

constexpr uint64_t kEsdbRootFrn = 5;
constexpr uint64_t kEsdbFileFrnBase = 0x100000000ull;

bool ReadDbHeaderInfo(const wstring& path, DbHeaderInfo* out);

bool LoadDbFormat(Index* index, const wstring& path, DbSaveInfo* info, string* err);

}

enum class ChangeKind : uint32_t {
	kAdded = 0,
	kUpdated,
	kRenamed,
	kRemoved,
	kVolumeOnline,
	kVolumeOffline,
	kJournalReset,
	kRebuildStarted,
	kRebuildFinished,
	kError,
};

struct IndexChange {
	ChangeKind kind = ChangeKind::kAdded;
	uint32_t volume_id = 0;
	uint64_t frn = 0;
	uint64_t parent_frn = 0;
	wstring old_name;
	wstring name;
	uint32_t reason = 0;
	DWORD dwError = 0;
};

struct IndexerStats {
	bool running = false;
	bool paused = false;
	uint64_t objects = 0;
	uint64_t directories = 0;
	uint64_t mft_records = 0;
	uint64_t usn_records = 0;
	uint64_t volumes_done = 0;
	uint64_t volumes_total = 0;
	uint64_t errors = 0;
	double objects_per_second = 0.0;
	wstring phase;
};

struct IndexerConfig {
	VolumeEnumOptions volumes;
	bool use_usn_journal = true;
	bool mft_fallback = true;
	bool enrich_sizes_from_mft = false;
	size_t usn_buffer_bytes = 1u << 20;
	size_t mft_batch_records = 8192;
	uint32_t usn_poll_interval_ms = 100;
	wstring db_path;

	bool monitor_pause = false;
	bool read_only = false;
};

class Indexer {
	public:
	explicit Indexer(Index* index);
	~Indexer();
	Indexer(const Indexer&) = delete;
	Indexer& operator=(const Indexer&) = delete;

	bool Start(const IndexerConfig& config, std::function<void(const IndexChange&)> on_change = {});

	bool StartSync(const IndexerConfig& config,
				   std::function<void(const IndexChange&)> on_change = {});
	void Stop();

	bool IsBuilt() const;
	bool IsRunning() const;
	bool IsLoading() const;

	void SetFastExit(bool enable);

	void SetMonitorPaused(bool paused);
	bool MonitorPaused() const;

	IndexerStats Stats() const;

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
};

enum class UsnApplyAction : uint32_t {
	kIgnore = 0,
	kRemove,
	kRecordOldName,
	kUpsertRename,
	kUpsertCreate,
	kUpsertUpdate,
};
struct UsnApplyPlan {
	UsnApplyAction m_Action = UsnApplyAction::kIgnore;
	bool m_bDelete = false;
	bool m_bRecordOldName = false;
	bool m_bUpsert = false;
	bool m_bRename = false;
	bool m_bDataChanged = false;
	bool m_bCloseOnly = false;
};

UsnApplyPlan PlanUsnApply(uint32_t reason);

int SelfTest();

int ParserSelfTest();

void SetSelfTestSink(std::function<void(const wstring&)> sink);

inline std::mutex& BuildStatusMutex()
{
	static std::mutex m;
	return m;
}
inline std::wstring& BuildStatusStorage()
{
	static std::wstring s;
	return s;
}
inline std::atomic<unsigned long long>& BuildStatusVersion()
{
	static std::atomic<unsigned long long> v{0};
	return v;
}
inline unsigned long long GetBuildStatusVersion()
{
	return BuildStatusVersion().load(std::memory_order_relaxed);
}
inline std::wstring GetBuildStatusText()
{
	std::lock_guard<std::mutex> lk(BuildStatusMutex());
	return BuildStatusStorage();
}
inline void SetBuildStatus(const wchar_t* fmt, ...)
{
	wchar_t buf[512] = {};
	if (fmt) {
		va_list ap;
		va_start(ap, fmt);
		::_vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
		va_end(ap);
	}
	{
		std::lock_guard<std::mutex> lk(BuildStatusMutex());
		BuildStatusStorage() = buf;
	}
	BuildStatusVersion().fetch_add(1, std::memory_order_relaxed);
}

}

#endif INDEX_HF28C594DE3E7F7F0A094F53515D51C55
