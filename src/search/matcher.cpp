#include "ev/search.h"
#include "regex_engine.h"

#include <cwctype>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shlwapi.h>

namespace ev::search {
namespace {

struct DupKeyHash {
	size_t operator()(const wstring& s) const noexcept
	{
		uint64_t h = 1469598103934665603ull;
		for (wchar_t c : s) {
			h ^= static_cast<uint64_t>(::towlower(static_cast<wint_t>(c)));
			h *= 1099511628211ull;
		}
		return static_cast<size_t>(h);
	}
};
struct DupKeyEq {
	bool operator()(const wstring& a, const wstring& b) const noexcept
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (size_t i = 0; i < a.size(); ++i) {
			if (::towlower(static_cast<wint_t>(a[i])) != ::towlower(static_cast<wint_t>(b[i]))) {
				return false;
			}
		}
		return true;
	}
};

struct Haystack {
	std::wstring_view m_wstrViewName;
	std::wstring_view m_wstrViewNameFolded;
	std::wstring_view m_wstrViewFull;
	std::wstring_view m_wstrViewFullFolded;
	std::wstring_view m_wstrViewPath;
	const FileEntry* m_pEntry = nullptr;
};

inline wchar_t FoldCharFast(wchar_t c)
{
	if (c < 0x80) {
		return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
	}
	return static_cast<wchar_t>(::towlower(static_cast<wint_t>(c)));
}

bool ContainsFolded(std::wstring_view hay, std::wstring_view needle, bool case_sensitive,
					bool* saw_non_ascii)
{
	if (needle.empty()) {
		return true;
	}
	if (needle.size() > hay.size()) {
		return false;
	}
	const wchar_t first = case_sensitive ? needle[0] : FoldCharFast(needle[0]);
	const size_t last = hay.size() - needle.size();
	for (size_t i = 0; i <= last; ++i) {
		wchar_t c = hay[i];
		if (c >= 0x80) {
			if (saw_non_ascii) {
				*saw_non_ascii = true;
			}
			if (!case_sensitive) {
				c = static_cast<wchar_t>(::towlower(static_cast<wint_t>(c)));
			}
		} else if (!case_sensitive && c >= L'A' && c <= L'Z') {
			c = static_cast<wchar_t>(c + 32);
		}
		if (c != first) {
			continue;
		}
		size_t j = 1;
		for (; j < needle.size(); ++j) {
			wchar_t hc = hay[i + j];
			if (hc >= 0x80) {
				if (saw_non_ascii) {
					*saw_non_ascii = true;
				}
				if (!case_sensitive) {
					hc = static_cast<wchar_t>(::towlower(static_cast<wint_t>(hc)));
				}
			} else if (!case_sensitive && hc >= L'A' && hc <= L'Z') {
				hc = static_cast<wchar_t>(hc + 32);
			}
			if (hc != needle[j]) {
				break;
			}
		}
		if (j == needle.size()) {
			return true;
		}
	}
	return false;
}

wstring StripDiacritics(wstring_view text)
{
	wstring out;
	out.reserve(text.size());
	for (wchar_t c : text) {
		if (c >= 0x0300 && c <= 0x036F) {
			continue;
		}
		wchar_t mapped = c;
		if ((c >= 0x00C0 && c <= 0x00C5) || (c >= 0x00E0 && c <= 0x00E5)) {
			mapped = (c < 0x00E0) ? L'A' : L'a';
		} else if (c == 0x00C7 || c == 0x00E7) {
			mapped = (c == 0x00C7) ? L'C' : L'c';
		} else if ((c >= 0x00C8 && c <= 0x00CB) || (c >= 0x00E8 && c <= 0x00EB)) {
			mapped = (c < 0x00E0) ? L'E' : L'e';
		} else if ((c >= 0x00CC && c <= 0x00CF) || (c >= 0x00EC && c <= 0x00EF)) {
			mapped = (c < 0x00E0) ? L'I' : L'i';
		} else if (c == 0x00D1 || c == 0x00F1) {
			mapped = (c == 0x00D1) ? L'N' : L'n';
		} else if ((c >= 0x00D2
			&& c <= 0x00D6)
			|| c == 0x00D8
			|| (c >= 0x00F2
			&& c <= 0x00F6)
			|| c == 0x00F8)
		{
			mapped = (c < 0x00E0) ? L'O' : L'o';
		} else if ((c >= 0x00D9 && c <= 0x00DC) || (c >= 0x00F9 && c <= 0x00FC)) {
			mapped = (c < 0x00E0) ? L'U' : L'u';
		} else if (c == 0x00DD || c == 0x00FD || c == 0x00FF) {
			mapped = (c == 0x00DD) ? L'Y' : L'y';
		}
		out.push_back(mapped);
	}
	return out;
}

bool WildcardFrom(const std::wstring_view hay, size_t hi, const std::wstring_view pattern,
				  size_t pi, bool whole_word, vector<vector<uint8_t>>& memo)
{
	uint8_t& cell = memo[hi][pi];
	if (cell != 0) {
		return cell == 2;
	}
	bool result = false;
	if (pi == pattern.size()) {
		if (!whole_word) {
			result = true;
		} else {
			result = (hi == hay.size()
				|| !(hay[hi] == L'_'
				|| ::iswalnum(static_cast<wint_t>(hay[hi])) != 0));
		}
	} else if (pattern[pi] == L'*') {
		for (size_t k = hi; k <= hay.size(); ++k) {
			if (WildcardFrom(hay, k, pattern, pi + 1, whole_word, memo)) {
				result = true;
				break;
			}
		}
	} else if (hi < hay.size()) {
		if (pattern[pi] == L'?' || pattern[pi] == hay[hi]) {
			result = WildcardFrom(hay, hi + 1, pattern, pi + 1, whole_word, memo);
		}
	}
	cell = result ? 2 : 1;
	return result;
}

bool WildcardExactFrom(const std::wstring_view hay, size_t hi, const std::wstring_view pattern,
					   size_t pi, vector<vector<uint8_t>>& memo)
{
	uint8_t& cell = memo[hi][pi];
	if (cell != 0) {
		return cell == 2;
	}
	bool result = false;
	if (pi == pattern.size()) {
		result = (hi == hay.size());
	} else if (pattern[pi] == L'*') {
		for (size_t k = hi; k <= hay.size(); ++k) {
			if (WildcardExactFrom(hay, k, pattern, pi + 1, memo)) {
				result = true;
				break;
			}
		}
	} else if (hi < hay.size()) {
		if (pattern[pi] == L'?' || pattern[pi] == hay[hi]) {
			result = WildcardExactFrom(hay, hi + 1, pattern, pi + 1, memo);
		}
	}
	cell = result ? 2 : 1;
	return result;
}

bool CharEqCI(wchar_t a, wchar_t b, bool ci)
{
	if (a == b) {
		return true;
	}
	if (!ci) {
		return false;
	}
	return ::towlower(static_cast<wint_t>(a)) == ::towlower(static_cast<wint_t>(b));
}
bool GreedyPrefixMatch(const std::wstring_view text, size_t start, const std::wstring_view pattern,
					   bool ci, bool end_boundary, bool require_end = false)
{
	size_t ti = start, pi = 0;
	size_t star = wstring::npos, mark = 0;
	while (ti < text.size()) {
		if (pi < pattern.size() && (pattern[pi] == L'?' || CharEqCI(pattern[pi], text[ti], ci))) {
			++ti;
			++pi;
		} else if (pi < pattern.size() && pattern[pi] == L'*') {
			star = pi;
			++pi;
			mark = ti;
		} else if (star != wstring::npos) {
			pi = star + 1;
			ti = ++mark;
		} else {
			return false;
		}
	}
	while (pi < pattern.size() && pattern[pi] == L'*') {
		++pi;
	}
	if (pi != pattern.size()) {
		return false;
	}
	if (require_end) {
		return ti == text.size();
	}
	if (!end_boundary) {
		return true;
	}
	return ti >= text.size()
		|| !(text[ti] == L'_'
		|| ::iswalnum(static_cast<wint_t>(text[ti])) != 0);
}

bool WildcardSearchExact(const std::wstring_view hay, const std::wstring_view pattern)
{
	vector<vector<uint8_t>> memo(hay.size() + 1, vector<uint8_t>(pattern.size() + 1, 0));
	return WildcardExactFrom(hay, 0, pattern, 0, memo);
}

std::shared_ptr<const RegexEngine> RegexFor(const Term& term)
{
	if (term.regex) {
		return term.regex;
	}

	static std::mutex cache_mu;
	static std::unordered_map<wstring, std::shared_ptr<const RegexEngine>> cache;
	const wstring key = (term.case_sensitive ? L"1:" : L"0:") + term.text;
	{
		std::lock_guard<std::mutex> lock(cache_mu);
		const auto it = cache.find(key);
		if (it != cache.end()) {
			return it->second;
		}
	}
	auto compiled = RegexEngine::Compile(term.text, term.case_sensitive, nullptr);
	if (!compiled) {
		return nullptr;
	}
	{
		std::lock_guard<std::mutex> lock(cache_mu);
		if (cache.size() > 512) {
			cache.clear();
		}
		cache.emplace(key, compiled);
	}
	return compiled;
}

bool RegexWholeName(const std::wstring_view hay, const Term& term)
{
	auto re = RegexFor(term);
	if (!re) {
		return false;
	}
	return re->MatchWhole(hay);
}

bool PathLiteralMatches(const Haystack& hay, std::wstring_view needle, bool case_sensitive,
						bool strip_diacritics)
{
	if (needle.empty()) {
		return true;
	}
	const std::wstring_view path = hay.m_wstrViewPath;
	const std::wstring_view name = hay.m_wstrViewName;
	bool saw_non_ascii = false;
	const bool needle_has_bs = needle.find(L'\\') != std::wstring_view::npos;
	if (ContainsFolded(path, needle, case_sensitive, &saw_non_ascii)) {
		return true;
	}
	if (ContainsFolded(name, needle, case_sensitive, &saw_non_ascii)) {
		return true;
	}
	if (needle_has_bs && needle.size() >= 2 && !path.empty() && !name.empty()) {

		const size_t span = needle.size() - 1;
		const size_t tail = path.size() < span ? path.size() : span;
		const size_t head = name.size() < span ? name.size() : span;
		const size_t total = tail + 1 + head;
		wchar_t stack_window[1024];
		wchar_t* window = stack_window;
		std::wstring heap_window;
		if (total > std::size(stack_window)) {
			heap_window.resize(total);
			window = heap_window.data();
		}
		std::wmemcpy(window, path.data() + (path.size() - tail), tail);
		window[tail] = L'\\';
		std::wmemcpy(window + tail + 1, name.data(), head);
		if (ContainsFolded(std::wstring_view(window, total), needle, case_sensitive,
						   &saw_non_ascii))
		{
			return true;
		}
	}

	bool needle_non_ascii = false;
	for (wchar_t c : needle) {
		if (c >= 0x80) {
			needle_non_ascii = true;
			break;
		}
	}
	if (strip_diacritics && hay.m_pEntry && (saw_non_ascii || needle_non_ascii)) {
		const wstring full = FullPath(*hay.m_pEntry);
		const wstring base = case_sensitive ? full : FoldCase(full);
		const wstring text = StripDiacritics(base);
		const wstring pat = StripDiacritics(wstring(needle));
		if (pat.empty()) {
			return true;
		}
		return text.find(pat) != wstring::npos;
	}
	return false;
}

bool TermMatches(const Term& term, const Haystack& hay, bool strip_diacritics,
				 bool bWildcardsWholeFilename)
{
	const bool use_path = term.match_path;
	const std::wstring_view folded_src =
		use_path ? hay.m_wstrViewFullFolded : hay.m_wstrViewNameFolded;
	std::wstring folded_storage;
	std::wstring_view folded = folded_src;
	if (folded.empty() && !term.case_sensitive) {
		folded_storage = FoldCase(use_path ? hay.m_wstrViewFull : hay.m_wstrViewName);
		folded = folded_storage;
	}
	const std::wstring_view original = use_path ? hay.m_wstrViewFull : hay.m_wstrViewName;

	if (use_path
		&& hay.m_wstrViewFull.empty()
		&& (term.kind == TermKind::Literal
		|| term.kind == TermKind::Phrase))
	{
		wstring needle_storage;
		std::wstring_view needle;
		if (term.case_sensitive) {
			needle = term.text;
		} else if (!term.text_folded.empty()) {
			needle = term.text_folded;
		} else {
			needle_storage = FoldCase(term.text);
			needle = needle_storage;
		}
		return PathLiteralMatches(hay, needle, term.case_sensitive, strip_diacritics);
	}

	if (term.kind == TermKind::Wildcard) {

		const std::wstring_view hay_text = use_path ? hay.m_wstrViewFull : hay.m_wstrViewName;
		wstring pattern_local;
		const wstring* pat = &term.text;
		if (!term.case_sensitive) {
			if (!term.text_folded.empty()) {
				pat = &term.text_folded;
			} else {
				pattern_local = FoldCase(term.text);
				pat = &pattern_local;
			}
		}
		wstring folded_hay;
		std::wstring_view hay_view = hay_text;
		bool ci = !term.case_sensitive;
		if (strip_diacritics) {
			folded_hay = StripDiacritics(FoldCase(hay_text));
			hay_view = folded_hay;
			ci = false;
		}
		if (pat->empty()) {
			return true;
		}
		if (term.whole_filename) {
			return GreedyPrefixMatch(hay.m_wstrViewName, 0, *pat, ci, false, true);
		}

		if (bWildcardsWholeFilename || term.whole_word) {
			return GreedyPrefixMatch(hay_view, 0, *pat, ci, term.whole_word, true);
		}
		for (size_t nStart = 0; nStart <= hay_view.size(); ++nStart) {
			if (term.whole_word && nStart > 0) {
				const wchar_t chPrev = hay_view[nStart - 1];
				if (chPrev == L'_' || ::iswalnum(static_cast<wint_t>(chPrev)) != 0) {
					continue;
				}
			}
			if (GreedyPrefixMatch(hay_view, nStart, *pat, ci, term.whole_word, false)) {
				return true;
			}
		}
		return false;
	}

	wstring text_storage;
	wstring pattern_storage;
	const std::wstring_view folded_ref =
		use_path ? hay.m_wstrViewFullFolded : hay.m_wstrViewNameFolded;
	std::wstring_view text_base = term.case_sensitive ? original : folded_ref;
	if (!term.case_sensitive && text_base.empty()) {
		text_storage = FoldCase(original);
		text_base = text_storage;
	}
	std::wstring_view pattern_base;
	if (term.case_sensitive) {
		pattern_base = term.text;
	} else if (!term.text_folded.empty()) {
		pattern_base = term.text_folded;
	} else {
		pattern_storage = FoldCase(term.text);
		pattern_base = pattern_storage;
	}
	wstring text_holder2;
	wstring pattern_holder2;
	std::wstring_view text = text_base;
	std::wstring_view pattern = pattern_base;
	if (strip_diacritics) {
		text_holder2 = StripDiacritics(text_base);
		pattern_holder2 = StripDiacritics(pattern_base);
		text = text_holder2;
		pattern = pattern_holder2;
	}

	switch (term.kind) {
	case TermKind::Literal:
	case TermKind::Phrase:

		if (term.whole_filename) {
			return text == pattern;
		}
		{
			bool lc_result = false;
			if (pattern.empty()) {
				lc_result = true;
			} else {
				size_t lc_pos = 0;
				while (lc_pos <= text.size()) {
					lc_pos = text.find(pattern, lc_pos);
					if (lc_pos == std::wstring_view::npos) {
						break;
					}
					bool lc_ok = true;
					if (term.whole_word) {
						if (lc_pos > 0
							&& (text[lc_pos - 1] == L'_'
							|| ::iswalnum(static_cast<wint_t>(text[lc_pos - 1])) != 0))
						{
							lc_ok = false;
						}
						const size_t lc_end = lc_pos + pattern.size();
						if (lc_end < text.size()
							&& (text[lc_end] == L'_'
							|| ::iswalnum(static_cast<wint_t>(text[lc_end])) != 0))
						{
							lc_ok = false;
						}
					}
					if (lc_ok) {
						lc_result = true;
						break;
					}
					++lc_pos;
				}
			}
			return lc_result;
		}
	case TermKind::Wildcard:
		if (term.whole_filename) {
			return WildcardSearchExact(text, pattern);
		}
		{
			if (pattern.empty()) {
				return true;
			}
			for (size_t start = 0; start <= text.size(); ++start) {
				if ((term.whole_word)
					&& start > 0
					&& (text[start - 1] == L'_'
					|| ::iswalnum(static_cast<wint_t>(text[start - 1])) != 0))
				{
					continue;
				}
				vector<vector<uint8_t>> memo(text.size() + 1,
											 vector<uint8_t>(pattern.size() + 1, 0));
				if (WildcardFrom(text, start, pattern, 0, (term.whole_word), memo)) {
					return true;
				}
			}
			return false;
		}
	case TermKind::Regex:
		if (term.whole_filename) {
			return RegexWholeName(term.case_sensitive ? original : folded, term);
		}
		{
			auto rx_re = RegexFor(term);
			if (!rx_re) {
				return false;
			}

			const std::wstring_view rx_hay = term.case_sensitive ? original : folded;
			if (!term.whole_word) {
				return rx_re->Search(rx_hay);
			}
			size_t cursor = 0;
			size_t mb = 0;
			size_t me = 0;
			while (cursor <= rx_hay.size() && rx_re->Find(rx_hay, cursor, &mb, &me)) {
				const bool before_ok =
					mb == 0
					|| !(rx_hay[mb - 1] == L'_'
					|| ::iswalnum(static_cast<wint_t>(rx_hay[mb - 1])) != 0);
				const bool after_ok =
					me >= rx_hay.size()
					|| !(rx_hay[me] == L'_'
					|| ::iswalnum(static_cast<wint_t>(rx_hay[me])) != 0);
				if (before_ok && after_ok) {
					return true;
				}
				cursor = me > mb ? me : mb + 1;
			}
			return false;
		}
	}
	return false;
}

bool MatchNode(const AstNode& node, const Haystack& hay, bool strip_diacritics,
			   bool bWildcardsWholeFilename)
{
	switch (node.kind) {
	case AstNode::Kind::True:
		return true;
	case AstNode::Kind::Term:
		return TermMatches(node.term, hay, strip_diacritics, bWildcardsWholeFilename);
	case AstNode::Kind::And:
		for (const auto& child : node.children) {
			if (!child || !MatchNode(*child, hay, strip_diacritics, bWildcardsWholeFilename)) {
				return false;
			}
		}
		return true;
	case AstNode::Kind::Or:
		for (const auto& child : node.children) {
			if (child && MatchNode(*child, hay, strip_diacritics, bWildcardsWholeFilename)) {
				return true;
			}
		}
		return false;
	case AstNode::Kind::Not:
		return !node.children.empty()
		&& node.children.front()
		&& !MatchNode(*node.children.front(), hay, strip_diacritics, bWildcardsWholeFilename);
	}
	return false;
}

bool SizeMatches(const SizeConstraint& c, const FileEntry& entry)
{

	if (c.size_class != SizeClass::None) {
		bool ok = false;
		if (c.size_class == SizeClass::Unknown) {
			ok = entry.is_folder;
		} else if (entry.is_folder) {
			ok = false;
		} else {
			const uint64_t size = entry.size;
			switch (c.size_class) {
			case SizeClass::Empty:
				ok = size == 0;
				break;
			case SizeClass::Tiny:
				ok = size >= 1 && size <= 10240;
				break;
			case SizeClass::Small:
				ok = size >= 10241 && size <= 102400;
				break;
			case SizeClass::Medium:
				ok = size >= 102401 && size <= 1048576;
				break;
			case SizeClass::Large:
				ok = size >= 1048577 && size <= 16777216;
				break;
			case SizeClass::Huge:
				ok = size >= 16777217 && size <= 134217728;
				break;
			case SizeClass::Gigantic:
				ok = size > 134217728;
				break;
			case SizeClass::None:
			case SizeClass::Unknown:
				break;
			}
		}
		return c.negated ? !ok : ok;
	}

	if (entry.is_folder) {
		return c.negated;
	}
	if (entry.size == std::numeric_limits<uint64_t>::max()) {
		return c.negated;
	}
	if (c.kb_units) {

		const uint64_t u = (entry.size + 1023) / 1024;
		bool kbon = false;
		switch (c.op) {
		case CompareOp::Equal:
			kbon = u == c.first;
			break;
		case CompareOp::Greater:
			kbon = u > c.first;
			break;
		case CompareOp::GreaterEqual:
			kbon = u >= c.first;
			break;
		case CompareOp::Less:
			kbon = u < c.first;
			break;
		case CompareOp::LessEqual:
			kbon = u <= c.first;
			break;
		case CompareOp::Range:
			kbon = u >= c.first && u <= c.second;
			break;
		}
		return c.negated ? !kbon : kbon;
	}
	bool ok = false;
	switch (c.op) {
	case CompareOp::Equal:
		ok = entry.size == c.first;
		break;
	case CompareOp::Greater:
		ok = entry.size > c.first;
		break;
	case CompareOp::GreaterEqual:
		ok = entry.size >= c.first;
		break;
	case CompareOp::Less:
		ok = entry.size < c.first;
		break;
	case CompareOp::LessEqual:
		ok = entry.size <= c.first;
		break;
	case CompareOp::Range:
		ok = entry.size >= c.first && entry.size <= c.second;
		break;
	}
	return c.negated ? !ok : ok;
}

}

