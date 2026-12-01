#include "ev/db_format_write.h"

#include "ev/db_format_sort.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <future>
#include <limits>
#include <numeric>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ev::index::db_format {
namespace {

constexpr std::uint32_t kFolderExtraBytes = 8;
constexpr std::uint32_t kFileExtraBytes = 16;
constexpr std::uint32_t kRootFolderFrn = 5;
constexpr std::uint64_t kFrnIndexMask = 0x0000FFFFFFFFFFFFull;
constexpr std::uint32_t kMaxVolumes = 4096;
constexpr std::size_t kMaxNameBytes = 4096;
constexpr std::size_t kWriteBufferBytes = 1u << 20;
constexpr std::uint32_t kInvalidIndex = (std::numeric_limits<std::uint32_t>::max)();
constexpr unsigned kMaxSortThreads = 8;

std::uint32_t CountFolderArrays(std::uint32_t flags)
{
	std::uint32_t n = 0;
	if (flags & 0x2000u) {
		++n;
	}
	if ((flags & 0x0020u) && (flags & 0x0100u)) {
		++n;
	}
	if (flags & 0x0200u) {
		++n;
	}
	if (flags & 0x0400u) {
		++n;
	}
	if (flags & 0x0800u) {
		++n;
	}
	if (flags & 0x1000u) {
		++n;
	}
	if (flags & 0x4000u) {
		++n;
	}
	return n;
}

std::uint32_t CountFileArrays(std::uint32_t flags)
{
	std::uint32_t v = flags & 0x7F00u;
	std::uint32_t n = 0;
	while (v) {
		n += v & 1u;
		v >>= 1;
	}
	return n;
}

unsigned HardwareThreads()
{
	const unsigned hw = std::thread::hardware_concurrency();
	if (hw == 0) {
		return 1;
	}
	return (std::min)(hw, kMaxSortThreads);
}

std::string Win32ErrorText(DWORD dwCode)
{
	std::string text;
	LPSTR buffer = nullptr;
	const DWORD dwN = ::FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
										 FORMAT_MESSAGE_IGNORE_INSERTS,
									 nullptr, dwCode, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
									 reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
	if (dwN != 0 && buffer != nullptr) {
		std::size_t len = static_cast<std::size_t>(dwN);
		while (len != 0
			&& (buffer[len - 1] == '\r'
			|| buffer[len - 1] == '\n'
			|| buffer[len - 1] == ' '))
		{
			--len;
		}
		text.assign(buffer, len);
	} else {
		text = "unknown error";
	}
	if (buffer != nullptr) {
		::LocalFree(buffer);
	}
	char buf[32];
	std::snprintf(buf, sizeof(buf), " (%lu)", static_cast<unsigned long>(dwCode));
	return text + buf;
}

template <std::size_t N> std::string WideArrayToUtf8(const wchar_t (&arr)[N])
{
	std::size_t len = 0;
	while (len < N && arr[len] != L'\0') {
		++len;
	}
	if (len == 0) {
		return {};
	}
	return ev::WideToUtf8(std::wstring_view(arr, len));
}

std::string TrimTrailingSeparators(std::string s)
{
	while (!s.empty() && (s.back() == '\\' || s.back() == '/')) {
		s.pop_back();
	}
	return s;
}

void FastWideToUtf8(const wchar_t* s, std::size_t n, std::string* out)
{
	out->clear();
	for (std::size_t i = 0; i < n; ++i) {
		const std::uint32_t c = static_cast<std::uint32_t>(s[i] & 0xFF80);
		if (c != 0) {
			const std::string converted = ev::WideToUtf8(std::wstring_view(s, n));
			out->assign(converted);
			return;
		}
	}
	out->resize(n);
	for (std::size_t i = 0; i < n; ++i) {
		(*out)[i] = static_cast<char>(s[i] & 0x7F);
	}
}

inline bool NextCollateWeight(const std::uint8_t* s, std::size_t n, std::size_t* i,
							  const std::uint8_t* table, std::uint32_t* weight)
{
	if (*i >= n) {
		return false;
	}
	const std::uint32_t b = s[*i];
	if (b < 0x80) {
		*weight = table[b];
		++*i;
		return true;
	}
	std::uint32_t cp = 0;
	if ((b & 0xE0) == 0xC0 && *i + 1 < n) {
		cp = ((b & 0x1F) << 6) | (s[*i + 1] & 0x3F);
		*i += 2;
	} else if ((b & 0xF0) == 0xE0 && *i + 2 < n) {
		cp = ((b & 0x0F) << 12) | ((s[*i + 1] & 0x3F) << 6) | (s[*i + 2] & 0x3F);
		*i += 3;
	} else if ((b & 0xF8) == 0xF0 && *i + 3 < n) {
		cp = ((b & 0x07) << 18) | ((s[*i + 1] & 0x3F) << 12) | ((s[*i + 2] & 0x3F) << 6) |
			 (s[*i + 3] & 0x3F);
		*i += 4;
	} else {
		cp = b;
		++*i;
	}
	*weight = FoldCodepoint(cp);
	return true;
}

int CompareCollateStream(std::string_view a, std::string_view b, bool caseSensitive)
{
	const std::uint8_t* table = caseSensitive ? kCollateCS : kCollateCI;
	const std::uint8_t* pa = reinterpret_cast<const std::uint8_t*>(a.data());
	const std::uint8_t* pb = reinterpret_cast<const std::uint8_t*>(b.data());
	std::size_t ia = 0;
	std::size_t ib = 0;
	while (true) {
		std::uint32_t wa = 0;
		std::uint32_t wb = 0;
		const bool oa = NextCollateWeight(pa, a.size(), &ia, table, &wa);
		const bool ob = NextCollateWeight(pb, b.size(), &ib, table, &wb);
		if (!oa) {
			return ob ? -1 : 0;
		}
		if (!ob) {
			return 1;
		}
		if (wa != wb) {
			return wa < wb ? -1 : 1;
		}
	}
}

int CompareRawBytes(std::string_view a, std::string_view b)
{
	const std::size_t n = (std::min)(a.size(), b.size());
	const int c = (n != 0) ? std::memcmp(a.data(), b.data(), n) : 0;
	if (c != 0) {
		return c < 0 ? -1 : 1;
	}
	if (a.size() < b.size()) {
		return -1;
	}
	if (a.size() > b.size()) {
		return 1;
	}
	return 0;
}

class FileBuffer {
	public:
	FileBuffer() = default;
	~FileBuffer() { CloseHandleInternal(); }
	FileBuffer(const FileBuffer&) = delete;
	FileBuffer& operator=(const FileBuffer&) = delete;

