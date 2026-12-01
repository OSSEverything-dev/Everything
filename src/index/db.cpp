#include "ev/index.h"
#include "ev/db_format_write.h"
#include "ev/index_ntfs.h"
#include "ev/cmdline.h"
#include "ev/config.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace ev::index::db {
namespace {

#pragma pack(push, 1)
struct Header {
	char m_Magic[4];
	uint16_t m_ulVersion;
	uint16_t m_ulHeaderSize;
	uint32_t m_ulFlags;
	uint32_t m_ulEntryCount;
	uint32_t m_ulVolumeCount;
	uint32_t m_ulHeaderCrc;
	uint32_t m_ulPayloadCrc;
	uint32_t m_ulReserved;
	uint64_t m_ullBuildFiletime;
	uint64_t m_ullPayloadBytes;
	uint64_t m_ullReserved2[6];
};

struct VolumeRec {
	uint32_t m_ulVolumeId;
	uint32_t m_ulSerial;
	uint32_t m_ulBytesPerCluster;
	uint32_t m_ulBytesPerRecord;
	uint64_t m_ullJournalId;
	int64_t m_ullNextUsn;
	uint64_t m_ullTotalBytes;
	uint32_t m_ulRecordBytes;
	uint16_t m_ulMountLen;
	uint16_t m_ulRootLen;
	uint16_t m_ulNtfs;
	uint16_t m_ulReserved;
	uint64_t m_ullReserved2;
};

struct EntryRec {
	uint64_t m_ullFrn;
	uint64_t m_ullParentFrn;
	uint32_t m_ulVolumeId;
	uint32_t m_ulFlags;
	uint64_t m_ullSize;
	uint64_t m_ullDateModified;
	uint64_t m_ullDateCreated;
	uint32_t m_ulAttributes;
	uint16_t m_ulNameLen;
	uint16_t m_ulReserved;
	uint64_t m_ullAlias;
};
#pragma pack(pop)

static_assert(sizeof(Header) == 96, "EVDB header must be 96 bytes");
static_assert(offsetof(Header, m_ulHeaderCrc) == 0x14, "EVDB header layout");
static_assert(offsetof(Header, m_ullPayloadBytes) == 0x28, "EVDB header layout");
static_assert(sizeof(VolumeRec) == 0x3C, "EVDB volume record header");
static_assert(sizeof(EntryRec) == 0x40, "EVDB entry record header");

const uint32_t* Table()
{
	static uint32_t table[256];
	static bool init = false;
	if (!init) {
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i;
			for (int k = 0; k < 8; ++k) {
				c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
			}
			table[i] = c;
		}
		init = true;
	}
	return table;
}

struct FileOut {
	HANDLE m_hH = INVALID_HANDLE_VALUE;
	uint64_t m_ullPos = 0;

	~FileOut() { Close(); }

	void Close()
	{
		if (m_hH != INVALID_HANDLE_VALUE) {
			::CloseHandle(m_hH);
			m_hH = INVALID_HANDLE_VALUE;
		}
	}

	bool Open(const wstring& path, string* err)
	{
		m_hH = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
							 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if (m_hH == INVALID_HANDLE_VALUE) {
			if (err) {
				*err = "CreateFileW(" + WideToUtf8(path) +
					   ", CREATE_ALWAYS): " + WideToUtf8(FormatWin32Error(::GetLastError()));
			}
			return false;
		}
		return true;
	}

	bool Write(const void* data, size_t len, string* err)
	{
		const uint8_t* p = static_cast<const uint8_t*>(data);
		size_t left = len;
		while (left) {
			DWORD dwChunk = static_cast<DWORD>(std::min<size_t>(left, 1u << 20));
			DWORD dwWritten = 0;
			if (!::WriteFile(m_hH, p, dwChunk, &dwWritten, nullptr) || dwWritten != dwChunk) {
				if (err) {
					*err = "WriteFile: " + WideToUtf8(FormatWin32Error(::GetLastError()));
				}
				return false;
			}
			p += dwWritten;
			left -= dwWritten;
			m_ullPos += dwWritten;
		}
		return true;
	}
};

struct MappedFile {
	HANDLE m_hH = INVALID_HANDLE_VALUE;
	HANDLE m_hMapping = nullptr;
	const uint8_t* m_pData = nullptr;
	uint64_t m_ullSize = 0;
	vector<uint8_t> m_vecFallback;

	~MappedFile() { Close(); }

	void Close()
	{
		if (m_pData && m_hMapping) {
			::UnmapViewOfFile(m_pData);
		}
		m_pData = nullptr;
		if (m_hMapping) {
			::CloseHandle(m_hMapping);
			m_hMapping = nullptr;
		}
		if (m_hH != INVALID_HANDLE_VALUE) {
			::CloseHandle(m_hH);
			m_hH = INVALID_HANDLE_VALUE;
		}
	}

	bool Open(const wstring& path, string* err)
	{
		m_hH = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
							 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if (m_hH == INVALID_HANDLE_VALUE) {
			if (err) {
				*err = "CreateFileW(" + WideToUtf8(path) +
					   "): " + WideToUtf8(FormatWin32Error(::GetLastError()));
			}
			return false;
		}
		LARGE_INTEGER sz;
		if (!::GetFileSizeEx(m_hH, &sz) || sz.QuadPart <= 0) {
			if (err) {
				*err = "GetFileSizeEx: empty or failed (" +
					   WideToUtf8(FormatWin32Error(::GetLastError())) + ")";
			}
			return false;
		}
		m_ullSize = static_cast<uint64_t>(sz.QuadPart);

		if (m_ullSize < (1ull << 30)) {
			m_hMapping = ::CreateFileMappingW(m_hH, nullptr, PAGE_READONLY, 0, 0, nullptr);
			if (m_hMapping) {
				m_pData = static_cast<const uint8_t*>(
					::MapViewOfFile(m_hMapping, FILE_MAP_READ, 0, 0, 0));
			}
		}
		if (!m_pData) {

			m_vecFallback.resize(static_cast<size_t>(m_ullSize));
			size_t got = 0;
			while (got < m_vecFallback.size()) {
				DWORD dwChunk =
					static_cast<DWORD>(std::min<size_t>(m_vecFallback.size() - got, 1u << 20));
				DWORD dwRead = 0;
				if (!::ReadFile(m_hH, m_vecFallback.data() + got, dwChunk, &dwRead, nullptr)
					|| dwRead != dwChunk)
				{
					if (err) {
						*err = "ReadFile: " + WideToUtf8(FormatWin32Error(::GetLastError()));
					}
					return false;
				}
				got += dwRead;
			}
			m_pData = m_vecFallback.data();
		}
		return true;
	}
};

using SHChangeNotifyFn = void(WINAPI*)(LONG, UINT, LPCVOID, LPCVOID);
static SHChangeNotifyFn LoadSHChangeNotify()
{
	HMODULE shell = ::LoadLibraryW(L"shell32.dll");
	if (!shell) {
		return nullptr;
	}
	return reinterpret_cast<SHChangeNotifyFn>(::GetProcAddress(shell, "SHChangeNotify"));
}
static SHChangeNotifyFn ResolveSHChangeNotify()
{
	static SHChangeNotifyFn fn = LoadSHChangeNotify();
	return fn;
}

