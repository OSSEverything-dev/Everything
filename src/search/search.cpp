#include "ev/search.h"
#include "regex_engine.h"
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace ev::search {

std::wstring BuiltinSearchFilterText(BuiltinSearchFilter filter)
{
	static const wchar_t kVideos[] =
		L"ext:3g2;3gp;3gp2;3gpp;amr;amv;asf;avi;bdmv;bik;d2v;divx;drc;dsa;dsm;dss;dsv;evo;f4v;flc;fli;flic;flv;hdmov;ifo;ivf;m1v;m2p;m2t;m2ts;m2v;m4v;mkv;mp2v;mp4;mp4v;mpe;mpeg;mpg;mpls;mpv2;mpv4;mov;mts;ogm;ogv;pss;pva;qt;ram;ratdvd;rm;rmm;rmvb;roq;rpm;smil;smk;swf;tp;tpr;ts;vob;vp6;webm;wm;wmp;wmv";
	static const wchar_t kCompressed[] =
		L"ext:7z;ace;arj;bz2;cab;gz;gzip;jar;r00;r01;r02;r03;r04;r05;r06;r07;r08;r09;r10;r11;r12;r13;r14;r15;r16;r17;r18;r19;r20;r21;r22;r23;r24;r25;r26;r27;r28;r29;rar;tar;tgz;z;zip";
	static const wchar_t kAudio[] =
		L"ext:aac;ac3;aif;aifc;aiff;au;cda;dts;fla;flac;it;m1a;m2a;m3u;m4a;m4b;m4p;mid;midi;mka;mod;mp2;mp3;mpa;ogg;ra;rmi;snd;spc;umx;voc;wav;wma;xm";
	static const wchar_t kPictures[] =
		L"ext:ani;bmp;gif;ico;jpe;jpeg;jpg;pcx;png;psd;tga;tif;tiff;webp;wmf";
	static const wchar_t kExecutables[] = L"ext:bat;cmd;exe;msi;msp;scr";
	static const wchar_t kDocuments[] =
		L"ext:c;chm;cpp;csv;cxx;doc;docm;docx;dot;dotm;dotx;h;hpp;htm;html;hxx;ini;java;lua;mht;mhtml;odt;pdf;potx;potm;ppam;ppsm;ppsx;pps;ppt;pptm;pptx;rtf;sldm;sldx;thmx;txt;vsd;wpd;wps;wri;xlam;xls;xlsb;xlsm;xlsx;xltm;xltx;xml";
	switch (filter) {
	case BuiltinSearchFilter::Everything:
		return std::wstring();
	case BuiltinSearchFilter::Audio:
		return kAudio;
	case BuiltinSearchFilter::Compressed:
		return kCompressed;
	case BuiltinSearchFilter::Document:
		return kDocuments;
	case BuiltinSearchFilter::Executable:
		return kExecutables;
	case BuiltinSearchFilter::Folder:
		return L"folder:";
	case BuiltinSearchFilter::Picture:
		return kPictures;
	case BuiltinSearchFilter::Video:
		return kVideos;
	}
	return std::wstring();
}

std::wstring CombineFilterSearch(std::wstring_view filter_search, std::wstring_view query)
{
	if (filter_search.empty()) {
		return std::wstring(query);
	}
	if (query.empty()) {
		return std::wstring(filter_search);
	}
	std::wstring combined(query);
	combined.push_back(L' ');
	combined.append(filter_search);
	return combined;
}

namespace {

constexpr int64_t kEpochBiasSeconds = 11644473600ll;

int64_t LocalNoonPlusDays(int days)
{
	SYSTEMTIME st{};
	st.wYear = 2024;
	st.wMonth = 1;
	st.wDay = 1;
	st.wHour = 12;
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&st, &ft)) {
		return 0;
	}
	ULARGE_INTEGER u{};
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	u.QuadPart += static_cast<uint64_t>(days) * 86400ull * 10000000ull;
	ft.dwLowDateTime = u.LowPart;
	ft.dwHighDateTime = u.HighPart;
	SYSTEMTIME local{};
	if (!::FileTimeToSystemTime(&ft, &local)) {
		return 0;
	}
	SYSTEMTIME utc{};
	if (!::TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc)) {
		utc = local;
	}
	if (!::SystemTimeToFileTime(&utc, &ft)) {
		return 0;
	}
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	return static_cast<int64_t>(u.QuadPart / 10000000ull) - kEpochBiasSeconds;
}

int64_t LocalTodayNoon()
{
	SYSTEMTIME st{};
	::GetLocalTime(&st);
	st.wHour = 12;
	st.wMinute = 0;
	st.wSecond = 0;
	st.wMilliseconds = 0;
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&st, &ft)) {
		return 0;
	}
	ULARGE_INTEGER u{};
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	u.QuadPart += static_cast<uint64_t>(0) * 86400ull * 10000000ull;
	ft.dwLowDateTime = u.LowPart;
	ft.dwHighDateTime = u.HighPart;
	SYSTEMTIME utc{};
	if (!::TzSpecificLocalTimeToSystemTime(nullptr, &st, &utc)) {
		utc = st;
	}
	if (!::SystemTimeToFileTime(&utc, &ft)) {
		return 0;
	}
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	return static_cast<int64_t>(u.QuadPart / 10000000ull) - kEpochBiasSeconds;
}

struct TestContext {
	int m_nPassed = 0;
	int m_nFailed = 0;

	void Check(bool condition, const std::string& label)
	{
		if (condition) {
			++m_nPassed;
			std::printf("PASS  %s\n", label.c_str());
		} else {
			++m_nFailed;
			std::printf("FAIL  %s\n", label.c_str());
		}
	}
};

void FilterChildConstraints(const Query& query, const std::vector<FileEntry>& entries,
							std::vector<const FileEntry*>& hits);
void FilterFileListConstraints(const Query& query, const class FileIndex& index,
							   std::vector<const FileEntry*>& hits);
void FilterSessionRunCountConstraints(const Query& query, const class FileIndex& index,
									  std::vector<const FileEntry*>& hits);
int CountHits(const FileIndex& index, wstring_view text, const Config& config = Config{})
{
	Query query = Query::Parse(text, config);
	if (!query.ok) {
		return -1;
	}
	Matcher matcher(query);
	vector<const FileEntry*> hits;
	for (const FileEntry& entry : index.GetEntries()) {
		if (matcher.Match(entry)) {
			hits.push_back(&entry);
		}
	}
	FilterChildConstraints(query, index.GetEntries(), hits);
	FilterFileListConstraints(query, index, hits);
	FilterSessionRunCountConstraints(query, index, hits);
	FilterDupes(query, hits, &index);
	return static_cast<int>(hits.size());
}

void CheckQuery(TestContext& ctx, const FileIndex& index, const wchar_t* text, int expected)
{
	const int actual = CountHits(index, text);
	std::string label = "count \"";
	label += WideToUtf8(text);
	label += "\" = " + std::to_string(expected);
	if (actual != expected) {
		label += " (got " + std::to_string(actual) + ")";
	}
	ctx.Check(actual == expected, label);
}

void CheckParseError(TestContext& ctx, const wchar_t* text)
{
	wstring error;
	Query query = Query::Parse(text, Config{}, &error);
	std::string label = "parse error \"";
	label += WideToUtf8(text);
	label += "\"";
	if (query.ok) {
		label += " (unexpectedly ok)";
	} else if (!error.empty()) {
		label += " -> " + WideToUtf8(error);
	}
	ctx.Check(!query.ok, label);
}

vector<const FileEntry*> RunSearch(const FileIndex& index, wstring_view text, SortField field,
								   bool ascending, size_t count = 1000)
{
	SortSpec sort;
	sort.field = field;
	sort.ascending = ascending;
	SearchResponse response;
	wstring error;
	index.Search(text, Config{}, sort, 0, count, response, &error);
	return response.results;
}

void AddDupeFixture(FileIndex& index)
{
	FileEntry a;
	a.name = L"dup.txt";
	a.path = L"C:\\Dup\\a";
	a.size = 10;
	a.date_modified = 100;
	index.Add(a);
	FileEntry b = a;
	b.path = L"C:\\Dup\\b";
	b.size = 20;
	b.date_modified = 200;
	index.Add(b);
	FileEntry c = a;
	c.name = L"unique.txt";
	c.path = L"C:\\Dup\\c";
	c.date_modified = 300;
	index.Add(c);
	FileEntry d = a;
	d.name = L"other.txt";
	d.path = L"C:\\Dup\\d";
	d.size = 30;
	d.date_modified = 400;
	index.Add(d);
	index.Finalize();
}

void AddSpacedPathFixture(FileIndex& index)
{
	FileEntry file;
	file.name = L"tool.exe";
	file.path = L"C:\\Program Files\\App";
	file.size = 1;
	index.Add(file);

	FileEntry root;
	root.name = L"C:";
	root.path = L"";
	root.is_folder = true;
	index.Add(root);
	index.Finalize();
}

void AddDateFixture(FileIndex& index)
{
	const int64_t today = LocalTodayNoon();
	const wchar_t* names[] = {L"today.txt", L"yesterday.txt", L"tomorrow.txt", L"older.txt"};
	const int64_t offsets[] = {0, -86400, 86400, -2 * 86400};
	for (int i = 0; i < 4; ++i) {
		FileEntry e;
		e.name = names[i];
		e.path = L"C:\\Dates";
		e.size = 1;
		e.date_modified = today + offsets[i];
		e.date_created = (i == 1) ? today : today - 10 * 86400;
		e.date_accessed = (i == 2) ? today : today - 20 * 86400;
		index.Add(e);
	}
	index.Finalize();
}