Matcher::Matcher(const Query& query) : m_pQuery(&query)
{

	if (!query.root) {
		return;
	}
	for (const Term& t : query.terms) {
		if (!t.match_path) {
			continue;
		}
		const bool view_matched = (t.kind == TermKind::Literal
			|| t.kind == TermKind::Phrase)
			&& !t.whole_word
			&& !t.whole_filename;
		if (!view_matched) {
			m_bNeedFull = true;
			break;
		}
	}
}

namespace {

bool ReadFileBounded(const std::wstring& path, uint64_t nMaxBytes, std::vector<uint8_t>* out)
{
	out->clear();
	HANDLE hFile = ::CreateFileW(
		path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER file_size{};
	uint64_t ullWant = nMaxBytes;
	if (::GetFileSizeEx(hFile, &file_size)
		&& file_size.QuadPart >= 0
		&& static_cast<uint64_t>(file_size.QuadPart) < ullWant)
	{
		ullWant = static_cast<uint64_t>(file_size.QuadPart);
	}
	bool bOk = true;
	if (ullWant > 0) {
		out->resize(static_cast<size_t>(ullWant));
		DWORD dwRead = 0;
		if (!::ReadFile(hFile, out->data(), static_cast<DWORD>(ullWant), &dwRead, nullptr)) {
			bOk = false;
		}
		out->resize(bOk ? dwRead : 0);
	}
	::CloseHandle(hFile);
	return bOk;
}

bool DecodeToWide(const std::vector<uint8_t>& bytes, ContentEncoding enc, std::wstring* out)
{
	out->clear();
	const uint8_t* pData = bytes.data();
	size_t nLen = bytes.size();
	if (nLen == 0) {
		return true;
	}
	if (enc == ContentEncoding::Auto) {
		if (nLen >= 2 && pData[0] == 0xFF && pData[1] == 0xFE) {
			enc = ContentEncoding::Utf16Le;
			pData += 2;
			nLen -= 2;
		} else if (nLen >= 2 && pData[0] == 0xFE && pData[1] == 0xFF) {
			enc = ContentEncoding::Utf16Be;
			pData += 2;
			nLen -= 2;
		} else if (nLen >= 3 && pData[0] == 0xEF && pData[1] == 0xBB && pData[2] == 0xBF) {
			enc = ContentEncoding::Utf8;
			pData += 3;
			nLen -= 3;
		} else {
			enc = ContentEncoding::Ansi;
		}
	}
	auto ansi_to_wide = [&](UINT uCodePage) -> bool {
		if (nLen == 0) {
			return true;
		}
		const int n = ::MultiByteToWideChar(uCodePage, 0, reinterpret_cast<const char*>(pData),
											static_cast<int>(nLen), nullptr, 0);
		if (n <= 0) {
			return false;
		}
		out->resize(static_cast<size_t>(n));
		return ::MultiByteToWideChar(uCodePage, 0, reinterpret_cast<const char*>(pData),
									 static_cast<int>(nLen), out->data(), n) > 0;
	};
	auto utf16_to_wide = [&](bool bBigEndian) -> bool {
		const size_t n = nLen / 2;
		out->resize(n);
		if (n == 0) {
			return true;
		}
		if (!bBigEndian) {
			std::memcpy(out->data(), pData, n * 2);
			return true;
		}
		for (size_t i = 0; i < n; ++i) {
			(*out)[i] = static_cast<wchar_t>((pData[2 * i] << 8) | pData[2 * i + 1]);
		}
		return true;
	};
	switch (enc) {
	case ContentEncoding::Ansi:
		return ansi_to_wide(CP_ACP);
	case ContentEncoding::Utf8:
		return ansi_to_wide(CP_UTF8);
	case ContentEncoding::Utf16Le:
		return utf16_to_wide(false);
	case ContentEncoding::Utf16Be:
		return utf16_to_wide(true);
	case ContentEncoding::Utf16: {
		if (nLen >= 2 && pData[0] == 0xFF && pData[1] == 0xFE) {
			pData += 2;
			nLen -= 2;
			return utf16_to_wide(false);
		}
		if (nLen >= 2 && pData[0] == 0xFE && pData[1] == 0xFF) {
			pData += 2;
			nLen -= 2;
			return utf16_to_wide(true);
		}
		return utf16_to_wide(false);
	}
	case ContentEncoding::Auto:
		return ansi_to_wide(CP_ACP);
	}
	return false;
}

bool WideContains(std::wstring_view hay, std::wstring_view needle, bool bCaseSensitive)
{
	if (needle.empty()) {
		return true;
	}
	if (needle.size() > hay.size()) {
		return false;
	}
	auto fold = [](wchar_t c) -> wchar_t {
		return static_cast<wchar_t>(::towlower(static_cast<wint_t>(c)));
	};
	for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
		bool bEq = true;
		for (size_t k = 0; k < needle.size(); ++k) {
			const wchar_t a = bCaseSensitive ? hay[i + k] : fold(hay[i + k]);
			const wchar_t b = bCaseSensitive ? needle[k] : fold(needle[k]);
			if (a != b) {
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

std::wstring ShellTypeName(const FileEntry& entry)
{
	if (entry.is_folder) {
		return L"File folder";
	}
	const std::wstring_view name = entry.name.view();
	const size_t dot = name.rfind(L'.');
	std::wstring wstrExt;
	if (dot != std::wstring_view::npos && dot + 1 < name.size()) {
		wstrExt.assign(name.substr(dot + 1));
		for (wchar_t& ch : wstrExt) {
			ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
		}
	}
	if (wstrExt.empty()) {
		return L"File";
	}
	static std::mutex mutexCache;
	static std::unordered_map<std::wstring, std::wstring> mapCache;
	{
		std::lock_guard<std::mutex> lock(mutexCache);
		const auto it = mapCache.find(wstrExt);
		if (it != mapCache.end()) {
			return it->second;
		}
	}
	std::wstring wstrDesc;
	wchar_t wszBuf[256] = {};
	DWORD dwCch = static_cast<DWORD>(std::size(wszBuf));
	const std::wstring wstrAssoc = L"." + wstrExt;
	if (SUCCEEDED(::AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYDOCNAME, wstrAssoc.c_str(),
									  nullptr, wszBuf, &dwCch))
		&& wszBuf[0])
	{
		wstrDesc.assign(wszBuf);
	} else {
		wstrDesc = wstrExt;
		for (wchar_t& ch : wstrDesc) {
			ch = static_cast<wchar_t>(::towupper(static_cast<wint_t>(ch)));
		}
		wstrDesc += L" File";
	}
	{
		std::lock_guard<std::mutex> lock(mutexCache);
		if (mapCache.size() > 4096) {
			mapCache.clear();
		}
		mapCache.emplace(wstrExt, wstrDesc);
	}
	return wstrDesc;
}

bool TypeMatches(const TypeConstraint& c, const FileEntry& entry)
{
	if (c.text.empty()) {
		return true;
	}
	const bool bHit = WideContains(ShellTypeName(entry), c.text, false);
	return c.negated ? !bHit : bHit;
}

bool ContentMatches(const ContentConstraint& c, const FileEntry& entry)
{
	bool bHit = false;
	if (!entry.is_folder) {
		std::vector<uint8_t> bytes;
		if (ReadFileBounded(FullPath(entry), c.max_bytes, &bytes)) {
			std::wstring text;
			if (DecodeToWide(bytes, c.encoding, &text)) {
				if (c.regex) {
					if (c.compiled) {
						bHit = c.compiled->Search(text);
					}
				} else if (!c.text.empty()) {
					bHit = WideContains(text, c.text, c.case_sensitive);
				}
			}
		}
	}
	return c.negated ? !bHit : bHit;
}

struct MediaValues {
	bool m_bLoaded = false;
	bool m_bHasAlbum = false, has_artist = false, has_comment = false, has_genre = false;
	bool m_bHasTitle = false, has_year = false, has_track = false;

	bool seen_v2_title = false, seen_v2_artist = false, seen_v2_album = false, seen_v2_year = false,
		 seen_v2_genre = false, seen_v2_comment = false, seen_v2_track = false;
	bool m_bHasWidth = false, has_height = false, has_bitdepth = false;
	std::wstring m_wstrAlbum, artist, comment, genre, title;
	uint64_t m_ullYear = 0, track = 0, width = 0, height = 0, bitdepth = 0;
};

const wchar_t* const kId3v1Genres[126] = {
	L"Blues",
	L"Classic Rock",
	L"Country",
	L"Dance",
	L"Disco",
	L"Funk",
	L"Grunge",
	L"Hip-Hop",
	L"Jazz",
	L"Metal",
	L"New Age",
	L"Oldies",
	L"Other",
	L"Pop",
	L"R&B",
	L"Rap",
	L"Reggae",
	L"Rock",
	L"Techno",
	L"Industrial",
	L"Alternative",
	L"Ska",
	L"Death Metal",
	L"Pranks",
	L"Soundtrack",
	L"Euro-Techno",
	L"Ambient",
	L"Trip-Hop",
	L"Vocal",
	L"Jazz+Funk",
	L"Fusion",
	L"Trance",
	L"Classical",
	L"Instrumental",
	L"Acid",
	L"House",
	L"Game",
	L"Sound Clip",
	L"Gospel",
	L"Noise",
	L"AlternRock",
	L"Bass",
	L"Soul",
	L"Punk",
	L"Space",
	L"Meditative",
	L"Instrumental Pop",
	L"Instrumental Rock",
	L"Ethnic",
	L"Gothic",
	L"Darkwave",
	L"Techno-Industrial",
	L"Electronic",
	L"Pop-Folk",
	L"Eurodance",
	L"Dream",
	L"Southern Rock",
	L"Comedy",
	L"Cult",
	L"Gangsta",
	L"Top 40",
	L"Christian Rap",
	L"Pop/Funk",
	L"Jungle",
	L"Native American",
	L"Cabaret",
	L"New Wave",
	L"Psychadelic",
	L"Rave",
	L"Showtunes",
	L"Trailer",
	L"Lo-Fi",
	L"Tribal",
	L"Acid Punk",
	L"Acid Jazz",
	L"Polka",
	L"Retro",
	L"Musical",
	L"Rock & Roll",
	L"Hard Rock",
	L"Folk",
	L"Folk-Rock",
	L"National Folk",
	L"Swing",
	L"Fast Fusion",
	L"Bebob",
	L"Latin",
	L"Revival",
	L"Celtic",
	L"Bluegrass",
	L"Avantgarde",
	L"Gothic Rock",
	L"Progressive Rock",
	L"Psychedelic Rock",
	L"Symphonic Rock",
	L"Slow Rock",
	L"Big Band",
	L"Chorus",
	L"Easy Listening",
	L"Acoustic",
	L"Humour",
	L"Speech",
	L"Chanson",
	L"Opera",
	L"Chamber Music",
	L"Sonata",
	L"Symphony",
	L"Booty Bass",
	L"Primus",
	L"Porn Groove",
	L"Satire",
	L"Slow Jam",
	L"Club",
	L"Tango",
	L"Samba",
	L"Folklore",
	L"Ballad",
	L"Power Ballad",
	L"Rhythmic Soul",
	L"Freestyle",
	L"Duet",
	L"Punk Rock",
	L"Drum Solo",
	L"A capella",
	L"Euro-House",
	L"Dance Hall",
};

const wchar_t* Id3GenreName(int nCode)
{
	if (nCode < 0 || nCode >= 126) {
		return nullptr;
	}
	return kId3v1Genres[nCode];
}

std::wstring DecodeId3Text(const uint8_t* pData, size_t nLen)
{
	if (nLen == 0) {
		return std::wstring();
	}
	const uint8_t enc = pData[0];
	const uint8_t* p = pData + 1;
	size_t n = nLen - 1;
	while (n > 0 && (p[n - 1] == 0 || p[n - 1] == 0x20)) {
		--n;
	}
	if (n == 0) {
		return std::wstring();
	}
	std::wstring out;
	if (enc == 0 || enc == 3) {
		const UINT cp = enc == 0 ? CP_ACP : CP_UTF8;
		const int cch = ::MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(p),
											  static_cast<int>(n), nullptr, 0);
		if (cch <= 0) {
			return std::wstring();
		}
		out.resize(static_cast<size_t>(cch));
		::MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(p), static_cast<int>(n),
							  out.data(), cch);
	} else {
		const bool bBigEndian = enc == 2;
		const size_t nChars = n / 2;
		out.reserve(nChars);
		for (size_t i = 0; i < nChars; ++i) {
			const uint16_t u = bBigEndian ? static_cast<uint16_t>((p[i * 2] << 8) | p[i * 2 + 1])
										  : static_cast<uint16_t>(p[i * 2] | (p[i * 2 + 1] << 8));
			if (u == 0) {
				break;
			}
			out.push_back(static_cast<wchar_t>(u));
		}
	}
	return out;
}

std::wstring NormalizeId3GenreText(const std::wstring& refText)
{
	if (refText.empty()) {
		return refText;
	}
	size_t i = 0;
	while (i < refText.size() && refText[i] == L'(') {
		size_t j = i + 1;
		while (j < refText.size() && refText[j] >= L'0' && refText[j] <= L'9') {
			++j;
		}
		if (j == i + 1) {

			if (j < refText.size() && refText[j] == L')') {
				return refText.substr(0, i + 1);
			}
			break;
		}
		if (j >= refText.size() || refText[j] != L')') {
			break;
		}
		const int nCode = _wtoi(refText.substr(i + 1, j - i - 1).c_str());
		if (nCode >= 0 && nCode < 126) {
			const std::wstring wstrName = Id3GenreName(nCode);
			if (!wstrName.empty()) {
				return wstrName;
			}
		}
		if (nCode >= 126) {
			return refText.substr(0, j);
		}
		i = j + 1;
	}

	return refText;
}

bool ReadId3v1Fields(HANDLE hFile, uint64_t ullSize, MediaValues* pValues)
{
	if (!pValues || ullSize < 128) {
		return false;
	}
	LARGE_INTEGER liPos{};
	liPos.QuadPart = static_cast<LONGLONG>(ullSize - 128);
	if (!::SetFilePointerEx(hFile, liPos, nullptr, FILE_BEGIN)) {
		return false;
	}
	uint8_t buf[128]{};
	DWORD dwNRead = 0;
	if (!::ReadFile(hFile, buf, 128, &dwNRead, nullptr) || dwNRead != 128) {
		return false;
	}
	if (buf[0] != 'T' || buf[1] != 'A' || buf[2] != 'G') {
		return false;
	}
	auto field = [&buf](int nOff, int nLen) {
		std::wstring out;
		const UINT cp = CP_ACP;
		const int cch = ::MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(buf + nOff),
											  nLen, nullptr, 0);
		if (cch > 0) {
			out.resize(static_cast<size_t>(cch));
			::MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(buf + nOff), nLen,
								  out.data(), cch);
			while (!out.empty() && (out.back() == L' ' || out.back() == 0)) {
				out.pop_back();
			}
		}
		return out;
	};
	const std::wstring title = field(3, 30);
	const std::wstring artist = field(33, 30);
	const std::wstring album = field(63, 30);
	const std::wstring year = field(93, 4);
	const std::wstring comment = field(97, 30);
	if (!title.empty() && !pValues->m_bHasTitle && !pValues->seen_v2_title) {
		pValues->title = title;
		pValues->m_bHasTitle = true;
	}
	if (!artist.empty() && !pValues->has_artist && !pValues->seen_v2_artist) {
		pValues->artist = artist;
		pValues->has_artist = true;
	}
	if (!album.empty() && !pValues->m_bHasAlbum && !pValues->seen_v2_album) {
		pValues->m_wstrAlbum = album;
		pValues->m_bHasAlbum = true;
	}
	if (!comment.empty() && !pValues->has_comment && !pValues->seen_v2_comment) {
		pValues->comment = comment;
		pValues->has_comment = true;
	}
	if (!year.empty() && !pValues->has_year && !pValues->seen_v2_year) {
		const uint64_t ullYear = ::_wcstoui64(year.c_str(), nullptr, 10);
		if (ullYear != 0) {
			pValues->m_ullYear = ullYear;
			pValues->has_year = true;
		}
	}

