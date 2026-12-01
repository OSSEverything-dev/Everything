#pragma once
#ifndef SEARCH_H714EE39CDE3C11766EA4260F64DD3723
#define SEARCH_H714EE39CDE3C11766EA4260F64DD3723

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include "ev/common.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <cwctype>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace ev::search {

class RegexEngine;

enum class TermKind {
	Literal,
	Phrase,
	Wildcard,
	Regex,
};

struct Term {
	TermKind kind = TermKind::Literal;
	wstring text;
	bool negated = false;
	bool case_sensitive = false;
	bool match_path = false;
	bool whole_word = false;
	bool whole_filename = false;
	std::shared_ptr<const RegexEngine> regex;
	wstring text_folded;
};

struct AstNode {
	enum class Kind { True, Term, And, Or, Not };
	Kind kind = Kind::True;
	Term term;
	vector<std::shared_ptr<const AstNode>> children;

	static std::shared_ptr<const AstNode> MakeTrue();
	static std::shared_ptr<const AstNode> MakeTerm(Term t);
};

enum class CompareOp { Equal, Greater, GreaterEqual, Less, LessEqual, Range };

enum class SizeClass { None, Empty, Tiny, Small, Medium, Large, Huge, Gigantic, Unknown };

struct SizeConstraint {
	CompareOp op = CompareOp::Equal;
	uint64_t first = 0;
	uint64_t second = 0;
	bool negated = false;
	SizeClass size_class = SizeClass::None;
	bool kb_units = false;
};

enum class DateField { Modified, Created, Accessed, RecentlyChanged, Run };

struct DateConstraint {
	DateField field = DateField::Modified;
	int64_t start = 0;
	int64_t end = 0;
	bool negated = false;

	bool month_only = false;
	int month = 0;
	bool year_only = false;
	int year = 0;
	bool unknown = false;
	bool has_date = false;
};

struct ExtConstraint {
	vector<wstring> extensions;
	bool negated = false;
	bool no_extension = false;
};

struct AttribConstraint {
	uint32_t mask = 0;
	uint32_t value = 0;
	bool negated = false;
	bool impossible = false;
};

enum class NumericField { NameLength, PathLength, Depth, Parents, RunCount, Frn, Fsi };

struct NumericConstraint {
	NumericField field = NumericField::NameLength;
	CompareOp op = CompareOp::Equal;
	uint64_t first = 0;
	uint64_t second = 0;
	bool negated = false;
};

struct EmptyConstraint {
	bool negated = false;
	bool files = false;
};

enum class StructField {
	Parent,
	InFolder,
	NosubFolders,
	Root,
	Child,
	Shell,
	FileList,
	FileListFilename
};

enum class ContentEncoding { Auto, Ansi, Utf8, Utf16, Utf16Le, Utf16Be };

struct ContentConstraint {
	std::wstring text;
	ContentEncoding encoding = ContentEncoding::Auto;
	bool negated = false;
	bool case_sensitive = false;
	bool regex = false;
	std::shared_ptr<const RegexEngine> compiled;
	uint64_t max_bytes = 4ull * 1024 * 1024;
};

enum class MediaField {
	Album,
	Artist,
	Comment,
	Genre,
	Title,
	Year,
	Track,
	Orientation,
	Dimensions,
	Dimension,
	BitDepth,
	High,
	Height,
	Wide,
	Width
};

struct TypeConstraint {
	std::wstring text;
	bool negated = false;
};

enum class ChildField { Name, Count, FileCount, FolderCount };

struct ChildConstraint {
	ChildField field = ChildField::Name;
	std::wstring pattern;
	uint64_t first = 0;
	uint64_t second = 0;
	CompareOp op = CompareOp::Equal;
	bool negated = false;
	bool impossible = false;
};

struct MediaConstraint {
	MediaField field = MediaField::Album;
	std::wstring text;
	uint64_t first = 0;
	uint64_t second = 0;
	CompareOp op = CompareOp::Equal;
	bool has_number = false;
	bool negated = false;
};

bool TestId3Media(const std::wstring& refPath, bool* pHasGenre, std::wstring* pGenre,
				  bool* pHasTitle, std::wstring* pTitle);

struct StructConstraint {
	StructField field = StructField::Parent;
	std::wstring text;
	bool negated = false;
	bool impossible = false;
};

enum class DupeField {
	Name,
	NamePart,
	Size,
	Path,
	DateModified,
	DateCreated,
	DateAccessed,
	Attributes,
};

struct DupeConstraint {
	DupeField field = DupeField::Name;
	bool negated = false;

	bool field_only = false;
};

