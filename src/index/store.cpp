#include "ev/index.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <numeric>
#include <shared_mutex>
#include <shlwapi.h>

#include <unordered_map>
#include <utility>

#pragma comment(lib, "shlwapi.lib")

namespace ev::index {
namespace {

constexpr uint64_t kIndexMask = 0x0000FFFFFFFFFFFFull;
constexpr uint64_t kRootFrnIndex = 5;
constexpr size_t kMaxPathDepth = 512;

constexpr uint32_t kNoNode = 0xFFFFFFFFu;
constexpr uint32_t kArenaNone = 0xFFFFFFFFu;
constexpr uint32_t kDeadFlag = 0x80000000u;

constexpr uint32_t kExcludedFlag = 0x40000000u;
constexpr uint32_t kTombstone = 0xFFFFFFFEu;
constexpr uint32_t kArenaChunkBits = 19;
constexpr uint32_t kArenaChunkSize = 1u << kArenaChunkBits;
constexpr uint32_t kArenaChunkMask = kArenaChunkSize - 1;

constexpr size_t kMaxStoredChars = 0xFFFF;

constexpr uint64_t kMaxAlias = 0xFFFFFFFEull;

bool MapStringLocale(const wchar_t* src, int src_len, wstring* out)
{
	const int need = ::LCMapStringW(0, LCMAP_UPPERCASE, src, src_len, nullptr, 0);
	if (need <= 0) {
		return false;
	}
	out->assign(static_cast<size_t>(need), L'\0');
	const int got = ::LCMapStringW(0, LCMAP_UPPERCASE, src, src_len, out->data(), need);
	if (got <= 0) {
		return false;
	}
	out->resize(static_cast<size_t>(got));
	return true;
}

wchar_t FoldCharFallback(wchar_t c)
{
	if (c < 0x80) {
		if (c >= L'a' && c <= L'z') {
			return static_cast<wchar_t>(c - 0x20);
		}
		return c;
	}
	if (c >= 0x00E0 && c <= 0x00FE && c != 0x00F7) {
		return static_cast<wchar_t>(c - 0x20);
	}
	if (c >= 0x0100 && c <= 0x017F) {
		if (c == 0x0131) {
			return L'I';
		}
		if (c == 0x017F) {
			return L'S';
		}
		return (c & 1) ? static_cast<wchar_t>(c - 1) : c;
	}
	if (c == 0x03C2) {
		return 0x03A3;
	}
	if (c >= 0x03B1 && c <= 0x03C9) {
		return static_cast<wchar_t>(c - 0x20);
	}
	if (c >= 0x0430 && c <= 0x044F) {
		return static_cast<wchar_t>(c - 0x20);
	}
	if (c >= 0x0450 && c <= 0x045F) {
		return static_cast<wchar_t>(c - 0x50);
	}
	return c;
}

}

wchar_t FoldChar(wchar_t c)
{
	if (c < 0x80) {
		if (c >= L'a' && c <= L'z') {
			return static_cast<wchar_t>(c - 0x20);
		}
		return c;
	}
	static std::mutex mu;
	static std::unordered_map<wchar_t, wchar_t> cache;
	{
		std::lock_guard<std::mutex> lock(mu);
		auto it = cache.find(c);
		if (it != cache.end()) {
			return it->second;
		}
	}
	wstring mapped;
	wchar_t result = FoldCharFallback(c);
	if (MapStringLocale(&c, 1, &mapped) && !mapped.empty()) {
		result = mapped[0];
	}
	std::lock_guard<std::mutex> lock(mu);
	cache.emplace(c, result);
	return result;
}

wstring FoldText(wstring_view s)
{
	if (s.empty()) {
		return {};
	}
	wstring out;
	if (MapStringLocale(s.data(), static_cast<int>(s.size()), &out)) {
		return out;
	}
	out.resize(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		out[i] = FoldChar(s[i]);
	}
	return out;
}

bool FoldLess(wstring_view a, wstring_view b)
{
	const int r = ::CompareStringW(0x409, NORM_IGNORECASE, a.data(), static_cast<int>(a.size()),
								   b.data(), static_cast<int>(b.size()));
	return r == CSTR_LESS_THAN;
}

namespace {

class StrArena {
	public:
	StrArena()
	{
		NewChunk();
		m_vecChunks.back().get()[0] = L'\0';
		m_ulUsed = 1;
	}

	uint32_t Add(wstring_view s)
	{
		if (s.empty()) {
			return 0;
		}
		const uint32_t need = static_cast<uint32_t>(s.size()) + 1;
		if (need > kArenaChunkSize) {
			return 0;
		}
		if (m_ulUsed + need > kArenaChunkSize) {
			NewChunk();
		}
		const uint32_t chunk = static_cast<uint32_t>(m_vecChunks.size() - 1);
		const uint32_t off = m_ulUsed;
		wchar_t* p = m_vecChunks.back().get() + m_ulUsed;
		std::memcpy(p, s.data(), s.size() * sizeof(wchar_t));
		p[s.size()] = L'\0';
		m_ulUsed += need;
		return (chunk << kArenaChunkBits) | off;
	}

	const wchar_t* At(uint32_t off) const
	{
		return m_vecChunks[off >> kArenaChunkBits].get() + (off & kArenaChunkMask);
	}

	private:
	void NewChunk()
	{
		m_vecChunks.emplace_back(std::unique_ptr<wchar_t[]>(new wchar_t[kArenaChunkSize]));
		m_ulUsed = 0;
	}

	std::vector<std::unique_ptr<wchar_t[]>> m_vecChunks;
	uint32_t m_ulUsed = 0;
};

class FrnMap {
	public:
	void Clear()
	{
		m_vecKeys.clear();
		m_vecVals.clear();
		m_nLive = 0;
		m_nTombstones = 0;
	}

	void Reserve(size_t expected)
	{
		size_t cap = 16;
		while (cap * 3 / 4 < expected + 1) {
			cap <<= 1;
		}
		if (cap > m_vecVals.size()) {
			Rehash(cap);
		}
	}

	uint32_t Find(uint64_t key) const
	{
		if (m_vecVals.empty()) {
			return kNoNode;
		}
		const size_t mask = m_vecVals.size() - 1;
		size_t i = static_cast<size_t>(Hash(key)) & mask;
		for (;;) {
			const uint32_t v = m_vecVals[i];
			if (v == kNoNode) {
				return kNoNode;
			}
			if (v != kTombstone && m_vecKeys[i] == key) {
				return v;
			}
			i = (i + 1) & mask;
		}
	}

	void Insert(uint64_t key, uint32_t value)
	{
		if (m_vecVals.empty()) {
			Rehash(16);
		}
		if ((m_nLive + m_nTombstones + 1) * 4 >= m_vecVals.size() * 3) {
			Rehash(m_vecVals.size() * 2);
		}
		InsertNoGrow(key, value);
	}

	void Erase(uint64_t key, uint32_t expect)
	{
		if (m_vecVals.empty()) {
			return;
		}
		const size_t mask = m_vecVals.size() - 1;
		size_t i = static_cast<size_t>(Hash(key)) & mask;
		for (;;) {
			const uint32_t v = m_vecVals[i];
			if (v == kNoNode) {
				return;
			}
			if (v != kTombstone && m_vecKeys[i] == key) {
				if (v == expect) {
					m_vecVals[i] = kTombstone;
					--m_nLive;
					++m_nTombstones;
				}
				return;
			}
			i = (i + 1) & mask;
		}
	}

	size_t size() const { return m_nLive; }

	private:
	static uint64_t Hash(uint64_t x)
	{
		x ^= x >> 33;
		x *= 0xff51afd7ed558ccdull;
		x ^= x >> 33;
		x *= 0xc4ceb9fe1a85ec53ull;
		x ^= x >> 33;
		return x;
	}

	void InsertNoGrow(uint64_t key, uint32_t value)
	{
		const size_t mask = m_vecVals.size() - 1;
		size_t i = static_cast<size_t>(Hash(key)) & mask;
		size_t first_tomb = static_cast<size_t>(-1);
		for (;;) {
			const uint32_t v = m_vecVals[i];
			if (v == kTombstone) {
				if (first_tomb == static_cast<size_t>(-1)) {
					first_tomb = i;
				}
			} else if (v == kNoNode) {
				const size_t slot = (first_tomb == static_cast<size_t>(-1)) ? i : first_tomb;
				m_vecKeys[slot] = key;
				m_vecVals[slot] = value;
				if (first_tomb != static_cast<size_t>(-1)) {
					--m_nTombstones;
				}
				++m_nLive;
				return;
			} else if (m_vecKeys[i] == key) {
				m_vecVals[i] = value;
				return;
			}
			i = (i + 1) & mask;
		}
	}