	if (buf[125] == 0 && buf[126] != 0 && !pValues->has_track && !pValues->seen_v2_track) {
		pValues->track = buf[126];
		pValues->has_track = true;
	}
	const wchar_t* pszGenre = Id3GenreName(buf[127]);
	if (pszGenre && *pszGenre && !pValues->has_genre && !pValues->seen_v2_genre) {
		pValues->genre = pszGenre;
		pValues->has_genre = true;
	}
	return true;
}

bool ReadId3v2Fields(HANDLE hFile, uint64_t ullSize, MediaValues* pValues)
{
	if (!pValues || ullSize < 10) {
		return false;
	}
	LARGE_INTEGER liZero{};
	if (!::SetFilePointerEx(hFile, liZero, nullptr, FILE_BEGIN)) {
		return false;
	}
	uint8_t hdr[10]{};
	DWORD dwNRead = 0;
	if (!::ReadFile(hFile, hdr, 10, &dwNRead, nullptr) || dwNRead != 10) {
		return false;
	}
	if (hdr[0] != 'I' || hdr[1] != 'D' || hdr[2] != '3') {
		return false;
	}
	const int nVersion = hdr[3];
	if (nVersion < 2 || nVersion > 4) {
		return false;
	}
	const uint64_t ullTagSize = (static_cast<uint64_t>(hdr[6] & 0x7f) << 21) |
								(static_cast<uint64_t>(hdr[7] & 0x7f) << 14) |
								(static_cast<uint64_t>(hdr[8] & 0x7f) << 7) |
								static_cast<uint64_t>(hdr[9] & 0x7f);
	if (ullTagSize == 0 || ullTagSize > 16 * 1024 * 1024) {
		return false;
	}
	const uint64_t ullAvail = ullSize > 10 ? ullSize - 10 : 0;
	const uint64_t ullRead = ullTagSize < ullAvail ? ullTagSize : ullAvail;
	std::vector<uint8_t> tag(static_cast<size_t>(ullRead));
	if (!tag.empty()
		&& (!::ReadFile(hFile, tag.data(), static_cast<DWORD>(tag.size()), &dwNRead, nullptr)
		|| dwNRead != tag.size()))
	{
		return false;
	}
	size_t pos = 0;
	bool bFound = false;
	const size_t nHdr = nVersion == 2 ? 6 : 10;
	while (pos + nHdr <= tag.size()) {
		char szId[5] = {};
		uint64_t ullFrameSize = 0;
		if (nVersion == 2) {
			std::memcpy(szId, tag.data() + pos, 3);
			ullFrameSize = (static_cast<uint64_t>(tag[pos + 3]) << 16) |
						   (static_cast<uint64_t>(tag[pos + 4]) << 8) | tag[pos + 5];
		} else {
			std::memcpy(szId, tag.data() + pos, 4);
			const uint8_t* pS = tag.data() + pos + 4;
			if (nVersion == 4) {
				ullFrameSize = (static_cast<uint64_t>(pS[0] & 0x7f) << 21) |
							   (static_cast<uint64_t>(pS[1] & 0x7f) << 14) |
							   (static_cast<uint64_t>(pS[2] & 0x7f) << 7) |
							   static_cast<uint64_t>(pS[3] & 0x7f);
			} else {
				ullFrameSize = (static_cast<uint64_t>(pS[0]) << 24) |
							   (static_cast<uint64_t>(pS[1]) << 16) |
							   (static_cast<uint64_t>(pS[2]) << 8) | pS[3];
			}
		}
		if (szId[0] == 0) {
			break;
		}
		if (ullFrameSize == 0 || pos + nHdr + ullFrameSize > tag.size()) {
			break;
		}
		const uint8_t* pData = tag.data() + pos + nHdr;
		const size_t nLen = static_cast<size_t>(ullFrameSize);
		auto text = [&]() { return DecodeId3Text(pData, nLen); };
		if (std::strcmp(szId, "TIT2") == 0 || std::strcmp(szId, "TT2") == 0) {
			pValues->seen_v2_title = true;
			const std::wstring v = text();
			if (!v.empty()) {
				pValues->title = v;
				pValues->m_bHasTitle = true;
				bFound = true;
			}
		} else if (std::strcmp(szId, "TPE1") == 0 || std::strcmp(szId, "TP1") == 0) {
			pValues->seen_v2_artist = true;
			const std::wstring v = text();
			if (!v.empty()) {
				pValues->artist = v;
				pValues->has_artist = true;
				bFound = true;
			}
		} else if (std::strcmp(szId, "TALB") == 0 || std::strcmp(szId, "TAL") == 0) {
			pValues->seen_v2_album = true;
			const std::wstring v = text();
			if (!v.empty()) {
				pValues->m_wstrAlbum = v;
				pValues->m_bHasAlbum = true;
				bFound = true;
			}
		} else if (std::strcmp(szId, "TYER") == 0
			|| std::strcmp(szId, "TYE") == 0
			|| std::strcmp(szId, "TDRC") == 0)
		{
			pValues->seen_v2_year = true;
			const std::wstring v = text();
			const uint64_t ullYear = ::_wcstoui64(v.c_str(), nullptr, 10);
			if (ullYear != 0) {
				pValues->m_ullYear = ullYear;
				pValues->has_year = true;
				bFound = true;
			}
		} else if (std::strcmp(szId, "TCON") == 0 || std::strcmp(szId, "TCO") == 0) {
			pValues->seen_v2_genre = true;
			const std::wstring v = NormalizeId3GenreText(text());
			if (!v.empty()) {
				pValues->genre = v;
				pValues->has_genre = true;
				bFound = true;
			}
		} else if (std::strcmp(szId, "COMM") == 0 || std::strcmp(szId, "COM") == 0) {
			pValues->seen_v2_comment = true;
			if (nLen > 4) {
				const std::wstring v = DecodeId3Text(pData + 4, nLen - 4);
				if (!v.empty()) {
					pValues->comment = v;
					pValues->has_comment = true;
					bFound = true;
				}
			}
		} else if (std::strcmp(szId, "TRCK") == 0 || std::strcmp(szId, "TRK") == 0) {
			pValues->seen_v2_track = true;
			const std::wstring v = text();
			const uint64_t ullTrack = ::_wcstoui64(v.c_str(), nullptr, 10);
			if (ullTrack != 0) {
				pValues->track = ullTrack;
				pValues->has_track = true;
				bFound = true;
			}
		}
		pos += nHdr + static_cast<size_t>(ullFrameSize);
	}
	return bFound;
}