void TestParserAndMatcher(TestContext& ctx, const FileIndex& demo)
{
	std::printf("\n[parser + matcher]\n");
	CheckQuery(ctx, demo, L"", 100);
	CheckQuery(ctx, demo, L"file", 90);
	CheckQuery(ctx, demo, L"FILE", 90);
	CheckQuery(ctx, demo, L"case:FILE", 0);
	CheckQuery(ctx, demo, L"dir_03", 1);
	CheckQuery(ctx, demo, L"path:dir_03", 10);
	CheckQuery(ctx, demo, L"nopath:dir_03", 1);
	CheckQuery(ctx, demo, L"*.txt", 12);
	CheckQuery(ctx, demo, L"*file_00?.jpg", 2);
	CheckQuery(ctx, demo, L"ext:jpg;png", 23);
	CheckQuery(ctx, demo, L"file: ext:txt", 12);
	CheckQuery(ctx, demo, L"folder:", 10);
	CheckQuery(ctx, demo, L"!file:", 10);
	CheckQuery(ctx, demo, L"file: folder:", 0);
	CheckQuery(ctx, demo, L"empty:", 2);
	CheckQuery(ctx, demo, L"!empty:", 98);
	CheckQuery(ctx, demo, L"size:>1mb", 58);
	CheckQuery(ctx, demo, L"size:1mb..2mb", 33);
	CheckQuery(ctx, demo, L"size:<1mb", 31);
	CheckQuery(ctx, demo, L"size:32kb", 1);
	CheckQuery(ctx, demo, L"ext:txt size:>1mb", 8);
	CheckQuery(ctx, demo, L"dm:2024-01-01", 1);
	CheckQuery(ctx, demo, L"dm:2024-01-01..2024-01-10", 10);
	CheckQuery(ctx, demo, L"dm:>2024-03-29", 11);
	CheckQuery(ctx, demo, L"dm:<2024-01-02", 1);
	CheckQuery(ctx, demo, L"attrib:H", 9);
	CheckQuery(ctx, demo, L"attrib:R", 6);
	CheckQuery(ctx, demo, L"attrib:H/R", 3);
	CheckQuery(ctx, demo, L"foo bar", 0);
	CheckQuery(ctx, demo, L"file_000|dir_00", 2);
	CheckQuery(ctx, demo, L"!file_000", 99);
	CheckQuery(ctx, demo, L"\"file_000.txt\"", 1);
	CheckQuery(ctx, demo, L"\"file 000\"", 0);
	CheckQuery(ctx, demo, L"regex:^file_0[0-9][0-9]\\.txt$", 12);
	CheckQuery(ctx, demo, L"regex:^dir_0[0-4]$", 5);
	CheckQuery(ctx, demo, L"wholeword:txt", 12);
	CheckQuery(ctx, demo, L"wholeword:file", 0);
	CheckQuery(ctx, demo, L"path:Demo", 100);
	CheckQuery(ctx, demo, L"!ext:txt", 88);

	CheckQuery(ctx, demo, L"(file_000|file_001) ext:txt", 0);
	CheckQuery(ctx, demo, L"!(file_000|file_001)", 100);
	CheckQuery(ctx, demo, L"dupe:", 0);

	CheckQuery(ctx, demo, L"type:folder", 21);
	CheckQuery(ctx, demo, L"type:zzzz", 0);
	CheckQuery(ctx, demo, L"!type:zzzz", 100);
	CheckQuery(ctx, demo, L"!type:folder", 79);

	CheckQuery(ctx, demo, L"child:dir_00", 0);
	CheckQuery(ctx, demo, L"child:file_000", 1);
	CheckQuery(ctx, demo, L"!child:dir_00", 100);
	CheckQuery(ctx, demo, L"childcount:9", 10);
	CheckQuery(ctx, demo, L"childfilecount:9", 10);
	CheckQuery(ctx, demo, L"childfoldercount:0", 10);
	CheckQuery(ctx, demo, L"childcount:0", 0);
	CheckQuery(ctx, demo, L"regex:zzz|dir_00", 1);
	CheckQuery(ctx, demo, L"regex:content:ZZQ(ALPHA|BETA)", 0);
	CheckQuery(ctx, demo, L"regex:\\bfile_000\\b", 1);
	CheckQuery(ctx, demo, L"regex:\\Bfile_000", 0);
	CheckQuery(ctx, demo, L"regex:\\b", 100);

	CheckQuery(ctx, demo, L"<file_000|file_001>", 2);
	CheckQuery(ctx, demo, L"<file_000 file_001>", 0);
	CheckQuery(ctx, demo, L"<>", 100);
	CheckQuery(ctx, demo, L"<", 100);
	CheckQuery(ctx, demo, L">", 0);
	CheckQuery(ctx, demo, L"!<file_000|file_001>", 98);
	CheckQuery(ctx, demo, L"runcount:0", 100);
	CheckQuery(ctx, demo, L"runcount:unknown", 100);
	CheckQuery(ctx, demo, L"daterun:unknown", 0);
	CheckQuery(ctx, demo, L"root:", 0);
	CheckQuery(ctx, demo, L"filelist:", 0);
	CheckQuery(ctx, demo, L"filelistfilename:x", 0);

	CheckQuery(ctx, demo, L"root:", 0);
	CheckQuery(ctx, demo, L"dm:2020", 0);
	CheckQuery(ctx, demo, L"dm:202001", 0);
	CheckQuery(ctx, demo, L"dm:20200115", 0);
	CheckQuery(ctx, demo, L"dm:20200115T10:30:00.000", 0);
	CheckQuery(ctx, demo, L"dm:01/15/2020", 0);
	CheckQuery(ctx, demo, L"dm:january", 0);
	CheckQuery(ctx, demo, L"dm:friday", 0);
	CheckQuery(ctx, demo, L"dm:last2weeks", 0);
	CheckQuery(ctx, demo, L"dm:coming2weeks", 0);
	CheckQuery(ctx, demo, L"dm:>=2020", 100);
	CheckQuery(ctx, demo, L"ascii: file_000", 1);
	CheckQuery(ctx, demo, L"utf8: file_000", 1);
	CheckQuery(ctx, demo, L"noascii: file_000", 1);
	CheckQuery(ctx, demo, L"filtercase: file_000", 1);
	CheckQuery(ctx, demo, L"nofiltercase: file_000", 1);
	CheckQuery(ctx, demo, L"filterpath: file_000", 1);
	CheckQuery(ctx, demo, L"nofilterwholeword: file_000", 1);

	CheckQuery(ctx, demo, L"file_0*", 90);
	CheckQuery(ctx, demo, L"*_000.txt", 1);
	CheckQuery(ctx, demo, L"file_00?.txt", 2);
	CheckQuery(ctx, demo, L"file_000.?xt", 1);
	CheckQuery(ctx, demo, L"wildcards: file_0*", 90);

	CheckQuery(ctx, demo, L"nowildcards: file_000.?xt", 1);
	CheckQuery(ctx, demo, L"wildcards:false file_000.?xt", 0);
	CheckQuery(ctx, demo, L"filelist:file_000.txt", 1);
	CheckQuery(ctx, demo, L"filelist:file_000.txt|file_008.txt", 2);
	CheckQuery(ctx, demo, L"filelist:FILE_000.TXT", 1);
	CheckQuery(ctx, demo, L"filelist:", 0);
	CheckQuery(ctx, demo, L"filelist:file_0*", 0);
	CheckQuery(ctx, demo, L"filelistfilename:", 100);
	CheckQuery(ctx, demo, L"filelistfilename:x", 0);
	{
		ctx.Check(SortTypeName(SortField::Name, true) == std::wstring(L"NAME_ASCENDING"),
				  "sort type NAME_ASCENDING");
		ctx.Check(SortTypeName(SortField::Path, false) == std::wstring(L"PATH_DESCENDING"),
				  "sort type PATH_DESCENDING");
		ctx.Check(SortTypeName(SortField::RunCount, true) == std::wstring(L"NAME_ASCENDING"),
				  "sort type RunCount fallback");
		ctx.Check(SortTypeName(SortField::DateRun, false) == std::wstring(L"NAME_ASCENDING"),
				  "sort type DateRun fallback");
		SortField sf = SortField::Name;
		bool asc = true;
		ctx.Check(SortFieldFromName(L"run_count", sf) && sf == SortField::RunCount,
				  "sort field run_count");
		ctx.Check(SortFieldFromName(L"date_run", sf) && sf == SortField::DateRun,
				  "sort field date_run");
		ctx.Check(SortTypeFromName(L"NAME_DESCENDING", sf, asc) && !asc && sf == SortField::Name,
				  "sort type parse");
	}
	{
		ctx.Check(BuiltinSearchFilterText(BuiltinSearchFilter::Everything).empty(),
				  "filter Everything = empty");
		ctx.Check(BuiltinSearchFilterText(BuiltinSearchFilter::Folder) == L"folder:",
				  "filter Folder = folder:");
		const std::wstring wstrAudio = BuiltinSearchFilterText(BuiltinSearchFilter::Audio);
		ctx.Check(wstrAudio.find(L"ext:") == 0
			&& wstrAudio.find(L"mp3") != std::wstring::npos
			&& wstrAudio.find(L"wav") != std::wstring::npos,
				  "filter Audio = audio ext list");
		const std::wstring wstrVideo = BuiltinSearchFilterText(BuiltinSearchFilter::Video);
		ctx.Check(wstrVideo.find(L"mkv") != std::wstring::npos
			&& wstrVideo.find(L"mp4") != std::wstring::npos,
				  "filter Video = video ext list");
		const std::wstring wstrCompressed =
			BuiltinSearchFilterText(BuiltinSearchFilter::Compressed);
		ctx.Check(wstrCompressed.find(L"7z") != std::wstring::npos
			&& wstrCompressed.find(L"zip") != std::wstring::npos,
				  "filter Compressed = compressed ext list");
		const std::wstring wstrDoc = BuiltinSearchFilterText(BuiltinSearchFilter::Document);
		ctx.Check(wstrDoc.find(L"docx") != std::wstring::npos
			&& wstrDoc.find(L"pdf") != std::wstring::npos,
				  "filter Document = document ext list");
		const std::wstring wstrExe = BuiltinSearchFilterText(BuiltinSearchFilter::Executable);
		ctx.Check(wstrExe.find(L"bat") != std::wstring::npos
			&& wstrExe.find(L"exe") != std::wstring::npos,
				  "filter Executable = executable ext list");
		const std::wstring wstrPic = BuiltinSearchFilterText(BuiltinSearchFilter::Picture);
		ctx.Check(wstrPic.find(L"jpg") != std::wstring::npos
			&& wstrPic.find(L"png") != std::wstring::npos,
				  "filter Picture = picture ext list");
		ctx.Check(CombineFilterSearch(L"ext:txt", L"name") == L"name ext:txt",
				  "combine filter search order");
		ctx.Check(CombineFilterSearch(L"", L"x") == L"x" && CombineFilterSearch(L"f", L"") == L"f",
				  "combine filter empty side");
		Config cfg_filter;
		cfg_filter.filter_search = L"folder:";
		ctx.Check(CountHits(demo, L"", cfg_filter) == 10, "config filter_search folder: = 10");
		Config cfg_filter2;
		cfg_filter2.filter_search = L"ext:txt";
		ctx.Check(CountHits(demo, L"file_000", cfg_filter2) == 1, "config filter_search AND query");
	}
	CheckQuery(ctx, demo, L"album:abc", 0);
	CheckQuery(ctx, demo, L"!album:abc", 100);
	CheckQuery(ctx, demo, L"artist:x", 0);
	CheckQuery(ctx, demo, L"genre:x", 0);
	CheckQuery(ctx, demo, L"width:>0", 0);
	CheckQuery(ctx, demo, L"content:abc", 0);
	CheckQuery(ctx, demo, L"root:", 0);
	CheckQuery(ctx, demo, L"child:dir_00", 0);
	CheckQuery(ctx, demo, L"shell:desktop", 0);
	CheckQuery(ctx, demo, L"filelistfilename:x", 0);
	CheckQuery(ctx, demo, L"parent:C:\\Demo", 10);
	CheckQuery(ctx, demo, L"parent:C:\\demo", 10);
	CheckQuery(ctx, demo, L"infolder:C:\\Demo", 10);
	CheckQuery(ctx, demo, L"nosubfolders:C:\\Demo", 10);
	CheckQuery(ctx, demo, L"parent:C:\\Demo\\dir_00", 9);
	CheckQuery(ctx, demo, L"foobarquux:abc", 0);

	CheckQuery(ctx, demo, L"content:zzzz", 0);
	CheckQuery(ctx, demo, L"!content:zzzz", 100);
	CheckQuery(ctx, demo, L"regex:content:^abc$", 0);
	CheckQuery(ctx, demo, L"!width:>0", 100);
	CheckQuery(ctx, demo, L"album:", 0);
	CheckQuery(ctx, demo, L"!album:", 100);
	CheckQuery(ctx, demo, L"fsi:0", 100);
	CheckQuery(ctx, demo, L"fsi:1", 0);
	CheckQuery(ctx, demo, L"daterun:today", 0);
	CheckQuery(ctx, demo, L"dr:today", 0);
	CheckQuery(ctx, demo, L"apos:abc", 0);
	{
		SortSpec m6_sort;
		m6_sort.field = SortField::Name;
		m6_sort.ascending = true;
		SearchResponse m6_response;
		wstring m6_error;
		demo.Search(L"count:7", Config{}, m6_sort, 0, 100, m6_response, &m6_error);
		ctx.Check(m6_response.total == 7, "count:7 totalResults == 7");
	}

	std::printf("\n[parser errors]\n");
	CheckParseError(ctx, L"\"unterminated");
	CheckQuery(ctx, demo, L"(file", 0);
	CheckParseError(ctx, L"size:>abc");
	CheckParseError(ctx, L"dm:2024-13-01");
	CheckQuery(ctx, demo, L"ext:", 0);
	CheckQuery(ctx, demo, L"attrib:Q", 100);
	CheckParseError(ctx, L"size:1mb..");
	CheckParseError(ctx, L"a |");
	CheckQuery(ctx, demo, L"dupe:bogus", 0);
}