	void Rehash(size_t cap)
	{
		std::vector<uint64_t> old_keys = std::move(m_vecKeys);
		std::vector<uint32_t> old_vals = std::move(m_vecVals);
		m_vecKeys.assign(cap, 0);
		m_vecVals.assign(cap, kNoNode);
		m_nLive = 0;
		m_nTombstones = 0;
		for (size_t i = 0; i < old_vals.size(); ++i) {
			if (old_vals[i] == kNoNode || old_vals[i] == kTombstone) {
				continue;
			}
			InsertNoGrow(old_keys[i], old_vals[i]);
		}
	}

	std::vector<uint64_t> m_vecKeys;
	std::vector<uint32_t> m_vecVals;
	size_t m_nLive = 0;
	size_t m_nTombstones = 0;
};

}

struct Index::Impl {

	struct Node {
		uint64_t m_ullFrn = 0;
		uint64_t m_ullParentFrn = 0;
		uint64_t m_ullSize = 0;
		uint64_t m_ullDateModified = 0;
		uint64_t m_ullDateCreated = 0;
		uint32_t m_ulVolumeId = 0;
		uint32_t m_ulFlags = 0;
		uint32_t m_ulAttributes = 0;
		uint32_t m_ulAlias = 0;
		uint32_t m_ulParentIdx = kNoNode;
		uint32_t m_ulNameOff = 0;
		uint32_t m_ulKeyOff = 0;
		uint32_t m_ulPathOff = kArenaNone;
		uint32_t m_ulPathLen = 0;
		uint32_t m_ulChildHead = kNoNode;
		uint32_t m_ulSibling = kNoNode;
		uint16_t m_ulNameLen = 0;
		uint16_t m_ulKeyLen = 0;
	};
	static_assert(sizeof(Node) == 88, "Node layout must stay 88 bytes (M2-A memory target)");

	mutable std::shared_mutex m_Mu;

	vector<Volume> m_vecVolumes;
	vector<Node> m_vecNodes;
	mutable vector<uint32_t> m_vecOrder;
	mutable std::mutex m_MuOrder;
	mutable std::atomic<bool> m_bOrderDirty{false};
	size_t m_nLiveCount = 0;
	StrArena m_Arena;
	FrnMap m_FrnMap;
	std::unordered_map<uint64_t, std::vector<uint32_t>> m_AliasMap;
	bool m_bBulk = false;
	size_t m_nAliasCount = 0;
	uint64_t m_ullGeneration = 0;

	mutable std::mutex m_MuNameLookup;
	struct NameLookupEntry {
		uint64_t key;
		uint32_t node;
	};
	mutable std::vector<NameLookupEntry> m_vecNameTable;
	mutable size_t m_nNameTableCount = 0;
	mutable std::atomic<bool> m_bNameLookupDirty{true};
	std::atomic<bool> m_bNameLookupEnabled{false};

	struct ExcludeFilter {
		bool m_bEnabled = false;
		bool m_bExcludeHidden = false;
		bool m_bExcludeSystem = false;
		vector<wstring> m_vecPrefixes;
		vector<wstring> m_vecFilePatterns;
	};
	ExcludeFilter m_Exclude;
	size_t m_nExcludedCount = 0;

	void MarkNameLookupDirty() { m_bNameLookupDirty.store(true, std::memory_order_relaxed); }
	void NameLookupRawInsert(uint64_t key, uint32_t node) const;
	void NameLookupGrow() const;
	void NameLookupInsertNode(uint32_t idx) const;
	void EnsureNameLookup() const;
	void EnsureOrder() const;
	bool FindByParentNameImpl(uint32_t volume_id, uint64_t parent_frn, wstring_view name,
							  FileEntry* out) const;

	bool Dead(const Node& n) const { return (n.m_ulFlags & kDeadFlag) != 0; }
	bool Excluded(const Node& n) const { return (n.m_ulFlags & kExcludedFlag) != 0; }
	uint32_t PublicFlags(const Node& n) const { return n.m_ulFlags & ~(kDeadFlag | kExcludedFlag); }
	wstring_view Name(const Node& n) const
	{
		return wstring_view(m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
	}
	wstring_view Key(const Node& n) const
	{
		return wstring_view(m_Arena.At(n.m_ulKeyOff), n.m_ulKeyLen);
	}

	static bool PathUnderPrefix(wstring_view path, wstring_view prefix)
	{
		if (prefix.empty() || path.size() < prefix.size()) {
			return false;
		}
		if (::_wcsnicmp(path.data(), prefix.data(), prefix.size()) != 0) {
			return false;
		}
		return path.size() == prefix.size() || path[prefix.size()] == L'\\';
	}

	bool NameMatchesPatterns(const Node& n) const
	{
		const wstring_view name = Name(n);
		for (const wstring& pattern : m_Exclude.m_vecFilePatterns) {
			if (::PathMatchSpecW(name.data(), pattern.c_str())) {
				return true;
			}
		}
		return false;
	}

	bool PathExcludedView(wstring_view path) const
	{
		for (const wstring& prefix : m_Exclude.m_vecPrefixes) {
			if (PathUnderPrefix(path, prefix)) {
				return true;
			}
		}
		return false;
	}

	bool ComputeNodeExcluded(uint32_t idx) const
	{
		if (!m_Exclude.m_bEnabled) {
			return false;
		}
		const Node& n = m_vecNodes[idx];
		if (m_Exclude.m_bExcludeHidden && (n.m_ulAttributes & FILE_ATTRIBUTE_HIDDEN) != 0) {
			return true;
		}
		if (m_Exclude.m_bExcludeSystem && (n.m_ulAttributes & FILE_ATTRIBUTE_SYSTEM) != 0) {
			return true;
		}
		if (!m_Exclude.m_vecFilePatterns.empty() && !IsDir(n) && NameMatchesPatterns(n)) {
			return true;
		}
		if (m_Exclude.m_vecPrefixes.empty()) {
			return false;
		}
		if (n.m_ulPathOff != kArenaNone) {
			return PathExcludedView(wstring_view(m_Arena.At(n.m_ulPathOff), n.m_ulPathLen));
		}
		wstring scratch;
		bool orphan = false;
		ComposePath(idx, &scratch, &orphan);
		return PathExcludedView(scratch);
	}

	void SetNodeExcludedBit(uint32_t idx, bool excluded)
	{
		const bool was = Excluded(m_vecNodes[idx]);
		if (excluded) {
			m_vecNodes[idx].m_ulFlags |= kExcludedFlag;
			if (!was) {
				++m_nExcludedCount;
			}
		} else {
			m_vecNodes[idx].m_ulFlags &= ~kExcludedFlag;
			if (was && m_nExcludedCount > 0) {
				--m_nExcludedCount;
			}
		}
	}

	void RefreshAllExcludedFlags()
	{
		m_nExcludedCount = 0;
		for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
			if (Dead(m_vecNodes[i])) {
				continue;
			}
			if (ComputeNodeExcluded(i)) {
				m_vecNodes[i].m_ulFlags |= kExcludedFlag;
				++m_nExcludedCount;
			} else {
				m_vecNodes[i].m_ulFlags &= ~kExcludedFlag;
			}
		}
	}

	void RefreshSubtreeExcludedFlags(uint32_t root_idx)
	{
		vector<uint32_t> stack;
		stack.push_back(root_idx);
		size_t guard = 0;
		const size_t limit = m_vecNodes.size() + 1024;
		while (!stack.empty() && guard++ < limit) {
			const uint32_t idx = stack.back();
			stack.pop_back();
			if (Dead(m_vecNodes[idx])) {
				continue;
			}
			SetNodeExcludedBit(idx, ComputeNodeExcluded(idx));
			for (uint32_t c = m_vecNodes[idx].m_ulChildHead; c != kNoNode;) {
				const uint32_t next = m_vecNodes[c].m_ulSibling;
				if (c != idx) {
					stack.push_back(c);
				}
				c = next;
			}
		}
	}

	bool HasVisibleChild(uint32_t idx) const
	{
		for (uint32_t c = m_vecNodes[idx].m_ulChildHead; c != kNoNode;) {
			if (c != idx && !Dead(m_vecNodes[c]) && !Excluded(m_vecNodes[c])) {
				return true;
			}
			c = m_vecNodes[c].m_ulSibling;
		}
		return false;
	}

	static uint64_t IndexKey(uint32_t volume_id, uint64_t frn)
	{
		return (static_cast<uint64_t>(volume_id) << 48) | (frn & kIndexMask);
	}