void ApplyId3Tags(const std::wstring& refPath, MediaValues* pValues)
{
	HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
								 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return;
	}
	LARGE_INTEGER liSize{};
	uint64_t ullSize = 0;
	if (::GetFileSizeEx(hFile, &liSize)) {
		ullSize = static_cast<uint64_t>(liSize.QuadPart);
	}

	ReadId3v2Fields(hFile, ullSize, pValues);
	ReadId3v1Fields(hFile, ullSize, pValues);
	::CloseHandle(hFile);
}

void ReadPropString(IPropertyStore* pStore, REFPROPERTYKEY key, std::wstring* out, bool* pHas)
{
	PROPVARIANT var;
	::PropVariantInit(&var);
	if (SUCCEEDED(pStore->GetValue(key, &var))) {
		if (var.vt == VT_LPWSTR && var.pwszVal) {
			*out = var.pwszVal;
			*pHas = true;
		} else if (var.vt == VT_BSTR && var.bstrVal) {
			*out = var.bstrVal;
			*pHas = true;
		} else if (var.vt == VT_LPSTR && var.pszVal) {
			const int n = ::MultiByteToWideChar(CP_ACP, 0, var.pszVal, -1, nullptr, 0);
			if (n > 1) {
				out->resize(static_cast<size_t>(n - 1));
				::MultiByteToWideChar(CP_ACP, 0, var.pszVal, -1, out->data(), n);
				*pHas = true;
			}
		}
	}
	::PropVariantClear(&var);
}