bool ReplaceFileAtomic(const wstring& tmp, const wstring& final_path, string* err, bool is_dir)
{
	auto notify = [&](bool ok) {
		if (!ok) {
			return;
		}
		if (SHChangeNotifyFn fn = ResolveSHChangeNotify()) {
			fn(is_dir ? 0x20000 : 1, 0x0005, tmp.c_str(), final_path.c_str());
		}
	};
	auto set_err = [&](const char* api, DWORD dwE) {
		if (!err) {
			return;
		}
		char buf[64];
		std::snprintf(
			buf, sizeof(buf), "%s(): GetLastError(): %lu: Failed to move file from %s to %s\n", api,
			static_cast<unsigned long>(dwE), WideToUtf8(tmp).c_str(), WideToUtf8(final_path).c_str());
		*err = buf;
	};

	const DWORD dwFlags = MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING;
	if (::MoveFileExW(tmp.c_str(), final_path.c_str(), dwFlags)) {
		notify(true);
		return true;
	}
	const DWORD dwFirst = ::GetLastError();
	if (dwFirst != ERROR_CALL_NOT_IMPLEMENTED) {
		set_err("MoveFileExW", dwFirst);
		return false;
	}

	::SetLastError(ERROR_SUCCESS);
	if (is_dir) {
		::RemoveDirectoryW(final_path.c_str());
	} else {
		::DeleteFileW(final_path.c_str());
	}
	if (::MoveFileW(tmp.c_str(), final_path.c_str())) {
		notify(true);
		return true;
	}
	set_err("MoveFileW", ::GetLastError());
	return false;
}

}

uint32_t Crc32(const void* data, size_t len, uint32_t seed)
{

	uint32_t crc = seed ^ 0xFFFFFFFFu;
	const uint8_t* crc_p = static_cast<const uint8_t*>(data);
	const uint32_t* crc_t = Table();
	for (size_t ci = 0; ci < len; ++ci) {
		crc = crc_t[(crc ^ crc_p[ci]) & 0xFF] ^ (crc >> 8);
	}
	return crc ^ 0xFFFFFFFFu;
}