	bool Open(const std::wstring& path, std::string* err)
	{
		m_hHandle = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if (m_hHandle == INVALID_HANDLE_VALUE) {
			*err = "CreateFileW(" + Utf8Of(path) + ") failed: " + Win32ErrorText(::GetLastError());
			return false;
		}
		m_strBuf.reserve(kWriteBufferBytes + 65536);
		return true;
	}

	bool IsOk() const { return m_strError.empty(); }
	const std::string& GetError() const { return m_strError; }

	void PutBytes(const void* data, std::size_t n)
	{
		if (!m_strError.empty() || n == 0) {
			return;
		}
		m_strBuf.append(static_cast<const char*>(data), n);
		if (m_strBuf.size() >= kWriteBufferBytes) {
			FlushBuffer();
		}
	}
	void PutU8(std::uint8_t v) { PutBytes(&v, 1); }
	void PutU32(std::uint32_t v)
	{
		std::uint8_t b[4];
		for (int i = 0; i < 4; ++i) {
			b[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
		}
		PutBytes(b, sizeof(b));
	}
	void PutU64(std::uint64_t v)
	{
		std::uint8_t b[8];
		for (int i = 0; i < 8; ++i) {
			b[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
		}
		PutBytes(b, sizeof(b));
	}

	void PutVarLen(std::uint64_t v)
	{
		if (v < 0xFFu) {
			PutU8(static_cast<std::uint8_t>(v));
			return;
		}
		if (v > 0xFFFFFFFFull) {
			m_strError = "varint value exceeds the range encodable in u32";
			return;
		}
		PutU8(0xFF);
		PutU32(static_cast<std::uint32_t>(v));
	}

	void PutStr(std::string_view s)
	{
		PutVarLen(s.size());
		PutBytes(s.data(), s.size());
	}

	std::uint64_t GetWritten() const { return m_ullWritten + m_strBuf.size(); }

	bool Close(std::string* err)
	{
		FlushBuffer();
		if (m_hHandle != INVALID_HANDLE_VALUE) {
			if (!::CloseHandle(m_hHandle)) {
				if (m_strError.empty()) {
					m_strError = "CloseHandle failed: " + Win32ErrorText(::GetLastError());
				}
			}
			m_hHandle = INVALID_HANDLE_VALUE;
		}
		if (!m_strError.empty()) {
			*err = m_strError;
			return false;
		}
		return true;
	}

	private:
	static std::string Utf8Of(const std::wstring& s)
	{
		return ev::WideToUtf8(std::wstring_view(s));
	}

	void CloseHandleInternal()
	{
		if (m_hHandle != INVALID_HANDLE_VALUE) {
			::CloseHandle(m_hHandle);
			m_hHandle = INVALID_HANDLE_VALUE;
		}
	}

	void FlushBuffer()
	{
		if (!m_strError.empty() || m_strBuf.empty()) {
			return;
		}
		std::size_t off = 0;
		while (off < m_strBuf.size()) {
			const std::size_t remain = m_strBuf.size() - off;
			const DWORD dwChunk =
				static_cast<DWORD>((std::min)(remain, static_cast<std::size_t>(1u << 20)));
			DWORD dwWrote = 0;
			if (!::WriteFile(m_hHandle, m_strBuf.data() + off, dwChunk, &dwWrote, nullptr)
				|| dwWrote != dwChunk)
			{
				m_strError = "WriteFile failed: " + Win32ErrorText(::GetLastError());
				return;
			}
			off += dwWrote;
		}
		m_ullWritten += m_strBuf.size();
		m_strBuf.clear();
	}

	HANDLE m_hHandle = INVALID_HANDLE_VALUE;
	std::string m_strBuf;
	std::uint64_t m_ullWritten = 0;
	std::string m_strError;
};

void EncodePoolName(FileBuffer* out, std::string_view name, std::string* prev)
{
	if (name == *prev && !name.empty()) {
		out->PutVarLen(0);
		return;
	}
	std::size_t common = 0;
	const std::size_t max_common = (std::min)(name.size(), prev->size());
	while (common < max_common && (*prev)[common] == name[common]) {
		++common;
	}
	const std::size_t trim = prev->size() - common;
	const std::string_view suffix = name.substr(common);
	out->PutVarLen(suffix.size());
	out->PutVarLen(trim);
	out->PutBytes(suffix.data(), suffix.size());
	prev->assign(name.data(), name.size());
}

class StringArena {
	public:
	std::uint32_t Append(std::string_view s)
	{
		const std::size_t off = m_vecData.size();
		if (off + s.size() > 0xFFFFFFFFull) {
			m_bOverflow = true;
			return 0;
		}
		m_vecData.insert(m_vecData.end(), s.begin(), s.end());
		return static_cast<std::uint32_t>(off);
	}
	std::string_view Get(std::uint32_t off, std::uint32_t len) const
	{
		if (len == 0) {
			return std::string_view();
		}
		return std::string_view(m_vecData.data() + off, len);
	}
	bool HasOverflow() const { return m_bOverflow; }
	void Release() { std::vector<char>().swap(m_vecData); }

	private:
	std::vector<char> m_vecData;
	bool m_bOverflow = false;
};

template <class Less>
void SortIndicesParallel(std::vector<std::uint32_t>* v, const Less& less, unsigned nthreads,
						 std::vector<std::uint32_t>* scratch)
{
	const std::size_t n = v->size();
	nthreads = (std::max)(1u, (std::min)(nthreads, kMaxSortThreads));
	if (n < 16384 || nthreads <= 1) {
		std::sort(v->begin(), v->end(), less);
		return;
	}
	const std::size_t runs = nthreads;
	const std::size_t chunk = (n + runs - 1) / runs;
	{
		std::vector<std::thread> threads;
		threads.reserve(runs);
		for (std::size_t t = 0; t < runs; ++t) {
			const std::size_t begin = t * chunk;
			if (begin >= n) {
				break;
			}
			const std::size_t end = (std::min)(n, begin + chunk);
			threads.emplace_back([v, begin, end, &less]() {
				std::sort(v->begin() + static_cast<std::ptrdiff_t>(begin),
						  v->begin() + static_cast<std::ptrdiff_t>(end), less);
			});
		}
		for (std::thread& th : threads) {
			th.join();
		}
	}
	if (runs <= 1) {
		return;
	}

	scratch->resize(n);
	std::vector<std::uint32_t> pos(runs);
	std::vector<std::uint32_t> endp(runs);
	for (std::size_t t = 0; t < runs; ++t) {
		pos[t] = static_cast<std::uint32_t>((std::min)(n, t * chunk));
		endp[t] = static_cast<std::uint32_t>((std::min)(n, (t + 1) * chunk));
	}
	auto heap_cmp = [v, &pos, &less](std::uint32_t a, std::uint32_t b) {
		return less((*v)[pos[b]], (*v)[pos[a]]);
	};
	std::vector<std::uint32_t> heap;
	heap.reserve(runs);
	for (std::uint32_t t = 0; t < runs; ++t) {
		if (pos[t] < endp[t]) {
			heap.push_back(t);
		}
	}
	std::make_heap(heap.begin(), heap.end(), heap_cmp);
	std::uint32_t* out = scratch->data();
	std::size_t written = 0;
	while (!heap.empty()) {
		std::pop_heap(heap.begin(), heap.end(), heap_cmp);
		const std::uint32_t t = heap.back();
		heap.pop_back();
		out[written++] = (*v)[pos[t]++];
		if (pos[t] < endp[t]) {
			heap.push_back(t);
			std::push_heap(heap.begin(), heap.end(), heap_cmp);
		}
	}
	v->swap(*scratch);
}

template <class RankOf, class LessRest>
void SortByRankBuckets(std::vector<std::uint32_t>* v, std::uint32_t max_rank, const RankOf& rank_of,
					   const LessRest& less_rest, unsigned nthreads)
{
	const std::size_t n = v->size();
	if (n == 0) {
		return;
	}
	std::vector<std::uint32_t> count(static_cast<std::size_t>(max_rank) + 2, 0);
	for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(n); ++i) {
		++count[rank_of(i)];
	}
	std::vector<std::uint32_t> start(count.size(), 0);
	std::uint32_t total = 0;
	for (std::size_t r = 0; r < count.size(); ++r) {
		start[r] = total;
		total += count[r];
	}
	std::vector<std::uint32_t> tmp(n);
	{
		std::vector<std::uint32_t> cursor = start;
		for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(n); ++i) {
			tmp[cursor[rank_of(i)]++] = i;
		}
	}
	v->swap(tmp);

