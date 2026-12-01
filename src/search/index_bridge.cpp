#include "ev/index.h"
#include "ev/search.h"

#include <algorithm>
#include <limits>

namespace ev::index {
namespace {}

void Index::Search(const SearchRequest& request, vector<Result>& results)
{
	results.clear();
	const vector<EntrySnapshot> snapshots = Snapshot();
	vector<search::FileEntry> entries;
	vector<size_t> origins;
	entries.reserve(snapshots.size());
	origins.reserve(snapshots.size());
	for (size_t i = 0; i < snapshots.size(); ++i) {
		const EntrySnapshot& snap = snapshots[i];

		bool path_ok = true;
		if (!request.path_filter.empty()) {
			const wstring fp_path = FoldText(snap.path);
			const wstring fp_filter = FoldText(request.path_filter);
			path_ok = false;
			if (fp_path.rfind(fp_filter, 0) == 0) {
				if (!fp_filter.empty() && (fp_filter.back() == L'\\' || fp_filter.back() == L'/')) {
					path_ok = true;
				} else {
					const wchar_t fp_next = fp_path[fp_filter.size()];
					path_ok = (fp_next == L'\\' || fp_next == L'/');
				}
			}
		}
		if (!path_ok) {
			continue;
		}

		search::FileEntry entry;
		entry.name = snap.name;
		{
			const wstring& full = snap.path;
			wstring dir;
			if (full.size() >= 2
				&& full[1] == L':'
				&& (full.size() == 2
				|| (full.size() == 3
				&& (full[2] == L'\\'
				|| full[2] == L'/'))))
			{
				dir = full.substr(0, 2);
			} else if (snap.name.empty() || full.size() <= snap.name.size()) {
				dir = full;
			} else {
				const size_t offset = full.size() - snap.name.size();
				if (full.compare(offset, snap.name.size(), snap.name) != 0) {
					dir = full;
				} else {
					size_t end = offset;
					if (end > 0 && (full[end - 1] == L'\\' || full[end - 1] == L'/')) {
						--end;
					}
					dir = full.substr(0, end);
				}
			}
			entry.path = dir;
		}
		entry.size = snap.size;
		entry.date_modified_raw =
			snap.date_modified == std::numeric_limits<uint64_t>::max() ? 0 : snap.date_modified;
		entry.date_modified =
			snap.date_modified == 0 || snap.date_modified == std::numeric_limits<uint64_t>::max()
				? 0
				: static_cast<int64_t>(snap.date_modified / 10000000ull) - 11644473600ll;
		entry.date_created =
			snap.date_created == 0 || snap.date_created == std::numeric_limits<uint64_t>::max()
				? 0
				: static_cast<int64_t>(snap.date_created / 10000000ull) - 11644473600ll;
		entry.date_accessed = 0;
		entry.attributes = snap.attributes;
		entry.is_folder = (snap.flags & kEntryDirectory) != 0;
		entry.empty_folder = snap.empty_folder;
		entries.push_back(std::move(entry));
		origins.push_back(i);
	}

	search::Config config;
	config.match_case = request.match_case;
	config.whole_word = request.match_whole_word;
	config.match_path = request.match_path;
	config.regex = request.regex;
	config.files_only = request.files_only;
	config.folders_only = request.folders_only;
	config.match_diacritics = !request.ignore_diacritics;

	search::Query query = search::Query::Parse(request.query, config);
	if (!query.ok) {
		return;
	}

	search::Matcher matcher(query);
	vector<const search::FileEntry*> hits;
	hits.reserve(entries.size());
	for (const search::FileEntry& entry : entries) {
		if (matcher.Match(entry)) {
			hits.push_back(&entry);
		}
	}
	search::FilterDupes(query, hits, nullptr);

	search::SortSpec sort;
	sort.field = search::SortField::Name;
	sort.ascending = true;
	search::SortResults(hits, sort);

	size_t limit = hits.size();
	if (request.max_results != 0) {
		limit = std::min<size_t>(limit, request.max_results);
	}
	results.reserve(limit);
	for (size_t i = 0; i < limit; ++i) {
		const search::FileEntry* hit = hits[i];
		const size_t entry_index = static_cast<size_t>(hit - entries.data());
		const EntrySnapshot& snapshot = snapshots[origins[entry_index]];
		Result result;
		result.name = hit->name;
		result.path = hit->path;
		result.frn = snapshot.frn;
		result.parent_frn = snapshot.parent_frn;
		result.size = snapshot.size;
		result.date_modified = snapshot.date_modified;
		result.date_created = snapshot.date_created;
		result.attributes = snapshot.attributes;
		result.volume_id = snapshot.volume_id;
		results.push_back(std::move(result));
	}
}

}
