#pragma once
#ifndef INDEX_NTFS_H09187ECE087504318E15451043008A49
#define INDEX_NTFS_H09187ECE087504318E15451043008A49

#include "ev/common.h"
#include "ev/index.h"

#include <winioctl.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace ev::index::ntfs {

constexpr uint32_t kAttrStandardInformation = 0x10;
constexpr uint32_t kAttrAttributeList = 0x20;
constexpr uint32_t kAttrFileName = 0x30;
constexpr uint32_t kAttrObjectId = 0x40;
constexpr uint32_t kAttrSecurityDescriptor = 0x50;
constexpr uint32_t kAttrVolumeName = 0x60;
constexpr uint32_t kAttrVolumeInformation = 0x70;
constexpr uint32_t kAttrData = 0x80;
constexpr uint32_t kAttrIndexRoot = 0x90;
constexpr uint32_t kAttrIndexAllocation = 0xA0;
constexpr uint32_t kAttrBitmap = 0xB0;
constexpr uint32_t kAttrReparsePoint = 0xC0;
constexpr uint32_t kAttrEaInformation = 0xD0;
constexpr uint32_t kAttrEa = 0xE0;
constexpr uint32_t kAttrPropertySet = 0xF0;
constexpr uint32_t kAttrLoggedUtilityStream = 0x100;
constexpr uint32_t kAttrEnd = 0xFFFFFFFFu;

constexpr uint16_t kRecordFlagInUse = 0x0001;
constexpr uint16_t kRecordFlagDirectory = 0x0002;
constexpr uint16_t kRecordFlagExtension = 0x0004;

namespace ns {
constexpr uint8_t kPosix = 0;
constexpr uint8_t kWin32 = 1;
constexpr uint8_t kDos = 2;
constexpr uint8_t kWin32Dos = 3;
}

constexpr uint32_t kMinRecordSize = 512;
constexpr uint32_t kMaxRecordSize = 65536;
constexpr uint32_t kMinSectorSize = 512;
constexpr uint32_t kMaxSectorSize = 4096;

constexpr DWORD kFsctlGetNtfsVolumeData = FSCTL_GET_NTFS_VOLUME_DATA;
constexpr DWORD kFsctlGetNtfsFileRecord = FSCTL_GET_NTFS_FILE_RECORD;
constexpr DWORD kFsctlQueryUsnJournal = FSCTL_QUERY_USN_JOURNAL;
constexpr DWORD kFsctlEnumUsnData = FSCTL_ENUM_USN_DATA;
constexpr DWORD kFsctlReadUsnJournal = FSCTL_READ_USN_JOURNAL;
constexpr DWORD kFsctlCreateUsnJournal = FSCTL_CREATE_USN_JOURNAL;
constexpr DWORD kFsctlDeleteUsnJournal = FSCTL_DELETE_USN_JOURNAL;

#pragma pack(push, 1)

struct NtfsVolumeData {
	uint32_t serial;
	uint32_t reserved0;
	uint64_t number_sectors;
	uint64_t total_clusters;
	uint64_t free_clusters;
	uint64_t total_reserved;
	uint32_t bytes_per_sector;
	uint32_t bytes_per_cluster;
	uint32_t bytes_per_record;
	uint32_t clusters_per_record;
	uint64_t mft_valid_data_length;
	uint64_t mft_start_lcn;
	uint64_t mft2_start_lcn;
	uint64_t mft_zone_start;
	uint64_t mft_zone_end;
};

struct UsnJournalData {
	uint64_t journal_id;
	int64_t first_usn;
	int64_t next_usn;
	int64_t lowest_valid_usn;
	int64_t max_usn;
	uint64_t maximum_size;
	uint64_t allocation_delta;
	uint16_t min_major_version;
	uint16_t max_major_version;
};

struct MftEnumData {
	uint64_t start_frn;
	int64_t low_usn;
	int64_t high_usn;
};

struct ReadUsnJournalData {
	int64_t start_usn;
	uint32_t reason_mask;
	uint32_t return_only_on_close;
	uint64_t timeout;
	uint64_t bytes_to_wait_for;
	uint64_t journal_id;
};