	nthreads = (std::max)(1u, (std::min)(nthreads, kMaxSortThreads));
	const std::size_t per = (n + nthreads - 1) / nthreads;
	std::vector<std::pair<std::uint32_t, std::uint32_t>> groups;
	std::uint32_t rbegin = 0;
	std::size_t acc = 0;
	for (std::size_t r = 0; r < count.size(); ++r) {
		acc += count[r];
		if (acc >= per || r + 1 == count.size()) {
			if (rbegin < static_cast<std::uint32_t>(r + 1)) {
				groups.emplace_back(rbegin, static_cast<std::uint32_t>(r + 1));
			}
			rbegin = static_cast<std::uint32_t>(r + 1);
			acc = 0;
		}
	}
	std::uint32_t* base = v->data();
	const std::size_t rank_count = count.size();
	std::vector<std::thread> threads;
	threads.reserve(groups.size());
	for (const auto& g : groups) {

		threads.emplace_back([base, g, &start, rank_count, n, &less_rest]() {
			for (std::uint32_t r = g.first; r < g.second; ++r) {
				const std::uint32_t b = start[r];
				const std::uint32_t e = (static_cast<std::size_t>(r) + 1 < rank_count)
											? start[r + 1]
											: static_cast<std::uint32_t>(n);
				if (b + 1 < e) {
					std::sort(base + b, base + e, less_rest);
				}
			}
		});
	}
	for (std::thread& th : threads) {
		th.join();
	}
}

struct VolumeRec {
	std::string m_strVolumePath;
	std::string m_strLabel;
	std::uint64_t m_ullQ1 = 0;
	std::uint64_t m_ullQ2 = 0;

	std::uint32_t m_ulType = 0;

	std::uint64_t m_ullRootFrn = 0;
	std::uint64_t m_ullRootDate = 0;
};

struct FolderRec {
	std::uint32_t m_ulNameOff = 0;
	std::uint32_t m_ulNameLen = 0;
	std::uint32_t m_ulPathOff = 0;
	std::uint32_t m_ulPathLen = 0;
	std::uint64_t m_ullFrn = 0;
	std::uint64_t m_ullDate = 0;
	std::uint64_t m_ullParentFrn = 0;
	std::uint32_t m_ulVolume = 0;
	std::int32_t m_nParent = -1;
};

struct FileRec {
	std::uint32_t m_ulNameOff = 0;
	std::uint32_t m_ulNameLen = 0;
	std::uint32_t m_ulParent = 0;
	std::uint64_t m_ullSize = 0;
	std::uint64_t m_ullDate = 0;
	std::uint64_t m_ullFrn = 0;
};

struct FrnKey {
	std::uint32_t m_ulVolume = 0;
	std::uint64_t m_ullFrn = 0;
};
struct FrnKeyHash {
	std::size_t operator()(const FrnKey& k) const noexcept
	{
		std::uint64_t h =
			k.m_ullFrn ^ (static_cast<std::uint64_t>(k.m_ulVolume) * 0x9E3779B97F4A7C15ull);
		h ^= h >> 33;
		h *= 0xff51afd7ed558ccdull;
		h ^= h >> 33;
		return static_cast<std::size_t>(h);
	}
};
struct FrnKeyEq {
	bool operator()(const FrnKey& a, const FrnKey& b) const noexcept
	{
		return a.m_ulVolume == b.m_ulVolume && a.m_ullFrn == b.m_ullFrn;
	}
};

class FlatFrnMap {
	public:
	void Reset(std::size_t expected)
	{
		std::size_t cap = 16;
		while (cap < expected * 2) {
			cap <<= 1;
		}
		m_nCap = cap;
		m_nMask = cap - 1;
		m_vecSlots.assign(cap, Slot{});
	}
	void Release() { std::vector<Slot>().swap(m_vecSlots); }
	void Insert(std::uint32_t volume, std::uint64_t frn, std::int32_t idx)
	{
		std::size_t i = Hash(volume, frn) & m_nMask;
		while (m_vecSlots[i].idx >= 0) {
			if (m_vecSlots[i].frn == frn && m_vecSlots[i].volume == volume) {
				return;
			}
			i = (i + 1) & m_nMask;
		}
		m_vecSlots[i].frn = frn;
		m_vecSlots[i].volume = volume;
		m_vecSlots[i].idx = idx;
	}
	std::int32_t Find(std::uint32_t volume, std::uint64_t frn) const
	{
		if (m_vecSlots.empty()) {
			return -1;
		}
		std::size_t i = Hash(volume, frn) & m_nMask;
		while (m_vecSlots[i].idx >= 0) {
			if (m_vecSlots[i].frn == frn && m_vecSlots[i].volume == volume) {
				return m_vecSlots[i].idx;
			}
			i = (i + 1) & m_nMask;
		}
		return -1;
	}