struct Config {
	bool match_case = false;
	bool wildcards = true;

	bool match_whole_filename_when_using_wildcards = true;
	bool whole_word = false;
	bool match_path = false;
	bool regex = false;
	bool files_only = false;
	bool folders_only = false;
	bool match_diacritics = false;

	std::wstring filter_search;

	bool match_path_when_search_contains_path_separator = true;
};

enum class BuiltinSearchFilter : int {
	Everything = 0,
	Audio = 1,
	Compressed = 2,
	Document = 3,
	Executable = 4,
	Folder = 5,
	Picture = 6,
	Video = 7,
};

std::wstring BuiltinSearchFilterText(BuiltinSearchFilter filter);

std::wstring CombineFilterSearch(std::wstring_view filter_search, std::wstring_view query);

struct Query {

	vector<Term> terms;

	vector<ExtConstraint> ext_constraints;
	vector<SizeConstraint> size_constraints;
	vector<DateConstraint> date_constraints;

	vector<NumericConstraint> numeric_constraints;
	vector<AttribConstraint> attrib_constraints;
	vector<EmptyConstraint> empty_constraints;
	vector<DupeConstraint> dupe_constraints;
	vector<wstring> endwith_constraints;
	vector<wstring> startwith_constraints;
	vector<StructConstraint> struct_constraints;
	vector<ContentConstraint> content_constraints;
	vector<MediaConstraint> media_constraints;
	vector<TypeConstraint> type_constraints;
	vector<ChildConstraint> child_constraints;
	size_t max_results = 0;
	bool has_max_results = false;

	bool files_only = false;
	bool folders_only = false;
	bool case_sensitive = false;
	bool match_path = false;
	bool whole_word = false;
	bool regex_mode = false;
	bool match_diacritics = false;
	bool wildcards = true;
	bool no_match = false;

	bool match_path_when_search_contains_path_separator = true;

	bool wildcards_whole_filename = true;

	struct FileListConstraint {
		std::vector<std::wstring> names;
		bool negated = false;
		bool impossible = false;
		bool match_all = false;
	};

	struct FileListFilenameConstraint {
		std::wstring text;
		bool negated = false;
		bool match_all = false;
	};
	std::vector<FileListConstraint> file_list_constraints;
	std::vector<FileListFilenameConstraint> file_list_filename_constraints;
	bool ascii_compare = false;

	bool filter_case = false;
	bool filter_diacritics = false;
	bool filter_path = false;
	bool filter_regex = false;
	bool filter_wholeword = false;
	std::shared_ptr<const AstNode> root;

	bool ok = true;
	wstring error;

	static Query Parse(wstring_view text, const Config& config = Config{}, wstring* err = nullptr);
};

#pragma pack(push, 4)
class FileString {
	public:
	static constexpr size_t npos = std::wstring_view::npos;

	FileString() noexcept = default;
	FileString(const FileString& other);
	FileString(FileString&& other) noexcept;
	~FileString();
	FileString& operator=(const FileString& other);
	FileString& operator=(FileString&& other) noexcept;
	FileString& operator=(const wchar_t* text);
	FileString& operator=(const std::wstring& text);
	FileString& operator=(std::wstring_view text) noexcept;

	std::wstring_view view() const noexcept
	{
		return std::wstring_view(m_pData, static_cast<size_t>(Length()));
	}
	operator std::wstring_view() const noexcept { return view(); }
	operator std::wstring() const { return std::wstring(view()); }
	const wchar_t* data() const noexcept { return m_pData; }
	size_t size() const noexcept { return static_cast<size_t>(Length()); }
	size_t length() const noexcept { return static_cast<size_t>(Length()); }
	bool empty() const noexcept { return Length() == 0; }
	wchar_t operator[](size_t index) const noexcept { return m_pData[index]; }
	wchar_t front() const noexcept { return m_pData[0]; }
	wchar_t back() const noexcept { return m_pData[Length() - 1]; }
	const wchar_t* begin() const noexcept { return m_pData; }
	const wchar_t* end() const noexcept { return m_pData + Length(); }
	size_t find(std::wstring_view needle, size_t pos = 0) const noexcept
	{
		return view().find(needle, pos);
	}
	size_t find(wchar_t ch, size_t pos = 0) const noexcept { return view().find(ch, pos); }
	size_t rfind(std::wstring_view needle, size_t pos = npos) const noexcept
	{
		return view().rfind(needle, pos);
	}
	size_t rfind(wchar_t ch, size_t pos = npos) const noexcept { return view().rfind(ch, pos); }
	size_t find_first_of(std::wstring_view chars, size_t pos = 0) const noexcept
	{
		return view().find_first_of(chars, pos);
	}
	size_t find_last_of(std::wstring_view chars, size_t pos = npos) const noexcept
	{
		return view().find_last_of(chars, pos);
	}
	size_t find_last_of(wchar_t ch, size_t pos = npos) const noexcept
	{
		return view().find_last_of(ch, pos);
	}
	int compare(std::wstring_view other) const noexcept { return view().compare(other); }
	FileString substr(size_t pos = 0, size_t count = npos) const noexcept;
	void clear() noexcept { SetView(L"", 0); }