struct ReadUsnJournalDataV1 {
	int64_t start_usn;
	uint32_t reason_mask;
	uint32_t return_only_on_close;
	uint64_t timeout;
	uint64_t bytes_to_wait_for;
	uint64_t journal_id;
	uint16_t min_major_version;
	uint16_t max_major_version;
	uint32_t reserved;
};

struct CreateUsnJournalData {
	uint64_t maximum_size;
	uint64_t allocation_delta;
};

struct DeleteUsnJournalData {
	uint64_t usn_journal_id;
	uint32_t delete_flags;
	uint32_t reserved;
};

struct NtfsFileRecordInput {
	uint64_t frn;
};
struct NtfsFileRecordOutput {
	uint64_t frn;
	uint32_t length;
	uint8_t data[1];
};

struct FileRecordHeader {
	uint32_t magic;
	uint16_t usa_offset;
	uint16_t usa_count;
	uint64_t lsn;
	uint16_t sequence;
	uint16_t link_count;
	uint16_t attrs_offset;
	uint16_t flags;
	uint32_t bytes_in_use;
	uint32_t bytes_allocated;
	uint64_t base_frn;
	uint16_t next_attr_id;
};

struct AttrHeader {
	uint32_t type;
	uint32_t length;
	uint8_t non_resident;
	uint8_t name_length;
	uint16_t name_offset;
	uint16_t flags;
	uint16_t attribute_id;
};

struct AttrResident {
	AttrHeader h;
	uint32_t value_length;
	uint16_t value_offset;
	uint8_t indexed_flag;
	uint8_t padding;
};

struct AttrNonResident {
	AttrHeader h;
	uint64_t lowest_vcn;
	uint64_t highest_vcn;
	uint16_t mapping_pairs_offset;
	uint16_t compression_unit;
	uint32_t padding;
	uint64_t allocated_length;
	uint64_t file_size;
	uint64_t valid_data_length;
	uint64_t total_allocated;
};

struct StandardInformation {
	uint64_t creation;
	uint64_t modification;
	uint64_t mft_change;
	uint64_t last_access;
	uint32_t dos_flags;
	uint32_t max_versions;
	uint32_t version;
	uint32_t class_id;
};

struct FileNameAttr {
	uint64_t parent_frn;
	uint64_t creation;
	uint64_t modification;
	uint64_t mft_change;
	uint64_t last_access;
	uint64_t allocated_size;
	uint64_t real_size;
	uint32_t flags;
	uint32_t reparse_ea;
	uint8_t name_length;
	uint8_t name_space;
};

struct IndexRoot {
	uint32_t type;
	uint32_t collation;
	uint32_t index_block_size;
	uint8_t clusters_per_block;
	uint8_t reserved[3];
	uint32_t entries_offset;
	uint32_t index_length;
	uint32_t allocated_size;
	uint32_t flags;
};

struct IndexBlockHeader {
	uint32_t magic;
	uint16_t usa_offset;
	uint16_t usa_count;
	uint64_t lsn;
	uint64_t vcn;
	uint32_t entries_offset;
	uint32_t index_length;
	uint32_t allocated_size;
	uint32_t flags;
};

struct AttrListEntry {
	uint32_t type;
	uint16_t length;
	uint8_t name_length;
	uint8_t name_offset;
	uint64_t lowest_vcn;
	uint64_t frn;
	uint16_t sequence;
	uint16_t reserved;
};

struct UsnRecordV2 {
	uint32_t record_length;
	uint16_t major_version;
	uint16_t minor_version;
	uint64_t frn;
	uint64_t parent_frn;
	int64_t usn;
	uint64_t timestamp;
	uint32_t reason;
	uint32_t source_info;
	uint32_t security_id;
	uint32_t attributes;
	uint16_t name_length;
	uint16_t name_offset;
};