void ReadPropNumber(IPropertyStore* pStore, REFPROPERTYKEY key, uint64_t* out, bool* pHas)
{
	PROPVARIANT var;
	::PropVariantInit(&var);
	if (SUCCEEDED(pStore->GetValue(key, &var))) {
		uint64_t ullValue = 0;
		bool bOk = false;
		switch (var.vt) {
		case VT_UI1:
			ullValue = var.bVal;
			bOk = true;
			break;
		case VT_UI2:
			ullValue = var.uiVal;
			bOk = true;
			break;
		case VT_UI4:
			ullValue = var.ulVal;
			bOk = true;
			break;
		case VT_UI8:
			ullValue = var.uhVal.QuadPart;
			bOk = true;
			break;
		case VT_I1:
			ullValue = static_cast<uint64_t>(var.cVal);
			bOk = true;
			break;
		case VT_I2:
			ullValue = static_cast<uint64_t>(var.iVal);
			bOk = true;
			break;
		case VT_I4:
			ullValue = static_cast<uint64_t>(var.lVal);
			bOk = true;
			break;
		case VT_I8:
			ullValue = static_cast<uint64_t>(var.hVal.QuadPart);
			bOk = true;
			break;
		case VT_LPWSTR:
		case VT_BSTR: {
			const wchar_t* psz = var.vt == VT_LPWSTR ? var.pwszVal : var.bstrVal;
			if (psz) {
				wchar_t* pEnd = nullptr;
				const unsigned long long ullParsed = ::wcstoull(psz, &pEnd, 10);
				if (pEnd != psz) {
					ullValue = static_cast<uint64_t>(ullParsed);
					bOk = true;
				}
			}
			break;
		}
		default:
			break;
		}
		if (bOk) {
			*out = ullValue;
			*pHas = true;
		}
	}
	::PropVariantClear(&var);
}