namespace {

bool TargetIsDbFormat(const wstring& path)
{
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ,
								FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	uint8_t header[4] = {};
	DWORD dwRead = 0;
	const bool ok = ::ReadFile(file, header, sizeof(header), &dwRead, nullptr) != FALSE && dwRead == 4;
	::CloseHandle(file);
	if (!ok) {
		return false;
	}
	uint32_t magic = 0;
	std::memcpy(&magic, header, sizeof(magic));
	if (magic == kEsdbMagic) {
		return true;
	}
	return header[0] == 'B' && header[1] == 'Z' && header[2] == 'h';
}

int ConfiguredDbCompressLevel()
{
	const core::CommandLine tagCmd = core::CommandLine::Parse(::GetCommandLineW());
	const core::ConfigLocation tagLoc = core::ResolveConfigLocation(
		tagCmd.Value(core::SwitchId::Config), tagCmd.Value(core::SwitchId::Instance),
		tagCmd.Has(core::SwitchId::NoDb), false);
	core::IniFile tagIni;
	bool bMissing = false;
	tagIni.LoadFromFile(tagLoc.ini_path, &bMissing);
	return tagIni.GetBool(L"Everything", L"db_compress", false) ? 9 : 0;
}

bool CompressDbFileInPlace(const wstring& path, int nCompressLevel, string* pErr)
{
	HANDLE hIn = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
							   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hIn == INVALID_HANDLE_VALUE) {
		if (pErr) {
			*pErr = "failed to open the database to compress";
		}
		return false;
	}
	LARGE_INTEGER liSize{};
	const bool bSizeOk = ::GetFileSizeEx(hIn, &liSize) != FALSE
		&& liSize.QuadPart > 0
		&& liSize.QuadPart <= (1ll << 31);
	if (!bSizeOk) {
		::CloseHandle(hIn);
		if (pErr) {
			*pErr = "invalid size for the database to compress";
		}
		return false;
	}
	std::vector<uint8_t> vecPlain(static_cast<size_t>(liSize.QuadPart));
	DWORD dwRead = 0;
	const bool bReadOk = ::ReadFile(hIn, vecPlain.data(), static_cast<DWORD>(vecPlain.size()),
									&dwRead, nullptr) != FALSE
		&& dwRead == vecPlain.size();
	::CloseHandle(hIn);
	if (!bReadOk) {
		if (pErr) {
			*pErr = "failed to read the uncompressed database";
		}
		return false;
	}
	std::vector<uint8_t> vecCompressed;
	string strBzErr;
	if (!Bz2Compress(vecPlain.data(), vecPlain.size(), &vecCompressed, nCompressLevel, &strBzErr)) {
		if (pErr) {
			*pErr = "bzip2 compression failed: " + strBzErr;
		}
		return false;
	}
	const wstring wstrTmp = path + L".tmp";
	HANDLE hOut = ::CreateFileW(wstrTmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hOut == INVALID_HANDLE_VALUE) {
		if (pErr) {
			*pErr = "failed to create the compressed temporary file";
		}
		return false;
	}
	DWORD dwWrote = 0;
	const bool bWriteOk =
		vecCompressed.empty()
		|| (::WriteFile(hOut, vecCompressed.data(), static_cast<DWORD>(vecCompressed.size()), &dwWrote,
					 nullptr) != FALSE
		&& dwWrote == vecCompressed.size());
	::CloseHandle(hOut);
	if (!bWriteOk || !::MoveFileExW(wstrTmp.c_str(), path.c_str(),
									MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
	{
		::DeleteFileW(wstrTmp.c_str());
		if (pErr) {
			*pErr = "failed to write the compressed temporary file / MoveFileExW failed";
		}
		return false;
	}
	return true;
}

}

bool Save(const Index& index, const wstring& path, const DbSaveInfo& info, string* err)
{
	const size_t entry_count = index.Count();
	const size_t volume_count = index.VolumeCount();
	if (entry_count == 0 && volume_count == 0) {
		if (err) {
			*err = "db save: empty index";
		}
		return false;
	}

	{

		db_format::WriteStats format_stats{};
		string format_err;
		bool format_ok = false;

		try {
			format_ok = db_format::SaveDbFormat(index, path, &format_stats, &format_err);
		} catch (const std::bad_alloc&) {
			format_err = "ESDb output ran out of address space (record count " +
						 std::to_string(index.Count()) + ", falling back to streaming EVDB)";
		} catch (const std::exception& ex) {
			format_err = string("ESDb write exception: ") + ex.what();
		} catch (...) {
			format_err = "unknown ESDb write exception (falling back to streaming EVDB)";
		}
		if (format_ok) {

			const int nCompressLevel = ConfiguredDbCompressLevel();
			if (nCompressLevel > 0) {
				string strBzErr;
				bool bCompressed = false;
				try {
					bCompressed = CompressDbFileInPlace(path, nCompressLevel, &strBzErr);
				} catch (const std::bad_alloc&) {
					strBzErr = "out of address space while writing the compressed database";
				} catch (const std::exception& ex) {
					strBzErr = string("compressed write exception: ") + ex.what();
				}
				if (!bCompressed && err) {
					*err = "db save: bzip2 compressed write failed (plain database kept): " + strBzErr;
				}
				if (bCompressed && err) {
					err->clear();
				}
			} else if (err) {
				err->clear();
			}
			return true;
		}
		if (err) {
			*err = "db save: ESDb write failed: " + format_err;
		}
		if (volume_count > 1) {
			return false;
		}
	}

	wstring target_path = path;
	if (TargetIsDbFormat(path)) {
		target_path = path + L".evdb";
		if (err) {
			*err = "db save: target is an ESDb database, writing to " + WideToUtf8(target_path) +
				   "; the original file is left unchanged";
		}
	}

	vector<Volume> volumes;
	volumes.reserve(volume_count);
	for (uint32_t i = 0; i < volume_count; ++i) {
		const Volume* v = index.GetVolume(i);
		if (v) {
			volumes.push_back(*v);
		}
	}
	for (const DbMeta& m : info.volumes) {
		if (m.volume_id < volumes.size() && m.journal_id) {
			volumes[m.volume_id].journal_id = m.journal_id;
		}
		if (m.volume_id < volumes.size() && m.next_usn > 0) {
			volumes[m.volume_id].next_usn = static_cast<uint64_t>(m.next_usn);
		}
	}

	vector<uint8_t> vol_payload;
	for (uint32_t i = 0; i < volumes.size(); ++i) {
		const Volume& v = volumes[i];
		const wstring mount = v.mount_path;
		const wstring root = v.root_path;
		VolumeRec rec{};
		rec.m_ulVolumeId = i;
		rec.m_ulSerial = v.serial;
		rec.m_ulBytesPerCluster = v.bytes_per_cluster;
		rec.m_ulBytesPerRecord = v.bytes_per_record;
		rec.m_ullJournalId = v.journal_id;
		rec.m_ullNextUsn = static_cast<int64_t>(v.next_usn);
		rec.m_ullTotalBytes = v.total_bytes;
		rec.m_ulMountLen = static_cast<uint16_t>(std::min<size_t>(mount.size(), 0xFFFF));
		rec.m_ulRootLen = static_cast<uint16_t>(std::min<size_t>(root.size(), 0xFFFF));
		rec.m_ulNtfs = v.ntfs ? 1 : 0;

		rec.m_ullReserved2 = v.root_filetime;
		rec.m_ulRecordBytes =
			static_cast<uint32_t>(sizeof(VolumeRec) + (rec.m_ulMountLen + rec.m_ulRootLen) * 2);
		const size_t off = vol_payload.size();
		vol_payload.resize(off + rec.m_ulRecordBytes);
		std::memcpy(vol_payload.data() + off, &rec, sizeof(rec));
		std::memcpy(vol_payload.data() + off + sizeof(rec), mount.data(), rec.m_ulMountLen * 2);
		std::memcpy(vol_payload.data() + off + sizeof(rec) + rec.m_ulMountLen * 2, root.data(),
					rec.m_ulRootLen * 2);
	}

	const wstring tmp = target_path + L".tmp";
	FileOut out;
	if (!out.Open(tmp, err)) {
		return false;
	}

	Header header{};
	std::memcpy(header.m_Magic, kMagic, 4);
	header.m_ulVersion = kVersion;
	header.m_ulHeaderSize = kHeaderSize;
	header.m_ulEntryCount = static_cast<uint32_t>(entry_count);
	header.m_ulVolumeCount = static_cast<uint32_t>(volumes.size());
	if (!info.build_filetime) {
		FILETIME now{};
		::GetSystemTimeAsFileTime(&now);
		ULARGE_INTEGER u{};
		u.LowPart = now.dwLowDateTime;
		u.HighPart = now.dwHighDateTime;
		header.m_ullBuildFiletime = u.QuadPart;
	} else {
		header.m_ullBuildFiletime = info.build_filetime;
	}
	header.m_ullPayloadBytes = 0;
	if (!out.Write(&header, sizeof(header), err)) {
		return false;
	}

	uint32_t crc = 0xFFFFFFFFu;
	if (!vol_payload.empty()) {
		if (!out.Write(vol_payload.data(), vol_payload.size(), err)) {
			return false;
		}
		{
			const uint8_t* vp = vol_payload.data();
			const uint32_t* vt = Table();
			for (size_t vi = 0; vi < vol_payload.size(); ++vi) {
				crc = vt[(crc ^ vp[vi]) & 0xFF] ^ (crc >> 8);
			}
		}
	}

	const size_t kChunk = 1u << 20;
	vector<uint8_t> buffer;
	buffer.reserve(kChunk + 4096);
	uint64_t payload_bytes = vol_payload.size();
	bool write_failed = false;
	string write_err;

	auto flush = [&]() -> bool {
		if (buffer.empty()) {
			return true;
		}
		if (!out.Write(buffer.data(), buffer.size(), &write_err)) {
			return false;
		}
		{
			const uint8_t* bp = buffer.data();
			const uint32_t* bt = Table();
			for (size_t bi = 0; bi < buffer.size(); ++bi) {
				crc = bt[(crc ^ bp[bi]) & 0xFF] ^ (crc >> 8);
			}
		}
		payload_bytes += buffer.size();
		buffer.clear();
		return true;
	};

	index.ForEach([&](const FileEntry& e) -> bool {
		const size_t name_bytes = static_cast<size_t>(e.name_len) * 2;
		EntryRec rec{};
		rec.m_ullFrn = e.frn;
		rec.m_ullParentFrn = e.parent_frn;
		rec.m_ulVolumeId = e.volume_id;
		rec.m_ulFlags = e.flags;
		rec.m_ullSize = e.size;
		rec.m_ullDateModified = e.date_modified;
		rec.m_ullDateCreated = e.date_created;
		rec.m_ulAttributes = e.attributes;
		rec.m_ulNameLen = static_cast<uint16_t>(std::min<uint32_t>(e.name_len, 0xFFFF));
		rec.m_ullAlias = e.alias;
		if (buffer.size() + sizeof(rec) + name_bytes > kChunk) {
			if (!flush()) {
				write_failed = true;
				return false;
			}
		}
		const size_t off = buffer.size();
		buffer.resize(off + sizeof(rec) + name_bytes);
		std::memcpy(buffer.data() + off, &rec, sizeof(rec));
		if (name_bytes) {
			std::memcpy(buffer.data() + off + sizeof(rec), e.name, name_bytes);
		}
		return true;
	});
	if (write_failed) {
		if (err) {
			*err = write_err;
		}
		return false;
	}
	if (!flush()) {
		if (err) {
			*err = write_err;
		}
		return false;
	}

	header.m_ullPayloadBytes = payload_bytes;
	header.m_ulPayloadCrc = crc ^ 0xFFFFFFFFu;
	header.m_ulHeaderCrc = Crc32(&header, sizeof(header), 0);

	{
		LARGE_INTEGER seek_v;
		seek_v.QuadPart = 0;
		if (!::SetFilePointerEx(out.m_hH, seek_v, nullptr, FILE_BEGIN)) {
			if (err) {
				*err = "SetFilePointerEx: " + WideToUtf8(FormatWin32Error(::GetLastError()));
			}
			return false;
		}
		out.m_ullPos = 0;
	}
	if (!out.Write(&header, sizeof(header), err)) {
		return false;
	}
	out.Close();

	if (!ReplaceFileAtomic(tmp, target_path, err, false)) {
		return false;
	}
	return true;
}

const char* const kCorruptText =
	"Everything database is corrupt.\nPlease restart Everything to rebuild the database.";

const char* const kNoDbFileText = "no db file";

namespace {

constexpr size_t kNoPayloadOff = static_cast<size_t>(-1);

constexpr uint32_t kMaxRecords = 200u * 1000u * 1000u;
constexpr uint32_t kMaxNameBytes = 65535;

struct RecordLayout {
	size_t m_nFileExtra = 0;
	size_t m_nFoldExtra = 0;
	size_t m_nFileSizeOff = kNoPayloadOff;
	size_t m_nFileModifiedOff = kNoPayloadOff;
	size_t m_nFileCreatedOff = kNoPayloadOff;
	size_t m_nFileAttrsOff = kNoPayloadOff;
	size_t m_nFoldModifiedOff = kNoPayloadOff;
};

RecordLayout ComputeRecordLayout(uint32_t flags)
{
	RecordLayout layout;
	size_t f = 0;
	size_t d = 0;
	if (flags & 0x0001u) {
		layout.m_nFileSizeOff = f;
		f += 8;
	}
	if (flags & 0x0020u) {
		d += 8;
	}
	if (flags & 0x0002u) {
		f += 8;
		d += 8;
	}
	if (flags & 0x0004u) {
		layout.m_nFileModifiedOff = f;
		f += 8;
		layout.m_nFoldModifiedOff = d;
		d += 8;
	}
	if (flags & 0x0008u) {
		layout.m_nFileCreatedOff = f;
		f += 8;
		d += 8;
	}
	if (flags & 0x0010u) {
		layout.m_nFileAttrsOff = f;
		f += 4;
		d += 4;
	}
	layout.m_nFileExtra = f;
	layout.m_nFoldExtra = d;
	return layout;
}

uint64_t PayloadU64(const uint8_t* payload, size_t payload_len, size_t off)
{
	if (!payload || off == kNoPayloadOff || off + 8 > payload_len) {
		return 0;
	}
	uint64_t v = 0;
	std::memcpy(&v, payload + off, 8);
	return v;
}

uint32_t PayloadU32(const uint8_t* payload, size_t payload_len, size_t off)
{
	if (!payload || off == kNoPayloadOff || off + 4 > payload_len) {
		return 0;
	}
	uint32_t v = 0;
	std::memcpy(&v, payload + off, 4);
	return v;
}

void SetCorrupt(string* err, const char* detail)
{
	if (!err) {
		return;
	}
	*err = kCorruptText;
	if (detail && *detail) {
		*err += "\n";
		*err += detail;
	}
}

struct EsdbCursor {
	const uint8_t* m_pData = nullptr;
	uint64_t m_ullSize = 0;
	uint64_t m_ullPos = 0;
	bool m_bOk = true;