struct UsnRecordV3 {
	uint32_t record_length;
	uint16_t major_version;
	uint16_t minor_version;
	uint8_t frn[16];
	uint8_t parent_frn[16];
	int64_t usn;
	uint64_t timestamp;
	uint32_t reason;
	uint32_t source_info;
	uint32_t security_id;
	uint32_t attributes;
	uint16_t name_length;
	uint16_t name_offset;
};

#pragma pack(pop)

static_assert(offsetof(NtfsVolumeData, number_sectors) == 0x08, "NtfsVolumeData layout");
static_assert(offsetof(NtfsVolumeData, bytes_per_record) == 0x30, "NtfsVolumeData layout");
static_assert(offsetof(NtfsVolumeData, mft_valid_data_length) == 0x38, "NtfsVolumeData layout");
static_assert(offsetof(NtfsVolumeData, mft_zone_end) == 0x58, "NtfsVolumeData layout");
static_assert(sizeof(NtfsVolumeData) == 0x60, "NtfsVolumeData size 96");

static_assert(sizeof(UsnJournalData) == 0x3C, "USN_JOURNAL_DATA_V1 size 60");
static_assert(offsetof(UsnJournalData, maximum_size) == 0x28, "UsnJournalData layout");
static_assert(sizeof(MftEnumData) == 0x18, "MFT_ENUM_DATA_V0 size 24");
static_assert(sizeof(ReadUsnJournalData) == 0x28, "READ_USN_JOURNAL_DATA_V0 size 40");
static_assert(sizeof(ReadUsnJournalDataV1) == 0x30, "READ_USN_JOURNAL_DATA_V1 size 48");
static_assert(offsetof(ReadUsnJournalDataV1, min_major_version) == 0x28, "V1 layout");
static_assert(sizeof(DeleteUsnJournalData) == 0x10, "DELETE_USN_JOURNAL_DATA size 16");

static_assert(offsetof(FileRecordHeader, usa_offset) == 0x04, "record header");
static_assert(offsetof(FileRecordHeader, lsn) == 0x08, "record header");
static_assert(offsetof(FileRecordHeader, sequence) == 0x10, "record header");
static_assert(offsetof(FileRecordHeader, attrs_offset) == 0x14, "record header");
static_assert(offsetof(FileRecordHeader, flags) == 0x16, "record header");
static_assert(offsetof(FileRecordHeader, bytes_in_use) == 0x18, "record header");
static_assert(offsetof(FileRecordHeader, base_frn) == 0x20, "record header");
static_assert(offsetof(FileRecordHeader, next_attr_id) == 0x28, "record header");
static_assert(sizeof(FileRecordHeader) == 0x2A, "record header size 42");

static_assert(sizeof(AttrHeader) == 0x10, "attr header size 16");
static_assert(sizeof(AttrResident) == 0x18, "resident attr size 24");
static_assert(offsetof(AttrResident, value_length) == 0x10, "resident attr");
static_assert(offsetof(AttrResident, value_offset) == 0x14, "resident attr");

static_assert(sizeof(AttrNonResident) == 0x48, "nonresident attr size 72");
static_assert(offsetof(AttrNonResident, lowest_vcn) == 0x10, "nonresident attr");
static_assert(offsetof(AttrNonResident, highest_vcn) == 0x18, "nonresident attr");
static_assert(offsetof(AttrNonResident, mapping_pairs_offset) == 0x20, "nonresident attr");
static_assert(offsetof(AttrNonResident, allocated_length) == 0x28, "nonresident attr");
static_assert(offsetof(AttrNonResident, file_size) == 0x30, "nonresident attr");
static_assert(offsetof(AttrNonResident, valid_data_length) == 0x38, "nonresident attr");
static_assert(offsetof(AttrNonResident, total_allocated) == 0x40, "nonresident attr");

static_assert(sizeof(StandardInformation) == 0x30, "standard information size 48");
static_assert(sizeof(FileNameAttr) == 0x42, "file name attr header size 66");
static_assert(offsetof(FileNameAttr, real_size) == 0x30, "file name attr");
static_assert(offsetof(FileNameAttr, name_length) == 0x40, "file name attr");
static_assert(offsetof(FileNameAttr, name_space) == 0x41, "file name attr");