	private:
	struct Slot {
		std::uint64_t frn = 0;
		std::uint32_t volume = 0;
		std::int32_t idx = -1;
	};
	static std::uint64_t Hash(std::uint32_t volume, std::uint64_t frn)
	{
		std::uint64_t h = frn ^ (static_cast<std::uint64_t>(volume) * 0x9E3779B97F4A7C15ull);
		h ^= h >> 33;
		h *= 0xff51afd7ed558ccdull;
		h ^= h >> 29;
		return h;
	}
	std::vector<Slot> m_vecSlots;
	std::size_t m_nMask = 0;
	std::size_t m_nCap = 0;
};

bool QueryVolumeJournalState(const wchar_t* volume_guid_path, const wchar_t* root_path,
							 std::uint64_t* journal_id, std::uint64_t* next_usn)
{

	wchar_t candidates[2][96] = {};
	bool have[2] = {false, false};
	if (root_path != nullptr && root_path[0] != L'\0' && root_path[1] == L':') {
		candidates[0][0] = L'\\';
		candidates[0][1] = L'\\';
		candidates[0][2] = L'.';
		candidates[0][3] = L'\\';
		candidates[0][4] = root_path[0];
		candidates[0][5] = L':';
		candidates[0][6] = L'\0';
		have[0] = true;
	}
	if (volume_guid_path != nullptr && volume_guid_path[0] != L'\0') {
		std::wcsncpy(candidates[1], volume_guid_path, 95);
		candidates[1][95] = L'\0';
		have[1] = true;
	}
	for (int i = 0; i < 2; ++i) {
		if (!have[i]) {
			continue;
		}
		HANDLE vol = ::CreateFileW(candidates[i], GENERIC_READ,
								   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								   OPEN_EXISTING, 0, nullptr);
		if (vol == INVALID_HANDLE_VALUE) {
			continue;
		}
		USN_JOURNAL_DATA_V0 data{};
		DWORD dwReturned = 0;
		const BOOL ok = ::DeviceIoControl(vol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &data,
										  sizeof(data), &dwReturned, nullptr);
		::CloseHandle(vol);
		if (!ok || dwReturned < sizeof(data)) {
			continue;
		}
		if (journal_id != nullptr) {
			*journal_id = data.UsnJournalID;
		}
		if (next_usn != nullptr) {
			*next_usn = data.NextUsn;
		}
		return true;
	}
	return false;
}

bool SaveDbFormatImpl(const ev::index::Index& index, const std::wstring& path, WriteStats* stats,
					  std::string* err)
{
	using Clock = std::chrono::steady_clock;
	const auto t_begin = Clock::now();
	auto ms_between = [](Clock::time_point a, Clock::time_point b) {
		return std::chrono::duration<double, std::milli>(b - a).count();
	};

	WriteStats st;
	if (path.empty()) {
		*err = "SaveDbFormat: target path is empty";
		return false;
	}

	const std::size_t volume_count = index.VolumeCount();
	if (volume_count == 0) {
		*err = "SaveDbFormat: the index has no volumes (the ESDb volume table needs at least one type=0 volume record; call "
			   "Index::AddVolume)";
		return false;
	}
	if (volume_count > kMaxVolumes) {
		*err = "SaveDbFormat: volume count " + std::to_string(volume_count) + " exceeds the limit " +
			   std::to_string(kMaxVolumes);
		return false;
	}
	std::vector<VolumeRec> volumes(volume_count);
	for (std::size_t v = 0; v < volume_count; ++v) {
		const Volume* vol = index.GetVolume(static_cast<std::uint32_t>(v));
		if (vol == nullptr) {
			*err = "SaveDbFormat: Index::GetVolume(" + std::to_string(v) + ") returned null";
			return false;
		}
		VolumeRec& rec = volumes[v];

		rec.m_ulType = vol->refs ? 3u : 0u;
		rec.m_ullQ1 = vol->journal_id;
		rec.m_ullQ2 = vol->next_usn;
		rec.m_ullRootFrn = vol->root_frn;
		rec.m_ullRootDate = vol->root_filetime;

		if (rec.m_ullQ1 == 0) {
			std::uint64_t live_journal = 0;
			std::uint64_t live_next = 0;
			if (QueryVolumeJournalState(vol->mount_path, vol->root_path, &live_journal,
										&live_next))
			{
				rec.m_ullQ1 = live_journal;
			}
		}
		const std::string mount = TrimTrailingSeparators(WideArrayToUtf8(vol->mount_path));
		const std::string root = TrimTrailingSeparators(WideArrayToUtf8(vol->root_path));
		std::string label = !root.empty() ? root : mount;
		std::string volume_path = !mount.empty() ? mount : label;
		if (label.empty()) {
			label = "?";
		}
		if (volume_path.empty()) {
			volume_path = label;
		}
		if (label.size() > kMaxNameBytes || volume_path.size() > 0xFFFFFFFFull) {
			*err = "SaveDbFormat: volume " + std::to_string(v) + " has an overlong label/volume_path";
			return false;
		}
		rec.m_strLabel = std::move(label);
		rec.m_strVolumePath = std::move(volume_path);
	}

	StringArena names;
	StringArena paths;
	names.Append("");
	std::size_t unknown_volume = 0;
	auto effective_volume = [&](std::uint32_t v) -> std::uint32_t {
		if (v < volume_count) {
			return v;
		}
		++unknown_volume;
		return 0;
	};

	std::vector<FolderRec> folders(volume_count);
	for (std::size_t v = 0; v < volume_count; ++v) {
		FolderRec& f = folders[v];
		f.m_ulNameOff = names.Append(volumes[v].m_strLabel);
		f.m_ulNameLen = static_cast<std::uint32_t>(volumes[v].m_strLabel.size());
		f.m_ulVolume = static_cast<std::uint32_t>(v);
		f.m_nParent = -1;

		f.m_ullFrn = volumes[v].m_ullRootFrn ? volumes[v].m_ullRootFrn : kRootFolderFrn;
		f.m_ullDate = volumes[v].m_ullRootDate;
	}
	std::vector<std::uint8_t> root_found(volume_count, 0);
	std::vector<FileRec> files;
	std::vector<std::uint64_t> file_parent_frn;
	std::vector<std::uint32_t> file_volume;
	const std::size_t entry_hint = index.Count();
	files.reserve(entry_hint);
	file_parent_frn.reserve(entry_hint);
	if (volume_count > 1) {
		file_volume.reserve(entry_hint);
	}
	std::string name_buf;
	index.ForEach([&](const FileEntry& e) {
		const std::uint32_t raw_volume = e.volume_id;
		if ((e.flags & kEntryVolumeRoot) != 0) {
			if (raw_volume < volume_count && !root_found[raw_volume]) {
				root_found[raw_volume] = 1;
				FolderRec& root = folders[raw_volume];

				root.m_ullFrn =
					volumes[raw_volume].m_ullRootFrn ? volumes[raw_volume].m_ullRootFrn : e.frn;
				root.m_ullDate = volumes[raw_volume].m_ullRootFrn
									 ? volumes[raw_volume].m_ullRootDate
									 : e.date_modified;
				return true;
			}
		}
		if (e.name == nullptr || e.name_len == 0) {
			if ((e.flags & kEntryDirectory) != 0 || (e.flags & kEntryVolumeRoot) != 0) {
				++st.skipped;
			} else {
				++st.skipped;
			}
			return true;
		}
		FastWideToUtf8(e.name, static_cast<std::size_t>(e.name_len), &name_buf);
		if (name_buf.empty() || name_buf.size() > kMaxNameBytes) {
			++st.skipped;
			return true;
		}
		if ((e.flags & kEntryDirectory) != 0) {
			FolderRec f;
			f.m_ulNameOff = names.Append(name_buf);
			f.m_ulNameLen = static_cast<std::uint32_t>(name_buf.size());
			f.m_ullFrn = e.frn;
			f.m_ullDate = e.date_modified;
			f.m_ullParentFrn = e.parent_frn;
			f.m_ulVolume = effective_volume(raw_volume);
			f.m_nParent = -1;
			folders.push_back(f);
			return true;
		}
		FileRec f;
		f.m_ulNameOff = names.Append(name_buf);
		f.m_ulNameLen = static_cast<std::uint32_t>(name_buf.size());
		f.m_ullSize = e.size;
		f.m_ullDate = e.date_modified;
		f.m_ullFrn = e.frn;
		const std::uint32_t eff = effective_volume(raw_volume);
		if (volume_count > 1) {
			file_volume.push_back(eff);
		}
		file_parent_frn.push_back(e.parent_frn);
		files.push_back(f);
		return true;
	});
	for (std::size_t v = 0; v < volume_count; ++v) {
		if (root_found[v]) {
			continue;
		}

		folders[v].m_ullFrn = volumes[v].m_ullRootFrn ? volumes[v].m_ullRootFrn : kRootFolderFrn;
		folders[v].m_ullDate = volumes[v].m_ullRootDate;
		folders[v].m_ullDate = 0;
	}
	const std::size_t NF = folders.size();
	const std::size_t NFL = files.size();
	if (NF > kInvalidIndex || NFL > kInvalidIndex) {
		*err = "SaveDbFormat: folder/file count exceeds the u32 limit";
		return false;
	}

	std::vector<std::int32_t> root_of_volume(volume_count, -1);
	for (std::size_t v = 0; v < volume_count; ++v) {
		root_of_volume[v] = static_cast<std::int32_t>(v);
	}
	FlatFrnMap frn_exact;
	FlatFrnMap frn_index48;
	frn_exact.Reset(NF + 16);
	frn_index48.Reset(NF + 16);
	auto register_folder = [&](std::uint32_t volume, std::uint64_t frn, std::int32_t idx) {
		frn_exact.Insert(volume, frn, idx);
		frn_index48.Insert(volume, frn & kFrnIndexMask, idx);
	};
	for (std::size_t v = 0; v < volume_count; ++v) {
		const std::int32_t idx = root_of_volume[v];
		register_folder(static_cast<std::uint32_t>(v),
						folders[static_cast<std::size_t>(idx)].m_ullFrn, idx);
		register_folder(static_cast<std::uint32_t>(v), kRootFolderFrn, idx);
	}
	for (std::size_t i = volume_count; i < NF; ++i) {
		register_folder(folders[i].m_ulVolume, folders[i].m_ullFrn, static_cast<std::int32_t>(i));
	}
	auto resolve_parent = [&](std::uint32_t volume, std::uint64_t parent_frn, std::int32_t self,
							  bool* orphan) -> std::int32_t {
		*orphan = false;
		std::int32_t p = frn_exact.Find(volume, parent_frn);
		if (p < 0) {
			p = frn_index48.Find(volume, parent_frn & kFrnIndexMask);
		}
		if (p < 0 || p == self) {
			*orphan = true;
			p = root_of_volume[volume];
		}
		return p;
	};
	for (std::size_t i = volume_count; i < NF; ++i) {
		bool orphan = false;
		folders[i].m_nParent = resolve_parent(folders[i].m_ulVolume, folders[i].m_ullParentFrn,
											  static_cast<std::int32_t>(i), &orphan);
		if (orphan) {
			++st.folder_orphans;
		}
	}
	for (std::size_t i = 0; i < NFL; ++i) {
		const std::uint32_t vol = (volume_count > 1) ? file_volume[i] : 0u;
		bool orphan = false;
		files[i].m_ulParent =
			static_cast<std::uint32_t>(resolve_parent(vol, file_parent_frn[i], -1, &orphan));
		if (orphan) {
			++st.file_orphans;
		}
	}

	std::vector<std::uint64_t>().swap(file_parent_frn);
	std::vector<std::uint32_t>().swap(file_volume);
	frn_exact.Release();
	frn_index48.Release();

	auto name_of = [&](std::uint32_t prov) {
		return names.Get(folders[prov].m_ulNameOff, folders[prov].m_ulNameLen);
	};
	auto path_of = [&](std::uint32_t prov) {
		return paths.Get(folders[prov].m_ulPathOff, folders[prov].m_ulPathLen);
	};
	{
		std::vector<std::uint8_t> state(NF, 0);
		std::string scratch;
		scratch.reserve(256);
		for (std::size_t v = 0; v < volume_count; ++v) {
			const std::uint32_t idx = static_cast<std::uint32_t>(root_of_volume[v]);
			const std::string_view nm = name_of(idx);
			folders[idx].m_ulPathOff = paths.Append(nm);
			folders[idx].m_ulPathLen = static_cast<std::uint32_t>(nm.size());
			state[idx] = 2;
		}
		for (std::size_t i = 0; i < NF; ++i) {
			if (state[i] == 2) {
				continue;
			}
			std::vector<std::uint32_t> chain;
			std::uint32_t cur = static_cast<std::uint32_t>(i);
			while (state[cur] == 0) {
				state[cur] = 1;
				chain.push_back(cur);
				const std::int32_t p = folders[cur].m_nParent;
				if (p < 0 || static_cast<std::size_t>(p) >= NF) {
					break;
				}
				cur = static_cast<std::uint32_t>(p);
			}
			if (state[cur] == 1 && !chain.empty() && folders[chain.back()].m_nParent >= 0) {
				const std::uint32_t tail = chain.back();
				folders[tail].m_nParent = root_of_volume[folders[tail].m_ulVolume];
				++st.folder_orphans;
			}
			for (std::size_t j = chain.size(); j-- > 0;) {
				const std::uint32_t idx = chain[j];
				const std::int32_t p = folders[idx].m_nParent;
				const std::string_view nm = name_of(idx);
				if (p < 0 || static_cast<std::size_t>(p) >= NF) {
					folders[idx].m_ulPathOff = paths.Append(nm);
					folders[idx].m_ulPathLen = static_cast<std::uint32_t>(nm.size());
				} else {
					const std::string_view pp = path_of(static_cast<std::uint32_t>(p));
					scratch.assign(pp.data(), pp.size());
					scratch.push_back('\\');
					scratch.append(nm.data(), nm.size());
					folders[idx].m_ulPathOff = paths.Append(scratch);
					folders[idx].m_ulPathLen = static_cast<std::uint32_t>(scratch.size());
				}
			}
			for (std::uint32_t idx : chain) {
				state[idx] = 2;
			}
		}
	}
	if (names.HasOverflow() || paths.HasOverflow()) {
		*err = "SaveDbFormat: name/path arena exceeds the 4 GiB offset limit";
		return false;
	}

	const unsigned hw = HardwareThreads();
	const unsigned thread_a = (hw >= 2) ? hw / 2 : 1;
	const unsigned thread_b = (hw >= 2) ? (hw - thread_a) : 1;
	std::vector<std::uint32_t> folder_order(NF);
	std::vector<std::uint32_t> file_order(NFL);
	std::vector<std::uint32_t> path_ci_rank(NF, 0);
	{
		std::iota(folder_order.begin(), folder_order.end(), 0u);
		std::iota(file_order.begin(), file_order.end(), 0u);
		auto folder_name_less = [&](std::uint32_t a, std::uint32_t b) {
			const int c = CompareCollateStream(name_of(a), name_of(b), false);
			if (c != 0) {
				return c < 0;
			}
			return a < b;
		};
		auto file_name_less = [&](std::uint32_t a, std::uint32_t b) {
			const FileRec& fa = files[a];
			const FileRec& fb = files[b];
			const int c = CompareCollateStream(names.Get(fa.m_ulNameOff, fa.m_ulNameLen),
											   names.Get(fb.m_ulNameOff, fb.m_ulNameLen), false);
			if (c != 0) {
				return c < 0;
			}
			return a < b;
		};
		std::vector<std::uint32_t> scratch_a;
		std::vector<std::uint32_t> scratch_b;
		std::thread name_thread(
			[&]() { SortIndicesParallel(&folder_order, folder_name_less, 1, &scratch_a); });
		std::thread file_thread(
			[&]() { SortIndicesParallel(&file_order, file_name_less, thread_a, &scratch_b); });

		{
			std::vector<std::uint32_t> order(NF);
			std::iota(order.begin(), order.end(), 0u);
			auto path_less = [&](std::uint32_t a, std::uint32_t b) {
				const int c =
					CompareCollateStream(path_of(folder_order[a]), path_of(folder_order[b]), false);
				if (c != 0) {
					return c < 0;
				}
				return a < b;
			};

			name_thread.join();
			std::vector<std::uint32_t> scratch_c;
			SortIndicesParallel(&order, path_less, thread_b, &scratch_c);
			std::uint32_t rank = 0;
			for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(NF); ++i) {
				if (i != 0) {
					const std::string_view pa = path_of(folder_order[order[i - 1]]);
					const std::string_view pb = path_of(folder_order[order[i]]);
					if (CompareCollateStream(pa, pb, false) != 0) {
						++rank;
					}
				}
				path_ci_rank[order[i]] = rank + 1;
			}
		}
		file_thread.join();
	}
	std::vector<std::uint32_t> folder_final(NF);
	for (std::uint32_t f = 0; f < NF; ++f) {
		folder_final[folder_order[f]] = f;
	}