void TestConstraintsAndDupes(TestContext& ctx)
{
	std::printf("\n[dupe / relative dates]\n");
	FileIndex dupes;
	AddDupeFixture(dupes);
	CheckQuery(ctx, dupes, L"dupe:", 2);
	CheckQuery(ctx, dupes, L"dupe:size", 0);
	CheckQuery(ctx, dupes, L"dupe:path", 0);
	CheckQuery(ctx, dupes, L"dupe:dm", 0);
	CheckQuery(ctx, dupes, L"!dupe:", 2);
	CheckQuery(ctx, dupes, L"dupe: !dupe:", 0);

	FileIndex dates;
	AddDateFixture(dates);
	CheckQuery(ctx, dates, L"dm:today", 1);
	CheckQuery(ctx, dates, L"dm:yesterday", 1);
	CheckQuery(ctx, dates, L"dc:today", 1);
	CheckQuery(ctx, dates, L"da:today", 1);
	CheckQuery(ctx, dates, L"!dm:today", 3);

	FileIndex accents;
	FileEntry cafe;
	cafe.name = L"caf\u00e9.txt";
	cafe.path = L"C:\\Accents";
	cafe.size = 1;
	accents.Add(cafe);
	accents.Finalize();
	CheckQuery(ctx, accents, L"cafe", 1);
	CheckQuery(ctx, accents, L"diacritics:0 cafe", 1);
	CheckQuery(ctx, accents, L"diacritics:1 cafe", 0);
	CheckQuery(ctx, accents, L"diacritics:1 caf\u00e9", 1);
}

void TestParity(TestContext& ctx, const FileIndex& demo)
{
	std::printf("\n[parity: modifiers / dates / dupe / sort names]\n");

	CheckQuery(ctx, demo, L"not:file_000", 99);

	CheckQuery(ctx, demo, L"wfn:file_000.txt", 1);
	CheckQuery(ctx, demo, L"wfn:file_000", 0);
	CheckQuery(ctx, demo, L"wfn:file_00?.txt", 2);

	CheckQuery(ctx, demo, L"wildcards:*.txt", 12);
	CheckQuery(ctx, demo, L"nowildcards:*.txt", 0);

	CheckQuery(ctx, demo, L"dm:2024", 100);
	CheckQuery(ctx, demo, L"dm:2024-01", 31);
	CheckQuery(ctx, demo, L"dm:january", 0);
	CheckQuery(ctx, demo, L"dm:unknown", 0);
	CheckQuery(ctx, demo, L"dm:last10years", 100);

	CheckQuery(ctx, demo, L"size:tiny", 0);
	CheckQuery(ctx, demo, L"size:small", 3);
	CheckQuery(ctx, demo, L"size:medium", 29);
	CheckQuery(ctx, demo, L"size:large", 58);
	CheckQuery(ctx, demo, L"size:gigantic", 0);
	CheckQuery(ctx, demo, L"size:unknown", 10);

	FileIndex dupes;
	AddDupeFixture(dupes);
	CheckQuery(ctx, dupes, L"sizedupe:", 2);
	CheckQuery(ctx, dupes, L"dupesize:", 2);
	CheckQuery(ctx, dupes, L"dupenamepart:", 2);
	FileIndex dates;
	AddDateFixture(dates);
	CheckQuery(ctx, dates, L"dcdupe:", 0);
	CheckQuery(ctx, dates, L"dadupe:", 0);

	SortField field = SortField::Name;
	bool ascending = true;
	ctx.Check(wcscmp(SortTypeName(SortField::Name, true), L"NAME_ASCENDING") == 0,
			  "SortTypeName NAME_ASCENDING");
	ctx.Check(wcscmp(SortTypeName(SortField::DateRecentlyChanged, false),
					 L"DATE_RECENTLY_CHANGED_DESCENDING") == 0,
			  "SortTypeName DATE_RECENTLY_CHANGED_DESCENDING");
	ctx.Check(SortTypeFromName(L"DATE_MODIFIED_DESCENDING", field, ascending)
		&& field == SortField::DateModified
		&& !ascending,
			  "SortTypeFromName DATE_MODIFIED_DESCENDING");
	ctx.Check(SortTypeFromName(L"FILE_LIST_FILENAME_ASCENDING", field, ascending)
		&& field == SortField::FileListFilename
		&& ascending,
			  "SortTypeFromName FILE_LIST_FILENAME_ASCENDING");
	ctx.Check(SortFieldFromName(L"attributes", field) && field == SortField::Attributes,
			  "SortFieldFromName attributes");
	ctx.Check(SortFieldFromName(L"date_recently_changed", field)
		&& field == SortField::DateRecentlyChanged,
			  "SortFieldFromName date_recently_changed");

	{
		const Query parsed = Query::Parse(L"ext:txt", Config{});
		SearchResponse ref_out;
		uint64_t ref_count = 0;
		DbQueryArgs ref_args;
		ref_args.query = &parsed;
		ref_args.count = 1000;
		ref_args.result_count = &ref_count;
		const uint64_t returned = demo.DbQuerySearch(ref_args, ref_out);
		ctx.Check(parsed.ok
			&& returned == 12
			&& ref_count == 12
			&& ref_out.total == 12
			&& ref_out.results.size() == 12,
				  "DbQuerySearch db entry (12 hits)");
	}

	CheckQuery(ctx, demo, L"regex:(?<=a)b", 0);
	CheckQuery(ctx, demo, L"regex:(?>a)", 0);
	CheckQuery(ctx, demo, L"regex:a*+", 100);
	CheckQuery(ctx, demo, L"regex:\\p{L}", 0);
	CheckQuery(ctx, demo, L"regex:(?=file_000)file_000", 1);

	{
		wchar_t temp_path[MAX_PATH]{};
		wchar_t temp_file[MAX_PATH]{};
		::GetTempPathW(MAX_PATH, temp_path);
		if (::GetTempFileNameW(temp_path, L"efu", 0, temp_file) != 0) {
			const std::string efu =
				"Filename,Size,Date Modified,Date Created,Attributes\r\n"
				"\"C:\\Efu\\a.txt\",100,134394907296288667,134394907296288667,32\r\n"
				"\"C:\\Efu\\b.txt\",200,134394907296288667,134394907296288667,1\r\n"
				"\"C:\\Efu\\sub\",0,134394907296288667,134394907296288667,16\r\n";
			HANDLE file = ::CreateFileW(temp_file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
										FILE_ATTRIBUTE_NORMAL, nullptr);
			bool written_ok = false;
			if (file != INVALID_HANDLE_VALUE) {
				DWORD dwWritten = 0;
				written_ok = ::WriteFile(file, efu.data(), static_cast<DWORD>(efu.size()), &dwWritten,
										 nullptr) != FALSE
					&& dwWritten == efu.size();
				::CloseHandle(file);
			}
			FileIndex imported;
			wstring import_error;
			const bool ok = written_ok && ImportEfu(temp_file, imported, &import_error);
			ctx.Check(ok && imported.size() == 3, "ImportEfu loads 5-column EFU");
			SortSpec efu_sort;
			SearchResponse efu_hits;
			imported.Search(L"ext:txt", Config{}, efu_sort, 0, 10, efu_hits, &import_error);
			ctx.Check(efu_hits.total == 2, "ImportEfu entries searchable");
			const FileEntry* folder = imported.FindByFullPath(L"C:\\Efu\\sub");
			ctx.Check(folder && folder->is_folder && folder->empty_folder,
					  "ImportEfu marks folder/empty flags");
			::DeleteFileW(temp_file);
		}
	}
}

void TestSorting(TestContext& ctx)
{
	std::printf("\n[sorting]\n");
	FileIndex demo;
	BuildDemoIndex(demo);

	auto name_asc = RunSearch(demo, L"", SortField::Name, true);
	ctx.Check(name_asc.size() == 100, "sort name asc returns 100");
	ctx.Check(!name_asc.empty() && name_asc.front()->name == L"dir_00",
			  "sort name asc first dir_00");
	ctx.Check(!name_asc.empty() && name_asc.back()->name == L"file_089.jpg",
			  "sort name asc last file_089");

	auto name_desc = RunSearch(demo, L"", SortField::Name, false);
	ctx.Check(!name_desc.empty() && name_desc.front()->name == L"file_089.jpg",
			  "sort name desc first file_089");
	ctx.Check(!name_desc.empty() && name_desc.back()->name == L"dir_00",
			  "sort name desc last dir_00");

	auto size_desc = RunSearch(demo, L"", SortField::Size, false);
	ctx.Check(!size_desc.empty() && size_desc.front()->name == L"file_089.jpg",
			  "sort size desc first file_089");
	auto size_asc = RunSearch(demo, L"", SortField::Size, true);
	ctx.Check(!size_asc.empty() && size_asc.front()->name == L"dir_00",
			  "sort size asc first dir_00");

	auto date_asc = RunSearch(demo, L"", SortField::DateModified, true);

	bool bDateAscOk = !date_asc.empty();
	for (size_t nI = 1; bDateAscOk && nI < date_asc.size(); ++nI) {
		if (date_asc[nI - 1]->date_modified > date_asc[nI]->date_modified) {
			bDateAscOk = false;
		}
	}
	ctx.Check(bDateAscOk, "sort date_modified asc non-decreasing (no folders-first)");
	const FileEntry* date_first_file = nullptr;
	for (const FileEntry* e : date_asc) {
		if (!e->is_folder) {
			date_first_file = e;
			break;
		}
	}
	ctx.Check(date_first_file && date_first_file->name == L"file_000.txt",
			  "sort date_modified asc first file_000");
	auto ext_asc = RunSearch(demo, L"", SortField::Extension, true);
	ctx.Check(!ext_asc.empty() && ext_asc.front()->is_folder,
			  "sort extension asc empty-extension group first (ordinal)");
	ctx.Check(!ext_asc.empty() && ext_asc.back()->name == L"file_086.zip",
			  "sort extension asc last file_086.zip");

	FileIndex natural;
	FileEntry two;
	two.name = L"file2.txt";
	two.path = L"C:\\Nat";
	natural.Add(two);
	FileEntry ten = two;
	ten.name = L"file10.txt";
	natural.Add(ten);
	natural.Finalize();
	auto sorted = RunSearch(natural, L"", SortField::Name, true);

	ctx.Check(sorted.size() == 2
		&& sorted[0]->name == L"file10.txt"
		&& sorted[1]->name == L"file2.txt",
			  "ordinal sort: file10 before file2");
}