static_assert(sizeof(IndexRoot) == 0x20, "index root size 32");
static_assert(sizeof(AttrListEntry) == 0x1C, "attr list entry size 28");
static_assert(sizeof(UsnRecordV2) == 0x3C, "USN_RECORD_V2 header size 60");
static_assert(offsetof(UsnRecordV2, frn) == 0x08, "usn record");
static_assert(offsetof(UsnRecordV2, reason) == 0x28, "usn record");
static_assert(offsetof(UsnRecordV2, name_length) == 0x38, "usn record");
static_assert(offsetof(UsnRecordV2, name_offset) == 0x3A, "usn record");
static_assert(sizeof(UsnRecordV3) == 0x4C, "USN_RECORD_V3 header size 76");
static_assert(offsetof(NtfsFileRecordOutput, data) == 0x0C, "file record output");

struct DataRun {
	int64_t vcn = 0;
	int64_t lcn = 0;
	int64_t clusters = 0;
	bool sparse = false;
};

bool DecodeMappingPairs(const uint8_t* p, size_t len, vector<DataRun>* out, size_t max_runs,
						string* err);

bool MapVcnToLcn(const vector<DataRun>& runs, int64_t vcn, int64_t* lcn, bool* sparse);

bool ApplyFixup(uint8_t* record, size_t record_len, uint32_t bytes_per_sector, string* err);

struct FileNameInfo {
	uint64_t parent_frn = 0;
	uint8_t name_space = 0;
	uint32_t flags = 0;
	uint64_t allocated_size = 0;
	uint64_t real_size = 0;
	uint64_t creation = 0;
	uint64_t modification = 0;
	uint64_t mft_change = 0;
	uint64_t last_access = 0;
	wstring name;
};

struct ParsedRecord {
	bool valid = false;
	uint64_t frn = 0;
	uint16_t sequence = 0;
	uint16_t flags = 0;
	uint32_t bytes_in_use = 0;
	uint32_t bytes_allocated = 0;
	uint64_t base_frn = 0;
	bool in_use = false;
	bool is_directory = false;
	bool is_extension = false;
	bool has_standard_information = false;
	StandardInformation si{};
	bool has_data = false;
	bool data_resident = false;
	uint64_t data_size = 0;
	uint32_t attr_count = 0;
	vector<FileNameInfo> names;
	vector<uint64_t> attr_list_name_frns;
	wstring parse_error;
};

bool ParseFileRecord(const uint8_t* record, size_t record_len, uint64_t frn, ParsedRecord* out,
					 string* err);

struct UsnRecordView {
	uint16_t major = 0;
	uint16_t minor = 0;
	uint64_t frn = 0;
	uint64_t parent_frn = 0;
	int64_t usn = 0;
	uint64_t timestamp = 0;
	uint32_t reason = 0;
	uint32_t source_info = 0;
	uint32_t security_id = 0;
	uint32_t attributes = 0;
	const wchar_t* name = nullptr;
	uint16_t name_len = 0;
	uint16_t record_len = 0;
};

struct UsnParseStats {
	size_t records = 0;
	size_t v2 = 0;
	size_t v3 = 0;
	size_t unsupported = 0;
	size_t malformed = 0;
	size_t bytes = 0;
	int64_t next_usn = 0;
};

bool ParseUsnBuffer(const uint8_t* data, size_t size, bool leading_usn, vector<UsnRecordView>* out,
					UsnParseStats* stats, string* err);

const wchar_t* UsnReasonName(uint32_t reason);

wstring UsnReasonNames(uint32_t reason);

class VolumeHandle {
	public:
	VolumeHandle() = default;
	~VolumeHandle();
	VolumeHandle(const VolumeHandle&) = delete;
	VolumeHandle& operator=(const VolumeHandle&) = delete;

	bool OpenPath(const wstring& path, DWORD dwAccess, string* err, bool overlapped = false);
	void Close();

	bool IsValid() const { return m_hHandle != INVALID_HANDLE_VALUE; }

	HANDLE get() const { return m_hHandle; }