	auto final_name = [&](std::uint32_t f) { return name_of(folder_order[f]); };
	auto final_frn = [&](std::uint32_t f) { return folders[folder_order[f]].m_ullFrn; };
	auto final_date = [&](std::uint32_t f) { return folders[folder_order[f]].m_ullDate; };

	std::vector<std::uint32_t> f_parent(NF, kInvalidIndex);
	for (std::uint32_t f = 0; f < NF; ++f) {
		const std::int32_t p = folders[folder_order[f]].m_nParent;

		f_parent[f] = (p < 0) ? static_cast<std::uint32_t>(NF + folders[folder_order[f]].m_ulVolume)
							  : folder_final[static_cast<std::size_t>(p)];
	}
	std::vector<std::uint32_t> f_top(NF, kInvalidIndex);
	{
		std::vector<std::uint32_t> chain;
		for (std::uint32_t f = 0; f < NF; ++f) {
			if (f_top[f] != kInvalidIndex) {
				continue;
			}
			chain.clear();
			std::uint32_t cur = f;
			while (f_top[cur] == kInvalidIndex) {
				chain.push_back(cur);
				const std::uint32_t p = f_parent[cur];
				if (p >= NF) {
					f_top[cur] = cur;
					break;
				}
				cur = p;
			}
			const std::uint32_t t = f_top[cur];
			for (std::uint32_t c : chain) {
				if (f_top[c] == kInvalidIndex) {
					f_top[c] = t;
				}
			}
		}
	}