	wstring RootPathOf(uint32_t volume_id) const
	{
		wstring rp;
		if (volume_id < m_vecVolumes.size()) {
			const Volume& v = m_vecVolumes[volume_id];
			rp = (v.root_path[0] ? wstring(v.root_path) : wstring(v.mount_path));
			if (!rp.empty() && rp.back() != L'\\') {
				rp += L'\\';
			}
		} else {
			rp = L"?\\";
		}
		return rp;
	}

	bool IsRootNode(const Node& n) const
	{
		return ((n.m_ulFlags & kEntryVolumeRoot) != 0
			|| n.m_ullParentFrn == n.m_ullFrn
			|| (n.m_ullFrn & kIndexMask) == kRootFrnIndex);
	}

	bool IsDir(const Node& n) const { return (n.m_ulFlags & kEntryDirectory) != 0; }

	wstring OrphanPath(const Node& n) const
	{
		wstring rp = RootPathOf(n.m_ulVolumeId);
		if (rp.empty() || rp.back() != L'\\') {
			rp += L'\\';
		}
		rp += L"[orphan]\\";
		rp.append(m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
		return rp;
	}

	static void AppendSeparator(wstring* path)
	{
		if (!path->empty() && path->back() != L'\\') {
			path->push_back(L'\\');
		}
	}

	void FillEntry(uint32_t idx, FileEntry* out, wstring* scratch) const;

	void ComposePath(uint32_t idx, wstring* out, bool* orphan) const;

	size_t LowerBound(wstring_view key) const
	{
		EnsureOrder();
		size_t lo = 0, hi = m_vecOrder.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const Node& n = m_vecNodes[m_vecOrder[mid]];
			if (Key(n) < key) {
				lo = mid + 1;
			} else {
				hi = mid;
			}
		}
		return lo;
	}

	void InsertOrder(uint32_t idx)
	{
		m_vecOrder.push_back(idx);
		m_bOrderDirty.store(true, std::memory_order_relaxed);
	}

	void EraseOrder(uint32_t idx)
	{
		(void)idx;
		m_bOrderDirty.store(true, std::memory_order_relaxed);
	}

	uint32_t FindParentIdx(uint32_t volume_id, uint64_t parent_frn) const
	{
		if (parent_frn == 0) {
			return kNoNode;
		}
		const uint32_t idx = m_FrnMap.Find(IndexKey(volume_id, parent_frn));
		if (idx == kNoNode || idx >= m_vecNodes.size() || Dead(m_vecNodes[idx])) {
			return kNoNode;
		}
		return idx;
	}

	void AttachToParent(uint32_t idx)
	{
		const uint32_t p = m_vecNodes[idx].m_ulParentIdx;
		if (p == kNoNode || p == idx || p >= m_vecNodes.size()) {
			m_vecNodes[idx].m_ulSibling = kNoNode;
			return;
		}
		m_vecNodes[idx].m_ulSibling = m_vecNodes[p].m_ulChildHead;
		m_vecNodes[p].m_ulChildHead = idx;
	}

	void DetachFromParent(uint32_t idx)
	{
		Node& n = m_vecNodes[idx];
		const uint32_t p = n.m_ulParentIdx;
		if (p != kNoNode && p != idx && p < m_vecNodes.size()) {
			if (m_vecNodes[p].m_ulChildHead == idx) {
				m_vecNodes[p].m_ulChildHead = n.m_ulSibling;
			} else {
				uint32_t cur = m_vecNodes[p].m_ulChildHead;
				size_t guard = 0;
				while (cur != kNoNode && guard++ < m_vecNodes.size()) {
					Node& cn = m_vecNodes[cur];
					if (cn.m_ulSibling == idx) {
						cn.m_ulSibling = n.m_ulSibling;
						break;
					}
					cur = cn.m_ulSibling;
				}
			}
		}
		n.m_ulSibling = kNoNode;
	}

	void RebuildSubtreePaths(uint32_t root_idx);

	void RebuildAllPaths();

	void RebuildFrnMap()
	{
		m_FrnMap.Clear();
		m_FrnMap.Reserve(m_vecNodes.size());
		m_AliasMap.clear();
		size_t aliases = 0;
		for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
			const Node& n = m_vecNodes[i];
			if (Dead(n)) {
				continue;
			}
			if (n.m_ulAlias == 0) {
				m_FrnMap.Insert(IndexKey(n.m_ulVolumeId, n.m_ullFrn), i);
			} else {
				m_AliasMap[IndexKey(n.m_ulVolumeId, n.m_ullFrn)].push_back(i);
				++aliases;
			}
		}
		m_nAliasCount = aliases;
	}

	void RebuildChildLinks()
	{
		for (Node& n : m_vecNodes) {
			n.m_ulChildHead = kNoNode;
			n.m_ulSibling = kNoNode;
		}
		for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
			Node& n = m_vecNodes[i];
			if (Dead(n)) {
				n.m_ulParentIdx = kNoNode;
				continue;
			}
			uint32_t p = FindParentIdx(n.m_ulVolumeId, n.m_ullParentFrn);
			if (p == i) {
				p = kNoNode;
			}
			n.m_ulParentIdx = p;
			if (p != kNoNode) {
				n.m_ulSibling = m_vecNodes[p].m_ulChildHead;
				m_vecNodes[p].m_ulChildHead = i;
			}
		}
	}

	bool SetName(Node* n, wstring_view name)
	{
		const uint32_t name_off = m_Arena.Add(name);
		wstring folded = FoldText(name);
		if (folded.size() > kMaxStoredChars) {
			return false;
		}
		uint32_t key_off = name_off;
		if (folded != name) {
			key_off = m_Arena.Add(folded);
		}
		n->m_ulNameOff = name_off;
		n->m_ulNameLen = static_cast<uint16_t>(name.size());
		n->m_ulKeyOff = key_off;
		n->m_ulKeyLen = static_cast<uint16_t>(folded.size());
		return true;
	}

	uint32_t InsertNode(uint32_t volume_id, const EntryUpdate& e)
	{
		Node n;
		n.m_ullFrn = e.frn;
		n.m_ulAlias = static_cast<uint32_t>(e.alias);
		n.m_ullParentFrn = e.parent_frn;
		n.m_ulVolumeId = volume_id;
		if (!SetName(&n, e.name)) {
			return kNoNode;
		}
		n.m_ulFlags = e.flags & ~kDeadFlag;
		n.m_ulAttributes = e.attributes;

		if (e.attributes != 0xFFFFFFFFu && (e.attributes & FILE_ATTRIBUTE_DIRECTORY)) {
			n.m_ulFlags |= kEntryDirectory;
		}
		if (e.attributes != 0xFFFFFFFFu && (e.attributes & FILE_ATTRIBUTE_HIDDEN)) {
			n.m_ulFlags |= kEntryHidden;
		}
		n.m_ullSize = e.size;
		n.m_ullDateModified = e.date_modified;
		n.m_ullDateCreated = e.date_created;
		if (!m_bBulk) {
			n.m_ulParentIdx = FindParentIdx(volume_id, e.parent_frn);
		}

		const uint32_t idx = static_cast<uint32_t>(m_vecNodes.size());
		m_vecNodes.push_back(n);
		++m_nLiveCount;
		if (e.alias == 0) {
			m_FrnMap.Insert(IndexKey(volume_id, e.frn), idx);
		} else {
			++m_nAliasCount;
			m_AliasMap[IndexKey(volume_id, e.frn)].push_back(idx);
		}
		if (!m_bBulk) {
			InsertOrder(idx);
			AttachToParent(idx);
			RebuildSubtreePaths(idx);
		}
		if (!m_bBulk) {
			NameLookupInsertNode(idx);
		}
		return idx;
	}

	vector<uint32_t> RemoveSingle(uint32_t idx)
	{
		const Node snapshot = m_vecNodes[idx];
		if (!m_bBulk) {
			EraseOrder(idx);
		}

		DetachFromParent(idx);
		if (snapshot.m_ulAlias == 0) {
			m_FrnMap.Erase(IndexKey(snapshot.m_ulVolumeId, snapshot.m_ullFrn), idx);
		} else {
			if (m_nAliasCount > 0) {
				--m_nAliasCount;
			}
			const uint64_t akey = IndexKey(snapshot.m_ulVolumeId, snapshot.m_ullFrn);
			auto it = m_AliasMap.find(akey);
			if (it != m_AliasMap.end()) {
				std::vector<uint32_t>& vec = it->second;
				vec.erase(std::remove(vec.begin(), vec.end(), idx), vec.end());
				if (vec.empty()) {
					m_AliasMap.erase(it);
				}
			}
		}

		vector<uint32_t> reparented;
		uint32_t c = m_vecNodes[idx].m_ulChildHead;
		m_vecNodes[idx].m_ulChildHead = kNoNode;
		while (c != kNoNode && reparented.size() < m_vecNodes.size()) {
			Node& cn = m_vecNodes[c];
			const uint32_t next = cn.m_ulSibling;
			cn.m_ullParentFrn = snapshot.m_ullParentFrn;
			reparented.push_back(c);
			c = next;
		}
		const uint32_t new_parent = snapshot.m_ulParentIdx;
		if (new_parent != kNoNode && new_parent != idx && new_parent < m_vecNodes.size()) {
			for (uint32_t child : reparented) {
				if (child == idx || Dead(m_vecNodes[child])) {
					continue;
				}
				m_vecNodes[child].m_ulParentIdx = new_parent;
				m_vecNodes[child].m_ulSibling = m_vecNodes[new_parent].m_ulChildHead;
				m_vecNodes[new_parent].m_ulChildHead = child;
			}
		} else {
			for (uint32_t child : reparented) {
				m_vecNodes[child].m_ulParentIdx = kNoNode;
			}
		}
		for (uint32_t child : reparented) {
			if (child == idx || Dead(m_vecNodes[child])) {
				continue;
			}
			NameLookupInsertNode(child);
		}

		if (Excluded(m_vecNodes[idx]) && m_nExcludedCount > 0) {
			--m_nExcludedCount;
		}
		if (!Dead(m_vecNodes[idx]) && m_nLiveCount > 0) {
			--m_nLiveCount;
		}
		m_vecNodes[idx].m_ulFlags &= ~kExcludedFlag;
		m_vecNodes[idx].m_ulFlags |= kDeadFlag;
		return reparented;
	}

	void RebuildOrder()
	{
		m_vecOrder.clear();
		m_vecOrder.reserve(m_vecNodes.size());
		for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
			if (!Dead(m_vecNodes[i])) {
				m_vecOrder.push_back(i);
			}
		}
		std::stable_sort(m_vecOrder.begin(), m_vecOrder.end(), [&](uint32_t a, uint32_t b) {
			const Node& na = m_vecNodes[a];
			const Node& nb = m_vecNodes[b];
			const wstring_view ka = Key(na);
			const wstring_view kb = Key(nb);
			if (ka != kb) {
				return ka < kb;
			}
			if (na.m_ulVolumeId != nb.m_ulVolumeId) {
				return na.m_ulVolumeId < nb.m_ulVolumeId;
			}
			if (na.m_ullFrn != nb.m_ullFrn) {
				return na.m_ullFrn < nb.m_ullFrn;
			}
			return na.m_ulAlias < nb.m_ulAlias;
		});
		m_nLiveCount = m_vecOrder.size();
		m_bOrderDirty.store(false, std::memory_order_relaxed);
	}
};