	bool HasFolded() const noexcept { return (Flags() & kFolded) != 0; }
	bool IsNormalized() const noexcept { return (Flags() & kNormalized) != 0; }
	std::wstring_view FoldedView() const noexcept
	{
		if ((Flags() & kFolded) == 0) {
			return std::wstring_view();
		}
		return std::wstring_view(m_pData + Length(), static_cast<size_t>(Length()));
	}

	private:
	friend class FileIndex;

	enum : uint32_t {
		kLenBits = 29u,
		kLenMask = (1u << kLenBits) - 1u,
		kOwned = 1u << 29,
		kFolded = 1u << 30,
		kNormalized = 1u << 31,
	};
	uint32_t Length() const noexcept { return m_ulLenFlags & kLenMask; }
	uint32_t Flags() const noexcept { return m_ulLenFlags & ~kLenMask; }
	void SetLengthFlags(uint32_t length, uint32_t flags) noexcept
	{
		m_ulLenFlags = (length & kLenMask) | (flags & ~kLenMask);
	}
	void Release() noexcept;
	void SetView(const wchar_t* data, size_t len, uint32_t extra_flags = 0) noexcept;
	const wchar_t* m_pData = L"";
	uint32_t m_ulLenFlags = 0;
};

#pragma pack(pop)

inline bool operator==(const FileString& a, const FileString& b)
{
	return a.view() == b.view();
}
inline bool operator!=(const FileString& a, const FileString& b)
{
	return !(a == b);
}
inline bool operator==(const FileString& a, const wchar_t* b)
{
	return a.view() == std::wstring_view(b);
}
inline bool operator==(const wchar_t* a, const FileString& b)
{
	return std::wstring_view(a) == b.view();
}
inline bool operator!=(const FileString& a, const wchar_t* b)
{
	return !(a == b);
}
inline bool operator<(const FileString& a, const FileString& b)
{
	return a.view() < b.view();
}
inline std::wstring operator+(const FileString& a, const FileString& b)
{
	std::wstring out;
	out.reserve(a.size() + b.size());
	out.append(a.data(), a.size());
	out.append(b.data(), b.size());
	return out;
}
inline std::wstring operator+(const FileString& a, const wchar_t* b)
{
	std::wstring out;
	const std::wstring_view tail(b);
	out.reserve(a.size() + tail.size());
	out.append(a.data(), a.size());
	out.append(tail.data(), tail.size());
	return out;
}
inline std::wstring operator+(const wchar_t* a, const FileString& b)
{
	std::wstring out;
	const std::wstring_view head(a);
	out.reserve(head.size() + b.size());
	out.append(head.data(), head.size());
	out.append(b.data(), b.size());
	return out;
}
inline std::wstring operator+(const std::wstring& a, const FileString& b)
{
	std::wstring out = a;
	out.append(b.data(), b.size());
	return out;
}
inline std::wstring operator+(const FileString& a, const std::wstring& b)
{
	std::wstring out;
	out.reserve(a.size() + b.size());
	out.append(a.data(), a.size());
	out.append(b);
	return out;
}

class StringArena {
	public:
	StringArena() = default;
	StringArena(StringArena&&) noexcept = default;
	StringArena& operator=(StringArena&&) noexcept = default;
	StringArena(const StringArena&) = delete;
	StringArena& operator=(const StringArena&) = delete;

	const wchar_t* Append(std::wstring_view text, std::wstring_view tail = {});
	void Clear();
	size_t UsedChars() const noexcept { return m_nUsedChars; }

	private:
	struct Block {
		std::unique_ptr<wchar_t[]> m_pChars;
		size_t m_nUsed = 0;
		size_t m_nCap = 0;
	};
	static constexpr size_t kBlockChars = 1u << 19;
	std::vector<Block> m_vecBlocks;
	size_t m_nUsedChars = 0;
};