	struct PathWeights {
		std::vector<std::uint32_t> m_vecW;
	};
	auto build_path_weights_cs = [&](std::uint32_t final_folder, std::vector<std::uint32_t>* out) {
		out->clear();
		std::vector<std::uint32_t> chain;
		std::uint32_t cur = folder_order[final_folder];
		while (true) {
			chain.push_back(cur);
			const std::int32_t p = folders[cur].m_nParent;
			if (p < 0 || static_cast<std::size_t>(p) >= NF) {
				break;
			}
			cur = static_cast<std::uint32_t>(p);
		}
		for (std::size_t i = chain.size(); i-- > 0;) {
			const std::string_view nm = name_of(chain[i]);
			std::size_t pos = 0;
			std::uint32_t w = 0;
			while (NextCollateWeight(reinterpret_cast<const std::uint8_t*>(nm.data()), nm.size(),
									 &pos, kCollateCS, &w))
			{
				out->push_back(w);
			}
			if (i != 0) {
				out->push_back(92);
			}
		}
	};
	auto compare_parent_path_cs = [&](std::uint32_t parent_a, std::uint32_t parent_b) -> int {
		const bool empty_a = (parent_a >= NF);
		const bool empty_b = (parent_b >= NF);
		if (empty_a && empty_b) {
			return 0;
		}
		if (empty_a) {
			return -1;
		}
		if (empty_b) {
			return 1;
		}
		std::vector<std::uint32_t> wa;
		std::vector<std::uint32_t> wb;
		build_path_weights_cs(parent_a, &wa);
		build_path_weights_cs(parent_b, &wb);
		const std::size_t n = (std::min)(wa.size(), wb.size());
		for (std::size_t i = 0; i < n; ++i) {
			if (wa[i] != wb[i]) {
				return wa[i] < wb[i] ? -1 : 1;
			}
		}
		if (wa.size() < wb.size()) {
			return -1;
		}
		if (wa.size() > wb.size()) {
			return 1;
		}
		return 0;
	};