void TestExport(TestContext& ctx, const FileIndex& demo)
{
	std::printf("\n[export]\n");
	SortSpec sort;
	sort.field = SortField::Name;
	sort.ascending = true;
	SearchResponse response;
	wstring error;
	demo.Search(L"file_000", Config{}, sort, 0, 10, response, &error);
	ctx.Check(response.total == 1 && response.results.size() == 1, "export fixture one result");

	const std::string efu = ExportResults(response.results, ExportFormat::Efu, response.total);

	ctx.Check(efu.rfind("Filename,Size,Date Modified,Date Created,Attributes\r\n", 0) == 0,
			  "EFU header (no BOM, 5 columns)");
	ctx.Check(efu.find("\"C:\\Demo\\dir_00\\file_000.txt\",32768,") != std::string::npos,
			  "EFU row: quoted path,size");
	ctx.Check(efu.find(",133") != std::string::npos, "EFU date columns are FILETIME ticks");

	const std::string csv = ExportResults(response.results, ExportFormat::Csv, response.total);
	ctx.Check(csv.size() >= 3 && static_cast<unsigned char>(csv[0]) == 0xEF,
			  "CSV starts with UTF-8 BOM");
	ctx.Check(csv.find("name,path,size,date_modified,date_created,attributes") != std::string::npos,
			  "CSV header");
	ctx.Check(csv.find("file_000.txt") != std::string::npos, "CSV contains name");

	const std::string json = ExportResults(response.results, ExportFormat::Json, response.total);
	ctx.Check(json.rfind("{\"totalResults\":1,\"results\":[", 0) == 0,
			  "JSON envelope and totalResults");
	ctx.Check(json.find("\"type\":\"file\"") != std::string::npos, "JSON type file");
	ctx.Check(json.find("\"name\":\"file_000.txt\"") != std::string::npos, "JSON name escaped");
	ctx.Check(json.find("\"date_modified\":\"") != std::string::npos, "JSON date_modified");

	const std::string txt = ExportResults(response.results, ExportFormat::Txt, response.total);
	ctx.Check(txt.find("C:\\Demo\\dir_00\\file_000.txt") != std::string::npos,
			  "TXT contains full path");

	FileIndex weird;
	FileEntry entry;
	entry.name = L"a\"b,c.txt";
	entry.path = L"C:\\Weird";
	entry.size = 7;
	entry.date_modified = LocalNoonPlusDays(0);
	weird.Add(entry);
	weird.Finalize();
	SearchResponse wr;
	weird.Search(L"a", Config{}, sort, 0, 10, wr, &error);
	const std::string wjson = ExportResults(wr.results, ExportFormat::Json, wr.total);
	const std::string wcsv = ExportResults(wr.results, ExportFormat::Csv, wr.total);
	ctx.Check(wjson.find("a\\\"b,c.txt") != std::string::npos, "JSON escapes quote");
	ctx.Check(wcsv.find("\"a\"\"b,c.txt\"") != std::string::npos, "CSV doubles quote");
}

}

void FileString::Release() noexcept
{
	if ((Flags() & kOwned) != 0) {
		delete[] m_pData;
	}
	m_pData = L"";
	SetLengthFlags(0, 0);
}

void FileString::SetView(const wchar_t* data, size_t len, uint32_t extra_flags) noexcept
{
	Release();
	if (len != 0 && data != nullptr) {
		m_pData = data;
		SetLengthFlags(static_cast<uint32_t>(len), extra_flags);
	}
}

FileString::FileString(const FileString& other)
{
	*this = other;
}

FileString::FileString(FileString&& other) noexcept
{
	m_pData = other.m_pData;
	m_ulLenFlags = other.m_ulLenFlags;
	other.m_pData = L"";
	other.m_ulLenFlags = 0;
}

FileString::~FileString()
{
	Release();
}

FileString& FileString::operator=(const FileString& other)
{
	if (this == &other) {
		return *this;
	}
	Release();
	const std::wstring_view text = other.view();
	if (!text.empty()) {
		wchar_t* memory = new wchar_t[text.size()];
		std::memcpy(memory, text.data(), text.size() * sizeof(wchar_t));
		m_pData = memory;
		SetLengthFlags(static_cast<uint32_t>(text.size()), kOwned);
	}
	return *this;
}

FileString& FileString::operator=(FileString&& other) noexcept
{
	if (this == &other) {
		return *this;
	}
	Release();
	m_pData = other.m_pData;
	m_ulLenFlags = other.m_ulLenFlags;
	other.m_pData = L"";
	other.m_ulLenFlags = 0;
	return *this;
}

FileString& FileString::operator=(const wchar_t* text)
{
	const std::wstring_view borrowed(text ? text : L"");
	SetView(borrowed.data(), borrowed.size());
	return *this;
}

FileString& FileString::operator=(const std::wstring& text)
{
	Release();
	if (!text.empty()) {
		wchar_t* memory = new wchar_t[text.size()];
		std::memcpy(memory, text.data(), text.size() * sizeof(wchar_t));
		m_pData = memory;
		SetLengthFlags(static_cast<uint32_t>(text.size()), kOwned);
	}
	return *this;
}

FileString& FileString::operator=(std::wstring_view text) noexcept
{
	SetView(text.data(), text.size());
	return *this;
}

FileString FileString::substr(size_t pos, size_t count) const noexcept
{
	const std::wstring_view text = view();
	if (pos > text.size()) {
		pos = text.size();
	}
	const size_t remain = text.size() - pos;
	if (count > remain) {
		count = remain;
	}
	FileString out;
	out.m_pData = m_pData + pos;
	out.SetLengthFlags(static_cast<uint32_t>(count), 0);
	return out;
}

const wchar_t* StringArena::Append(std::wstring_view text, std::wstring_view tail)
{
	const size_t total = text.size() + tail.size();
	if (total == 0) {
		return L"";
	}
	if (m_vecBlocks.empty() || m_vecBlocks.back().m_nCap - m_vecBlocks.back().m_nUsed < total) {
		Block block;
		block.m_nCap = total > kBlockChars ? total : kBlockChars;
		block.m_pChars.reset(new wchar_t[block.m_nCap]);
		m_vecBlocks.push_back(std::move(block));
	}
	Block& block = m_vecBlocks.back();
	wchar_t* dest = block.m_pChars.get() + block.m_nUsed;
	if (!text.empty()) {
		std::memcpy(dest, text.data(), text.size() * sizeof(wchar_t));
	}
	if (!tail.empty()) {
		std::memcpy(dest + text.size(), tail.data(), tail.size() * sizeof(wchar_t));
	}
	block.m_nUsed += total;
	m_nUsedChars += total;
	return dest;
}

void StringArena::Clear()
{
	m_vecBlocks.clear();
	m_nUsedChars = 0;
}

namespace {

uint32_t HashDirPath(std::wstring_view path)
{
	uint32_t h = 2166136261u;
	for (wchar_t c : path) {
		h ^= static_cast<uint32_t>(c);
		h *= 16777619u;
	}
	return h == 0 ? 1 : h;
}

bool NameNeedsFold(std::wstring_view name)
{
	for (wchar_t c : name) {
		if (c >= L'A' && c <= L'Z') {
			return true;
		}
		if (c > 127) {
			return true;
		}
	}
	return false;
}

}

void FileIndex::AdoptStrings(FileEntry& entry)
{

	const std::wstring_view name = entry.name.view();
	if (!name.empty()) {
		if (NameNeedsFold(name)) {
			m_wstrAdoptScratch.resize(name.size());
			for (size_t i = 0; i < name.size(); ++i) {
				m_wstrAdoptScratch[i] =
					static_cast<wchar_t>(::towlower(static_cast<wint_t>(name[i])));
			}
			const wchar_t* chars = m_NameArena.Append(name, m_wstrAdoptScratch);
			entry.name.SetView(chars, name.size(), FileString::kFolded | FileString::kNormalized);
		} else {
			const wchar_t* chars = m_NameArena.Append(name);
			entry.name.SetView(chars, name.size(), FileString::kNormalized);
		}
	} else {
		entry.name.SetView(L"", 0, FileString::kNormalized);
	}

	const std::wstring_view path = entry.path.view();
	if (path.empty()) {
		entry.path.SetView(L"", 0);
	} else {
		uint32_t len = 0;
		const wchar_t* chars = InternDir(path, &len);
		// Interned directory blocks hold [path][folded path]; expose the folded
		// copy so path sorting never has to fold at comparison time.
		entry.path.SetView(chars, len, FileString::kFolded);
	}
}

const wchar_t* FileIndex::InternDir(std::wstring_view path, uint32_t* out_len)
{
	if (!m_bDirInternReady) {
		RebuildDirIntern();
	}
	DirIntern& in = m_DirIntern;
	if (in.m_vecTable.empty()) {
		in.m_vecTable.assign(1024, 0);
	}
	const uint32_t hash = HashDirPath(path);
	const size_t mask = in.m_vecTable.size() - 1;
	size_t slot = static_cast<size_t>(hash) & mask;
	for (;;) {
		const uint32_t value = in.m_vecTable[slot];
		if (value == 0) {
			break;
		}
		const DirInfo& info = in.m_vecDirs[value - 1];
		if (info.m_ulHash == hash
			&& info.m_ulLen == path.size()
			&& std::wmemcmp(info.m_pPtr, path.data(), path.size()) == 0)
		{
			*out_len = info.m_ulLen;
			return info.m_pPtr;
		}
		slot = (slot + 1) & mask;
	}
	FoldCaseInto(path, m_wstrDirFoldScratch);
	const wchar_t* chars = m_DirArena.Append(path, m_wstrDirFoldScratch);
	const size_t id = in.m_nCount++;
	in.m_vecDirs.push_back(DirInfo{chars, static_cast<uint32_t>(path.size()), hash});
	in.m_vecTable[slot] = static_cast<uint32_t>(id + 1);
	*out_len = static_cast<uint32_t>(path.size());
	if (in.m_nCount * 20 > in.m_vecTable.size() * 17) {
		std::vector<uint32_t> old;
		old.swap(in.m_vecTable);
		in.m_vecTable.assign(old.size() * 2, 0);
		const size_t grow_mask = in.m_vecTable.size() - 1;
		for (size_t i = 0; i < in.m_vecDirs.size(); ++i) {
			size_t j = static_cast<size_t>(in.m_vecDirs[i].m_ulHash) & grow_mask;
			while (in.m_vecTable[j] != 0) {
				j = (j + 1) & grow_mask;
			}
			in.m_vecTable[j] = static_cast<uint32_t>(i + 1);
		}
	}
	return chars;
}

void FileIndex::ResetDirIntern()
{

	std::vector<DirInfo>().swap(m_DirIntern.m_vecDirs);
	std::vector<uint32_t>().swap(m_DirIntern.m_vecTable);
	m_DirIntern.m_nCount = 0;
	m_bDirInternReady = false;
}

void FileIndex::RebuildDirIntern()
{
	ResetDirIntern();
	m_bDirInternReady = true;
	for (const FileEntry& entry : m_vecEntries) {
		const std::wstring_view path = entry.path.view();
		if (path.empty()) {
			continue;
		}
		uint32_t len = 0;
		InternDir(path, &len);
	}
}

void FileIndex::Add(FileEntry entry)
{
	m_vecEntries.push_back(std::move(entry));
	AdoptStrings(m_vecEntries.back());
	m_bPathIndexBuilt = false;
}

void FileIndex::Clear()
{
	m_vecEntries.clear();
	m_NameArena.Clear();
	m_DirArena.Clear();
	ResetDirIntern();
	m_wstrAdoptScratch.clear();
	m_vecByPath.clear();
	m_pDupNames.reset();
	m_vecDupFlags.clear();
	m_ullDupEntryCount = 0;
	m_bDerivedReady = false;
	m_vecNamepartDupeFlags.clear();
	m_bNamepartReady = false;
	m_bPathIndexBuilt = false;
}