std::shared_ptr<const MediaValues> GetMediaValues(const std::wstring& wstrPath)
{
	static std::mutex mutex_cache;
	static std::unordered_map<std::wstring, std::shared_ptr<const MediaValues>> mapCache;
	std::wstring wstrKey;
	wstrKey.reserve(wstrPath.size());
	for (wchar_t c : wstrPath) {
		wstrKey.push_back(static_cast<wchar_t>(::towlower(static_cast<wint_t>(c))));
	}
	{
		std::lock_guard<std::mutex> lock(mutex_cache);
		const auto it = mapCache.find(wstrKey);
		if (it != mapCache.end()) {
			return it->second;
		}
	}

	static thread_local bool bComInitDone = false;
	if (!bComInitDone) {
		bComInitDone = true;
		::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	}
	auto pValues = std::make_shared<MediaValues>();
	IPropertyStore* pStore = nullptr;
	if (SUCCEEDED(::SHGetPropertyStoreFromParsingName(wstrPath.c_str(), nullptr, GPS_DEFAULT,
													  IID_PPV_ARGS(&pStore)))
		&& pStore)
	{
		ReadPropString(pStore, PKEY_Music_AlbumTitle, &pValues->m_wstrAlbum, &pValues->m_bHasAlbum);
		ReadPropString(pStore, PKEY_Music_Artist, &pValues->artist, &pValues->has_artist);
		ReadPropString(pStore, PKEY_Comment, &pValues->comment, &pValues->has_comment);
		ReadPropString(pStore, PKEY_Music_Genre, &pValues->genre, &pValues->has_genre);
		ReadPropString(pStore, PKEY_Title, &pValues->title, &pValues->m_bHasTitle);
		ReadPropNumber(pStore, PKEY_Media_Year, &pValues->m_ullYear, &pValues->has_year);
		ReadPropNumber(pStore, PKEY_Music_TrackNumber, &pValues->track, &pValues->has_track);
		ReadPropNumber(pStore, PKEY_Image_HorizontalSize, &pValues->width, &pValues->m_bHasWidth);
		ReadPropNumber(pStore, PKEY_Image_VerticalSize, &pValues->height, &pValues->has_height);
		ReadPropNumber(pStore, PKEY_Image_BitDepth, &pValues->bitdepth, &pValues->has_bitdepth);
		pStore->Release();
	}

	ApplyId3Tags(wstrPath, pValues.get());
	pValues->m_bLoaded = true;
	{
		std::lock_guard<std::mutex> lock(mutex_cache);
		if (mapCache.size() > 65536) {
			mapCache.clear();
		}
		mapCache.emplace(std::move(wstrKey), pValues);
	}
	return pValues;
}

bool NumOk(uint64_t ullValue, CompareOp op, uint64_t ullFirst, uint64_t ullSecond)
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

bool MediaMatches(const MediaConstraint& c, const FileEntry& entry)
{
	if (entry.is_folder) {
		return c.negated;
	}
	auto pValues = GetMediaValues(FullPath(entry));
	bool bMatch = false;
	switch (c.field) {
	case MediaField::Album:
		bMatch = pValues->m_bHasAlbum
		&& (c.text.empty()
		|| WideContains(pValues->m_wstrAlbum, c.text, false));
		break;
	case MediaField::Artist:
		bMatch =
			pValues->has_artist && (c.text.empty() || WideContains(pValues->artist, c.text, false));
		break;
	case MediaField::Comment:
		bMatch = pValues->has_comment
		&& (c.text.empty()
		|| WideContains(pValues->comment, c.text, false));
		break;
	case MediaField::Genre:
		bMatch =
			pValues->has_genre && (c.text.empty() || WideContains(pValues->genre, c.text, false));
		break;
	case MediaField::Title:
		bMatch =
			pValues->m_bHasTitle && (c.text.empty() || WideContains(pValues->title, c.text, false));
		break;
	case MediaField::Year:
		bMatch = pValues->has_year
		&& (!c.has_number
		|| NumOk(pValues->m_ullYear, c.op, c.first, c.second));
		break;
	case MediaField::Track:
		bMatch =
			pValues->has_track && (!c.has_number || NumOk(pValues->track, c.op, c.first, c.second));
		break;
	case MediaField::Width:
		bMatch = pValues->m_bHasWidth
		&& (!c.has_number
		|| NumOk(pValues->width, c.op, c.first, c.second));
		break;
	case MediaField::Height:
	case MediaField::High:
		bMatch = pValues->has_height
		&& (!c.has_number
		|| NumOk(pValues->height, c.op, c.first, c.second));
		break;
	case MediaField::Wide:
		bMatch = pValues->m_bHasWidth
		&& (!c.has_number
		|| NumOk(pValues->width, c.op, c.first, c.second));
		break;
	case MediaField::BitDepth:
		bMatch = pValues->has_bitdepth
		&& (!c.has_number
		|| NumOk(pValues->bitdepth, c.op, c.first, c.second));
		break;
	case MediaField::Orientation: {
		if (!pValues->m_bHasWidth || !pValues->has_height) {
			break;
		}
		const wchar_t* pszOrient = pValues->width >= pValues->height ? L"landscape" : L"portrait";
		bMatch = c.text.empty()
			|| WideContains(pszOrient, c.text, false)
			|| WideContains(c.text, pszOrient, false);
		break;
	}
	case MediaField::Dimensions:
	case MediaField::Dimension: {
		if (!pValues->m_bHasWidth || !pValues->has_height) {
			break;
		}
		uint64_t ullW = 0, ullH = 0;
		if (::swscanf_s(c.text.c_str(), L"%llux%llu", &ullW, &ullH) == 2) {
			bMatch = pValues->width == ullW && pValues->height == ullH;
		} else if (c.has_number) {
			bMatch = NumOk(pValues->width, c.op, c.first, c.second);
		} else {
			bMatch = !c.text.empty()
				&& (WideContains(c.text, std::to_wstring(pValues->width).c_str(), false)
				|| WideContains(c.text, std::to_wstring(pValues->height).c_str(), false));
		}
		break;
	}
	}
	return c.negated ? !bMatch : bMatch;
}

}