void Index::Impl::EnsureOrder() const
{
	if (!m_bOrderDirty.load(std::memory_order_relaxed)) {
		return;
	}
	std::lock_guard<std::mutex> lock(m_MuOrder);
	if (!m_bOrderDirty.load(std::memory_order_relaxed)) {
		return;
	}
	m_vecOrder.erase(std::remove_if(m_vecOrder.begin(), m_vecOrder.end(),
									[this](uint32_t idx) {
										return idx >= m_vecNodes.size() || Dead(m_vecNodes[idx]);
									}),
					 m_vecOrder.end());
	std::stable_sort(m_vecOrder.begin(), m_vecOrder.end(), [this](uint32_t a, uint32_t b) {
		const Node& na = m_vecNodes[a];
		const Node& nb = m_vecNodes[b];
		const wstring_view ka = Key(na);
		const wstring_view kb = Key(nb);
		if (ka != kb) {
			return ka < kb;
		}
		if (na.m_ulVolumeId != nb.m_ulVolumeId) {
			return na.m_ulVolumeId < nb.m_ulVolumeId;
		}
		if (na.m_ullFrn != nb.m_ullFrn) {
			return na.m_ullFrn < nb.m_ullFrn;
		}
		if (na.m_ulAlias != nb.m_ulAlias) {
			return na.m_ulAlias < nb.m_ulAlias;
		}
		return a < b;
	});
	m_vecOrder.erase(std::unique(m_vecOrder.begin(), m_vecOrder.end()), m_vecOrder.end());
	m_bOrderDirty.store(false, std::memory_order_relaxed);
}

void Index::Impl::ComposePath(uint32_t idx, wstring* out, bool* orphan) const
{
	// Root path as a view: ComposePath runs for every entry of every refresh, so
	// no temporary wstring is created per call.
	const auto root_view = [this](uint32_t volume_id) -> wstring_view {
		if (volume_id >= m_vecVolumes.size()) {
			return wstring_view(L"?\\");
		}
		const Volume& v = m_vecVolumes[volume_id];
		return v.root_path[0] ? wstring_view(v.root_path) : wstring_view(v.mount_path);
	};

	*orphan = false;
	const Node& n = m_vecNodes[idx];
	if (IsRootNode(n)) {
		*out = root_view(n.m_ulVolumeId);
		AppendSeparator(out);
		return;
	}

	uint32_t chain[kMaxPathDepth];
	size_t count = 0;
	uint32_t cur = idx;
	wstring_view wsvBase;
	wstring wstrOrphan;
	for (;;) {
		const Node& cn = m_vecNodes[cur];
		if (IsRootNode(cn)) {
			wsvBase = root_view(cn.m_ulVolumeId);
			break;
		}
		if (cn.m_ulPathOff != kArenaNone) {
			wsvBase = wstring_view(m_Arena.At(cn.m_ulPathOff), cn.m_ulPathLen);
			break;
		}
		if (cn.m_ulParentIdx == kNoNode
			|| cn.m_ulParentIdx == cur
			|| cn.m_ulParentIdx >= m_vecNodes.size())
		{

			wstrOrphan = OrphanPath(cn);
			wsvBase = wstrOrphan;
			if (cur == idx) {
				*orphan = true;
			}
			break;
		}
		if (count >= kMaxPathDepth) {
			wsvBase = root_view(cn.m_ulVolumeId);
			if (cur == idx) {
				*orphan = true;
			}
			break;
		}
		chain[count++] = cur;
		cur = cn.m_ulParentIdx;
	}
	out->assign(wsvBase.data(), wsvBase.size());
	for (size_t i = count; i-- > 0;) {
		const Node& cn = m_vecNodes[chain[i]];
		AppendSeparator(out);
		out->append(m_Arena.At(cn.m_ulNameOff), cn.m_ulNameLen);
	}
}

void Index::Impl::FillEntry(uint32_t idx, FileEntry* out, wstring* scratch) const
{
	const Node& n = m_vecNodes[idx];
	std::memset(out, 0, sizeof(*out));
	out->frn = n.m_ullFrn;
	out->parent_frn = n.m_ullParentFrn;
	out->name = const_cast<wchar_t*>(m_Arena.At(n.m_ulNameOff));
	out->name_len = n.m_ulNameLen;
	out->flags = PublicFlags(n);
	out->size = n.m_ullSize;
	out->date_modified = n.m_ullDateModified;
	out->date_created = n.m_ullDateCreated;
	out->attributes = n.m_ulAttributes;
	out->volume_id = n.m_ulVolumeId;
	out->alias = n.m_ulAlias;
	if (n.m_ulPathOff != kArenaNone) {
		out->path = const_cast<wchar_t*>(m_Arena.At(n.m_ulPathOff));
	} else {
		bool orphan = false;
		ComposePath(idx, scratch, &orphan);
		out->path = const_cast<wchar_t*>(scratch->c_str());
	}
	if (IsDir(n)) {

		out->empty_folder = (!IsRootNode(n) && !HasVisibleChild(idx));
	}
}

static uint64_t NameLookupHash(uint32_t volume_id, uint64_t parent_frn, const wchar_t* name,
							   uint16_t name_len)
{
	uint64_t h = 1469598103934665603ull;
	h = (h ^ parent_frn) * 1099511628211ull;
	h = (h ^ static_cast<uint64_t>(volume_id)) * 1099511628211ull;
	for (uint16_t i = 0; i < name_len; ++i) {
		h = (h ^ static_cast<uint64_t>(::towlower(static_cast<wint_t>(name[i])))) *
			1099511628211ull;
	}
	return h;
}