void FileIndex::Finalize()
{

	m_bPathIndexBuilt = false;

	ResetDirIntern();
	m_wstrAdoptScratch.clear();
	m_wstrAdoptScratch.shrink_to_fit();
}

namespace {

constexpr size_t kNameBuckets = 0x10001;
}

const std::vector<uint32_t>& FileIndex::NameAscendingOrder() const
{
	if (m_bNameOrderBuilt) {
		return m_vecNameOrder;
	}
	static std::mutex name_order_build_mu;
	std::lock_guard<std::mutex> lock(name_order_build_mu);
	if (m_bNameOrderBuilt) {
		return m_vecNameOrder;
	}
	const size_t n = m_vecEntries.size();
	m_vecNameOrder.resize(n);

	const auto folded_first = [this](uint32_t i) -> uint32_t {
		return NameOrderBucket(m_vecEntries[i]);
	};
	std::vector<uint32_t> bucket_of(n);
	std::vector<uint32_t> counts(kNameBuckets + 1, 0);
	for (size_t i = 0; i < n; ++i) {
		uint32_t b = folded_first(static_cast<uint32_t>(i));
		bucket_of[i] = b;
		++counts[b + 1];
	}
	for (size_t b = 0; b < kNameBuckets; ++b) {
		counts[b + 1] += counts[b];
	}
	std::vector<uint32_t> starts(counts.begin(), counts.end());
	std::vector<uint32_t> cursor = starts;
	for (size_t i = 0; i < n; ++i) {
		m_vecNameOrder[cursor[bucket_of[i]]++] = static_cast<uint32_t>(i);
	}
	unsigned hw = std::thread::hardware_concurrency();
	if (hw == 0) {
		hw = 4;
	}
	if (hw > 8) {
		hw = 8;
	}
	if (n >= 200000u && hw >= 2) {
		// Deal buckets largest-first through a shared cursor: round-robin by
		// bucket id leaves the big first-letter buckets stacked on one thread.
		std::vector<uint32_t> work;
		work.reserve(kNameBuckets);
		for (size_t b = 0; b < kNameBuckets; ++b) {
			if (counts[b + 1] - starts[b] >= 2) {
				work.push_back(static_cast<uint32_t>(b));
			}
		}
		std::sort(work.begin(), work.end(), [&starts, &counts](uint32_t a, uint32_t b) {
			return (counts[a + 1] - starts[a]) > (counts[b + 1] - starts[b]);
		});
		std::atomic<size_t> cursor{0};
		std::vector<std::thread> threads;
		threads.reserve(hw);
		for (unsigned t = 0; t < hw; ++t) {
			threads.emplace_back([this, &work, &cursor, &starts, &counts]() {
				for (;;) {
					const size_t k = cursor.fetch_add(1, std::memory_order_relaxed);
					if (k >= work.size()) {
						return;
					}
					if (m_pBuildCancel && m_pBuildCancel->load()) {
						return;
					}
					const uint32_t b = work[k];
					const size_t s = starts[b];
					const size_t e = counts[b + 1];
					std::sort(m_vecNameOrder.begin() + static_cast<ptrdiff_t>(s),
							  m_vecNameOrder.begin() + static_cast<ptrdiff_t>(e),
							  [this](uint32_t x, uint32_t y) {
								  const int nCmp =
									  CompareNameAscending(&m_vecEntries[x], &m_vecEntries[y]);
								  if (nCmp != 0) {
								  	return nCmp < 0;
								  }
								  return x < y;
							  });
				}
			});
		}
		for (std::thread& th : threads) {
			th.join();
		}
	} else {
		std::sort(m_vecNameOrder.begin(), m_vecNameOrder.end(), [this](uint32_t x, uint32_t y) {
			const int nCmp = CompareNameAscending(&m_vecEntries[x], &m_vecEntries[y]);
			if (nCmp != 0) {
				return nCmp < 0;
			}
			return x < y;
		});
	}
	m_vecNameRank.resize(m_vecEntries.size());
	for (size_t i = 0; i < m_vecNameOrder.size(); ++i) {
		m_vecNameRank[m_vecNameOrder[i]] = static_cast<uint32_t>(i);
	}
	m_bNameOrderBuilt = true;
	return m_vecNameOrder;
}

const std::vector<uint32_t>& FileIndex::NameRank() const
{
	(void)NameAscendingOrder();
	return m_vecNameRank;
}

const std::vector<uint32_t>& FileIndex::PathAscendingOrder() const
{
	if (m_bPathOrderBuilt) {
		return m_vecPathOrder;
	}
	static std::mutex path_order_build_mu;
	std::lock_guard<std::mutex> lock(path_order_build_mu);
	if (m_bPathOrderBuilt) {
		return m_vecPathOrder;
	}
	const size_t n = m_vecEntries.size();
	m_vecPathOrder.resize(n);
	for (size_t i = 0; i < n; ++i) {
		m_vecPathOrder[i] = static_cast<uint32_t>(i);
	}
	// Same order as SortLess(..., {Path, true}): path, then name/path/pointer.
	const auto less = [this](uint32_t x, uint32_t y) {
		const FileEntry& a = m_vecEntries[x];
		const FileEntry& b = m_vecEntries[y];
		int nCmp = ComparePathNatural(a.path, b.path);
		if (nCmp == 0) {
			nCmp = CompareNameAscending(&a, &b);
		}
		return nCmp < 0;
	};
	unsigned hw = std::thread::hardware_concurrency();
	if (hw == 0) {
		hw = 4;
	}
	if (hw > 8) {
		hw = 8;
	}
	if (n >= 100000u && hw >= 2) {
		// ComparePathNatural is a locale-aware compare; sort chunks in parallel
		// and merge, which is much cheaper than one thread doing all of it.
		const size_t chunk = (n + hw - 1u) / hw;
		std::vector<std::thread> threads;
		threads.reserve(hw);
		for (unsigned t = 0; t < hw; ++t) {
			const size_t begin = static_cast<size_t>(t) * chunk;
			const size_t end = std::min(n, begin + chunk);
			if (begin >= end) {
				break;
			}
			threads.emplace_back([this, begin, end, &less]() {
				std::sort(m_vecPathOrder.begin() + static_cast<ptrdiff_t>(begin),
						  m_vecPathOrder.begin() + static_cast<ptrdiff_t>(end), less);
			});
		}
		for (std::thread& th : threads) {
			th.join();
		}
		for (size_t step = chunk; step < n; step *= 2) {
			for (size_t s = 0; s < n; s += step * 2) {
				const size_t mid = std::min(n, s + step);
				const size_t end = std::min(n, s + step * 2);
				if (mid < end) {
					std::inplace_merge(m_vecPathOrder.begin() + static_cast<ptrdiff_t>(s),
									   m_vecPathOrder.begin() + static_cast<ptrdiff_t>(mid),
									   m_vecPathOrder.begin() + static_cast<ptrdiff_t>(end), less);
				}
			}
		}
	} else {
		std::sort(m_vecPathOrder.begin(), m_vecPathOrder.end(), less);
	}
	m_vecPathRank.resize(n);
	for (size_t i = 0; i < n; ++i) {
		m_vecPathRank[m_vecPathOrder[i]] = static_cast<uint32_t>(i);
	}
	m_bPathOrderBuilt = true;
	return m_vecPathOrder;
}

const std::vector<uint32_t>& FileIndex::PathRank() const
{
	(void)PathAscendingOrder();
	return m_vecPathRank;
}

const FileIndex::DupNameSet& FileIndex::GetDuplicatedNames() const
{
	static std::mutex dup_build_mu;
	std::lock_guard<std::mutex> lock(dup_build_mu);
	if (m_pDupNames) {
		return *m_pDupNames;
	}
	std::unordered_map<uint64_t, uint16_t> counts;
	counts.reserve(m_vecEntries.size() / 2 + 16);
	for (const FileEntry& e : m_vecEntries) {

		const uint64_t h = HashName(e.name);
		++counts[h];
	}
	auto set = std::make_shared<DupNameSet>();
	set->reserve(counts.size() / 4 + 16);
	for (const auto& kv : counts) {
		if (kv.second > 1) {
			set->insert(kv.first);
		}
	}
	m_pDupNames = set;
	return *m_pDupNames;
}

namespace {

bool NamePartKeyOf(const FileEntry& entry, uint64_t* hash)
{
	const std::wstring_view name = entry.name.view();
	size_t len = name.size();
	if (!entry.is_folder) {
		const size_t dot = name.rfind(L'.');
		if (dot == 0) {
			return false;
		}
		if (dot != std::wstring_view::npos) {
			len = dot;
		}
	}

	uint64_t h = entry.is_folder ? 0x9E3779B97F4A7C15ull : 0xC2B2AE3D27D4EB4Full;
	for (size_t i = 0; i < len; ++i) {
		h ^= static_cast<uint64_t>(::towlower(static_cast<wint_t>(name[i])));
		h *= 1099511628211ull;
	}
	*hash = h;
	return true;
}

}

void FileIndex::EnsureNamePartDerived() const
{
	if (m_bNamepartReady && m_vecNamepartDupeFlags.size() == m_vecEntries.size()) {
		return;
	}
	static std::mutex np_build_mu;
	std::lock_guard<std::mutex> lock(np_build_mu);
	if (m_bNamepartReady && m_vecNamepartDupeFlags.size() == m_vecEntries.size()) {
		return;
	}
	const size_t n = m_vecEntries.size();
	std::vector<uint64_t> hashes;
	hashes.reserve(n);
	for (const FileEntry& entry : m_vecEntries) {
		uint64_t h = 0;
		if (NamePartKeyOf(entry, &h)) {
			hashes.push_back(h);
		}
	}
	std::sort(hashes.begin(), hashes.end());
	m_vecNamepartDupeFlags.assign(n, 0);
	for (size_t i = 0; i < n; ++i) {
		uint64_t h = 0;
		if (!NamePartKeyOf(m_vecEntries[i], &h)) {
			continue;
		}
		const auto range = std::equal_range(hashes.begin(), hashes.end(), h);
		if (range.second - range.first > 1) {
			m_vecNamepartDupeFlags[i] = 1;
		}
	}
	m_bNamepartReady = true;
}

void FileIndex::PrepareDerived() const
{
	if (m_bDerivedReady && m_vecDupFlags.size() == m_vecEntries.size()) {
		return;
	}
	static std::mutex derived_build_mu;
	std::lock_guard<std::mutex> lock(derived_build_mu);
	if (m_bDerivedReady && m_vecDupFlags.size() == m_vecEntries.size()) {
		return;
	}

	const DupNameSet& set = GetDuplicatedNames();

	m_vecDupFlags.assign(m_vecEntries.size(), 0);
	uint64_t count = 0;
	for (size_t i = 0; i < m_vecEntries.size(); ++i) {
		if (set.find(HashName(m_vecEntries[i].name)) != set.end()) {
			m_vecDupFlags[i] = 1;
			++count;
		}
	}
	m_ullDupEntryCount = count;
	m_bDerivedReady = true;

	EnsureNamePartDerived();
}