bool ReadEntryFileTimes(const FileEntry& entry, int64_t* created, int64_t* accessed)
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!::GetFileAttributesExW(FullPath(entry).c_str(), GetFileExInfoStandard, &data)) {
		return false;
	}
	const auto to_unix = [](const FILETIME& ft) -> int64_t {
		ULARGE_INTEGER value{};
		value.LowPart = ft.dwLowDateTime;
		value.HighPart = ft.dwHighDateTime;
		if (value.QuadPart == 0) {
			return 0;
		}
		return static_cast<int64_t>(value.QuadPart / 10000000ull) - 11644473600ll;
	};
	if (created) {
		*created = to_unix(data.ftCreationTime);
	}
	if (accessed) {
		*accessed = to_unix(data.ftLastAccessTime);
	}
	return true;
}

uint32_t ResolveEntryAttributes(const FileEntry& entry)
{
	if (entry.attributes != 0xFFFFFFFFu) {
		return entry.attributes;
	}
	const DWORD dwAttrs = ::GetFileAttributesW(FullPath(entry).c_str());
	return dwAttrs == INVALID_FILE_ATTRIBUTES ? 0u : static_cast<uint32_t>(dwAttrs);
}

bool Matcher::Match(const FileEntry& entry) const
{
	const Query& q = *m_pQuery;
	if (!q.ok) {
		return false;
	}
	if (q.no_match) {
		return false;
	}
	if (q.files_only && q.folders_only) {
		return false;
	}
	if (q.files_only && entry.is_folder) {
		return false;
	}
	if (q.folders_only && !entry.is_folder) {
		return false;
	}

	if (q.root) {

		wstring full_storage;
		std::wstring_view full;
		if (m_bNeedFull) {
			full_storage = FullPath(entry);
			full = full_storage;
		}

		const std::wstring_view name = entry.name.view();
		std::wstring_view name_folded;
		if (entry.name.HasFolded()) {
			name_folded = entry.name.FoldedView();
		} else if (entry.name.IsNormalized()) {
			name_folded = name;
		}
		const Haystack hay{name, name_folded, full, std::wstring_view(), entry.path.view(), &entry};
		if (!MatchNode(*q.root, hay, !q.match_diacritics, q.wildcards_whole_filename)) {
			return false;
		}
	}

	for (const ExtConstraint& c : q.ext_constraints) {
		{

			const wstring ext_val = ExtensionOf(entry.name);
			bool ext_found = false;
			if (!entry.is_folder) {
				if (c.no_extension) {
					ext_found = ext_val.empty();
				} else {
					for (const wstring& ext_want : c.extensions) {
						if (ext_val == ext_want) {
							ext_found = true;
							break;
						}
					}
				}
			}
			if (!(c.negated ? !ext_found : ext_found)) {
				return false;
			}
		}
	}
	for (const SizeConstraint& c : q.size_constraints) {
		if (!SizeMatches(c, entry)) {
			return false;
		}
	}
	for (const NumericConstraint& c : q.numeric_constraints) {

		if (c.field == NumericField::RunCount) {
			continue;
		}

		uint64_t value = 0;
		switch (c.field) {
		case NumericField::NameLength:
			value = entry.name.size();
			break;
		case NumericField::PathLength:
			value = entry.path.size() + (entry.path.empty() ? 0 : 1) + entry.name.size();
			break;
		case NumericField::Depth:
		case NumericField::Parents:
			value = entry.path.empty() ? 0 : 1;
			for (wchar_t ch : entry.path) {
				if (ch == L'\\') {
					++value;
				}
			}
			break;
		case NumericField::RunCount:
			value = 0;
			break;
		case NumericField::Frn:
			value = entry.frn;
			break;
		case NumericField::Fsi:

			value = 0;
			break;
		}
		bool ok = false;
		switch (c.op) {
		case CompareOp::Equal:
			ok = value == c.first;
			break;
		case CompareOp::Greater:
			ok = value > c.first;
			break;
		case CompareOp::GreaterEqual:
			ok = value >= c.first;
			break;
		case CompareOp::Less:
			ok = value < c.first;
			break;
		case CompareOp::LessEqual:
			ok = value <= c.first;
			break;
		case CompareOp::Range:
			ok = value >= c.first && value <= c.second;
			break;
		}
		if (!(c.negated ? !ok : ok)) {
			return false;
		}
	}
	for (const DateConstraint& c : q.date_constraints) {

		bool dm_ok = false;
		{
			int64_t fs_created = 0;
			int64_t fs_accessed = 0;
			bool fs_loaded = false;
			const auto ensure_file_times = [&] {
				if (fs_loaded) {
					return;
				}
				fs_loaded = true;
				ReadEntryFileTimes(entry, &fs_created, &fs_accessed);
			};
			int64_t value = 0;
			switch (c.field) {
			case DateField::Modified:
				value = entry.date_modified;
				break;
			case DateField::Created:
				value = entry.date_created;
				if (value == 0) {
					ensure_file_times();
					value = fs_created;
				}
				break;
			case DateField::Accessed:
				value = entry.date_accessed;
				if (value == 0) {
					ensure_file_times();
					value = fs_accessed;
				}
				break;
			case DateField::RecentlyChanged:
				value = 0;
				break;
			case DateField::Run:
				value = std::numeric_limits<int64_t>::min();
				break;
			}
			bool ok = false;
			if (c.has_date) {
				ok = value != 0 && value != std::numeric_limits<int64_t>::min();
			} else if (c.unknown) {
				ok = value == 0;
			} else if (c.month_only || c.year_only) {
				SYSTEMTIME st{};
				bool valid = false;
				if (value >= -11644473600ll) {
					const uint64_t ticks =
						static_cast<uint64_t>(value + 11644473600ll) * 10000000ull;
					FILETIME ft{};
					ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xffffffffull);
					ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
					valid = ::FileTimeToSystemTime(&ft, &st) != FALSE;
				}
				ok = valid
					&& (!c.month_only
					|| static_cast<int>(st.wMonth) == c.month)
					&& (!c.year_only
					|| static_cast<int>(st.wYear) == c.year);
			} else {
				ok = c.field != DateField::Run && value >= c.start && value <= c.end;
			}
			dm_ok = c.negated ? !ok : ok;
		}
		if (!dm_ok) {
			return false;
		}
	}
	for (const AttribConstraint& c : q.attrib_constraints) {
		{

			uint32_t attrs = ResolveEntryAttributes(entry);
			const bool attr_ok = !c.impossible && (attrs & c.mask) == c.value;
			if (!(c.negated ? !attr_ok : attr_ok)) {
				return false;
			}
		}
	}
	if (!q.endwith_constraints.empty() || !q.startwith_constraints.empty()) {
		if (!q.endwith_constraints.empty()) {
			const wstring folded_name = FoldCase(entry.name);
			for (const wstring& suffix : q.endwith_constraints) {
				if (folded_name.size() < suffix.size()
					|| folded_name.compare(folded_name.size() - suffix.size(), suffix.size(),
										suffix) != 0)
				{
					return false;
				}
			}
		}
		if (!q.startwith_constraints.empty()) {

			const wstring folded_name = FoldCase(entry.name);
			for (const wstring& prefix : q.startwith_constraints) {
				if (folded_name.compare(0, prefix.size(), prefix) != 0) {
					return false;
				}
			}
		}
	}

	for (const StructConstraint& c : q.struct_constraints) {
		bool struct_ok = false;
		if (!c.impossible) {
			switch (c.field) {
			case StructField::Parent:
			case StructField::InFolder:
			case StructField::NosubFolders: {
				std::wstring_view dir = entry.path.view();
				std::wstring_view want = c.text;
				while (!want.empty() && (want.back() == L'\\' || want.back() == L'/')) {
					want.remove_suffix(1);
				}
				while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
					dir.remove_suffix(1);
				}
				if (!want.empty() && dir.size() == want.size()) {
					struct_ok = true;
					for (size_t i = 0; i < want.size(); ++i) {
						wchar_t a = dir[i];
						wchar_t b = want[i];
						if (a >= L'A' && a <= L'Z') {
							a = static_cast<wchar_t>(a - L'A' + L'a');
						}
						if (b >= L'A' && b <= L'Z') {
							b = static_cast<wchar_t>(b - L'A' + L'a');
						}
						if (a != b) {
							struct_ok = false;
							break;
						}
					}
				}
				break;
			}
			case StructField::Root: {

				struct_ok = entry.is_folder && entry.name.size() == 2 &&
							entry.name[1] == L':' &&
							((entry.name[0] >= L'A' && entry.name[0] <= L'Z') ||
							 (entry.name[0] >= L'a' && entry.name[0] <= L'z'));
				break;
			}
			default:
				struct_ok = false;
				break;
			}
		}
		if (!(c.negated ? !struct_ok : struct_ok)) {
			return false;
		}
	}

	for (const TypeConstraint& c : q.type_constraints) {
		if (!TypeMatches(c, entry)) {
			return false;
		}
	}

	for (const MediaConstraint& c : q.media_constraints) {
		if (!MediaMatches(c, entry)) {
			return false;
		}
	}

	for (const ContentConstraint& c : q.content_constraints) {
		if (!ContentMatches(c, entry)) {
			return false;
		}
	}
	for (const EmptyConstraint& c : q.empty_constraints) {
		{

			const bool empty_ok =
				c.files ? (!entry.is_folder && entry.size == 0) : (entry.is_folder && entry.empty_folder);
			if (!(c.negated ? !empty_ok : empty_ok)) {
				return false;
			}
		}
	}
	return true;
}