struct FileEntry {
	uint64_t size = 0;
	uint64_t date_modified_raw = 0;
	uint64_t date_created_raw = 0;
	uint64_t frn = 0;
	int64_t date_modified = 0;
	int64_t date_created = 0;
	int64_t date_accessed = 0;
	uint32_t attributes = 0;
	bool is_folder = false;
	bool empty_folder = false;
	FileString name;
	FileString path;
};

wstring FullPath(const FileEntry& entry);
wstring ExtensionOf(wstring_view name);
wstring FoldCase(wstring_view text);
void FoldCaseInto(wstring_view text, wstring& out);

class Matcher {
	public:
	explicit Matcher(const Query& query);
	bool Match(const FileEntry& entry) const;

	const Query& GetQuery() const { return *m_pQuery; }

	private:
	const Query* m_pQuery;

	bool m_bNeedFull = false;
};

void FilterDupes(const Query& query, vector<const FileEntry*>& hits,
				 const class FileIndex* universe = nullptr);

struct SortSpec;
struct SearchResponse;

struct DbQueryArgs;

enum class FileListRawFormat { Efu, Txt, Csv };

class FileIndex {
	public:
	FileIndex() = default;
	FileIndex(FileIndex&&) noexcept = default;
	FileIndex& operator=(FileIndex&&) noexcept = default;
	FileIndex(const FileIndex&) = delete;
	FileIndex& operator=(const FileIndex&) = delete;

	void Reserve(size_t count) { m_vecEntries.reserve(count); }

	size_t StorageBytes() const
	{
		return m_vecEntries.capacity() * sizeof(FileEntry) +
			   (m_NameArena.UsedChars() + m_DirArena.UsedChars()) * sizeof(wchar_t);
	}
	void Add(FileEntry entry);
	void Clear();
	void Finalize();

	size_t size() const { return m_vecEntries.size(); }

	const vector<FileEntry>& GetEntries() const { return m_vecEntries; }

	struct VolumeRoot {
		std::wstring name;
		uint64_t filetime = 0;
	};
	void SetVolumeRoots(std::vector<VolumeRoot>&& roots) { m_vecVolumeRoots = std::move(roots); }
	const std::vector<VolumeRoot>& VolumeRoots() const { return m_vecVolumeRoots; }

	static uint64_t HashName(std::wstring_view name)
	{
		uint64_t h = 1469598103934665603ull;
		for (wchar_t c : name) {
			h ^= static_cast<uint64_t>(::towlower(static_cast<wint_t>(c)));
			h *= 1099511628211ull;
		}
		return h;
	}
	using DupNameSet = std::unordered_set<uint64_t>;
	const DupNameSet& GetDuplicatedNames() const;
	const FileEntry* FindByFullPath(wstring_view full_path) const;

	const std::vector<uint32_t>& NameAscendingOrder() const;

	// Rank of each entry in NameAscendingOrder(): rank[entry index] = position.
	// Sorting hits by this integer rank produces exactly the order of
	// CompareNameAscending() without comparing strings.
	const std::vector<uint32_t>& NameRank() const;

	// Same for the Path sort (ComparePathNatural, then name/path/pointer).
	const std::vector<uint32_t>& PathAscendingOrder() const;
	const std::vector<uint32_t>& PathRank() const;
	void SetBuildCancel(const std::atomic<bool>* cancel) const { m_pBuildCancel = cancel; }

	void PrepareDerived() const;
	bool HasDuplicatedNameFlags() const { return !m_vecDupFlags.empty(); }
	const std::vector<uint8_t>& DuplicatedNameFlags() const { return m_vecDupFlags; }
	uint64_t GetDuplicatedEntryCount() const { return m_ullDupEntryCount; }

	void EnsureNamePartDerived() const;
	bool HasNamepartDupeFlags() const { return !m_vecNamepartDupeFlags.empty(); }
	const std::vector<uint8_t>& NamepartDupeFlags() const { return m_vecNamepartDupeFlags; }

	void SetFileListFilename(std::wstring wstrFileListFilename);

	void SetSessionRunCount(std::wstring_view fullPath, uint64_t count);
	uint64_t SessionRunCount(const FileEntry& entry) const;
	const std::wstring& FileListFilename() const { return m_wstrFileListFilename; }
	void FileListSetRawPaths(std::vector<std::string>&& refRawPaths);
	bool FileListGetRawPath(size_t nEntry, std::string* pRawPath) const;
	void FileListClearRawPaths();

	bool BuildFileListRawExport(const std::vector<size_t>& vecOrder, FileListRawFormat format,
								std::string* pOut, std::wstring* pErr) const;

	bool Search(wstring_view text, const Config& config, const SortSpec& sort, size_t offset,
				size_t count, struct SearchResponse& out, wstring* err) const;