const FileEntry* FileIndex::FindByFullPath(wstring_view full_path) const
{
	if (!m_bPathIndexBuilt) {
		m_vecByPath.clear();
		m_vecByPath.reserve(m_vecEntries.size());
		for (size_t i = 0; i < m_vecEntries.size(); ++i) {
			m_vecByPath[FoldCase(FullPath(m_vecEntries[i]))] = i;
		}
		m_bPathIndexBuilt = true;
	}
	const auto it = m_vecByPath.find(FoldCase(full_path));
	if (it == m_vecByPath.end()) {
		return nullptr;
	}
	return &m_vecEntries[it->second];
}

namespace {

uint64_t FoldHashPath(std::wstring_view wstrText)
{
	uint64_t ullHash = 1469598103934665603ull;
	for (wchar_t ch : wstrText) {
		ullHash ^= static_cast<uint64_t>(::towlower(static_cast<wint_t>(ch)));
		ullHash *= 1099511628211ull;
	}
	return ullHash;
}

bool FoldContainsText(std::wstring_view wstrHay, std::wstring_view wstrNeedle)
{
	if (wstrNeedle.empty()) {
		return true;
	}
	if (wstrNeedle.size() > wstrHay.size()) {
		return false;
	}
	for (size_t i = 0; i + wstrNeedle.size() <= wstrHay.size(); ++i) {
		bool bEq = true;
		for (size_t k = 0; k < wstrNeedle.size(); ++k) {
			if (::towlower(static_cast<wint_t>(wstrHay[i + k])) !=
				::towlower(static_cast<wint_t>(wstrNeedle[k])))
			{
				bEq = false;
				break;
			}
		}
		if (bEq) {
			return true;
		}
	}
	return false;
}

bool ChildNamePatternMatches(std::wstring_view wstrName, const std::wstring& wstrPattern)
{
	if (wstrPattern.empty()) {
		return false;
	}
	if (wstrPattern.find_first_of(L"*?") == std::wstring::npos) {
		return FoldContainsText(wstrName, wstrPattern);
	}

	const size_t n = wstrName.size();
	const size_t m = wstrPattern.size();
	std::vector<uint8_t> vecPrev(m + 1, 0);
	std::vector<uint8_t> vecCur(m + 1, 0);
	vecPrev[0] = 1;
	for (size_t j = 1; j <= m; ++j) {
		vecPrev[j] = wstrPattern[j - 1] == L'*' ? vecPrev[j - 1] : 0;
	}
	for (size_t i = 1; i <= n; ++i) {
		vecCur[0] = 0;
		for (size_t j = 1; j <= m; ++j) {
			const wchar_t chPat = wstrPattern[j - 1];
			if (chPat == L'*') {
				vecCur[j] = vecCur[j - 1] || vecPrev[j];
			} else if (chPat == L'?') {
				vecCur[j] = vecPrev[j - 1];
			} else {
				vecCur[j] = vecPrev[j - 1] && (::towlower(static_cast<wint_t>(wstrName[i - 1])) ==
											   ::towlower(static_cast<wint_t>(chPat)));
			}
		}
		std::swap(vecPrev, vecCur);
	}
	return vecPrev[m] != 0;
}

bool NumericCompare(uint64_t ullValue, CompareOp op, uint64_t ullFirst, uint64_t ullSecond)
{
	switch (op) {
	case CompareOp::Equal:
		return ullValue == ullFirst;
	case CompareOp::Greater:
		return ullValue > ullFirst;
	case CompareOp::GreaterEqual:
		return ullValue >= ullFirst;
	case CompareOp::Less:
		return ullValue < ullFirst;
	case CompareOp::LessEqual:
		return ullValue <= ullFirst;
	case CompareOp::Range:
		return ullValue >= ullFirst && ullValue <= ullSecond;
	}
	return false;
}

void FilterChildConstraints(const Query& query, const std::vector<FileEntry>& entries,
							std::vector<const FileEntry*>& hits)
{
	if (query.child_constraints.empty() || hits.empty()) {
		return;
	}
	bool bNeedCounts = false;
	for (const ChildConstraint& c : query.child_constraints) {
		if (c.field != ChildField::Name) {
			bNeedCounts = true;
			break;
		}
	}

	std::unordered_map<uint64_t, uint64_t> mapCounts;
	if (bNeedCounts) {
		mapCounts.reserve(entries.size() / 6);
		for (const FileEntry& e : entries) {
			if (e.is_folder) {
				mapCounts.emplace(FoldHashPath(FullPath(e)), 0);
			}
		}
		for (const FileEntry& e : entries) {
			const auto it = mapCounts.find(FoldHashPath(e.path.view()));
			if (it != mapCounts.end()) {
				it->second += e.is_folder ? (1ull << 32) : 1ull;
			}
		}
	}

	std::vector<std::unordered_set<uint64_t>> vecParentSets(query.child_constraints.size());
	for (size_t idx = 0; idx < query.child_constraints.size(); ++idx) {
		const ChildConstraint& c = query.child_constraints[idx];
		if (c.field != ChildField::Name || c.impossible) {
			continue;
		}
		auto& setParents = vecParentSets[idx];
		setParents.reserve(1024);
		for (const FileEntry& e : entries) {
			if (ChildNamePatternMatches(e.name.view(), c.pattern)) {
				setParents.insert(FoldHashPath(e.path.view()));
			}
		}
	}

	std::vector<const FileEntry*> vecFiltered;
	vecFiltered.reserve(hits.size());
	for (const FileEntry* pEntry : hits) {
		bool bMatchAll = true;
		for (size_t idx = 0; idx < query.child_constraints.size() && bMatchAll; ++idx) {
			const ChildConstraint& c = query.child_constraints[idx];
			bool bThis = false;
			if (!c.impossible) {
				if (c.field == ChildField::Name) {
					bThis = pEntry->is_folder
						&& vecParentSets[idx].count(FoldHashPath(FullPath(*pEntry))) != 0;
				} else if (pEntry->is_folder) {
					const auto it = mapCounts.find(FoldHashPath(FullPath(*pEntry)));
					uint64_t ullFiles = 0;
					uint64_t ullFolders = 0;
					if (it != mapCounts.end()) {
						ullFolders = it->second >> 32;
						ullFiles = it->second & 0xffffffffull;
					}
					const uint64_t ullValue = c.field == ChildField::Count ? ullFiles + ullFolders
											  : c.field == ChildField::FileCount ? ullFiles
																				 : ullFolders;
					bThis = NumericCompare(ullValue, c.op, c.first, c.second);
				}
			}
			if (c.negated) {
				bThis = !bThis;
			}
			if (!bThis) {
				bMatchAll = false;
			}
		}
		if (bMatchAll) {
			vecFiltered.push_back(pEntry);
		}
	}
	hits.swap(vecFiltered);
}

void FilterFileListConstraints(const Query& query, const class FileIndex& index,
							   std::vector<const FileEntry*>& hits)
{
	if (query.file_list_constraints.empty() && query.file_list_filename_constraints.empty()) {
		return;
	}
	std::vector<const FileEntry*> vecFiltered;
	vecFiltered.reserve(hits.size());
	for (const FileEntry* pEntry : hits) {
		if (!pEntry) {
			continue;
		}
		bool bMatch = true;
		for (const Query::FileListConstraint& c : query.file_list_constraints) {
			bool bThis = false;
			if (!c.impossible && !c.match_all) {
				const std::wstring wstrName = FoldCase(pEntry->name.view());
				for (const std::wstring& wstrWant : c.names) {
					if (wstrName == FoldCase(wstrWant)) {
						bThis = true;
						break;
					}
				}
			}
			if (c.negated) {
				bThis = !bThis;
			}
			if (!bThis) {
				bMatch = false;
				break;
			}
		}
		if (bMatch) {
			for (const Query::FileListFilenameConstraint& c :
				 query.file_list_filename_constraints)
			{
				bool bThis = c.match_all;
				if (!bThis && !c.text.empty()) {
					const std::wstring wstrList = FoldCase(index.FileListFilename());
					if (!wstrList.empty() && wstrList.find(FoldCase(c.text)) != std::wstring::npos) {
						bThis = true;
					}
				}
				if (c.negated) {
					bThis = !bThis;
				}
				if (!bThis) {
					bMatch = false;
					break;
				}
			}
		}
		if (bMatch) {
			vecFiltered.push_back(pEntry);
		}
	}
	hits.swap(vecFiltered);
}

void FilterSessionRunCountConstraints(const Query& query, const class FileIndex& index,
									  std::vector<const FileEntry*>& hits)
{
	bool bHas = false;
	for (const NumericConstraint& c : query.numeric_constraints) {
		if (c.field == NumericField::RunCount) {
			bHas = true;
			break;
		}
	}
	if (!bHas) {
		return;
	}
	std::vector<const FileEntry*> vecFiltered;
	vecFiltered.reserve(hits.size());
	for (const FileEntry* pEntry : hits) {
		if (!pEntry) {
			continue;
		}
		const uint64_t ullValue = index.SessionRunCount(*pEntry);
		bool bMatch = true;
		for (const NumericConstraint& c : query.numeric_constraints) {
			if (c.field != NumericField::RunCount) {
				continue;
			}
			bool bThis = false;
			switch (c.op) {
			case CompareOp::Equal:
				bThis = ullValue == c.first;
				break;
			case CompareOp::Greater:
				bThis = ullValue > c.first;
				break;
			case CompareOp::GreaterEqual:
				bThis = ullValue >= c.first;
				break;
			case CompareOp::Less:
				bThis = ullValue < c.first;
				break;
			case CompareOp::LessEqual:
				bThis = ullValue <= c.first;
				break;
			case CompareOp::Range:
				bThis = ullValue >= c.first && ullValue <= c.second;
				break;
			}
			if (c.negated) {
				bThis = !bThis;
			}
			if (!bThis) {
				bMatch = false;
				break;
			}
		}
		if (bMatch) {
			vecFiltered.push_back(pEntry);
		}
	}
	hits.swap(vecFiltered);
}

void CollectHitsParallel(const Query& query, const vector<FileEntry>& entries,
						 vector<const FileEntry*>& hits)
{
	const size_t n = entries.size();
	unsigned hw = std::thread::hardware_concurrency();
	constexpr unsigned kMaxThreads = 16;
	unsigned nt = hw == 0 ? 4u : (hw > kMaxThreads ? kMaxThreads : hw);
	if (n < 200000u || nt < 2u) {
		Matcher matcher(query);
		hits.reserve(n);
		for (const FileEntry& e : entries) {
			if (matcher.Match(e)) {
				hits.push_back(&e);
			}
		}
		return;
	}

	const Term* regex_term = nullptr;
	if (query.root
		&& query.root->kind == AstNode::Kind::Term
		&& query.root->children.empty()
		&& query.terms.size() == 1
		&& query.ext_constraints.empty()
		&& query.size_constraints.empty()
		&& query.date_constraints.empty()
		&& query.numeric_constraints.empty()
		&& query.attrib_constraints.empty()
		&& query.empty_constraints.empty()
		&& query.dupe_constraints.empty()
		&& query.endwith_constraints.empty()
		&& query.startwith_constraints.empty()
		&& query.type_constraints.empty()
		&& query.child_constraints.empty()
		&& !query.files_only
		&& !query.folders_only
		&& !query.no_match)
	{
		const Term& t = query.root->term;
		if (t.kind == TermKind::Regex
			&& !t.negated
			&& !t.whole_word
			&& !t.whole_filename
			&& !t.match_path
			&& t.regex)
		{
			regex_term = &t;
		}
	}
	const size_t chunk = (n + nt - 1u) / nt;
	vector<vector<const FileEntry*>> locals(nt);
	vector<std::thread> threads;
	threads.reserve(nt);
	for (unsigned t = 0; t < nt; ++t) {
		const size_t begin = static_cast<size_t>(t) * chunk;
		const size_t end = std::min(n, begin + chunk);
		if (begin >= end) {
			continue;
		}
		if (regex_term) {
			threads.emplace_back([&entries, &locals, t, begin, end, regex_term]() {
				const RegexEngine& re = *regex_term->regex;
				const bool case_sensitive = regex_term->case_sensitive;
				auto& local = locals[t];
				local.reserve(end - begin);
				std::wstring fold_scratch;
				for (size_t i = begin; i < end; ++i) {
					const FileEntry& e = entries[i];
					std::wstring_view hay;
					if (case_sensitive) {
						hay = e.name.view();
					} else if (e.name.HasFolded()) {
						hay = e.name.FoldedView();
					} else if (e.name.IsNormalized()) {
						hay = e.name.view();
					} else {
						fold_scratch.resize(e.name.size());
						for (size_t k = 0; k < e.name.size(); ++k) {
							fold_scratch[k] =
								static_cast<wchar_t>(::towlower(static_cast<wint_t>(e.name[k])));
						}
						hay = fold_scratch;
					}
					if (re.Search(hay)) {
						local.push_back(&e);
					}
				}
			});
			continue;
		}
		threads.emplace_back([&query, &entries, &locals, t, begin, end]() {
			Matcher matcher(query);
			auto& local = locals[t];
			local.reserve(end - begin);
			for (size_t i = begin; i < end; ++i) {
				if (matcher.Match(entries[i])) {
					local.push_back(&entries[i]);
				}
			}
		});
	}
	for (auto& th : threads) {
		th.join();
	}
	hits.clear();
	hits.reserve(n);
	for (auto& local : locals) {
		hits.insert(hits.end(), local.begin(), local.end());
	}
}

bool QueryIsAllWildcard(const Query& q)
{
	if (q.no_match) {
		return false;
	}
	if (!q.ext_constraints.empty()
		|| !q.size_constraints.empty()
		|| !q.date_constraints.empty()
		|| !q.numeric_constraints.empty()
		|| !q.attrib_constraints.empty()
		|| !q.empty_constraints.empty()
		|| !q.dupe_constraints.empty()
		|| !q.endwith_constraints.empty()
		|| !q.startwith_constraints.empty()
		|| q.files_only
		|| q.folders_only)
	{
		return false;
	}
	if (!q.root || q.terms.empty()) {
		return false;
	}
	std::function<bool(const AstNode&)> all_wildcard = [&](const AstNode& node) -> bool {
		switch (node.kind) {
		case AstNode::Kind::True:
			return true;
		case AstNode::Kind::Term: {
			const Term& t = node.term;
			if (t.kind != TermKind::Wildcard
				|| t.negated
				|| t.whole_word
				|| t.whole_filename
				|| t.match_path
				|| t.text.empty())
			{
				return false;
			}
			for (wchar_t c : t.text) {
				if (c != L'*') {
					return false;
				}
			}
			return true;
		}
		case AstNode::Kind::And: {
			if (node.children.empty()) {
				return false;
			}
			for (const auto& child : node.children) {
				if (!child || !all_wildcard(*child)) {
					return false;
				}
			}
			return true;
		}
		case AstNode::Kind::Or:
		case AstNode::Kind::Not:
			return false;
		}
		return false;
	};
	return all_wildcard(*q.root);
}

}