void FilterDupes(const Query& query, vector<const FileEntry*>& hits, const FileIndex* universe)
{
	if (query.dupe_constraints.empty()) {
		return;
	}
	for (const DupeConstraint& c : query.dupe_constraints) {

		const bool global_name = (c.field == DupeField::Name && universe != nullptr);
		std::unordered_map<wstring, vector<size_t>, DupKeyHash, DupKeyEq> groups;
		auto key_of = [&](const FileEntry& e) -> wstring {
			switch (c.field) {
			case DupeField::Name:
				return e.name;
			case DupeField::NamePart: {
				const size_t dk_dot = e.name.find_last_of(L'.');
				return dk_dot == wstring::npos || dk_dot == 0 ? e.name : e.name.substr(0, dk_dot);
			}
			case DupeField::Size:
				return std::to_wstring(e.size);
			case DupeField::Path:
				return e.path;
			case DupeField::DateModified:

				return std::to_wstring(e.date_modified_raw != 0
										   ? e.date_modified_raw
										   : static_cast<uint64_t>(e.date_modified));
			case DupeField::DateCreated:
				return std::to_wstring(e.date_created);
			case DupeField::DateAccessed:
				return std::to_wstring(e.date_accessed);
			case DupeField::Attributes:
				return std::to_wstring(e.attributes);
			}
			return wstring();
		};
		if (global_name) {

			if (universe->HasDuplicatedNameFlags()) {
				const std::vector<uint8_t>& flags = universe->DuplicatedNameFlags();
				const FileEntry* base = universe->GetEntries().data();
				vector<const FileEntry*> filtered;
				filtered.reserve(hits.size());
				for (const FileEntry* e : hits) {
					const ptrdiff_t index = e - base;
					const bool duplicate = index >= 0
						&& static_cast<size_t>(index) < flags.size()
						&& flags[static_cast<size_t>(index)] != 0;
					if (c.negated ? !duplicate : duplicate) {
						filtered.push_back(e);
					}
				}
				hits.swap(filtered);
				continue;
			}

			const FileIndex::DupNameSet& dup = universe->GetDuplicatedNames();
			vector<const FileEntry*> filtered;
			filtered.reserve(hits.size());
			for (const FileEntry* e : hits) {
				const uint64_t h = FileIndex::HashName(e->name);
				const bool duplicate = dup.find(h) != dup.end();
				if (c.negated ? !duplicate : duplicate) {
					filtered.push_back(e);
				}
			}
			hits.swap(filtered);
			continue;
		}

		const bool global_field =
			c.field_only
			&& universe != nullptr
			&& (c.field == DupeField::Size
			|| c.field == DupeField::DateModified);
		if (global_field) {
			std::unordered_map<wstring, uint32_t, DupKeyHash, DupKeyEq> univ_counts;
			const auto univ_key = [&c](const FileEntry& e) -> wstring {
				if (c.field == DupeField::Size) {
					return std::to_wstring(e.size);
				}

				const wstring kind = e.is_folder ? L"d:" : L"f:";
				return kind + std::to_wstring(e.date_modified_raw != 0
												  ? e.date_modified_raw
												  : static_cast<uint64_t>(e.date_modified));
			};
			for (const FileEntry& e : universe->GetEntries()) {

				if (c.field == DupeField::Size && e.is_folder) {
					continue;
				}
				++univ_counts[univ_key(e)];
			}
			vector<const FileEntry*> filtered;
			filtered.reserve(hits.size());
			for (const FileEntry* e : hits) {

				if (c.field == DupeField::Size && e->is_folder) {
					continue;
				}
				const wstring key = univ_key(*e);
				const auto it = univ_counts.find(key);
				const bool duplicate = it != univ_counts.end() && it->second > 1;
				if (c.negated ? !duplicate : duplicate) {
					filtered.push_back(e);
				}
			}
			hits.swap(filtered);
			continue;
		}
		groups.reserve(hits.size());
		for (size_t i = 0; i < hits.size(); ++i) {

			if (c.field_only
				&& hits[i]->is_folder
				&& (c.field == DupeField::Size
				|| c.field == DupeField::DateModified))
			{
				continue;
			}
			groups[key_of(*hits[i])].push_back(i);
		}

		if (c.field == DupeField::NamePart) {
			if (universe != nullptr) {
				universe->EnsureNamePartDerived();
				if (universe->HasNamepartDupeFlags()
					&& universe->NamepartDupeFlags().size() == universe->GetEntries().size())
				{
					const std::vector<uint8_t>& np_flags = universe->NamepartDupeFlags();
					const FileEntry* np_base = universe->GetEntries().data();
					vector<const FileEntry*> np_filtered;
					np_filtered.reserve(hits.size());
					for (const FileEntry* e : hits) {
						const ptrdiff_t index = e - np_base;
						const bool duplicate = index >= 0
							&& static_cast<size_t>(index) < np_flags.size()
							&& np_flags[static_cast<size_t>(index)] != 0;
						if (c.negated ? !duplicate : duplicate) {
							np_filtered.push_back(e);
						}
					}
					hits.swap(np_filtered);
					continue;
				}
			}

			std::unordered_map<wstring, vector<size_t>> exact_groups;
			exact_groups.reserve(hits.size());
			for (size_t i = 0; i < hits.size(); ++i) {
				const wstring& nm = hits[i]->name;
				if (!hits[i]->is_folder) {
					const size_t dot = nm.find_last_of(L'.');
					if (dot == 0) {
						continue;
					}
					exact_groups[dot == wstring::npos ? nm : nm.substr(0, dot)].push_back(i);
				} else {
					exact_groups[nm].push_back(i);
				}
			}
			vector<uint8_t> np_keep(hits.size(), 0);
			for (const auto& group : exact_groups) {
				const bool duplicate = group.second.size() > 1;
				const bool want = c.negated ? !duplicate : duplicate;
				if (!want) {
					continue;
				}
				for (size_t index : group.second) {
					np_keep[index] = 1;
				}
			}
			vector<const FileEntry*> np_filtered;
			np_filtered.reserve(hits.size());
			for (size_t i = 0; i < hits.size(); ++i) {
				if (np_keep[i]) {
					np_filtered.push_back(hits[i]);
				}
			}
			hits.swap(np_filtered);
			continue;
		}
		vector<uint8_t> keep(hits.size(), 0);
		for (const auto& group : groups) {
			const bool duplicate = group.second.size() > 1;
			const bool want = c.negated ? !duplicate : duplicate;
			if (!want) {
				continue;
			}
			for (size_t index : group.second) {
				keep[index] = 1;
			}
		}
		vector<const FileEntry*> filtered;
		filtered.reserve(hits.size());
		for (size_t i = 0; i < hits.size(); ++i) {
			if (keep[i]) {
				filtered.push_back(hits[i]);
			}
		}
		hits.swap(filtered);
	}
}

bool TestId3Media(const std::wstring& refPath, bool* pHasGenre, std::wstring* pGenre,
				  bool* pHasTitle, std::wstring* pTitle)
{
	auto pValues = GetMediaValues(refPath);
	if (!pValues) {
		return false;
	}
	if (pHasGenre) {
		*pHasGenre = pValues->has_genre;
	}
	if (pGenre) {
		*pGenre = pValues->genre;
	}
	if (pHasTitle) {
		*pHasTitle = pValues->m_bHasTitle;
	}
	if (pTitle) {
		*pTitle = pValues->title;
	}
	return true;
}

}