	const wstring& GetPath() const { return m_wstrPath; }

	bool Ioctl(DWORD dwCode, const char* op, const void* in, DWORD dwInLen, void* out, DWORD dwOutLen,
			   DWORD* dwBytes, string* err, DWORD dwWaitMs = INFINITE);

	bool ReadAt(uint64_t offset, void* buf, DWORD dwLen, DWORD* dwGot, string* err);

	bool QueryNtfsVolumeData(NtfsVolumeData* out, string* err);

	bool QueryUsnJournal(UsnJournalData* out, string* err, bool* no_journal);

	bool IsOverlapped() const { return m_bOverlapped; }

	DWORD LastError() const { return m_dwLastError; }

	private:
	HANDLE m_hHandle = INVALID_HANDLE_VALUE;
	HANDLE m_hEvent = nullptr;
	bool m_bOverlapped = false;
	wstring m_wstrPath;
	DWORD m_dwLastError = 0;
	string m_strLastErrorText;
	std::mutex m_IoMu;
};

class MftReader {
	public:
	MftReader() = default;
	~MftReader();
	MftReader(const MftReader&) = delete;
	MftReader& operator=(const MftReader&) = delete;

	bool OpenLetter(wchar_t letter, string* err);
	bool OpenPath(const wstring& volume_path, string* err);
	void Close();

	bool IsValid() const { return m_bValid; }

	const NtfsVolumeData& GetVolumeData() const { return m_Vol; }

	uint32_t RecordSize() const { return m_ulRecordSize; }
	uint64_t RecordCount() const;

	size_t RunCount() const { return m_vecRuns.size(); }

	bool MftDataResident() const { return m_bMftDataResident; }

	const vector<DataRun>& Runs() const { return m_vecRuns; }

	VolumeHandle& GetHandle() { return m_Volume; }

	bool ReadRecord(uint64_t frn, vector<uint8_t>* buf, string* err);

	bool ReadRecordParsed(uint64_t frn, ParsedRecord* out, string* err);

	bool ReadRecordViaIoctl(uint64_t frn, vector<uint8_t>* buf, string* err);

	bool CollectNames(uint64_t frn, ParsedRecord* rec, string* err);

	bool Enumerate(const std::function<bool(uint64_t frn, const ParsedRecord&)>& cb,
				   const std::atomic<bool>* cancel, uint64_t* scanned, uint64_t* skipped,
				   string* err);

	private:
	bool LoadMftDataRuns(string* err);

	VolumeHandle m_Volume;
	NtfsVolumeData m_Vol{};
	uint32_t m_ulRecordSize = 1024;
	uint32_t m_ulSectorSize = 512;
	vector<DataRun> m_vecRuns;
	vector<uint8_t> m_vecRecordBuf;
	uint64_t m_ullSparseRecords = 0;
	bool m_bMftDataResident = false;
	vector<uint8_t> m_vecResidentMft;
	bool m_bValid = false;
};

class UsnJournalReader {

	public:
	explicit UsnJournalReader(VolumeHandle* handle) : m_pVolumeHandle(handle) {}

	bool Query(UsnJournalData* out, string* err, bool* no_journal);

	bool Create(uint64_t maximum_size, uint64_t allocation_delta, string* err);

	bool Delete(uint64_t journal_id, string* err);

	bool EnumerateAll(uint64_t start_frn, int64_t low_usn, int64_t high_usn,
					  const std::function<bool(const UsnRecordView&)>& cb,
					  const std::atomic<bool>* cancel, UsnParseStats* stats, uint64_t* next_frn,
					  string* err);

	bool ReadDelta(int64_t start_usn, uint64_t journal_id,
				   const std::function<bool(const UsnRecordView&)>& cb,
				   const std::atomic<bool>* cancel, UsnParseStats* stats, int64_t* next_usn,
				   string* err, DWORD dwWaitMs = 1000);

	private:
	VolumeHandle* m_pVolumeHandle = nullptr;
	size_t m_nBufferBytes = 1u << 20;
};

}

#endif INDEX_NTFS_H09187ECE087504318E15451043008A49