	bool Need(uint64_t n)
	{
		if (!m_bOk) {
			return false;
		}
		if (m_ullPos > m_ullSize || n > m_ullSize - m_ullPos) {
			m_bOk = false;
			return false;
		}
		return true;
	}
	uint8_t U8()
	{
		if (!Need(1)) {
			return 0;
		}
		return m_pData[m_ullPos++];
	}
	uint32_t U32()
	{
		if (!Need(4)) {
			return 0;
		}
		uint32_t v = 0;
		std::memcpy(&v, m_pData + m_ullPos, 4);
		m_ullPos += 4;
		return v;
	}
	uint64_t U64()
	{
		if (!Need(8)) {
			return 0;
		}
		uint64_t v = 0;
		std::memcpy(&v, m_pData + m_ullPos, 8);
		m_ullPos += 8;
		return v;
	}

	uint32_t VLen()
	{
		const uint8_t v = U8();
		if (!m_bOk) {
			return 0;
		}
		return v == 0xFF ? U32() : v;
	}
	bool Raw(uint64_t n, const uint8_t** out)
	{
		if (!Need(n)) {
			return false;
		}
		*out = m_pData + m_ullPos;
		m_ullPos += n;
		return true;
	}
	bool Skip(uint64_t n)
	{
		if (!Need(n)) {
			return false;
		}
		m_ullPos += n;
		return true;
	}
	bool VStr(const uint8_t** out, uint32_t* len)
	{
		const uint32_t n = VLen();
		if (!m_bOk) {
			return false;
		}
		if (!Raw(n, out)) {
			return false;
		}
		*len = n;
		return true;
	}
};

struct IndexRecord {
	uint32_t m_ulType = 0;
	uint8_t m_ucFlags = 0;
	std::string m_strPath;
	std::string m_strLabel;
	std::string m_strReserved1;
	std::string m_strReserved2;
	uint64_t m_ullQ1 = 0;
	uint64_t m_ullQ2 = 0;
};

struct DbHeader {
	uint32_t m_ulVersion = 0;
	uint32_t m_ulStructureFlags = 0;
	uint32_t m_ulFolderCount = 0;
	uint32_t m_ulFileCount = 0;
	uint32_t m_ulIndexCount = 0;
	uint32_t m_ulVolumeCount = 0;
	std::string m_strVolumePath;
	std::string m_strVolumeLabel;
	uint64_t m_ullVolumeQ1 = 0;
	uint64_t m_ullVolumeQ2 = 0;
	uint64_t m_ullHeaderEnd = 0;

	uint32_t m_ulVolumeType = 0;