void Index::Impl::NameLookupRawInsert(uint64_t key, uint32_t node) const
{
	const size_t mask = m_vecNameTable.size() - 1;
	size_t i = static_cast<size_t>(key) & mask;
	while (m_vecNameTable[i].node != kNoNode) {
		i = (i + 1) & mask;
	}
	m_vecNameTable[i].key = key;
	m_vecNameTable[i].node = node;
	++m_nNameTableCount;
}

void Index::Impl::NameLookupGrow() const
{
	vector<NameLookupEntry> old;
	old.swap(m_vecNameTable);
	const size_t cap = old.empty() ? 1024 : old.size() * 2;
	m_vecNameTable.assign(cap, NameLookupEntry{0, kNoNode});
	m_nNameTableCount = 0;
	for (const NameLookupEntry& e : old) {
		if (e.node != kNoNode) {
			NameLookupRawInsert(e.key, e.node);
		}
	}
}

void Index::Impl::NameLookupInsertNode(uint32_t idx) const
{
	if (m_bNameLookupDirty.load(std::memory_order_relaxed)) {
		return;
	}
	if (idx >= m_vecNodes.size()) {
		return;
	}
	const Node& n = m_vecNodes[idx];
	if (Dead(n)) {
		return;
	}
	if (m_vecNameTable.empty()) {
		NameLookupGrow();
	}
	if ((m_nNameTableCount + 1) * 10 > m_vecNameTable.size() * 7) {
		NameLookupGrow();
	}
	NameLookupRawInsert(NameLookupHash(n.m_ulVolumeId, n.m_ullParentFrn, m_Arena.At(n.m_ulNameOff),
									  n.m_ulNameLen),
						idx);
}

void Index::Impl::EnsureNameLookup() const
{
	if (!m_bNameLookupDirty.load(std::memory_order_relaxed)) {
		return;
	}
	std::lock_guard<std::mutex> lock(m_MuNameLookup);
	if (!m_bNameLookupDirty.load(std::memory_order_relaxed)) {
		return;
	}
	size_t cap = 1024;
	while (cap * 7 / 10 <= m_vecNodes.size()) {
		cap <<= 1;
	}
	m_vecNameTable.assign(cap, NameLookupEntry{0, kNoNode});
	m_nNameTableCount = 0;
	for (uint32_t i = 0; i < static_cast<uint32_t>(m_vecNodes.size()); ++i) {
		const Node& n = m_vecNodes[i];
		if (Dead(n)) {
			continue;
		}
		NameLookupRawInsert(NameLookupHash(n.m_ulVolumeId, n.m_ullParentFrn, m_Arena.At(n.m_ulNameOff),
										   n.m_ulNameLen),
							i);
	}
	m_bNameLookupDirty.store(false, std::memory_order_relaxed);
}

bool Index::Impl::FindByParentNameImpl(uint32_t volume_id, uint64_t parent_frn, wstring_view name,
									   FileEntry* out) const
{
	EnsureNameLookup();
	const uint64_t key =
		NameLookupHash(volume_id, parent_frn, name.data(), static_cast<uint16_t>(name.size()));
	if (m_vecNameTable.empty()) {
		return false;
	}
	const size_t mask = m_vecNameTable.size() - 1;
	for (size_t i = static_cast<size_t>(key) & mask; m_vecNameTable[i].node != kNoNode;
		 i = (i + 1) & mask)
	{
		if (m_vecNameTable[i].key != key) {
			continue;
		}
		const uint32_t idx = m_vecNameTable[i].node;
		if (idx >= m_vecNodes.size()) {
			continue;
		}
		const Node& n = m_vecNodes[idx];
		if (Dead(n)) {
			continue;
		}
		if (n.m_ulVolumeId != volume_id) {
			continue;
		}
		if (n.m_ullParentFrn != parent_frn) {
			continue;
		}
		const wstring_view node_name = Name(n);
		if (node_name.size() != name.size()) {
			continue;
		}
		if (::_wcsnicmp(node_name.data(), name.data(), name.size()) != 0) {
			continue;
		}

		static thread_local wstring tls_path;
		FillEntry(idx, out, &tls_path);
		return true;
	}
	return false;
}

void Index::Impl::RebuildSubtreePaths(uint32_t root_idx)
{
	if (m_bBulk) {
		return;
	}
	vector<uint32_t> stack;
	stack.push_back(root_idx);
	wstring path;
	size_t guard = 0;
	const size_t limit = m_vecNodes.size() + 1024;
	while (!stack.empty() && guard++ < limit) {
		const uint32_t idx = stack.back();
		stack.pop_back();
		Node& n = m_vecNodes[idx];
		if (Dead(n)) {
			continue;
		}
		if (IsRootNode(n)) {
			n.m_ulFlags &= ~static_cast<uint32_t>(kEntryOrphan);
			path = RootPathOf(n.m_ulVolumeId);
			n.m_ulPathOff = m_Arena.Add(path);
			n.m_ulPathLen = static_cast<uint32_t>(path.size());
		} else if (IsDir(n)) {
			bool orphan = false;
			const uint32_t p = n.m_ulParentIdx;
			if (p == kNoNode || p == idx || p >= m_vecNodes.size()) {
				path = OrphanPath(n);
				orphan = true;
			} else {
				const Node& pn = m_vecNodes[p];
				if (pn.m_ulPathOff != kArenaNone) {
					path.assign(m_Arena.At(pn.m_ulPathOff), pn.m_ulPathLen);
					AppendSeparator(&path);
					path.append(m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
				} else {
					ComposePath(idx, &path, &orphan);
				}
			}
			if (orphan) {
				n.m_ulFlags |= kEntryOrphan;
			} else {
				n.m_ulFlags &= ~static_cast<uint32_t>(kEntryOrphan);
			}
			n.m_ulPathOff = m_Arena.Add(path);
			n.m_ulPathLen = static_cast<uint32_t>(path.size());
		}

		SetNodeExcludedBit(idx, ComputeNodeExcluded(idx));

		for (uint32_t c = n.m_ulChildHead; c != kNoNode;) {
			const Node& cn = m_vecNodes[c];
			const uint32_t next = cn.m_ulSibling;
			if (c != idx) {
				stack.push_back(c);
			}
			c = next;
		}
	}
}

void Index::Impl::RebuildAllPaths()
{

	vector<uint32_t> dirs;
	dirs.reserve(m_vecNodes.size() / 4 + 16);
	for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
		const Node& n = m_vecNodes[i];
		if (Dead(n)) {
			continue;
		}
		if (IsDir(n)) {
			dirs.push_back(i);
		}
	}
	vector<uint32_t> depth(dirs.size());
	for (size_t k = 0; k < dirs.size(); ++k) {
		const uint32_t start = dirs[k];
		uint32_t d = 0;
		uint32_t cur = start;
		size_t guard = 0;
		while (!IsRootNode(m_vecNodes[cur]) && guard++ < kMaxPathDepth) {
			const uint32_t p = m_vecNodes[cur].m_ulParentIdx;
			if (p == kNoNode || p == cur || p >= m_vecNodes.size()) {
				break;
			}
			cur = p;
			++d;
		}
		depth[k] = d;
	}
	vector<uint32_t> seq(dirs.size());
	std::iota(seq.begin(), seq.end(), 0u);
	std::stable_sort(seq.begin(), seq.end(),
					 [&](uint32_t a, uint32_t b) { return depth[a] < depth[b]; });

	wstring path;
	for (size_t k = 0; k < seq.size(); ++k) {
		const uint32_t idx = dirs[seq[k]];
		Node& n = m_vecNodes[idx];
		bool orphan = false;
		if (IsRootNode(n)) {
			path = RootPathOf(n.m_ulVolumeId);
		} else {
			const uint32_t p = n.m_ulParentIdx;
			if (p == kNoNode || p == idx || p >= m_vecNodes.size()) {
				path = OrphanPath(n);
				orphan = true;
			} else {
				const Node& pn = m_vecNodes[p];
				if (pn.m_ulPathOff != kArenaNone) {
					path.assign(m_Arena.At(pn.m_ulPathOff), pn.m_ulPathLen);
					AppendSeparator(&path);
					path.append(m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
				} else {
					ComposePath(idx, &path, &orphan);
				}
			}
		}
		if (orphan) {
			n.m_ulFlags |= kEntryOrphan;
		} else {
			n.m_ulFlags &= ~static_cast<uint32_t>(kEntryOrphan);
		}
		n.m_ulPathOff = m_Arena.Add(path);
		n.m_ulPathLen = static_cast<uint32_t>(path.size());
	}

	for (uint32_t i = 0; i < m_vecNodes.size(); ++i) {
		Node& n = m_vecNodes[i];
		if (Dead(n) || IsDir(n)) {
			continue;
		}
		if (IsRootNode(n)) {
			n.m_ulFlags &= ~static_cast<uint32_t>(kEntryOrphan);
			path = RootPathOf(n.m_ulVolumeId);
			n.m_ulPathOff = m_Arena.Add(path);
			n.m_ulPathLen = static_cast<uint32_t>(path.size());
			continue;
		}
		if (n.m_ulParentIdx == kNoNode
			|| n.m_ulParentIdx == i
			|| n.m_ulParentIdx >= m_vecNodes.size())
		{
			n.m_ulFlags |= kEntryOrphan;
			path = OrphanPath(n);
			n.m_ulPathOff = m_Arena.Add(path);
			n.m_ulPathLen = static_cast<uint32_t>(path.size());
		} else {
			n.m_ulFlags &= ~static_cast<uint32_t>(kEntryOrphan);
			n.m_ulPathOff = kArenaNone;
			n.m_ulPathLen = 0;
		}
	}

	RefreshAllExcludedFlags();
}

Index::Index() : m_pImpl(std::make_unique<Impl>()) {}
Index::~Index() = default;

uint32_t Index::AddVolume(const Volume& v)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	for (size_t i = 0; i < m_pImpl->m_vecVolumes.size(); ++i) {
		if (_wcsicmp(m_pImpl->m_vecVolumes[i].mount_path, v.mount_path) == 0
			&& m_pImpl->m_vecVolumes[i].mount_path[0] != 0)
		{
			return static_cast<uint32_t>(i);
		}
	}
	const uint32_t id = static_cast<uint32_t>(m_pImpl->m_vecVolumes.size());
	m_pImpl->m_vecVolumes.push_back(v);

	EntryUpdate root;
	root.frn = kRootFrnIndex;
	root.parent_frn = kRootFrnIndex;
	root.name = L".";
	root.attributes = FILE_ATTRIBUTE_DIRECTORY;
	root.flags = kEntryDirectory | kEntryVolumeRoot;
	m_pImpl->InsertNode(id, root);
	return id;
}