static void SearchTrace(const char* tag, uint64_t t0)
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
	std::fprintf(f, "[ui-search] %s ms=%llu tick=%llu\n", tag,
				 static_cast<unsigned long long>(::GetTickCount64() - t0),
				 static_cast<unsigned long long>(::GetTickCount64()));
	std::fclose(f);
}

void FileIndex::Search(const Query& query, const SortSpec& sort, size_t offset, size_t count,
					   SearchResponse& out) const
{
	const uint64_t st0 = ::GetTickCount64();
	out.total = 0;
	out.results.clear();
	if (!query.ok) {
		return;
	}
	SearchTrace("begin", st0);

	const bool no_terms_node = query.root == nullptr
		|| (query.root->kind == AstNode::Kind::True
		&& query.root->children.empty());
	bool dupe_only = no_terms_node
		&& query.terms.empty()
		&& query.ext_constraints.empty()
		&& query.size_constraints.empty()
		&& query.date_constraints.empty()
		&& query.numeric_constraints.empty()
		&& query.attrib_constraints.empty()
		&& query.empty_constraints.empty()
		&& query.endwith_constraints.empty()
		&& query.startwith_constraints.empty()
		&& query.type_constraints.empty()
		&& query.child_constraints.empty()
		&& query.file_list_constraints.empty()
		&& query.file_list_filename_constraints.empty()
		&& query.numeric_constraints.empty()
		&& !query.files_only
		&& !query.folders_only
		&& !query.no_match
		&& !query.dupe_constraints.empty();
	if (dupe_only) {
		for (const DupeConstraint& c : query.dupe_constraints) {
			if (c.field != DupeField::Name || c.field_only) {
				dupe_only = false;
				break;
			}
		}
	}
	if (dupe_only) {
		if (!m_bDerivedReady || m_vecDupFlags.size() != m_vecEntries.size()) {
			PrepareDerived();
		}
		const size_t n = m_vecEntries.size();
		if (m_vecDupFlags.size() == n) {
			const uint8_t* flags = m_vecDupFlags.data();
			const size_t constraint_count = query.dupe_constraints.size();
			auto keep = [&](size_t i) -> bool {
				const bool duplicate = flags[i] != 0;
				for (const DupeConstraint& c : query.dupe_constraints) {
					if (c.negated ? duplicate : !duplicate) {
						return false;
					}
				}
				return true;
			};
			uint64_t total = 0;
			if (constraint_count == 1) {
				total = query.dupe_constraints[0].negated ? (n - m_ullDupEntryCount)
														  : m_ullDupEntryCount;
			} else {
				for (size_t i = 0; i < n; ++i) {
					total += keep(i) ? 1u : 0u;
				}
			}
			out.total = total;
			if (count == 0 || offset >= total) {
				SearchTrace("dupe-bitmap", st0);
				return;
			}
			const size_t need = offset + count;
			if (sort.field == SortField::Name && sort.ascending) {
				const std::vector<uint32_t>& order = NameAscendingOrder();
				out.results.reserve(count);
				size_t kept = 0;
				for (uint32_t index : order) {
					if (!keep(index)) {
						continue;
					}
					if (kept >= offset) {
						out.results.push_back(&m_vecEntries[index]);
					}
					++kept;
					if (kept >= need) {
						break;
					}
				}
			} else {
				vector<const FileEntry*> hits;
				hits.reserve(static_cast<size_t>(total));
				for (size_t i = 0; i < n; ++i) {
					if (keep(i)) {
						hits.push_back(&m_vecEntries[i]);
					}
				}
				SortResults(hits, sort, need);
				if (offset < hits.size()) {
					const size_t end = std::min(hits.size(), need);
					out.results.assign(hits.begin() + static_cast<ptrdiff_t>(offset),
									   hits.begin() + static_cast<ptrdiff_t>(end));
				}
			}
			SearchTrace("dupe-bitmap", st0);
			return;
		}
	}

	const bool match_all =
		(!query.no_match
		&& !query.root
		&& query.terms.empty()
		&& query.ext_constraints.empty()
		&& query.size_constraints.empty()
		&& query.date_constraints.empty()
		&& query.attrib_constraints.empty()
		&& query.empty_constraints.empty()
		&& query.dupe_constraints.empty()
		&& query.endwith_constraints.empty()
		&& query.startwith_constraints.empty()
		&& query.type_constraints.empty()
		&& query.child_constraints.empty()
		&& query.file_list_constraints.empty()
		&& query.file_list_filename_constraints.empty()
		&& query.numeric_constraints.empty()
		&& !query.files_only
		&& !query.folders_only)
		|| QueryIsAllWildcard(query);
	{
		static const bool dbg_on =
			(::GetFileAttributesW(L"C:\\evtmp\\EVTRACE.on") != INVALID_FILE_ATTRIBUTES);
		if (dbg_on) {
			FILE* df = std::fopen("C:\\evtmp\\evtrace.log", "a");
			if (df) {
				std::fprintf(
					df,
					"[ui-flags] match_all=%d field=%d asc=%d terms=%zu nomatch=%d root=%d files=%d folders=%d count=%zu\n",
					match_all ? 1 : 0, static_cast<int>(sort.field), sort.ascending ? 1 : 0,
					query.terms.size(), query.no_match ? 1 : 0, query.root ? 1 : 0,
					query.files_only ? 1 : 0, query.folders_only ? 1 : 0, count);
				std::fclose(df);
			}
		}
	}

	if (match_all && sort.field == SortField::Name && sort.ascending) {
		const std::vector<uint32_t>& order = NameAscendingOrder();
		out.total = static_cast<uint64_t>(order.size());
		if (offset < order.size() && count > 0) {
			size_t end = order.size();
			if (count < end - offset) {
				end = offset + count;
			}
			out.results.resize(end - offset);
			for (size_t i = offset; i < end; ++i) {
				out.results[i - offset] = &m_vecEntries[order[i]];
			}
		}
		SearchTrace("name-order-fastpath", st0);
		return;
	}

	if (match_all && sort.field == SortField::Path && sort.ascending) {
		const std::vector<uint32_t>& order = PathAscendingOrder();
		out.total = static_cast<uint64_t>(order.size());
		if (offset < order.size() && count > 0) {
			size_t end = order.size();
			if (count < end - offset) {
				end = offset + count;
			}
			out.results.resize(end - offset);
			for (size_t i = offset; i < end; ++i) {
				out.results[i - offset] = &m_vecEntries[order[i]];
			}
		}
		SearchTrace("path-order-fastpath", st0);
		return;
	}

	if (match_all && count > 0 && count <= 64) {
		out.total = static_cast<uint64_t>(m_vecEntries.size());
		if (offset >= m_vecEntries.size()) {
			return;
		}
		const size_t need = std::min(m_vecEntries.size(), offset + count);
		vector<const FileEntry*> top;
		SelectTopEntries(m_vecEntries, sort, need, top);
		const size_t begin = std::min(offset, top.size());
		const size_t end = std::min(top.size(), offset + count);
		out.results.assign(top.begin() + static_cast<ptrdiff_t>(begin),
						   top.begin() + static_cast<ptrdiff_t>(end));
		return;
	}

	vector<const FileEntry*> hits;
	SearchTrace("pre-collect", st0);
	CollectHitsParallel(query, m_vecEntries, hits);
	FilterChildConstraints(query, m_vecEntries, hits);
	FilterFileListConstraints(query, *this, hits);
	FilterSessionRunCountConstraints(query, *this, hits);
	SearchTrace("post-collect", st0);
	FilterDupes(query, hits, this);
	SearchTrace("post-dupes", st0);
	out.total = static_cast<uint64_t>(hits.size());
	{
		const size_t top_n = (offset < hits.size())
								 ? (offset + count < hits.size() ? offset + count : hits.size())
								 : 0;
		bool bRankSorted = false;
		bool bRankCandidate = (sort.field == SortField::Name);
		if (sort.field == SortField::Path) {
			// Building the path order costs one full locale-aware sort, so only do
			// it for an (almost) unfiltered list, where sorting the hits directly
			// would cost at least as much on every query.
			bRankCandidate = hits.size() * 10 >= m_vecEntries.size() * 9;
		}
		if (bRankCandidate) {
			// The order for this snapshot already encodes the comparator chain
			// (name/path, then path/name, then pointer). Sorting hits by that
			// integer rank gives the identical order without comparing strings.
			const std::vector<uint32_t>& vecRank =
				(sort.field == SortField::Name) ? NameRank() : PathRank();
			if (vecRank.size() == m_vecEntries.size()) {
				const FileEntry* pBase = m_vecEntries.data();
				const bool bAscending = sort.ascending;
				const auto less = [&vecRank, pBase, bAscending](const FileEntry* a,
															   const FileEntry* b) {
					const uint32_t ulA = vecRank[static_cast<size_t>(a - pBase)];
					const uint32_t ulB = vecRank[static_cast<size_t>(b - pBase)];
					return bAscending ? ulA < ulB : ulA > ulB;
				};
				if (top_n > 0 && top_n < hits.size()) {
					std::partial_sort(hits.begin(),
									  hits.begin() + static_cast<ptrdiff_t>(top_n), hits.end(),
									  less);
				} else {
					std::sort(hits.begin(), hits.end(), less);
				}
				bRankSorted = true;
			}
		}
		if (!bRankSorted) {
			SortResults(hits, sort, top_n);
		}
	}
	SearchTrace("post-sort", st0);

	if (offset >= hits.size() || count == 0) {
		SearchTrace("done-empty", st0);
		return;
	}
	const size_t end = std::min(hits.size(), offset + count);
	out.results.assign(hits.begin() + static_cast<ptrdiff_t>(offset),
					   hits.begin() + static_cast<ptrdiff_t>(end));
	SearchTrace("done", st0);
}