	paths.Release();

	auto file_name = [&](std::uint32_t f) {
		const FileRec& r = files[file_order[f]];
		return names.Get(r.m_ulNameOff, r.m_ulNameLen);
	};
	auto file_parent_final = [&](std::uint32_t f) {
		return folder_final[static_cast<std::size_t>(files[file_order[f]].m_ulParent)];
	};
	auto file_frn = [&](std::uint32_t f) { return files[file_order[f]].m_ullFrn; };
	auto file_size = [&](std::uint32_t f) { return files[file_order[f]].m_ullSize; };
	auto file_date = [&](std::uint32_t f) { return files[file_order[f]].m_ullDate; };

	const auto t_collect = Clock::now();

	std::wstring tmp_path = path + L".tmp";
	FileBuffer out;
	if (!out.Open(tmp_path, err)) {
		return false;
	}

	std::vector<std::uint32_t> t1(NF);
	std::vector<std::uint32_t> a0(NF);
	std::vector<std::uint32_t> a1(NF);
	std::vector<std::uint32_t> a2(NFL);
	std::vector<std::uint32_t> a3(NFL);
	std::vector<std::uint32_t> a4(NFL);
	std::vector<std::uint32_t> scratch1;
	std::vector<std::uint32_t> scratch2;

	auto make_folder_arrays = [&]() {
		std::iota(t1.begin(), t1.end(), 0u);
		auto t1_less = [&](std::uint32_t a, std::uint32_t b) {
			const std::uint64_t fa = final_frn(a), fb = final_frn(b);
			if (fa != fb) {
				return fa < fb;
			}
			return a < b;
		};
		SortIndicesParallel(&t1, t1_less, 1, &scratch1);

		std::iota(a1.begin(), a1.end(), 0u);

		auto a1_less = [&](std::uint32_t a, std::uint32_t b) {
			const std::uint64_t da = final_date(a), db = final_date(b);
			if (da != db) {
				return da < db;
			}
			return a < b;
		};
		SortIndicesParallel(&a1, a1_less, 1, &scratch1);

		std::iota(a0.begin(), a0.end(), 0u);
		auto a0_less = [&](std::uint32_t a, std::uint32_t b) {
			const std::uint32_t ra = (f_parent[a] >= NF) ? 0u : path_ci_rank[f_parent[a]];
			const std::uint32_t rb = (f_parent[b] >= NF) ? 0u : path_ci_rank[f_parent[b]];
			if (ra != rb) {
				return ra < rb;
			}
			int c = CompareCollateStream(final_name(a), final_name(b), false);
			if (c != 0) {
				return c < 0;
			}
			if (f_parent[a] != f_parent[b]) {
				c = compare_parent_path_cs(f_parent[a], f_parent[b]);
				if (c != 0) {
					return c < 0;
				}
			}
			c = CompareCollateStream(final_name(a), final_name(b), true);
			if (c != 0) {
				return c < 0;
			}
			c = CompareRawBytes(final_name(a), final_name(b));
			if (c != 0) {
				return c < 0;
			}
			if (f_top[a] != f_top[b]) {
				return f_top[a] < f_top[b];
			}

			return a < b;
		};
		SortIndicesParallel(&a0, a0_less, 1, &scratch1);
	};