	std::vector<IndexRecord> m_vecIndices;
};

bool ParseDbHeader(EsdbCursor& c, DbHeader* h, string* err)
{
	const uint32_t magic = c.U32();
	h->m_ulVersion = c.U32();
	h->m_ulStructureFlags = c.U32();
	h->m_ulFolderCount = c.U32();
	h->m_ulFileCount = c.U32();
	if (!c.m_bOk) {
		SetCorrupt(err, "ESDb: truncated header");
		return false;
	}
	if (magic != kEsdbMagic) {
		SetCorrupt(err, "ESDb: magic is not 'ESDb'");
		return false;
	}
	if (h->m_ulVersion != kEsdbVersion) {
		SetCorrupt(err, "ESDb: version is not 0x01070014 (a rebuild is required)");
		return false;
	}
	if (h->m_ulFolderCount > kMaxRecords || h->m_ulFileCount > kMaxRecords) {
		SetCorrupt(err, "ESDb: folder/file count exceeds the defensive limit");
		return false;
	}

	h->m_ulIndexCount = c.VLen();
	if (!c.m_bOk || h->m_ulIndexCount == 0 || h->m_ulIndexCount > 4096) {
		SetCorrupt(err, "ESDb: invalid index/volume table count");
		return false;
	}
	for (uint32_t i = 0; i < h->m_ulIndexCount; ++i) {
		const uint32_t type = c.VLen();
		const uint8_t index_flags = c.U8();
		IndexRecord index_rec;
		index_rec.m_ulType = type;
		index_rec.m_ucFlags = index_flags;
		if (!c.m_bOk) {
			SetCorrupt(err, "ESDb: truncated volume table");
			return false;
		}
		if (type == 0 || type == 3) {
			std::string parts[2];
			for (int k = 0; k < 4; ++k) {
				const uint8_t* sp = nullptr;
				uint32_t sn = 0;
				if (!c.VStr(&sp, &sn)) {
					SetCorrupt(err, "ESDb: truncated volume table string");
					return false;
				}
				if (k < 2) {
					parts[k].assign(reinterpret_cast<const char*>(sp), sn);
				}
			}
			const uint64_t q1 = c.U64();
			const uint64_t q2 = c.U64();
			if (!c.m_bOk) {
				SetCorrupt(err, "ESDb: truncated volume table value");
				return false;
			}
			index_rec.m_strPath = parts[0];
			index_rec.m_strLabel = parts[1];
			index_rec.m_ullQ1 = q1;
			index_rec.m_ullQ2 = q2;
			if (h->m_ulVolumeCount == 0) {
				h->m_strVolumePath = std::move(parts[0]);
				h->m_strVolumeLabel = std::move(parts[1]);
				h->m_ullVolumeQ1 = q1;
				h->m_ullVolumeQ2 = q2;
				h->m_ulVolumeType = (type == 3) ? 3u : 0u;
			}
			++h->m_ulVolumeCount;
		} else if (type == 1 || type == 2) {
			const uint8_t* sp = nullptr;
			uint32_t sn = 0;
			if (!c.VStr(&sp, &sn) || !c.m_bOk) {
				SetCorrupt(err, "ESDb: truncated index path");
				return false;
			}
			index_rec.m_strPath.assign(reinterpret_cast<const char*>(sp), sn);
			index_rec.m_ullQ1 = c.U64();
			if (!c.m_bOk) {
				SetCorrupt(err, "ESDb: truncated index value");
				return false;
			}
		} else {
			SetCorrupt(err, "ESDb: unknown index type (unsupported format)");
			return false;
		}
		h->m_vecIndices.push_back(std::move(index_rec));
	}
	c.U8();

	for (int list = 0; list < 3; ++list) {
		const uint32_t n = c.VLen();
		if (!c.m_bOk || n > (1u << 20)) {
			SetCorrupt(err, "ESDb: invalid header count list");
			return false;
		}
		for (uint32_t k = 0; k < n; ++k) {
			const uint8_t* sp = nullptr;
			uint32_t sn = 0;
			c.U8();
			if (!c.VStr(&sp, &sn) || !c.m_bOk) {
				SetCorrupt(err, "ESDb: truncated header count list");
				return false;
			}
		}
	}
	if (!c.m_bOk) {
		SetCorrupt(err, "ESDb: truncated header");
		return false;
	}
	h->m_ullHeaderEnd = c.m_ullPos;
	return true;
}

bool DecodeName(EsdbCursor& c, std::string* prev, std::string* name, string* err, const char* kind)
{
	const uint32_t suffix_len = c.VLen();
	if (!c.m_bOk) {
		SetCorrupt(err, kind);
		return false;
	}
	if (suffix_len > kMaxNameBytes) {
		SetCorrupt(err, "ESDb: name suffix length exceeds the limit");
		return false;
	}
	if (suffix_len) {
		const uint32_t trim = c.VLen();
		if (!c.m_bOk || trim > prev->size()) {
			SetCorrupt(err, "ESDb: invalid name trim (larger than the previous name length)");
			return false;
		}
		const uint8_t* suf = nullptr;
		if (!c.Raw(suffix_len, &suf)) {
			SetCorrupt(err, kind);
			return false;
		}
		name->assign(prev->data(), prev->size() - trim);
		name->append(reinterpret_cast<const char*>(suf), suffix_len);
	} else {
		*name = *prev;
	}
	prev->swap(*name);
	return true;
}

template <typename Fn>
bool ForEachFolderRecord(EsdbCursor& c, uint32_t count, const RecordLayout& layout, Fn&& fn,
						 string* err)
{
	std::string prev;
	std::string name;
	for (uint32_t i = 0; i < count; ++i) {
		if (!DecodeName(c, &prev, &name, err, "ESDb: truncated folder name pool")) {
			return false;
		}
		const uint8_t* payload = nullptr;
		if (!c.Raw(layout.m_nFoldExtra, &payload)) {
			SetCorrupt(err, "ESDb: truncated folder record payload");
			return false;
		}
		const uint64_t frn = c.U64();
		if (!c.m_bOk) {
			SetCorrupt(err, "ESDb: truncated folder record FRN");
			return false;
		}
		if (!fn(i, prev, payload, layout.m_nFoldExtra, frn)) {
			return false;
		}
	}
	return true;
}

template <typename Fn>
bool ForEachFileRecord(EsdbCursor& c, uint32_t count, const RecordLayout& layout, Fn&& fn,
					   string* err)
{
	std::string prev;
	std::string name;
	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t parent = c.U32();
		if (!c.m_bOk) {
			SetCorrupt(err, "ESDb: truncated file record parent index");
			return false;
		}
		if (!DecodeName(c, &prev, &name, err, "ESDb: truncated file name pool")) {
			return false;
		}
		const uint8_t* payload = nullptr;
		if (!c.Raw(layout.m_nFileExtra, &payload)) {
			SetCorrupt(err, "ESDb: truncated file record payload");
			return false;
		}
		if (!fn(i, parent, prev, payload, layout.m_nFileExtra)) {
			return false;
		}
	}
	return true;
}

uint32_t Popcount(uint32_t v)
{
	uint32_t n = 0;
	while (v) {
		n += v & 1u;
		v >>= 1;
	}
	return n;
}

bool ValidateDbTail(EsdbCursor& c, const DbHeader& h, string* err)
{
	const uint32_t count1 = c.U32();
	if (!c.m_bOk || !c.Skip(4ull * count1)) {
		SetCorrupt(err, "ESDb: truncated first trailer count array");
		return false;
	}
	const uint32_t count2 = c.U32();
	if (!c.m_bOk || !c.Skip(4ull * count2)) {
		SetCorrupt(err, "ESDb: truncated second trailer count array");
		return false;
	}
	const uint32_t flags = h.m_ulStructureFlags;
	uint32_t n_fold = 0;
	n_fold += (flags & 0x2000u) ? 1u : 0u;
	n_fold += (flags & 0x0400u) ? 1u : 0u;
	n_fold += (flags & 0x0200u) ? 1u : 0u;
	n_fold += (flags & 0x0800u) ? 1u : 0u;
	n_fold += (flags & 0x1000u) ? 1u : 0u;
	n_fold += (flags & 0x4000u) ? 1u : 0u;
	n_fold += ((flags & 0x20u) && (flags & 0x100u)) ? 1u : 0u;
	const uint32_t n_file = Popcount(flags & 0x7F00u);
	if (!c.Skip(4ull * n_fold * h.m_ulFolderCount)) {
		SetCorrupt(err, "ESDb: truncated folder sort array in the trailer");
		return false;
	}
	if (!c.Skip(4ull * n_file * h.m_ulFileCount)) {
		SetCorrupt(err, "ESDb: truncated file sort array in the trailer");
		return false;
	}
	if (c.m_ullPos != c.m_ullSize) {
		char detail[160];
		std::snprintf(detail, sizeof(detail),
					  "ESDb: trailer model end offset 0x%llX != file size 0x%llX (database should be delta=0)",
					  static_cast<unsigned long long>(c.m_ullPos),
					  static_cast<unsigned long long>(c.m_ullSize));
		SetCorrupt(err, detail);
		return false;
	}
	return true;
}

void CopyToWideArray(wchar_t* dst, size_t capacity, const std::wstring& src)
{
	if (!dst || capacity == 0) {
		return;
	}
	size_t n = std::min(src.size(), capacity - 1);
	if (n) {
		std::memcpy(dst, src.data(), n * sizeof(wchar_t));
	}
	dst[n] = L'\0';
}

bool LoadDbFormatImpl(Index* index, const uint8_t* pData, uint64_t nSize, DbSaveInfo* info,
					  string* err)
{
	EsdbCursor c;
	c.m_pData = pData;
	c.m_ullSize = nSize;
	DbHeader h;
	if (!ParseDbHeader(c, &h, err)) {
		return false;
	}
	if (h.m_ulIndexCount == 0 || h.m_vecIndices.size() != h.m_ulIndexCount) {
		SetCorrupt(err, "ESDb: index table parse mismatch");
		return false;
	}

	if (h.m_ulVolumeCount != h.m_ulIndexCount) {
		SetCorrupt(err, "ESDb: databases with folder indexes (type 1/2) are not supported yet (only type 0/3 local volume indexes)");
		return false;
	}
	const RecordLayout layout = ComputeRecordLayout(h.m_ulStructureFlags);

	std::vector<uint32_t> parents(h.m_ulFolderCount);
	if (h.m_ulFolderCount) {
		if (!c.Need(4ull * h.m_ulFolderCount)) {
			SetCorrupt(err, "ESDb: truncated folder parent index table");
			return false;
		}
		std::memcpy(parents.data(), c.m_pData + c.m_ullPos,
					static_cast<size_t>(4ull * h.m_ulFolderCount));
		c.m_ullPos += 4ull * h.m_ulFolderCount;
	}
	const uint64_t folder_pool_off = c.m_ullPos;

	struct FolderMeta {
		uint64_t m_ullFrn = 0;
		uint64_t m_ullDateModified = 0;
	};
	std::vector<FolderMeta> folders(h.m_ulFolderCount);
	if (!ForEachFolderRecord(
			c, h.m_ulFolderCount, layout,
			[&](uint32_t idx, const std::string&, const uint8_t* payload, size_t payload_len,
				uint64_t frn) {
				folders[idx].m_ullFrn = frn;
				folders[idx].m_ullDateModified =
					PayloadU64(payload, payload_len, layout.m_nFoldModifiedOff);
				return true;
			},
			err))
	{
		return false;
	}
	const uint64_t file_pool_off = c.m_ullPos;

	if (!ForEachFileRecord(
			c, h.m_ulFileCount, layout,
			[](uint32_t, uint32_t, const std::string&, const uint8_t*, size_t) { return true; },
			err))
	{
		return false;
	}
	const uint64_t pool_end = c.m_ullPos;

	if (!ValidateDbTail(c, h, err)) {
		return false;
	}

	std::vector<int32_t> folder_index_of(h.m_ulFolderCount, -1);
	std::vector<uint8_t> root_slot_used(h.m_ulIndexCount, 0);
	for (uint32_t i = 0; i < h.m_ulFolderCount; ++i) {
		const uint32_t p = parents[i];
		if (p >= h.m_ulFolderCount) {
			const uint32_t index_id = p - h.m_ulFolderCount;
			if (index_id >= h.m_ulIndexCount) {
				SetCorrupt(err, "ESDb: root folder parent index code exceeds index_count");
				return false;
			}
			if (root_slot_used[index_id]) {
				SetCorrupt(err, "ESDb: multiple root folders point to the same index");
				return false;
			}
			root_slot_used[index_id] = 1;
			folder_index_of[i] = static_cast<int32_t>(index_id);
		} else if (p == i) {
			folder_index_of[i] = -2;
		}
	}
	if (h.m_ulFolderCount) {
		for (uint32_t i = 0; i < h.m_ulFolderCount; ++i) {
			if (folder_index_of[i] != -2) {
				continue;
			}
			int32_t slot = -1;
			for (uint32_t k = 0; k < h.m_ulIndexCount; ++k) {
				if (!root_slot_used[k]) {
					slot = static_cast<int32_t>(k);
					break;
				}
			}
			if (slot < 0) {
				SetCorrupt(err, "ESDb: root folder count exceeds the index count");
				return false;
			}
			root_slot_used[slot] = 1;
			folder_index_of[i] = slot;
		}
	}

	for (uint32_t i = 0; i < h.m_ulFolderCount; ++i) {
		if (folder_index_of[i] >= 0) {
			continue;
		}
		if (folder_index_of[i] == -2) {
			continue;
		}
		std::vector<uint32_t> chain;
		uint32_t cur = i;
		while (folder_index_of[cur] == -1 && chain.size() <= h.m_ulFolderCount) {
			chain.push_back(cur);
			const uint32_t p = parents[cur];
			if (p >= h.m_ulFolderCount || p == cur) {
				SetCorrupt(err, "ESDb: dangling folder parent chain");
				return false;
			}
			cur = p;
		}
		if (folder_index_of[cur] < 0 && folder_index_of[cur] != -2) {
			SetCorrupt(err, "ESDb: folder parent chain is cyclic or too deep");
			return false;
		}
		const int32_t inherited = folder_index_of[cur];
		for (uint32_t node : chain) {
			folder_index_of[node] = inherited;
		}
	}

	std::vector<uint64_t> root_index_frn(h.m_ulIndexCount, 0);
	std::vector<uint64_t> root_index_date(h.m_ulIndexCount, 0);
	for (uint32_t i = 0; i < h.m_ulFolderCount; ++i) {
		const bool is_root = (parents[i] >= h.m_ulFolderCount || parents[i] == i);
		if (!is_root) {
			continue;
		}
		if (folder_index_of[i] < 0) {
			continue;
		}
		const std::size_t slot = static_cast<std::size_t>(folder_index_of[i]);
		root_index_frn[slot] = folders[i].m_ullFrn;
		root_index_date[slot] = folders[i].m_ullDateModified;
	}

	std::vector<uint64_t> folder_frn(h.m_ulFolderCount);
	for (uint32_t i = 0; i < h.m_ulFolderCount; ++i) {
		const bool is_root = (parents[i] >= h.m_ulFolderCount || parents[i] == i);
		folder_frn[i] = is_root ? kEsdbRootFrn : folders[i].m_ullFrn;
	}

	index->Clear();
	std::vector<uint32_t> index_volume_id(h.m_ulIndexCount, 0);
	std::vector<Volume> loaded_volumes(h.m_ulIndexCount);
	for (uint32_t k = 0; k < h.m_ulIndexCount; ++k) {
		const IndexRecord& rec = h.m_vecIndices[k];
		Volume volume{};
		const std::wstring label = Utf8ToWide(rec.m_strLabel);
		const std::wstring volume_path = Utf8ToWide(rec.m_strPath);
		std::wstring root_path = label.empty() ? volume_path : label;
		if (!root_path.empty() && root_path.back() != L'\\') {
			root_path += L'\\';
		}

		std::wstring mount = volume_path;
		if (!mount.empty() && mount.back() != L'\\') {
			mount += L'\\';
		}
		if (mount.empty()) {
			mount = label;
		}
		CopyToWideArray(volume.mount_path, sizeof(volume.mount_path) / sizeof(volume.mount_path[0]),
						mount);
		CopyToWideArray(volume.root_path, sizeof(volume.root_path) / sizeof(volume.root_path[0]),
						root_path);
		volume.serial = 0;
		volume.journal_id = rec.m_ullQ1;
		volume.next_usn = rec.m_ullQ2;
		volume.first_usn = 0;
		volume.journal_enabled = rec.m_ullQ1 != 0;

		volume.ntfs = (rec.m_ulType != 3);
		volume.refs = (rec.m_ulType == 3);
		volume.mounted = true;
		volume.indexable = true;
		volume.kind = VolumeKind::kFixed;
		volume.drive_type = DRIVE_FIXED;

		volume.root_frn = root_index_frn[k];
		volume.root_filetime = root_index_date[k];
		index_volume_id[k] = index->AddVolume(volume);
		if (index_volume_id[k] != k) {
			SetCorrupt(err, "ESDb: AddVolume order does not match the index table");
			return false;
		}
		loaded_volumes[k] = volume;
	}

	index->BeginBulk();

	EsdbCursor folder_cursor;
	folder_cursor.m_pData = pData;
	folder_cursor.m_ullSize = nSize;
	folder_cursor.m_ullPos = folder_pool_off;
	bool folders_ok = ForEachFolderRecord(
		folder_cursor, h.m_ulFolderCount, layout,
		[&](uint32_t idx, const std::string& name, const uint8_t* payload, size_t payload_len,
			uint64_t) {
			if (parents[idx] >= h.m_ulFolderCount || parents[idx] == idx) {
				return true;
			}

			const std::wstring wide_name = Utf8ToWide(name);
			if (wide_name.empty()) {
				SetCorrupt(err, "ESDb: empty folder name");
				return false;
			}
			EntryUpdate e;
			e.frn = folder_frn[idx];
			e.parent_frn = folder_frn[parents[idx]];
			e.name = wstring_view(wide_name);

			e.attributes = 0xFFFFFFFFu;
			e.flags = kEntryDirectory;
			e.size = 0;
			e.date_modified = PayloadU64(payload, payload_len, layout.m_nFoldModifiedOff);
			e.date_created = 0;
			e.replace_size = true;
			e.replace_timestamps = true;
			const uint32_t folder_vid = index_volume_id[static_cast<size_t>(folder_index_of[idx])];
			if (!index->AddBulk(folder_vid, e)) {
				SetCorrupt(err, "ESDb: folder AddBulk failed (invalid FRN/name)");
				return false;
			}
			return true;
		},
		err);
	if (!folders_ok) {
		index->EndBulk();
		return false;
	}
	if (folder_cursor.m_ullPos != file_pool_off) {
		index->EndBulk();
		SetCorrupt(err, "ESDb: folder name pool second-pass position differs from the first pass");
		return false;
	}

	EsdbCursor file_cursor;
	file_cursor.m_pData = pData;
	file_cursor.m_ullSize = nSize;
	file_cursor.m_ullPos = file_pool_off;
	bool files_ok = ForEachFileRecord(
		file_cursor, h.m_ulFileCount, layout,
		[&](uint32_t idx, uint32_t parent, const std::string& name, const uint8_t* payload,
			size_t payload_len) {
			if (parent >= h.m_ulFolderCount) {
				SetCorrupt(err, "ESDb: file parent folder index out of range");
				return false;
			}

			const std::wstring wide_name = Utf8ToWide(name);
			if (wide_name.empty()) {
				SetCorrupt(err, "ESDb: empty file name");
				return false;
			}
			EntryUpdate e;
			e.frn = kEsdbFileFrnBase + idx;
			e.parent_frn = folder_frn[parent];
			e.name = wstring_view(wide_name);

			e.flags = 0;
			e.size = layout.m_nFileSizeOff == kNoPayloadOff
						 ? std::numeric_limits<uint64_t>::max()
						 : PayloadU64(payload, payload_len, layout.m_nFileSizeOff);
			e.date_modified = PayloadU64(payload, payload_len, layout.m_nFileModifiedOff);
			e.date_created = PayloadU64(payload, payload_len, layout.m_nFileCreatedOff);
			e.attributes = layout.m_nFileAttrsOff == kNoPayloadOff
							   ? 0xFFFFFFFFu
							   : PayloadU32(payload, payload_len, layout.m_nFileAttrsOff);
			e.replace_size = true;
			e.replace_timestamps = true;
			const uint32_t file_vid = index_volume_id[static_cast<size_t>(folder_index_of[parent])];
			if (!index->AddBulk(file_vid, e)) {
				SetCorrupt(err, "ESDb: file AddBulk failed (invalid FRN/name)");
				return false;
			}
			return true;
		},
		err);
	if (!files_ok) {
		index->EndBulk();
		return false;
	}
	if (file_cursor.m_ullPos != pool_end) {
		index->EndBulk();
		SetCorrupt(err, "ESDb: file pool second-pass position differs from the first pass");
		return false;
	}
	index->EndBulk();

	index->EnableParentNameLookup();

	const uint64_t expected =
		h.m_ulFolderCount ? (static_cast<uint64_t>(h.m_ulFolderCount) + h.m_ulFileCount) : 1ull;
	if (index->Count() != expected) {
		char detail[192];
		std::snprintf(
			detail, sizeof(detail), "ESDb: index entry count %llu != expected %llu (folder %u + file %u)",
			static_cast<unsigned long long>(index->Count()),
			static_cast<unsigned long long>(expected), h.m_ulFolderCount, h.m_ulFileCount);
		SetCorrupt(err, detail);
		return false;
	}
	if (info) {
		DbSaveInfo loaded;
		loaded.build_filetime = h.m_vecIndices.empty() ? 0 : h.m_vecIndices[0].m_ullQ1;
		for (uint32_t k = 0; k < h.m_ulIndexCount; ++k) {
			DbMeta meta;
			meta.volume_id = index_volume_id[k];
			meta.serial = loaded_volumes[k].serial;
			meta.journal_id = loaded_volumes[k].journal_id;
			meta.next_usn = static_cast<int64_t>(loaded_volumes[k].next_usn);
			meta.mount_path = loaded_volumes[k].mount_path;
			meta.root_path = loaded_volumes[k].root_path;
			loaded.volumes.push_back(std::move(meta));
		}
		*info = std::move(loaded);
	}
	return true;
}

}