const Volume* Index::GetVolume(uint32_t volume_id) const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	if (volume_id >= m_pImpl->m_vecVolumes.size()) {
		return nullptr;
	}
	return &m_pImpl->m_vecVolumes[volume_id];
}

bool Index::SetVolumeJournalState(uint32_t volume_id, uint64_t journal_id, uint64_t next_usn)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	if (volume_id >= m_pImpl->m_vecVolumes.size()) {
		return false;
	}
	m_pImpl->m_vecVolumes[volume_id].journal_id = journal_id;
	m_pImpl->m_vecVolumes[volume_id].next_usn = next_usn;
	m_pImpl->m_vecVolumes[volume_id].journal_enabled = journal_id != 0;
	return true;
}

size_t Index::VolumeCount() const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	return m_pImpl->m_vecVolumes.size();
}

bool Index::Upsert(uint32_t volume_id, const EntryUpdate& e)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	if (volume_id >= m_pImpl->m_vecVolumes.size()) {
		return false;
	}
	if (e.name.empty() && (e.flags & kEntryVolumeRoot) == 0) {
		return false;
	}
	if (e.alias > kMaxAlias || e.name.size() > kMaxStoredChars) {
		return false;
	}

	++m_pImpl->m_ullGeneration;
	uint32_t idx = kNoNode;
	if (e.alias == 0) {
		idx = m_pImpl->m_FrnMap.Find(Impl::IndexKey(volume_id, e.frn));
		if (idx != kNoNode) {
			const Impl::Node& cand = m_pImpl->m_vecNodes[idx];
			if (m_pImpl->Dead(cand) || cand.m_ullFrn != e.frn || cand.m_ulAlias != 0) {
				idx = kNoNode;
			}
		}
	}
	if (idx == kNoNode) {
		return m_pImpl->InsertNode(volume_id, e) != kNoNode;
	}

	Impl::Node& n = m_pImpl->m_vecNodes[idx];
	const bool reparented = (n.m_ullParentFrn != e.parent_frn);
	const bool renamed = (m_pImpl->Name(n) != e.name);
	const bool moved = reparented || renamed;

	if (moved) {
		if (!m_pImpl->m_bBulk) {
			m_pImpl->EraseOrder(idx);
		}
		m_pImpl->DetachFromParent(idx);
		n.m_ullParentFrn = e.parent_frn;
		n.m_ulParentIdx = m_pImpl->FindParentIdx(volume_id, e.parent_frn);
		if (!m_pImpl->SetName(&n, e.name)) {
			return false;
		}
		if (!m_pImpl->m_bBulk) {
			m_pImpl->InsertOrder(idx);
			m_pImpl->AttachToParent(idx);
			m_pImpl->RebuildSubtreePaths(idx);
		} else {
			m_pImpl->AttachToParent(idx);
		}
	}
	if (e.replace_size) {
		n.m_ullSize = e.size;
	}
	if (e.replace_timestamps) {
		if (e.date_modified) {
			n.m_ullDateModified = e.date_modified;
		}
		if (e.date_created) {
			n.m_ullDateCreated = e.date_created;
		}
	}
	if (moved) {
		m_pImpl->NameLookupInsertNode(idx);
	}
	n.m_ulAttributes = e.attributes;
	n.m_ulFlags &= ~static_cast<uint32_t>(kEntryDirectory | kEntryHidden);
	n.m_ulFlags |= (e.flags & ~kDeadFlag);

	if (e.attributes != 0xFFFFFFFFu && (e.attributes & FILE_ATTRIBUTE_DIRECTORY)) {
		n.m_ulFlags |= kEntryDirectory;
	}
	if (e.attributes != 0xFFFFFFFFu && (e.attributes & FILE_ATTRIBUTE_HIDDEN)) {
		n.m_ulFlags |= kEntryHidden;
	}

	if (!moved && !m_pImpl->m_bBulk) {
		m_pImpl->RefreshSubtreeExcludedFlags(idx);
	}
	return true;
}

bool Index::Rename(uint32_t volume_id, uint64_t frn, uint64_t new_parent, wstring_view new_name)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	uint32_t idx = m_pImpl->m_FrnMap.Find(Impl::IndexKey(volume_id, frn));
	if (idx != kNoNode) {
		const Impl::Node& cand = m_pImpl->m_vecNodes[idx];
		if (m_pImpl->Dead(cand) || cand.m_ullFrn != frn || cand.m_ulAlias != 0) {
			idx = kNoNode;
		}
	}
	if (idx == kNoNode) {
		return false;
	}
	if (new_name.size() > kMaxStoredChars) {
		return false;
	}
	Impl::Node& n = m_pImpl->m_vecNodes[idx];
	if (n.m_ullParentFrn == new_parent && m_pImpl->Name(n) == new_name) {
		return true;
	}
	m_pImpl->m_ullGeneration++;
	m_pImpl->EraseOrder(idx);
	m_pImpl->DetachFromParent(idx);
	n.m_ullParentFrn = new_parent;
	n.m_ulParentIdx = m_pImpl->FindParentIdx(volume_id, new_parent);
	if (!m_pImpl->SetName(&n, new_name)) {
		return false;
	}
	m_pImpl->InsertOrder(idx);
	m_pImpl->AttachToParent(idx);
	m_pImpl->RebuildSubtreePaths(idx);
	m_pImpl->NameLookupInsertNode(idx);
	return true;
}