	auto make_a2 = [&]() {
		auto rank_of = [&](std::uint32_t i) { return path_ci_rank[file_parent_final(i)] - 1u; };
		auto rest_less = [&](std::uint32_t a, std::uint32_t b) {
			int c = CompareCollateStream(file_name(a), file_name(b), false);
			if (c != 0) {
				return c < 0;
			}
			const std::uint32_t pa = file_parent_final(a);
			const std::uint32_t pb = file_parent_final(b);
			if (pa != pb) {
				c = compare_parent_path_cs(pa, pb);
				if (c != 0) {
					return c < 0;
				}
			}
			c = CompareCollateStream(file_name(a), file_name(b), true);
			if (c != 0) {
				return c < 0;
			}
			c = CompareRawBytes(file_name(a), file_name(b));
			if (c != 0) {
				return c < 0;
			}
			const std::uint32_t ta = f_top[file_parent_final(a)];
			const std::uint32_t tb = f_top[file_parent_final(b)];
			if (ta != tb) {
				return ta < tb;
			}

			return a < b;
		};
		std::iota(a2.begin(), a2.end(), 0u);
		std::uint32_t max_rank = 0;
		for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(NFL); ++i) {
			const std::uint32_t r = rank_of(i);
			if (r > max_rank) {
				max_rank = r;
			}
		}
		SortByRankBuckets(&a2, max_rank, rank_of, rest_less, 2);
	};

	auto make_a3 = [&]() {
		std::vector<std::uint32_t> scratch_local;
		std::iota(a3.begin(), a3.end(), 0u);

		auto a3_less = [&](std::uint32_t a, std::uint32_t b) {
			const std::uint64_t sa = file_size(a), sb = file_size(b);
			if (sa != sb) {
				return sa < sb;
			}
			return a < b;
		};
		SortIndicesParallel(&a3, a3_less, 2, &scratch_local);
	};

	auto make_a4 = [&]() {
		std::vector<std::uint32_t> scratch_local;
		std::iota(a4.begin(), a4.end(), 0u);
		auto a4_less = [&](std::uint32_t a, std::uint32_t b) {
			const std::uint64_t da = file_date(a), db = file_date(b);
			if (da != db) {
				return da < db;
			}
			return a < b;
		};
		SortIndicesParallel(&a4, a4_less, 2, &scratch_local);
	};

	auto fut_folder = std::async(std::launch::async, make_folder_arrays);
	auto fut_a2 = std::async(std::launch::async, make_a2);
	auto fut_a3 = std::async(std::launch::async, make_a3);
	auto fut_a4 = std::async(std::launch::async, make_a4);

	out.PutU32(kWriteMagic);
	out.PutU32(kWriteVersion);
	out.PutU32(kWriteStructureFlags);
	out.PutU32(static_cast<std::uint32_t>(NF));
	out.PutU32(static_cast<std::uint32_t>(NFL));

	out.PutVarLen(volume_count);
	for (const VolumeRec& v : volumes) {
		out.PutVarLen(v.m_ulType);
		out.PutU8(0);
		out.PutStr(v.m_strVolumePath);
		out.PutStr(v.m_strLabel);
		out.PutStr("");
		out.PutStr("");
		out.PutU64(v.m_ullQ1);
		out.PutU64(v.m_ullQ2);
	}

	out.PutU8(0);
	out.PutVarLen(0);
	out.PutVarLen(0);
	out.PutVarLen(0);

	st.header_end = out.GetWritten();
	st.folder_parent_off = st.header_end;

	for (std::uint32_t f = 0; f < NF; ++f) {
		out.PutU32(f_parent[f]);
	}

	st.folder_pool_off = out.GetWritten();
	{
		std::string prev;
		for (std::uint32_t f = 0; f < NF; ++f) {
			EncodePoolName(&out, final_name(f), &prev);
			out.PutU64(final_date(f));
			out.PutU64(final_frn(f));
		}
	}

	st.file_pool_off = out.GetWritten();
	{
		std::string prev;
		for (std::uint32_t f = 0; f < NFL; ++f) {
			out.PutU32(file_parent_final(f));
			EncodePoolName(&out, file_name(f), &prev);
			out.PutU64(file_size(f));
			out.PutU64(file_date(f));
		}
	}

	st.tail_start = out.GetWritten();
	const std::uint32_t nfold = CountFolderArrays(kWriteStructureFlags);
	const std::uint32_t nfile = CountFileArrays(kWriteStructureFlags);
	st.tail_folder_arrays = nfold;
	st.tail_file_arrays = nfile;

	auto put_u32_array = [&](const std::vector<std::uint32_t>& values) {
		out.PutBytes(values.data(), values.size() * sizeof(std::uint32_t));
	};
	fut_folder.get();
	out.PutU32(static_cast<std::uint32_t>(NF));
	put_u32_array(t1);
	out.PutU32(0);

	if constexpr ((kWriteStructureFlags & 0x2000u) != 0) {
		put_u32_array(a0);
	}
	if constexpr ((kWriteStructureFlags & 0x0400u) != 0) {
		put_u32_array(a1);
	}

	if constexpr ((kWriteStructureFlags & 0x2000u) != 0) {
		fut_a2.get();
		put_u32_array(a2);
	}
	if constexpr ((kWriteStructureFlags & 0x0100u) != 0) {
		fut_a3.get();
		put_u32_array(a3);
	}
	if constexpr ((kWriteStructureFlags & 0x0400u) != 0) {
		fut_a4.get();
		put_u32_array(a4);
	}
	st.bytes = out.GetWritten();

	const auto t_write = Clock::now();

	std::string io_err;
	if (!out.Close(&io_err)) {
		::DeleteFileW(tmp_path.c_str());
		*err = "SaveDbFormat: failed to write the temporary file: " + io_err;
		return false;
	}
	if (!::MoveFileExW(tmp_path.c_str(), path.c_str(),
					   MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
	{
		const DWORD dwCode = ::GetLastError();
		::DeleteFileW(tmp_path.c_str());
		*err = "SaveDbFormat: MoveFileExW failed to replace the target: " + Win32ErrorText(dwCode);
		return false;
	}

	st.volumes = volume_count;
	st.folders = NF;
	st.files = NFL;
	st.unknown_volume = unknown_volume;
	st.collect_ms = ms_between(t_begin, t_collect);
	st.sort_ms = ms_between(t_collect, t_write);
	st.write_ms = ms_between(t_write, Clock::now());
	if (stats != nullptr) {
		*stats = st;
	}
	return true;
}

}

bool SaveDbFormat(const ev::index::Index& index, const std::wstring& path, WriteStats* stats,
				  std::string* err)
{
	std::string local_error;
	std::string* out_err = (err != nullptr) ? err : &local_error;
	out_err->clear();
	if (stats != nullptr) {
		*stats = WriteStats{};
	}
	try {
		return SaveDbFormatImpl(index, path, stats, out_err);
	} catch (const std::exception& e) {
		*out_err = std::string("SaveDbFormat: exception: ") + e.what();
	} catch (...) {
		*out_err = "SaveDbFormat: unknown exception";
	}
	return false;
}

}