	void Search(const Query& query, const SortSpec& sort, size_t offset, size_t count,
				struct SearchResponse& out) const;

	uint64_t DbQuerySearch(const DbQueryArgs& args, struct SearchResponse& out) const;

	private:
	struct DirInfo {
		const wchar_t* m_pPtr;
		uint32_t m_ulLen;
		uint32_t m_ulHash;
	};
	struct DirIntern {
		std::vector<DirInfo> m_vecDirs;
		std::vector<uint32_t> m_vecTable;
		size_t m_nCount = 0;
	};

	void AdoptStrings(FileEntry& entry);
	const wchar_t* InternDir(std::wstring_view path, uint32_t* len);
	void ResetDirIntern();
	void RebuildDirIntern();

	vector<FileEntry> m_vecEntries;

	std::vector<VolumeRoot> m_vecVolumeRoots;
	StringArena m_NameArena;
	StringArena m_DirArena;
	DirIntern m_DirIntern;
	bool m_bDirInternReady = false;
	std::wstring m_wstrAdoptScratch;
	std::wstring m_wstrDirFoldScratch;

	mutable std::unordered_map<wstring, size_t> m_vecByPath;
	mutable bool m_bPathIndexBuilt = false;
	mutable std::shared_ptr<DupNameSet> m_pDupNames;
	mutable std::vector<uint32_t> m_vecNameOrder;
	mutable std::vector<uint32_t> m_vecNameRank;
	mutable bool m_bNameOrderBuilt = false;

	mutable std::vector<uint32_t> m_vecPathOrder;
	mutable std::vector<uint32_t> m_vecPathRank;
	mutable bool m_bPathOrderBuilt = false;
	mutable const std::atomic<bool>* m_pBuildCancel = nullptr;

	mutable std::vector<uint8_t> m_vecDupFlags;
	mutable uint64_t m_ullDupEntryCount = 0;
	mutable bool m_bDerivedReady = false;

	mutable std::vector<uint8_t> m_vecNamepartDupeFlags;
	mutable bool m_bNamepartReady = false;

	mutable std::unordered_map<std::wstring, uint64_t> m_SessionRunCounts;
	std::wstring m_wstrFileListFilename;
	mutable std::vector<uint32_t> m_vecFileListRawOffsets;
	mutable std::string m_strFileListRawBlob;
};

enum class SortField {
	Name,
	Path,
	Size,
	DateModified,
	DateCreated,
	DateAccessed,
	DateRecentlyChanged,
	Attributes,
	FileListFilename,
	Type,
	Extension,

	RunCount,
	DateRun,
};

struct SortSpec {
	SortField field = SortField::Name;
	bool ascending = true;
};

struct SearchResponse {
	uint64_t total = 0;
	vector<const FileEntry*> results;
};

struct DbQueryArgs {
	const Query* query = nullptr;
	SortSpec sort;
	size_t offset = 0;
	size_t count = 0;
	uint64_t* result_count = nullptr;
};

void SortResults(vector<const FileEntry*>& results, const SortSpec& spec, size_t top_n = 0);

int CompareNameAscending(const FileEntry* a, const FileEntry* b);

// Natural, locale-aware path comparison (same order as the Path sort).
int ComparePathNatural(const FileString& wstrA, const FileString& wstrB);

std::uint32_t NameOrderBucket(const FileEntry& entry);

void SelectTopEntries(const vector<FileEntry>& entries, const SortSpec& spec, size_t k,
					  vector<const FileEntry*>& out);
bool SortFieldFromName(wstring_view name, SortField& out);
const wchar_t* SortFieldName(SortField field);

const wchar_t* SortTypeName(SortField field, bool ascending);

bool SortTypeFromName(wstring_view name, SortField& field, bool& ascending);

enum class ExportFormat { Csv, Txt, Efu, Json };

std::string ExportResults(const vector<const FileEntry*>& results, ExportFormat format);
std::string ExportResults(const vector<const FileEntry*>& results, ExportFormat format,
						  uint64_t total_results);

bool ImportEfu(wstring_view path, FileIndex& out, wstring* err);

bool ImportEfuWithParents(wstring_view path, FileIndex& out, wstring* err);

bool ImportFileListText(wstring_view path, FileIndex& out, wstring* err);

wstring FormatLocalDateTime(int64_t unix_seconds);
wstring FormatFileTimeUtc(int64_t unix_seconds, bool with_seconds);

void BuildDemoIndex(FileIndex& index);

int SelfTest();

}

#endif SEARCH_H714EE39CDE3C11766EA4260F64DD3723