uint64_t FileIndex::DbQuerySearch(const DbQueryArgs& args, SearchResponse& out) const
{
	out.total = 0;
	out.results.clear();
	if (!args.query || !args.query->ok) {
		return 0;
	}
	Search(*args.query, args.sort, args.offset, args.count, out);
	if (args.result_count) {
		*args.result_count = out.total;
	}
	return out.total;
}

bool FileIndex::Search(wstring_view text, const Config& config, const SortSpec& sort, size_t offset,
					   size_t count, SearchResponse& out, wstring* err) const
{

	if (text.empty()) {
		const size_t n = m_vecEntries.size();
		out.total = static_cast<uint64_t>(n);
		if (offset < n && count > 0) {
			size_t end = n;
			if (count < end - offset) {
				end = offset + count;
			}
			if (sort.field == SortField::Name && sort.ascending && count <= 64) {

				vector<const FileEntry*> top;
				SelectTopEntries(m_vecEntries, sort, end, top);
				const size_t begin = std::min(offset, top.size());
				out.results.assign(top.begin() + static_cast<ptrdiff_t>(begin),
								   top.begin() + static_cast<ptrdiff_t>(std::min(end, top.size())));
			} else if (sort.field == SortField::Name && sort.ascending) {
				const std::vector<uint32_t>& order = NameAscendingOrder();
				out.results.resize(end - offset);
				for (size_t i = offset; i < end; ++i) {
					out.results[i - offset] = &m_vecEntries[order[i]];
				}
			} else {
				vector<const FileEntry*> all;
				all.reserve(n);
				for (const FileEntry& entry : m_vecEntries) {
					all.push_back(&entry);
				}
				SortResults(all, sort, end);
				out.results.assign(all.begin() + static_cast<ptrdiff_t>(offset),
								   all.begin() + static_cast<ptrdiff_t>(end));
			}
		}
		return true;
	}
	Query query = Query::Parse(text, config, err);
	if (!query.ok) {
		out.total = 0;
		out.results.clear();
		return false;
	}
	Search(query, sort, offset, count, out);

	if (query.has_max_results || query.max_results > 0) {
		const uint64_t cap = static_cast<uint64_t>(query.max_results);
		if (out.total > cap) {
			out.total = cap;
		}
		const size_t keep = query.max_results > offset ? static_cast<size_t>(cap - offset) : 0;
		if (out.results.size() > keep) {
			out.results.resize(keep);
		}
	}
	return true;
}

void BuildDemoIndex(FileIndex& index)
{
	index.Clear();
	const wchar_t* extensions[] = {L"txt", L"jpg", L"png", L"log", L"exe", L"dll", L"zip", L"md"};
	for (int i = 0; i < 90; ++i) {
		FileEntry entry;
		wchar_t name[64]{};
		std::swprintf(name, 64, L"file_%03d.%ls", i, extensions[i % 8]);
		entry.name = name;
		wchar_t path[64]{};
		std::swprintf(path, 64, L"C:\\Demo\\dir_%02d", i % 10);
		entry.path = path;
		entry.size = static_cast<uint64_t>(i + 1) * 32768ull;
		entry.date_modified = LocalNoonPlusDays(i);
		entry.date_created = entry.date_modified - 86400;
		entry.date_accessed = entry.date_modified + 3600;
		entry.attributes = FILE_ATTRIBUTE_ARCHIVE;
		if (i % 10 == 0) {
			entry.attributes |= FILE_ATTRIBUTE_HIDDEN;
		}
		if (i % 15 == 0) {
			entry.attributes |= FILE_ATTRIBUTE_READONLY;
		}
		index.Add(entry);
	}
	for (int i = 0; i < 10; ++i) {
		FileEntry entry;
		wchar_t name[32]{};
		std::swprintf(name, 32, L"dir_%02d", i);
		entry.name = name;
		entry.path = L"C:\\Demo";
		entry.is_folder = true;
		entry.empty_folder = (i == 0 || i == 5);
		entry.date_modified = LocalNoonPlusDays(90 + i);
		entry.date_created = entry.date_modified;
		entry.date_accessed = entry.date_modified;
		entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
		index.Add(entry);
	}
	index.Finalize();
}

void TestId3Genre(TestContext& ctx)
{
	wchar_t wszDir[MAX_PATH] = {};
	if (!::GetTempPathW(MAX_PATH, wszDir)) {
		return;
	}
	std::wstring base = wszDir;
	if (!base.empty() && base.back() != L'\\') {
		base += L'\\';
	}
	base += L"evid3_";
	auto write_file = [](const std::wstring& refPath, const uint8_t* pData, DWORD dwNLen) {
		HANDLE h = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								 FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE) {
			return false;
		}
		DWORD dwNWritten = 0;
		const bool ok =
			::WriteFile(h, pData, dwNLen, &dwNWritten, nullptr) != FALSE && dwNWritten == dwNLen;
		::CloseHandle(h);
		return ok;
	};

	{
		const std::wstring path = base + L"v1.mp3";
		uint8_t buf[128] = {};
		buf[0] = 'T';
		buf[1] = 'A';
		buf[2] = 'G';
		std::memcpy(buf + 3, "T1", 2);
		std::memcpy(buf + 33, "A1", 2);
		std::memcpy(buf + 63, "AL1", 3);
		std::memcpy(buf + 93, "2020", 4);
		buf[127] = 17;
		const bool wrote = write_file(path, buf, 128);
		bool bGenre = false, bTitle = false;
		std::wstring genre, title;
		const bool ok = wrote && TestId3Media(path, &bGenre, &genre, &bTitle, &title);
		ctx.Check(ok && bGenre && genre == L"Rock", "ID3v1 genre 17 -> Rock");
		ctx.Check(ok && bTitle && title == L"T1", "ID3v1 title T1");
		::DeleteFileW(path.c_str());
	}

	{
		const std::wstring path = base + L"v2.mp3";
		uint8_t buf[41] = {};
		std::memcpy(buf, "ID3", 3);
		buf[3] = 3;
		buf[4] = 0;
		buf[5] = 0;
		buf[9] = 31;
		std::memcpy(buf + 10, "TCON", 4);
		buf[17] = 5;
		buf[20] = 0;
		std::memcpy(buf + 21, "(17)", 4);
		std::memcpy(buf + 25, "TIT2", 4);
		buf[32] = 6;
		buf[35] = 0;
		std::memcpy(buf + 36, "Hello", 5);
		const bool wrote = write_file(path, buf, 41);
		bool bGenre = false, bTitle = false;
		std::wstring genre, title;
		const bool ok = wrote && TestId3Media(path, &bGenre, &genre, &bTitle, &title);
		ctx.Check(ok && bGenre && genre == L"Rock", "ID3v2 TCON (17) normalizes to Rock");
		ctx.Check(ok && bTitle && title == L"Hello", "ID3v2 TIT2 Hello");
		::DeleteFileW(path.c_str());
	}
}

int SelfTest()
{
	std::printf("=== ev::search::SelfTest ===\n");
	FileIndex demo;
	BuildDemoIndex(demo);
	std::printf("demo index: %zu entries\n", demo.size());

	TestContext ctx;
	ctx.Check(demo.size() == 100, "demo index has 100 entries");
	int folders = 0;
	int files = 0;
	for (const FileEntry& entry : demo.GetEntries()) {
		(entry.is_folder ? folders : files) += 1;
	}
	ctx.Check(folders == 10 && files == 90, "demo index 10 folders + 90 files");
	ctx.Check(demo.FindByFullPath(L"c:\\demo\\dir_03\\FILE_003.LOG") != nullptr,
			  "FindByFullPath is case-insensitive");

	{
		FileIndex spaced;
		AddSpacedPathFixture(spaced);
		ctx.Check(spaced.size() == 2, "spaced fixture has 2 entries");
		CheckQuery(ctx, spaced, L"path:\"C:\\Program Files\"", 1);
		CheckQuery(ctx, spaced, L"parent:\"C:\\Program Files\\App\"", 1);
		CheckQuery(ctx, spaced, L"root:", 1);
		CheckQuery(ctx, spaced, L"wfn:C:", 1);
		CheckQuery(ctx, spaced, L"!root:", 1);
		CheckQuery(ctx, spaced, L"len:8", 1);
		CheckQuery(ctx, spaced, L"pathlen:>=20", 1);
		CheckQuery(ctx, spaced, L"pathlen:3..5", 0);
	}
	TestParserAndMatcher(ctx, demo);
	TestConstraintsAndDupes(ctx);
	TestParity(ctx, demo);
	TestSorting(ctx);

	{
		const std::vector<uint32_t>& order = demo.NameAscendingOrder();
		std::vector<uint32_t> ref(demo.size());
		for (size_t i = 0; i < ref.size(); ++i) {
			ref[i] = static_cast<uint32_t>(i);
		}
		std::sort(ref.begin(), ref.end(), [&demo](uint32_t x, uint32_t y) {
			return CompareNameAscending(&demo.GetEntries()[x], &demo.GetEntries()[y]) < 0;
		});
		ctx.Check(order == ref, "NameAscendingOrder == reference full sort");
	}
	TestExport(ctx, demo);
	TestId3Genre(ctx);

	std::printf("\n=== ev::search::SelfTest: %d passed, %d failed ===\n", ctx.m_nPassed,
				ctx.m_nFailed);
	return ctx.m_nFailed;
}

void FileIndex::SetSessionRunCount(std::wstring_view fullPath, uint64_t count)
{
	m_SessionRunCounts[FoldCase(fullPath)] = count;
}
uint64_t FileIndex::SessionRunCount(const FileEntry& entry) const
{
	if (m_SessionRunCounts.empty()) {
		return 0;
	}
	const std::wstring wstrKey = FoldCase(FullPath(entry));
	const auto it = m_SessionRunCounts.find(wstrKey);
	return it == m_SessionRunCounts.end() ? 0 : it->second;
}

}