bool Index::Remove(uint32_t volume_id, uint64_t frn, bool recursive)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	uint32_t root_idx = m_pImpl->m_FrnMap.Find(Impl::IndexKey(volume_id, frn));
	if (root_idx != kNoNode) {
		const Impl::Node& cand = m_pImpl->m_vecNodes[root_idx];
		if (m_pImpl->Dead(cand) || cand.m_ullFrn != frn || cand.m_ulAlias != 0) {
			root_idx = kNoNode;
		}
	}
	if (root_idx == kNoNode) {
		return false;
	}
	m_pImpl->m_ullGeneration++;

	if (recursive) {

		vector<uint32_t> subtree;
		{
			vector<uint32_t> stk{root_idx};
			size_t walk_guard = 0;
			const size_t walk_limit = m_pImpl->m_vecNodes.size() + 1024;
			while (!stk.empty() && walk_guard++ < walk_limit) {
				const uint32_t cur = stk.back();
				stk.pop_back();
				subtree.push_back(cur);
				for (uint32_t child = m_pImpl->m_vecNodes[cur].m_ulChildHead; child != kNoNode;) {
					const uint32_t next = m_pImpl->m_vecNodes[child].m_ulSibling;
					if (child != cur) {
						stk.push_back(child);
					}
					child = next;
				}
			}
		}

		for (auto rit = subtree.rbegin(); rit != subtree.rend(); ++rit) {
			const uint32_t idx = *rit;
			if (m_pImpl->Dead(m_pImpl->m_vecNodes[idx])) {
				continue;
			}
			m_pImpl->RemoveSingle(idx);
		}
		return true;
	}

	const uint64_t alias_key = Impl::IndexKey(volume_id, frn);
	if (m_pImpl->m_AliasMap.find(alias_key) != m_pImpl->m_AliasMap.end()) {
		const vector<uint32_t> aliases = m_pImpl->m_AliasMap[alias_key];
		for (uint32_t ai : aliases) {
			if (m_pImpl->Dead(m_pImpl->m_vecNodes[ai])) {
				continue;
			}
			m_pImpl->RemoveSingle(ai);
		}
	}
	const vector<uint32_t> reparented = m_pImpl->RemoveSingle(root_idx);

	if (!m_pImpl->m_bBulk) {
		for (uint32_t child : reparented) {
			if (child == root_idx || m_pImpl->Dead(m_pImpl->m_vecNodes[child])) {
				continue;
			}
			m_pImpl->RebuildSubtreePaths(child);
		}
	}
	return true;
}

size_t Index::RemoveVolumeEntries(uint32_t volume_id)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	m_pImpl->MarkNameLookupDirty();
	Impl& s = *m_pImpl;
	s.EnsureOrder();
	const size_t before = s.m_nLiveCount;
	vector<Impl::Node> kept;
	kept.reserve(s.m_vecNodes.size());
	StrArena fresh;
	for (uint32_t idx : s.m_vecOrder) {
		const Impl::Node& n = s.m_vecNodes[idx];
		if (s.Dead(n) || n.m_ulVolumeId == volume_id) {
			continue;
		}
		Impl::Node copy = n;
		copy.m_ulNameOff = fresh.Add(s.Name(n));
		copy.m_ulKeyOff = (n.m_ulKeyOff == n.m_ulNameOff) ? copy.m_ulNameOff : fresh.Add(s.Key(n));
		if (n.m_ulPathOff != kArenaNone) {
			copy.m_ulPathOff = fresh.Add(wstring_view(s.m_Arena.At(n.m_ulPathOff), n.m_ulPathLen));
			copy.m_ulPathLen = n.m_ulPathLen;
		} else {
			copy.m_ulPathOff = kArenaNone;
			copy.m_ulPathLen = 0;
		}
		kept.push_back(copy);
	}
	s.m_vecNodes.swap(kept);
	s.m_Arena = std::move(fresh);
	s.m_vecOrder.clear();
	s.RebuildFrnMap();
	s.RebuildChildLinks();
	s.RebuildOrder();
	s.RebuildAllPaths();
	return before - s.m_nLiveCount;
}

void Index::SetExcludeFilter(const vector<wstring>& exclude_folders,
							 const vector<wstring>& exclude_files, bool exclude_hidden,
							 bool exclude_system, bool enabled)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	Impl& s = *m_pImpl;
	s.m_Exclude.m_bEnabled = enabled;
	s.m_Exclude.m_bExcludeHidden = exclude_hidden;
	s.m_Exclude.m_bExcludeSystem = exclude_system;
	s.m_Exclude.m_vecPrefixes.clear();
	s.m_Exclude.m_vecFilePatterns.clear();
	auto trim = [](wstring wstr) {
		size_t b = 0, e = wstr.size();
		while (b < e
			&& (wstr[b] == L' '
			|| wstr[b] == L'\t'
			|| wstr[b] == L'\r'
			|| wstr[b] == L'\n'))
		{
			++b;
		}
		while (e > b
			&& (wstr[e - 1] == L' '
			|| wstr[e - 1] == L'\t'
			|| wstr[e - 1] == L'\r'
			|| wstr[e - 1] == L'\n'))
		{
			--e;
		}
		return wstr.substr(b, e - b);
	};
	for (const wstring& raw : exclude_folders) {
		wstring wstr = trim(raw);

		for (wchar_t& ch : wstr) {
			if (ch == L'/') {
				ch = L'\\';
			}
		}
		while (wstr.size() > 3 && (wstr.back() == L'\\')) {
			wstr.pop_back();
		}
		if (!wstr.empty()) {
			s.m_Exclude.m_vecPrefixes.push_back(std::move(wstr));
		}
	}
	for (const wstring& raw : exclude_files) {
		const wstring wstr = trim(raw);
		if (!wstr.empty()) {
			s.m_Exclude.m_vecFilePatterns.push_back(wstr);
		}
	}
	s.RefreshAllExcludedFlags();
	++s.m_ullGeneration;
}

bool Index::IsPathExcluded(wstring_view full_path) const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	if (!m_pImpl->m_Exclude.m_bEnabled) {
		return false;
	}
	return m_pImpl->PathExcludedView(full_path);
}

void Index::EnableParentNameLookup()
{
	m_pImpl->m_bNameLookupEnabled.store(true, std::memory_order_relaxed);
	m_pImpl->MarkNameLookupDirty();
}

bool Index::FindByParentName(uint32_t volume_id, uint64_t parent_frn, wstring_view name,
							 FileEntry* out) const
{
	if (!out || !m_pImpl->m_bNameLookupEnabled.load(std::memory_order_relaxed)) {
		return false;
	}
	std::shared_lock lock(m_pImpl->m_Mu);
	return m_pImpl->FindByParentNameImpl(volume_id, parent_frn, name, out);
}

bool Index::FindByFrn(uint32_t volume_id, uint64_t frn, FileEntry* out) const
{
	if (!out) {
		return false;
	}
	std::shared_lock lock(m_pImpl->m_Mu);
	const uint32_t idx = m_pImpl->m_FrnMap.Find(Impl::IndexKey(volume_id, frn));
	if (idx == kNoNode) {
		return false;
	}
	const Impl::Node& n = m_pImpl->m_vecNodes[idx];

	if (m_pImpl->Dead(n) || n.m_ullFrn != frn || n.m_ulAlias != 0) {
		return false;
	}

	static thread_local wstring tls_path;
	m_pImpl->FillEntry(idx, out, &tls_path);
	return true;
}

size_t Index::FindByNamePrefix(wstring_view prefix, vector<EntrySnapshot>* out, size_t limit) const
{
	if (!out) {
		return 0;
	}
	std::shared_lock lock(m_pImpl->m_Mu);
	const wstring key = FoldText(prefix);
	size_t pos = m_pImpl->LowerBound(key);
	size_t found = 0;
	while (pos < m_pImpl->m_vecOrder.size()) {
		const Impl::Node& n = m_pImpl->m_vecNodes[m_pImpl->m_vecOrder[pos]];
		if (m_pImpl->Excluded(n)) {
			++pos;
			continue;
		}
		const wstring_view nk = m_pImpl->Key(n);
		if (nk.size() < key.size() || nk.compare(0, key.size(), key) != 0) {
			break;
		}
		{
			EntrySnapshot sn;
			sn.frn = n.m_ullFrn;
			sn.parent_frn = n.m_ullParentFrn;
			sn.name.assign(m_pImpl->m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
			if (n.m_ulPathOff != kArenaNone) {
				sn.path.assign(m_pImpl->m_Arena.At(n.m_ulPathOff), n.m_ulPathLen);
			} else {
				bool orphan = false;
				m_pImpl->ComposePath(m_pImpl->m_vecOrder[pos], &sn.path, &orphan);
			}
			sn.flags = m_pImpl->PublicFlags(n);
			sn.size = n.m_ullSize;
			sn.date_modified = n.m_ullDateModified;
			sn.date_created = n.m_ullDateCreated;
			sn.attributes = n.m_ulAttributes;
			sn.volume_id = n.m_ulVolumeId;
			if (m_pImpl->IsDir(n)) {
				sn.empty_folder = (!m_pImpl->IsRootNode(n)
					&& !m_pImpl->HasVisibleChild(m_pImpl->m_vecOrder[pos]));
			}
			out->push_back(std::move(sn));
		}
		++found;
		++pos;
		if (limit && found >= limit) {
			break;
		}
	}
	return found;
}

void Index::ForEach(const std::function<bool(const FileEntry&)>& fn) const
{
	if (!fn) {
		return;
	}
	std::shared_lock lock(m_pImpl->m_Mu);
	m_pImpl->EnsureOrder();
	FileEntry entry{};
	wstring scratch;
	for (uint32_t idx : m_pImpl->m_vecOrder) {

		if (m_pImpl->Excluded(m_pImpl->m_vecNodes[idx])) {
			continue;
		}
		m_pImpl->FillEntry(idx, &entry, &scratch);
		if (!fn(entry)) {
			break;
		}
	}
}

vector<EntrySnapshot> Index::Snapshot() const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	m_pImpl->EnsureOrder();
	vector<EntrySnapshot> out;
	out.reserve(m_pImpl->m_vecOrder.size());
	for (uint32_t idx : m_pImpl->m_vecOrder) {
		const Impl::Node& n = m_pImpl->m_vecNodes[idx];
		if (m_pImpl->Excluded(n)) {
			continue;
		}
		{
			EntrySnapshot sn;
			sn.frn = n.m_ullFrn;
			sn.parent_frn = n.m_ullParentFrn;
			sn.name.assign(m_pImpl->m_Arena.At(n.m_ulNameOff), n.m_ulNameLen);
			if (n.m_ulPathOff != kArenaNone) {
				sn.path.assign(m_pImpl->m_Arena.At(n.m_ulPathOff), n.m_ulPathLen);
			} else {
				bool orphan = false;
				m_pImpl->ComposePath(idx, &sn.path, &orphan);
			}
			sn.flags = m_pImpl->PublicFlags(n);
			sn.size = n.m_ullSize;
			sn.date_modified = n.m_ullDateModified;
			sn.date_created = n.m_ullDateCreated;
			sn.attributes = n.m_ulAttributes;
			sn.volume_id = n.m_ulVolumeId;
			if (m_pImpl->IsDir(n)) {
				sn.empty_folder = (!m_pImpl->IsRootNode(n) && !m_pImpl->HasVisibleChild(idx));
			}
			out.push_back(std::move(sn));
		}
	}
	return out;
}