bool ReadDbHeaderInfo(const wstring& path, DbHeaderInfo* out)
{
	if (!out) {
		return false;
	}
	HANDLE file = ::CreateFileW(
		path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	uint8_t header[20] = {};
	DWORD dwRead = 0;
	const bool ok =
		::ReadFile(file, header, sizeof(header), &dwRead, nullptr) != FALSE && dwRead == sizeof(header);
	::CloseHandle(file);
	if (!ok) {
		return false;
	}
	uint32_t magic = 0;
	std::memcpy(&magic, header + 0, 4);
	if (magic != kEsdbMagic) {
		return false;
	}
	std::memcpy(&out->version, header + 4, 4);
	std::memcpy(&out->structure_flags, header + 8, 4);
	std::memcpy(&out->folder_count, header + 12, 4);
	std::memcpy(&out->file_count, header + 16, 4);
	return true;
}

bool LoadDbFormat(Index* index, const wstring& path, DbSaveInfo* info, string* err)
{
	if (!index) {
		return false;
	}
	MappedFile file;
	string open_err;
	if (!file.Open(path, &open_err)) {
		if (err) {
			*err = kNoDbFileText;
		}
		return false;
	}

	if (file.m_ullSize >= 4 && std::memcmp(file.m_pData, "BZh", 3) == 0) {
		std::vector<uint8_t> inflated;
		string bz_err;
		if (!Bz2Decompress(file.m_pData, static_cast<size_t>(file.m_ullSize), &inflated, 0,
						   &bz_err))
		{
			const std::string strBzDetail = "ESDb: bzip2 decompression failed (" + bz_err + ")";
			SetCorrupt(err, strBzDetail.c_str());
			return false;
		}
		return LoadDbFormatImpl(index, inflated.data(), inflated.size(), info, err);
	}
	return LoadDbFormatImpl(index, file.m_pData, file.m_ullSize, info, err);
}

bool Load(Index* index, const wstring& path, DbSaveInfo* info, string* err)
{
	if (!index) {
		return false;
	}

	{
		DbHeaderInfo header{};
		bool bFormatOrCompressed = ReadDbHeaderInfo(path, &header);
		if (!bFormatOrCompressed) {

			HANDLE hProbe = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
										  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hProbe != INVALID_HANDLE_VALUE) {
				uint8_t aHead[4] = {0};
				DWORD dwRead = 0;
				if (::ReadFile(hProbe, aHead, sizeof(aHead), &dwRead, nullptr)
					&& dwRead >= 3
					&& std::memcmp(aHead, "BZh", 3) == 0)
				{
					bFormatOrCompressed = true;
				}
				::CloseHandle(hProbe);
			}
		}
		if (bFormatOrCompressed) {

			const uint64_t t_load = ::GetTickCount64();
			const bool ok = LoadDbFormat(index, path, info, err);
			if (::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES) {
				if (FILE* tf = std::fopen("C:\\evtmp\\evtrace.log", "a")) {
					std::fprintf(tf, "[db] LoadDbFormat ok=%d ms=%llu count=%zu tick=%llu\n",
								 ok ? 1 : 0,
								 static_cast<unsigned long long>(::GetTickCount64() - t_load),
								 static_cast<size_t>(index->Count()),
								 static_cast<unsigned long long>(::GetTickCount64()));
					std::fclose(tf);
				}
			}
			return ok;
		}
	}
	MappedFile file;
	string open_err;
	if (!file.Open(path, &open_err)) {
		if (err) {
			*err = kNoDbFileText;
		}
		return false;
	}

	if (file.m_ullSize < sizeof(Header)) {
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}

	Header header{};
	std::memcpy(&header, file.m_pData, sizeof(header));
	if (std::memcmp(header.m_Magic, kMagic, 4) != 0) {

		if (err) {
			*err = kCorruptText;
		}
		return false;
	}
	if (header.m_ulVersion != kVersion) {
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}
	if (header.m_ulHeaderSize != kHeaderSize) {
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}

	Header check = header;
	check.m_ulHeaderCrc = 0;
	if (Crc32(&check, sizeof(check), 0) != header.m_ulHeaderCrc) {
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}
	const uint64_t payload_offset = sizeof(Header);
	if (header.m_ullPayloadBytes != file.m_ullSize - payload_offset) {
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}
	if (Crc32(file.m_pData + payload_offset, static_cast<size_t>(header.m_ullPayloadBytes), 0) !=
		header.m_ulPayloadCrc)
	{
		if (err) {
			*err = kCorruptText;
		}
		return false;
	}

	struct PendingVolume {
		Volume m_Volume;
		uint32_t m_ulFileVolumeId = 0;
	};
	vector<PendingVolume> pending;
	uint64_t pos = payload_offset;
	const uint64_t payload_end = file.m_ullSize;
	for (uint32_t i = 0; i < header.m_ulVolumeCount; ++i) {
		if (pos + sizeof(VolumeRec) > payload_end) {
			if (err) {
				*err = kCorruptText;
			}
			return false;
		}
		VolumeRec rec{};
		std::memcpy(&rec, file.m_pData + pos, sizeof(rec));
		if (rec.m_ulRecordBytes < sizeof(VolumeRec)
			|| pos + rec.m_ulRecordBytes > payload_end
			|| static_cast<uint64_t>(sizeof(VolumeRec)) + (rec.m_ulMountLen + rec.m_ulRootLen) * 2ull >
				rec.m_ulRecordBytes)
		{
			if (err) {
				*err = kCorruptText;
			}
			return false;
		}
		PendingVolume pv{};
		std::memset(&pv.m_Volume, 0, sizeof(pv.m_Volume));
		pv.m_ulFileVolumeId = rec.m_ulVolumeId;
		const size_t mount_chars = std::min<size_t>(rec.m_ulMountLen, 63);
		const size_t root_chars = std::min<size_t>(rec.m_ulRootLen, 15);
		std::memcpy(pv.m_Volume.mount_path, file.m_pData + pos + sizeof(VolumeRec),
					mount_chars * 2);
		std::memcpy(pv.m_Volume.root_path,
					file.m_pData + pos + sizeof(VolumeRec) + rec.m_ulMountLen * 2, root_chars * 2);
		pv.m_Volume.serial = rec.m_ulSerial;
		pv.m_Volume.bytes_per_cluster = rec.m_ulBytesPerCluster;
		pv.m_Volume.bytes_per_record = rec.m_ulBytesPerRecord;
		pv.m_Volume.journal_id = rec.m_ullJournalId;
		pv.m_Volume.next_usn = static_cast<uint64_t>(rec.m_ullNextUsn);
		pv.m_Volume.total_bytes = rec.m_ullTotalBytes;
		pv.m_Volume.ntfs = rec.m_ulNtfs != 0;

		pv.m_Volume.root_filetime = rec.m_ullReserved2;
		pv.m_Volume.mounted = true;
		pending.push_back(pv);
		pos += rec.m_ulRecordBytes;
	}

	struct PendingEntry {
		EntryUpdate m_Update;
		wstring m_wstrName;
		uint32_t m_ulFileVolumeId = 0;
	};
	vector<PendingEntry> entries;
	entries.reserve(std::min<size_t>(header.m_ulEntryCount, 1u << 20));
	for (uint32_t i = 0; i < header.m_ulEntryCount; ++i) {
		if (pos + sizeof(EntryRec) > payload_end) {
			if (err) {
				*err = kCorruptText;
			}
			return false;
		}
		EntryRec rec{};
		std::memcpy(&rec, file.m_pData + pos, sizeof(rec));
		const size_t name_bytes = static_cast<size_t>(rec.m_ulNameLen) * 2;
		if (pos + sizeof(rec) + name_bytes > payload_end) {
			if (err) {
				*err = kCorruptText;
			}
			return false;
		}
		PendingEntry pe{};
		pe.m_wstrName.assign(reinterpret_cast<const wchar_t*>(file.m_pData + pos + sizeof(rec)),
							 rec.m_ulNameLen);
		pe.m_ulFileVolumeId = rec.m_ulVolumeId;
		pe.m_Update.frn = rec.m_ullFrn;
		pe.m_Update.parent_frn = rec.m_ullParentFrn;
		pe.m_Update.flags = rec.m_ulFlags;
		pe.m_Update.size = rec.m_ullSize;
		pe.m_Update.date_modified = rec.m_ullDateModified;
		pe.m_Update.date_created = rec.m_ullDateCreated;
		pe.m_Update.attributes = rec.m_ulAttributes;
		pe.m_Update.alias = rec.m_ullAlias;
		pe.m_Update.replace_size = true;
		pe.m_Update.replace_timestamps = true;
		entries.push_back(std::move(pe));
		pos += sizeof(rec) + name_bytes;
	}

	index->Clear();
	vector<uint32_t> id_map(pending.size(), 0);
	DbSaveInfo loaded;
	loaded.build_filetime = header.m_ullBuildFiletime;
	for (size_t i = 0; i < pending.size(); ++i) {
		id_map[i] = index->AddVolume(pending[i].m_Volume);
		DbMeta meta{};
		meta.volume_id = id_map[i];
		meta.serial = pending[i].m_Volume.serial;
		meta.bytes_per_cluster = pending[i].m_Volume.bytes_per_cluster;
		meta.bytes_per_record = pending[i].m_Volume.bytes_per_record;
		meta.journal_id = pending[i].m_Volume.journal_id;
		meta.next_usn = static_cast<int64_t>(pending[i].m_Volume.next_usn);
		meta.total_bytes = pending[i].m_Volume.total_bytes;
		meta.mount_path = pending[i].m_Volume.mount_path;
		meta.root_path = pending[i].m_Volume.root_path;
		loaded.volumes.push_back(std::move(meta));
	}
	index->BeginBulk();
	for (const PendingEntry& pe : entries) {
		if (pe.m_ulFileVolumeId >= pending.size()) {
			if (err) {
				*err = kCorruptText;
			}
			index->EndBulk();
			return false;
		}

		EntryUpdate update = pe.m_Update;
		update.name = wstring_view(pe.m_wstrName);
		if (!index->AddBulk(id_map[pe.m_ulFileVolumeId], update)) {
			if (err) {
				*err = "db load: AddBulk failed for frn " + std::to_string(update.frn);
			}
			index->EndBulk();
			return false;
		}
	}
	index->EndBulk();
	if (info) {
		*info = std::move(loaded);
	}
	return true;
}

}