size_t Index::Count() const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	return m_pImpl->m_nLiveCount - m_pImpl->m_nExcludedCount;
}

uint64_t Index::Generation() const
{
	std::shared_lock lock(m_pImpl->m_Mu);
	return m_pImpl->m_ullGeneration;
}

void Index::BeginBulk()
{
	std::unique_lock lock(m_pImpl->m_Mu);
	m_pImpl->MarkNameLookupDirty();
	m_pImpl->m_bBulk = true;
	m_pImpl->m_vecNodes.reserve(m_pImpl->m_vecNodes.size() + 1024);
}

bool Index::AddBulk(uint32_t volume_id, const EntryUpdate& e)
{
	std::unique_lock lock(m_pImpl->m_Mu);
	if (volume_id >= m_pImpl->m_vecVolumes.size()) {
		return false;
	}
	if (e.name.empty() && (e.flags & kEntryVolumeRoot) == 0) {
		return false;
	}
	if (e.alias > kMaxAlias || e.name.size() > kMaxStoredChars) {
		return false;
	}

	if (e.alias == 0) {
		const uint32_t idx = m_pImpl->m_FrnMap.Find(Impl::IndexKey(volume_id, e.frn));
		if (idx != kNoNode) {
			Impl::Node& n = m_pImpl->m_vecNodes[idx];
			if (!m_pImpl->Dead(n) && n.m_ullFrn == e.frn && n.m_ulAlias == 0) {
				if (!m_pImpl->SetName(&n, e.name)) {
					return false;
				}
				n.m_ullParentFrn = e.parent_frn;
				n.m_ulParentIdx = m_pImpl->FindParentIdx(volume_id, e.parent_frn);
				n.m_ulAttributes = e.attributes;

				n.m_ulFlags =
					(e.flags & ~kDeadFlag) |
					((e.attributes != 0xFFFFFFFFu && (e.attributes & FILE_ATTRIBUTE_DIRECTORY))
						 ? static_cast<uint32_t>(kEntryDirectory)
						 : 0u);
				n.m_ullSize = e.size;
				n.m_ullDateModified = e.date_modified;
				n.m_ullDateCreated = e.date_created;
				return true;
			}
		}
	}
	return m_pImpl->InsertNode(volume_id, e) != kNoNode;
}

void Index::EndBulk()
{
	std::unique_lock lock(m_pImpl->m_Mu);
	m_pImpl->MarkNameLookupDirty();
	Impl& s = *m_pImpl;
	if (!s.m_bBulk) {
		return;
	}
	s.m_bBulk = false;

	s.m_FrnMap.Clear();
	s.m_FrnMap.Reserve(s.m_vecNodes.size());
	for (uint32_t i = 0; i < s.m_vecNodes.size(); ++i) {
		const Impl::Node& n = s.m_vecNodes[i];
		if (s.Dead(n) || n.m_ulAlias != 0) {
			continue;
		}
		s.m_FrnMap.Insert(Impl::IndexKey(n.m_ulVolumeId, n.m_ullFrn), i);
	}
	s.RebuildChildLinks();

	{
		const uint32_t nNodes = static_cast<uint32_t>(s.m_vecNodes.size());
		std::vector<uint8_t> st(nNodes, 0);
		std::vector<uint32_t> chain;
		chain.reserve(64);
		for (uint32_t i = 0; i < nNodes; ++i) {
			if (s.Dead(s.m_vecNodes[i]) || st[i] != 0) {
				continue;
			}
			chain.clear();
			uint32_t cur = i;
			bool bRootReached = false;
			while (cur < nNodes) {
				Impl::Node& cn = s.m_vecNodes[cur];
				if (s.IsRootNode(cn) || st[cur] == 1) {
					bRootReached = true;
					break;
				}
				if (st[cur] == 2) {
					break;
				}
				chain.push_back(cur);
				if (chain.size() > 65536) {
					break;
				}
				if (cn.m_ulParentIdx == kNoNode || cn.m_ulParentIdx == cur) {
					break;
				}
				cur = cn.m_ulParentIdx;
			}
			if (bRootReached) {
				for (uint32_t idx : chain) {
					st[idx] = 1;
				}
				continue;
			}
			for (uint32_t idx : chain) {
				Impl::Node& node = s.m_vecNodes[idx];
				if ((node.m_ulFlags & kEntryFromMft) != 0) {
					node.m_ulFlags |= kDeadFlag;
					st[idx] = 2;
				} else {
					st[idx] = 1;
				}
			}
		}
	}
	s.RebuildOrder();
	s.RebuildAllPaths();
	++s.m_ullGeneration;
}

void Index::Compact()
{
	std::unique_lock lock(m_pImpl->m_Mu);
	m_pImpl->MarkNameLookupDirty();
	Impl& s = *m_pImpl;
	vector<Impl::Node> alive;
	alive.reserve(s.m_vecNodes.size());
	StrArena fresh;
	for (Impl::Node& n : s.m_vecNodes) {
		if (s.Dead(n)) {
			continue;
		}
		Impl::Node copy = n;
		copy.m_ulNameOff = fresh.Add(s.Name(n));
		copy.m_ulKeyOff = (n.m_ulKeyOff == n.m_ulNameOff) ? copy.m_ulNameOff : fresh.Add(s.Key(n));
		if (n.m_ulPathOff != kArenaNone) {
			copy.m_ulPathOff = fresh.Add(wstring_view(s.m_Arena.At(n.m_ulPathOff), n.m_ulPathLen));
			copy.m_ulPathLen = n.m_ulPathLen;
		} else {
			copy.m_ulPathOff = kArenaNone;
			copy.m_ulPathLen = 0;
		}
		alive.push_back(copy);
	}

	s.m_vecNodes.swap(alive);
	s.m_vecNodes.shrink_to_fit();
	s.m_Arena = std::move(fresh);
	s.m_vecOrder.clear();
	s.m_vecOrder.shrink_to_fit();
	s.RebuildFrnMap();
	s.RebuildChildLinks();
	s.RebuildOrder();
	s.RebuildAllPaths();
	++s.m_ullGeneration;
}

void Index::Clear()
{
	std::unique_lock lock(m_pImpl->m_Mu);
	m_pImpl->MarkNameLookupDirty();

	m_pImpl->m_vecVolumes.clear();
	m_pImpl->m_vecNodes.clear();
	m_pImpl->m_vecOrder.clear();
	m_pImpl->m_FrnMap.Clear();
	m_pImpl->m_AliasMap.clear();
	m_pImpl->m_Arena = StrArena();
	m_pImpl->m_bBulk = false;
	m_pImpl->m_nAliasCount = 0;
	m_pImpl->m_nExcludedCount = 0;
	m_pImpl->m_nLiveCount = 0;
	m_pImpl->m_bOrderDirty.store(false, std::memory_order_relaxed);
}

}
