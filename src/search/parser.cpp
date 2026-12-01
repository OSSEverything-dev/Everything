#include "ev/search.h"
#include "regex_engine.h"
#include "ev/util.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <limits>

namespace ev::search {
namespace {

constexpr int64_t kEpochBiasSeconds = 11644473600ll;

bool ParseInt(wstring_view s, int& out)
{
	if (s.empty()) {
		return false;
	}
	int value = 0;
	for (wchar_t c : s) {
		if (c < L'0' || c > L'9') {
			return false;
		}
		value = value * 10 + static_cast<int>(c - L'0');
	}
	out = value;
	return true;
}

bool LocalToUnix(const SYSTEMTIME& local, int64_t& unix_seconds)
{
	SYSTEMTIME utc{};
	if (!::TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc)) {

		utc = local;
	}
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&utc, &ft)) {
		return false;
	}
	ULARGE_INTEGER u{};
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	unix_seconds = static_cast<int64_t>(u.QuadPart / 10000000ull) - kEpochBiasSeconds;
	return true;
}

struct DatePoint {
	int64_t m_ullStart = 0;
	int64_t m_ullEnd = 0;
};

int MonthFromName(wstring_view lower)
{
	static const wchar_t* kNames[] = {L"january",	L"february", L"march",	  L"april",
									  L"may",		L"june",	 L"july",	  L"august",
									  L"september", L"october",	 L"november", L"december"};
	for (int i = 0; i < 12; ++i) {
		if (lower == kNames[i]) {
			return i + 1;
		}
	}

	static const wchar_t* kShortNames[] = {L"jan", L"feb", L"mar", L"apr", L"may", L"jun",
										   L"jul", L"aug", L"sep", L"oct", L"nov", L"dec"};
	for (int i = 0; i < 12; ++i) {
		if (lower == kShortNames[i]) {
			return i + 1;
		}
	}
	return 0;
}

bool AddDaysLocalEx(SYSTEMTIME& st, int days)
{
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&st, &ft)) {
		return false;
	}
	ULARGE_INTEGER u{};
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	u.QuadPart += static_cast<uint64_t>(static_cast<int64_t>(days) * 86400ll * 10000000ll);
	ft.dwLowDateTime = u.LowPart;
	ft.dwHighDateTime = u.HighPart;
	SYSTEMTIME tmp{};
	if (!::FileTimeToSystemTime(&ft, &tmp)) {
		return false;
	}
	st = tmp;
	return true;
}
int DaysInMonthY(int year, int month)
{
	static const int kDim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (month < 1 || month > 12) {
		return 0;
	}
	if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) {
		return 29;
	}
	return kDim[month - 1];
}
bool MakeRangeLocal(const SYSTEMTIME& start, const SYSTEMTIME& end, DatePoint& out)
{
	int64_t a = 0;
	int64_t b = 0;
	if (!LocalToUnix(start, a) || !LocalToUnix(end, b)) {
		return false;
	}
	out.m_ullStart = a;
	out.m_ullEnd = b;
	return true;
}
bool MakeDayRange(int year, int month, int day, DatePoint& out)
{
	SYSTEMTIME s{};
	s.wYear = static_cast<WORD>(year);
	s.wMonth = static_cast<WORD>(month);
	s.wDay = static_cast<WORD>(day);
	SYSTEMTIME e = s;
	e.wHour = 23;
	e.wMinute = 59;
	e.wSecond = 59;
	return MakeRangeLocal(s, e, out);
}
bool MakeMonthRange(int year, int month, DatePoint& out)
{
	SYSTEMTIME s{};
	s.wYear = static_cast<WORD>(year);
	s.wMonth = static_cast<WORD>(month);
	s.wDay = 1;
	SYSTEMTIME e = s;
	e.wDay = static_cast<WORD>(DaysInMonthY(year, month));
	e.wHour = 23;
	e.wMinute = 59;
	e.wSecond = 59;
	return MakeRangeLocal(s, e, out);
}
bool MakeYearRange(int year, DatePoint& out)
{
	SYSTEMTIME s{};
	s.wYear = static_cast<WORD>(year);
	s.wMonth = 1;
	s.wDay = 1;
	SYSTEMTIME e = s;
	e.wMonth = 12;
	e.wDay = 31;
	e.wHour = 23;
	e.wMinute = 59;
	e.wSecond = 59;
	return MakeRangeLocal(s, e, out);
}

int WeekdayFromName(wstring_view lower)
{
	static const wchar_t* kFull[] = {L"sunday",	  L"monday", L"tuesday", L"wednesday",
									 L"thursday", L"friday", L"saturday"};
	static const wchar_t* kShort[] = {L"sun", L"mon", L"tue", L"wed", L"thu", L"fri", L"sat"};
	for (int i = 0; i < 7; ++i) {
		if (lower == kFull[i] || lower == kShort[i]) {
			return i;
		}
	}
	return -1;
}

bool BuildRelativeDateRange(wstring_view lower, DatePoint& out)
{
	wstring text;
	for (wchar_t c : lower) {
		if (c != L' ' && c != L'\t') {
			text.push_back(c);
		}
	}
	if (text.empty()) {
		return false;
	}
	size_t pos = 0;
	int mode = 0;
	if (text.rfind(L"this", 0) == 0) {
		mode = 0;
		pos = 4;
	} else if (text.rfind(L"current", 0) == 0) {
		mode = 0;
		pos = 7;
	} else if (text.rfind(L"last", 0) == 0) {
		mode = -1;
		pos = 4;
	} else if (text.rfind(L"past", 0) == 0) {
		mode = -1;
		pos = 4;
	} else if (text.rfind(L"prev", 0) == 0) {
		mode = -1;
		pos = 4;
	} else if (text.rfind(L"next", 0) == 0) {
		mode = 1;
		pos = 4;
	} else if (text.rfind(L"coming", 0) == 0) {
		mode = 1;
		pos = 6;
	} else {
		return false;
	}
	int count = 0;
	bool has_count = false;
	while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') {
		count = count * 10 + static_cast<int>(text[pos] - L'0');
		has_count = true;
		++pos;
	}
	const wstring unit = text.substr(pos);
	int unit_kind = 0;
	if (unit == L"year" || unit == L"years") {
		unit_kind = 1;
	} else if (unit == L"month" || unit == L"months") {
		unit_kind = 2;
	} else if (unit == L"week" || unit == L"weeks") {
		unit_kind = 3;
	} else if (unit == L"day" || unit == L"days") {
		unit_kind = 4;
	} else if (unit == L"hour" || unit == L"hours") {
		unit_kind = 5;
	} else if (unit == L"minute" || unit == L"minutes" || unit == L"min" || unit == L"mins") {
		unit_kind = 6;
	} else if (unit == L"second" || unit == L"seconds" || unit == L"sec" || unit == L"secs") {
		unit_kind = 7;
	} else {
		return false;
	}
	if (has_count && mode == 0) {
		return false;
	}
	if (has_count && count <= 0) {
		return false;
	}

	SYSTEMTIME now{};
	::GetLocalTime(&now);
	SYSTEMTIME now_midnight = now;
	now_midnight.wHour = now_midnight.wMinute = now_midnight.wSecond = now_midnight.wMilliseconds =
		0;
	int64_t now_midnight_unix = 0;
	if (!LocalToUnix(now_midnight, now_midnight_unix)) {
		return false;
	}
	int64_t now_unix = 0;
	if (!LocalToUnix(now, now_unix)) {
		return false;
	}

	if (has_count) {
		const int64_t unit_seconds = unit_kind == 1	  ? 365ll * 86400
									 : unit_kind == 2 ? 30ll * 86400
									 : unit_kind == 3 ? 7ll * 86400
									 : unit_kind == 4 ? 86400ll
									 : unit_kind == 5 ? 3600ll
									 : unit_kind == 6 ? 60ll
													  : 1ll;
		const int64_t span = unit_seconds * count;

		if (mode < 0) {
			out.m_ullStart = now_unix - span;
			out.m_ullEnd = std::numeric_limits<int64_t>::max();
		} else {
			out.m_ullStart = now_unix;
			out.m_ullEnd = now_unix + span;
		}
		return true;
	}

	SYSTEMTIME start{};
	SYSTEMTIME end{};
	if (unit_kind == 1) {
		start.wYear = static_cast<WORD>(now.wYear + mode);
		start.wMonth = 1;
		start.wDay = 1;
		end = start;
		end.wMonth = 12;
		end.wDay = 31;
	} else if (unit_kind == 2) {
		int year = now.wYear;
		int month = static_cast<int>(now.wMonth) + mode;
		while (month < 1) {
			month += 12;
			--year;
		}
		while (month > 12) {
			month -= 12;
			++year;
		}
		start.wYear = static_cast<WORD>(year);
		start.wMonth = static_cast<WORD>(month);
		start.wDay = 1;
		end = start;
		{
			static const int dim_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
			int dim = 0;
			if (month >= 1 && month <= 12) {
				dim = (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
						  ? 29
						  : dim_days[month - 1];
			}
			end.wDay = static_cast<WORD>(dim);
		}
	} else if (unit_kind == 3) {
		SYSTEMTIME week_start = now;
		week_start.wDay =
			static_cast<WORD>(static_cast<int>(now.wDay) - static_cast<int>(now.wDayOfWeek));
		start = week_start;
		end = week_start;
		for (int k = 0; k < 6; ++k) {
			AddDaysLocalEx(end, 1);
		}
		if (mode < 0) {
			for (int k = 0; k < 7; ++k) {
				AddDaysLocalEx(start, -1);
			}
			for (int k = 0; k < 7; ++k) {
				AddDaysLocalEx(end, -1);
			}
		} else if (mode > 0) {
			for (int k = 0; k < 7; ++k) {
				AddDaysLocalEx(start, 1);
			}
			for (int k = 0; k < 7; ++k) {
				AddDaysLocalEx(end, 1);
			}
		}
	} else {
		return false;
	}
	start.wHour = start.wMinute = start.wSecond = 0;
	end.wHour = 23;
	end.wMinute = 59;
	end.wSecond = 59;
	int64_t start_unix = 0;
	int64_t end_unix = 0;
	if (!LocalToUnix(start, start_unix) || !LocalToUnix(end, end_unix)) {
		return false;
	}
	out.m_ullStart = start_unix;
	out.m_ullEnd = end_unix;
	return true;
}

bool ParseDatePoint(wstring_view raw, DatePoint& out, wstring& err)
{
	wstring s = ev::core::Trim(raw);
	if (s.empty()) {
		err = L"date value is empty";
		return false;
	}
	wstring lower = FoldCase(s);
	if (lower == L"today" || lower == L"yesterday" || lower == L"tomorrow") {

		SYSTEMTIME st{};
		::GetLocalTime(&st);
		st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
		if (lower == L"yesterday") {
			{
				FILETIME add_ft{};
				if (::SystemTimeToFileTime(&st, &add_ft)) {
					ULARGE_INTEGER add_u{};
					add_u.LowPart = add_ft.dwLowDateTime;
					add_u.HighPart = add_ft.dwHighDateTime;
					add_u.QuadPart += static_cast<uint64_t>(-1) * 86400ull * 10000000ull;
					add_ft.dwLowDateTime = add_u.LowPart;
					add_ft.dwHighDateTime = add_u.HighPart;
					SYSTEMTIME add_tmp{};
					if (::FileTimeToSystemTime(&add_ft, &add_tmp)) {
						st = add_tmp;
					}
				}
			}
		}
		if (lower == L"tomorrow") {
			{
				FILETIME add_ft{};
				if (::SystemTimeToFileTime(&st, &add_ft)) {
					ULARGE_INTEGER add_u{};
					add_u.LowPart = add_ft.dwLowDateTime;
					add_u.HighPart = add_ft.dwHighDateTime;
					add_u.QuadPart += static_cast<uint64_t>(1) * 86400ull * 10000000ull;
					add_ft.dwLowDateTime = add_u.LowPart;
					add_ft.dwHighDateTime = add_u.HighPart;
					SYSTEMTIME add_tmp{};
					if (::FileTimeToSystemTime(&add_ft, &add_tmp)) {
						st = add_tmp;
					}
				}
			}
		}
		int64_t start = 0;
		if (!LocalToUnix(st, start)) {
			err = L"cannot convert local date";
			return false;
		}
		out.m_ullStart = start;
		out.m_ullEnd = start + 86399;
		return true;
	}

	if (lower == L"unknown") {

		out.m_ullStart = 0;
		out.m_ullEnd = 0;
		return true;
	}
	if (BuildRelativeDateRange(lower, out)) {
		return true;
	}

	int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, frac_ms = 0;
	bool has_month = false, has_day = false, has_time = false, has_frac = false;
	size_t pos = 0;
	auto read_num = [&](size_t count, int& value) -> bool {
		if (pos + count > s.size()) {
			return false;
		}
		int v = 0;
		for (size_t k = 0; k < count; ++k) {
			const wchar_t c = s[pos + k];
			if (c < L'0' || c > L'9') {
				return false;
			}
			v = v * 10 + static_cast<int>(c - L'0');
		}
		pos += count;
		value = v;
		return true;
	};
	if (s.find(L'/') != wstring::npos) {
		int parts[3] = {0, 0, 0};
		int nParts = 0;
		int acc = 0;
		bool bAny = false;
		for (size_t k = 0; k < s.size(); ++k) {
			if (s[k] == L'/') {
				if (!bAny) {
					err = L"invalid date";
					return false;
				}
				if (nParts < 3) {
					parts[nParts] = acc;
				}
				++nParts;
				acc = 0;
				bAny = false;
			} else if (s[k] >= L'0' && s[k] <= L'9') {
				acc = acc * 10 + static_cast<int>(s[k] - L'0');
				bAny = true;
			} else {
				err = L"invalid date";
				return false;
			}
		}
		if (bAny && nParts < 3) {
			parts[nParts] = acc;
		}
		++nParts;
		if (nParts != 3 || !bAny) {
			err = L"invalid date: expected m/d/yyyy";
			return false;
		}

		if (parts[0] >= 1601) {
			year = parts[0];
			month = parts[1];
			day = parts[2];
		} else if (parts[0] >= 1 && parts[0] <= 12 && parts[1] >= 1 && parts[1] <= 31) {
			year = parts[2];
			month = parts[0];
			day = parts[1];
		} else {

			out.m_ullStart = 1;
			out.m_ullEnd = 0;
			return true;
		}
		if (year < 1601 || month < 1 || month > 12 || day < 1 || day > DaysInMonthY(year, month)) {
			err = L"invalid date value";
			return false;
		}
		return MakeDayRange(year, month, day, out);
	}
	if (!read_num(4, year)) {
		err = L"invalid date: expected YYYY";
		return false;
	}
	if (pos < s.size() && (s[pos] == L'-' || s[pos] == L'/')) {
		++pos;
		if (!read_num(2, month)) {
			err = L"invalid date: bad month";
			return false;
		}
		has_month = true;
		if (pos < s.size() && (s[pos] == L'-' || s[pos] == L'/')) {
			++pos;
			if (!read_num(2, day)) {
				err = L"invalid date: bad day";
				return false;
			}
			has_day = true;
		}
	} else if (pos < s.size() && pos + 2 <= s.size() && read_num(2, month)) {
		has_month = true;
		if (pos + 2 <= s.size() && read_num(2, day)) {
			has_day = true;
		}
	}
	if (pos < s.size() && (s[pos] == L'T' || s[pos] == L't' || s[pos] == L' ')) {
		++pos;
		has_time = true;
		if (!read_num(2, hour)) {
			err = L"invalid time: expected HH";
			return false;
		}
		if (pos < s.size() && s[pos] == L':') {
			++pos;
		}
		if (pos + 2 <= s.size() && read_num(2, minute)) {
			if (pos < s.size() && s[pos] == L':') {
				++pos;
			}
			if (pos + 2 <= s.size() && read_num(2, second)) {
				if (pos < s.size() && s[pos] == L'.') {
					++pos;
					has_frac = true;
					int nDigits = 0;
					while (nDigits < 3 && pos < s.size() && s[pos] >= L'0' && s[pos] <= L'9') {
						frac_ms = frac_ms * 10 + static_cast<int>(s[pos] - L'0');
						++pos;
						++nDigits;
					}
					if (nDigits == 0) {
						err = L"invalid time: bad fraction";
						return false;
					}
					for (int k = nDigits; k < 3; ++k) {
						frac_ms *= 10;
					}
				}
			}
		}
	}
	if (pos != s.size()) {
		err = L"invalid date: trailing characters";
		return false;
	}
	if (year < 1601
		|| year > 30827
		|| (has_month
		&& (month < 1
		|| month > 12))
		|| (has_day
		&& (day < 1
		|| day > DaysInMonthY(year, month)))
		|| (has_time
		&& (hour < 0
		|| hour > 23
		|| minute < 0
		|| minute > 59
		|| second < 0
		|| second > 59)))
	{
		err = L"invalid date value";
		return false;
	}
	if (!has_month) {
		return MakeYearRange(year, out);
	}
	if (!has_day) {
		return MakeMonthRange(year, month, out);
	}
	if (!has_time) {
		return MakeDayRange(year, month, day, out);
	}
	SYSTEMTIME st{};
	st.wYear = static_cast<WORD>(year);
	st.wMonth = static_cast<WORD>(month);
	st.wDay = static_cast<WORD>(day);
	st.wHour = static_cast<WORD>(hour);
	st.wMinute = static_cast<WORD>(minute);
	st.wSecond = static_cast<WORD>(second);
	int64_t start = 0;
	if (!LocalToUnix(st, start)) {
		err = L"cannot convert local date";
		return false;
	}
	if (has_frac && frac_ms != 0) {

		out.m_ullStart = 1;
		out.m_ullEnd = 0;
		return true;
	}
	out.m_ullStart = start;
	out.m_ullEnd = start;
	return true;
}

bool ParseDateConstraint(wstring_view raw, DateField field, bool negated, DateConstraint& out,
						 wstring& err)
{
	wstring s = ev::core::Trim(raw);
	if (s.empty()) {
		out.field = field;
		out.negated = negated;
		out.has_date = true;
		return true;
	}
	CompareOp op = CompareOp::Equal;
	bool has_op = false;
	if (s.size() >= 2 && s[0] == L'=' && s[1] == L'=') {
		op = CompareOp::Equal;
		s.erase(0, 2);
		has_op = true;
	} else if (s.size() >= 2 && s[0] == L'>' && s[1] == L'=') {
		op = CompareOp::GreaterEqual;
		s.erase(0, 2);
		has_op = true;
	} else if (s.size() >= 2 && s[0] == L'<' && s[1] == L'=') {
		op = CompareOp::LessEqual;
		s.erase(0, 2);
		has_op = true;
	} else if (!s.empty() && s[0] == L'>') {
		op = CompareOp::Greater;
		s.erase(0, 1);
		has_op = true;
	} else if (!s.empty() && s[0] == L'<') {
		op = CompareOp::Less;
		s.erase(0, 1);
		has_op = true;
	} else if (!s.empty() && s[0] == L'=') {
		op = CompareOp::Equal;
		s.erase(0, 1);
		has_op = true;
	}
	s = ev::core::Trim(s);

	if (!has_op) {
		const wstring lower = FoldCase(s);
		if (lower == L"unknown") {
			out.field = field;
			out.negated = negated;
			out.unknown = true;
			return true;
		}
		const int month = MonthFromName(lower);
		if (month > 0) {
			SYSTEMTIME now{};
			::GetLocalTime(&now);
			DatePoint pt{};
			if (!MakeMonthRange(now.wYear, month, pt)) {
				err = L"cannot convert local date";
				return false;
			}
			out.field = field;
			out.negated = negated;
			out.start = pt.m_ullStart;
			out.end = pt.m_ullEnd;
			return true;
		}
		const int weekday = WeekdayFromName(lower);
		if (weekday >= 0) {
			SYSTEMTIME now{};
			::GetLocalTime(&now);
			SYSTEMTIME day = now;
			day.wHour = 0;
			day.wMinute = 0;
			day.wSecond = 0;
			day.wMilliseconds = 0;
			// Day of week within the current Sunday-based week. AddDaysLocalEx
			// handles the month and year rollover (e.g. "friday" late in a
			// month whose last day is not a Friday).
			if (!AddDaysLocalEx(day, weekday - static_cast<int>(now.wDayOfWeek))) {
				err = L"cannot convert local date";
				return false;
			}
			SYSTEMTIME end = day;
			end.wHour = 23;
			end.wMinute = 59;
			end.wSecond = 59;
			int64_t a = 0;
			int64_t b = 0;
			if (!LocalToUnix(day, a) || !LocalToUnix(end, b)) {
				err = L"cannot convert local date";
				return false;
			}
			out.field = field;
			out.negated = negated;
			out.start = a;
			out.end = b;
			return true;
		}
	}
	DatePoint lhs{}, rhs{};
	const size_t sep = s.find(L"..");
	if (sep != wstring::npos) {
		if (has_op) {
			err = L"date range cannot be combined with a comparison operator";
			return false;
		}
		if (!ParseDatePoint(s.substr(0, sep), lhs, err)) {
			return false;
		}
		if (!ParseDatePoint(s.substr(sep + 2), rhs, err)) {
			return false;
		}
		if (lhs.m_ullStart > rhs.m_ullEnd) {
			err = L"date range is reversed";
			return false;
		}
		out.field = field;
		out.start = lhs.m_ullStart;
		out.end = rhs.m_ullEnd;
		out.negated = negated;
		return true;
	}

	if (!ParseDatePoint(s, lhs, err)) {
		return false;
	}
	out.field = field;
	out.negated = negated;
	switch (op) {
	case CompareOp::Equal:
		out.start = lhs.m_ullStart;
		out.end = lhs.m_ullEnd;
		break;
	case CompareOp::Greater:
		out.start = lhs.m_ullEnd + 1;
		out.end = std::numeric_limits<int64_t>::max();
		break;
	case CompareOp::GreaterEqual:
		out.start = lhs.m_ullStart;
		out.end = std::numeric_limits<int64_t>::max();
		break;
	case CompareOp::Less:
		out.start = std::numeric_limits<int64_t>::min();
		out.end = lhs.m_ullStart - 1;
		break;
	case CompareOp::LessEqual:
		out.start = std::numeric_limits<int64_t>::min();
		out.end = lhs.m_ullEnd;
		break;
	case CompareOp::Range:
		break;
	}
	return true;
}

bool ParseSizeNumber(wstring_view raw, uint64_t& out, wstring& err)
{
	wstring s = ev::core::Trim(raw);
	if (s.empty()) {
		err = L"size value is empty";
		return false;
	}
	uint64_t value = 0;
	uint64_t frac = 0;
	uint64_t denom = 1;
	size_t i = 0;
	bool has_digit = false;
	bool overflow = false;
	for (; i < s.size(); ++i) {
		const wchar_t c = s[i];
		if (c == L',') {
			continue;
		}
		if (c < L'0' || c > L'9') {
			break;
		}
		has_digit = true;
		const uint64_t digit = static_cast<uint64_t>(c - L'0');
		if (value > (18446744073709551615ull - digit) / 10ull) {
			overflow = true;
		}
		value = value * 10ull + digit;
	}
	if (i < s.size() && s[i] == L'.') {
		++i;
		for (; i < s.size(); ++i) {
			const wchar_t c = s[i];
			if (c < L'0' || c > L'9') {
				break;
			}
			has_digit = true;
			if (denom <= 100000000ull) {
				frac = frac * 10ull + static_cast<uint64_t>(c - L'0');
				denom *= 10ull;
			}
		}
	}
	if (!has_digit) {
		err = L"invalid size value";
		return false;
	}
	if (overflow) {
		err = L"size is too large";
		return false;
	}
	wstring suffix = FoldCase(ev::core::Trim(s.substr(i)));
	uint64_t multiplier = 1;
	int shift = 0;
	if (suffix.empty() || suffix == L"b") {
		shift = 0;
	} else if (suffix == L"kb") {
		shift = 10;
	} else if (suffix == L"mb") {
		shift = 20;
	} else if (suffix == L"gb") {
		shift = 30;
	} else if (suffix == L"tb") {
		shift = 40;
	} else if (suffix == L"pb") {
		shift = 50;
	} else if (suffix == L"eb") {
		shift = 60;
	} else {
		err = L"unknown size suffix (use b/kb/mb/gb/tb/pb/eb)";
		return false;
	}
	if (shift > 0) {
		if (shift >= 64 || value > (18446744073709551615ull >> shift)) {
			err = L"size is too large";
			return false;
		}
		multiplier = 1ull << shift;
	}
	uint64_t bytes = value * multiplier;
	if (denom > 1) {
		const unsigned long long extra =
			static_cast<unsigned long long>((static_cast<long double>(frac) *
											 static_cast<long double>(multiplier)) /
											static_cast<long double>(denom));
		if (bytes > 18446744073709551615ull - extra) {
			err = L"size is too large";
			return false;
		}
		bytes += extra;
	}
	out = bytes;
	return true;
}

bool HasKbUnit(wstring_view comp)
{
	size_t i = 0;
	while (i < comp.size()
		&& ((comp[i] >= L'0'
		&& comp[i] <= L'9')
		|| comp[i] == L','
		|| comp[i] == L' '
		|| comp[i] == L'.'))
	{
		++i;
	}
	if (i >= comp.size()) {
		return false;
	}
	wchar_t c = comp[i];
	if (c >= L'A' && c <= L'Z') {
		c = static_cast<wchar_t>(c - L'A' + L'a');
	}
	return c == L'k' || c == L'm' || c == L'g' || c == L't' || c == L'p' || c == L'e';
}

bool ParseSizeConstraint(wstring_view raw, bool negated, SizeConstraint& out, wstring& err)
{
	wstring s = ev::core::Trim(raw);
	CompareOp op = CompareOp::Equal;
	bool has_op = false;

	// A trailing '+' is part of the size token in Everything and does not
	// change the comparison ("size:1kb+" matches exactly 1 KB).
	if (!s.empty() && s.back() == L'+') {
		op = CompareOp::Equal;
		s.pop_back();
		s = ev::core::Trim(s);
		has_op = true;
	} else if (s.size() >= 2 && s[0] == L'=' && s[1] == L'=') {
		op = CompareOp::Equal;
		s.erase(0, 2);
		has_op = true;
	} else if (s.size() >= 2 && s[0] == L'>' && s[1] == L'=') {
		op = CompareOp::GreaterEqual;
		s.erase(0, 2);
		has_op = true;
	} else if (s.size() >= 2 && s[0] == L'<' && s[1] == L'=') {
		op = CompareOp::LessEqual;
		s.erase(0, 2);
		has_op = true;
	} else if (!s.empty() && s[0] == L'>') {
		op = CompareOp::Greater;
		s.erase(0, 1);
		has_op = true;
	} else if (!s.empty() && s[0] == L'<') {
		op = CompareOp::Less;
		s.erase(0, 1);
		has_op = true;
	}
	s = ev::core::Trim(s);

	if (!has_op) {
		const wstring lower = FoldCase(s);
		SizeClass size_class = SizeClass::None;
		if (lower == L"empty") {
			size_class = SizeClass::Empty;
		} else if (lower == L"tiny") {
			size_class = SizeClass::Tiny;
		} else if (lower == L"small") {
			size_class = SizeClass::Small;
		} else if (lower == L"medium") {
			size_class = SizeClass::Medium;
		} else if (lower == L"large") {
			size_class = SizeClass::Large;
		} else if (lower == L"huge") {
			size_class = SizeClass::Huge;
		} else if (lower == L"gigantic") {
			size_class = SizeClass::Gigantic;
		} else if (lower == L"unknown") {
			size_class = SizeClass::Unknown;
		}
		if (size_class != SizeClass::None) {
			out.op = CompareOp::Equal;
			out.size_class = size_class;
			out.negated = negated;
			return true;
		}
	}

	if (!has_op) {
		size_t sep = s.find(L"..");
		size_t sep_len = 2;
		bool double_dot = true;
		if (sep == wstring::npos) {
			sep = s.find(L'-');
			sep_len = 1;
			double_dot = false;
		}
		if (sep != wstring::npos) {
			const wstring left = ev::core::Trim(s.substr(0, sep));
			const wstring right = ev::core::Trim(s.substr(sep + sep_len));
			if (double_dot && (left.empty() || right.empty())) {
				err = L"size range is incomplete";
				return false;
			}
			if (left.empty() && right.empty()) {
				err = L"size range is empty";
				return false;
			}
			if (!left.empty() && !ParseSizeNumber(left, out.first, err)) {
				return false;
			}
			if (left.empty()) {
				out.first = 0;
			}
			if (!right.empty() && !ParseSizeNumber(right, out.second, err)) {
				return false;
			}
			if (right.empty()) {
				out.second = std::numeric_limits<uint64_t>::max();
			}
			const bool left_kb = !left.empty() && HasKbUnit(left);
			const bool right_kb = !right.empty() && HasKbUnit(right);
			if (left_kb || right_kb) {
				out.kb_units = true;
				if (left_kb) {
					out.first >>= 10;
				}
				if (right_kb) {
					out.second >>= 10;
				}
			}
			if (out.first > out.second) {
				err = L"size range is reversed";
				return false;
			}
			out.op = CompareOp::Range;
			out.negated = negated;
			return true;
		}
	}
	if (!ParseSizeNumber(s, out.first, err)) {
		return false;
	}
	if (HasKbUnit(s)) {
		out.kb_units = true;
		out.first >>= 10;
	}
	out.op = op;
	out.second = out.first;
	out.negated = negated;
	return true;
}

bool ParseAttribConstraint(wstring_view raw, bool negated, AttribConstraint& out, wstring& err)
{
	(void)err;

	const wstring s = ev::core::Trim(raw);
	uint32_t mask = 0;
	for (wchar_t c : s) {
		if (c >= L'A' && c <= L'Z') {
			c = static_cast<wchar_t>(c - L'A' + L'a');
		}
		switch (c) {
		case L'a':
			mask |= 0x20u;
			break;
		case L'c':
			mask |= 0x800u;
			break;
		case L'd':
			mask |= 0x10u;
			break;
		case L'e':
			mask |= 0x4000u;
			break;
		case L'h':
			mask |= 0x2u;
			break;
		case L'i':
			mask |= 0x2000u;
			break;
		case L'l':
			mask |= 0x400u;
			break;
		case L'n':
			mask |= 0x80u;
			break;
		case L'o':
			mask |= 0x1000u;
			break;
		case L'p':
			mask |= 0x200u;
			break;
		case L'r':
			mask |= 0x1u;
			break;
		case L's':
			mask |= 0x4u;
			break;
		case L't':
			mask |= 0x100u;
			break;
		case L'v':
			mask |= 0x40u;
			break;
		default:
			break;
		}
	}

	out.mask = mask;
	out.value = mask;
	out.negated = negated;
	out.impossible = false;
	return true;
}

bool ParseExtConstraint(wstring_view raw, bool negated, ExtConstraint& out, wstring& err)
{
	(void)err;
	wstring s = ev::core::Trim(raw);
	if (s.empty()) {
		// ext: with no value means files that have no extension.
		out.no_extension = true;
		out.negated = negated;
		return true;
	}

	for (auto& part : Split(s, L';')) {
		wstring v = ev::core::Trim(part);
		if (v.empty()) {
			continue;
		}
		out.extensions.push_back(FoldCase(v));
	}
	if (out.extensions.empty()) {
		out.no_extension = true;
		out.negated = negated;
		return true;
	}
	out.negated = negated;
	return true;
}

bool ParseDupeConstraint(wstring_view raw, bool negated, DupeConstraint& out, wstring& err)
{
	wstring s = FoldCase(ev::core::Trim(raw));

	if (s.empty() || s == L"name" || s == L"dupename" || s == L"namedupe") {
		out.field = DupeField::Name;
	} else if (s == L"namepart" || s == L"namepartdupe" || s == L"dupenamepart") {
		out.field = DupeField::NamePart;
	} else if (s == L"size" || s == L"sizedupe" || s == L"dupesize") {
		out.field = DupeField::Size;
	} else if (s == L"path" || s == L"pathdupe" || s == L"dupepath") {
		out.field = DupeField::Path;
	} else if (s == L"dm"
		|| s == L"date_modified"
		|| s == L"date-modified"
		|| s == L"dmdupe"
		|| s == L"dupedm"
		|| s == L"datemodifieddupe")
	{

		out.field = DupeField::DateModified;
	} else if (s == L"dc"
		|| s == L"date_created"
		|| s == L"dcdupe"
		|| s == L"dupedc"
		|| s == L"datecreateddupe")
	{
		out.field = DupeField::DateCreated;
	} else if (s == L"da"
		|| s == L"date_accessed"
		|| s == L"dadupe"
		|| s == L"dupeda"
		|| s == L"dateaccesseddupe")
	{
		out.field = DupeField::DateAccessed;
	} else if (s == L"attrib"
		|| s == L"attributes"
		|| s == L"attribdupe"
		|| s == L"dupeattrib"
		|| s == L"attributesdupe")
	{
		out.field = DupeField::Attributes;
	} else {
		err = L"dupe: unknown field (name/namepart/size/path/dm/dc/da/attrib)";
		return false;
	}
	out.negated = negated;
	return true;
}

enum class TokKind { Word, Pipe, LParen, RParen, Bang, LAngle, RAngle };

struct Token {
	TokKind m_Kind = TokKind::Word;
	wstring m_wstrRaw;
	bool m_bLeadingQuote = false;
	bool m_bHadQuote = false;
	int m_nCaseOverride = -1;
	int m_nPathOverride = -1;
	int m_nWholewordOverride = -1;
	int m_nWfnOverride = -1;
	int m_nWildcardsOverride = -1;
	bool m_bRegexTerm = false;
};

wstring ExpandCharEntities(wstring_view s)
{
	static const struct {
		const wchar_t* name;
		wchar_t ch;
	} kEntities[] = {
		{L"quot:", L'"'}, {L"apos:", L'\''}, {L"amp:", L'&'}, {L"lt:", L'<'}, {L"gt:", L'>'}};
	wstring out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		bool matched = false;
		for (const auto& e : kEntities) {
			const size_t n = wcslen(e.name);
			if (i + n <= s.size() && _wcsnicmp(s.data() + i, e.name, n) == 0) {
				out.push_back(e.ch);
				i += n - 1;
				matched = true;
				break;
			}
		}
		if (matched) {
			continue;
		}
		if (s[i] == L'#' && i + 1 < s.size()) {
			size_t j = i + 1;
			bool hex = false;
			if (j < s.size() && (s[j] == L'x' || s[j] == L'X')) {
				hex = true;
				++j;
			}
			const size_t first = j;
			unsigned long val = 0;
			unsigned long d = 0;
			auto digit = [](wchar_t c, bool is_hex, unsigned long* v) -> bool {
				if (c >= L'0' && c <= L'9') {
					*v = static_cast<unsigned long>(c - L'0');
					return true;
				}
				if (is_hex && c >= L'a' && c <= L'f') {
					*v = static_cast<unsigned long>(c - L'a' + 10);
					return true;
				}
				if (is_hex && c >= L'A' && c <= L'F') {
					*v = static_cast<unsigned long>(c - L'A' + 10);
					return true;
				}
				return false;
			};
			while (j < s.size() && digit(s[j], hex, &d)) {
				val = val * (hex ? 16ul : 10ul) + d;
				++j;
			}
			if (j > first && j < s.size() && s[j] == L':') {
				out.push_back(static_cast<wchar_t>(val));
				i = j;
				continue;
			}
		}
		out.push_back(s[i]);
	}
	return out;
}

bool Lex(wstring_view s, vector<Token>& out, wstring& err)
{
	size_t i = 0;
	while (i < s.size()) {
		const wchar_t c = s[i];
		if ((c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f')) {
			++i;
			continue;
		}
		if (c == L'|') {
			Token t;
			t.m_Kind = TokKind::Pipe;
			out.push_back(t);
			++i;
			continue;
		}
		if (c == L'!') {
			// Only an attached '!' is the NOT operator.  Everything treats
			// "! notepad" as the literal term "!" AND "notepad", which matches
			// nothing, while "!notepad" negates the term.
			if (i + 1 < s.size()
				&& s[i + 1] != L' '
				&& s[i + 1] != L'\t'
				&& s[i + 1] != L'\r'
				&& s[i + 1] != L'\n'
				&& s[i + 1] != L'\v'
				&& s[i + 1] != L'\f')
			{
				Token t;
				t.m_Kind = TokKind::Bang;
				out.push_back(t);
			} else {
				Token t;
				t.m_Kind = TokKind::Word;
				t.m_wstrRaw = L"!";
				out.push_back(t);
			}
			++i;
			continue;
		}

		if (c == L'<') {
			Token t;
			t.m_Kind = TokKind::LAngle;
			out.push_back(t);
			++i;
			continue;
		}
		if (c == L'>') {
			Token t;
			t.m_Kind = TokKind::RAngle;
			out.push_back(t);
			++i;
			continue;
		}

		if (i + 6 <= s.size() && _wcsnicmp(s.data() + i, L"regex:", 6) == 0) {
			const size_t payload = i + 6;
			size_t endPos = payload;
			wstring value;
			if (payload < s.size() && s[payload] == L'"') {
				size_t k = payload + 1;
				while (k < s.size()) {
					if (s[k] == L'\\' && k + 1 < s.size()) {

						value.push_back(s[k]);
						value.push_back(s[k + 1]);
						k += 2;
						continue;
					}
					if (s[k] == L'"') {
						++k;
						break;
					}
					value.push_back(s[k]);
					++k;
				}
				endPos = k;
			} else {

				size_t k = payload;
				while (k < s.size()
					&& s[k] != L' '
					&& s[k] != L'\t'
					&& s[k] != L'\r'
					&& s[k] != L'\n'
					&& s[k] != L'|')
				{
					++k;
				}
				value = s.substr(payload, k - payload);
				endPos = k;
			}
			Token t;
			t.m_Kind = TokKind::Word;
			t.m_wstrRaw = L"regex:" + ExpandCharEntities(value);
			out.push_back(std::move(t));
			i = endPos;
			continue;
		}

		Token t;
		t.m_Kind = TokKind::Word;
		t.m_bLeadingQuote = (c == L'"');
		bool in_quote = false;
		while (i < s.size()) {
			const wchar_t ch = s[i];
			if (in_quote) {
				if (ch == L'\\' && i + 1 < s.size() && (s[i + 1] == L'"' || s[i + 1] == L'\\')) {
					t.m_wstrRaw.push_back(s[i + 1]);
					i += 2;
					continue;
				}
				if (ch == L'"') {
					in_quote = false;
					++i;
					continue;
				}
				t.m_wstrRaw.push_back(ch);
				++i;
				continue;
			}
			if (ch == L'"') {
				in_quote = true;
				t.m_bHadQuote = true;
				++i;
				continue;
			}
			if (ch == L'<' || ch == L'>') {
				if (t.m_wstrRaw.find(L':') != wstring::npos) {
					t.m_wstrRaw.push_back(ch);
					++i;
					continue;
				}
				break;
			}
			if ((ch == L' '
				|| ch == L'\t'
				|| ch == L'\r'
				|| ch == L'\n'
				|| ch == L'\v'
				|| ch == L'\f')
				|| ch == L'|')
			{
				break;
			}
			t.m_wstrRaw.push_back(ch);
			++i;
		}
		if (in_quote) {
			err = L"unterminated quote";
			return false;
		}

		t.m_wstrRaw = ExpandCharEntities(t.m_wstrRaw);
		out.push_back(std::move(t));
	}
	return true;
}

enum class ModKind { None, Bool, Constraint, EndWith, StartWith };

struct Modifier {
	ModKind m_Kind = ModKind::None;
	wstring m_wstrName;
	wstring m_wstrValue;
};

Modifier Classify(const Token& t)
{
	Modifier m;
	if (t.m_bLeadingQuote) {
		return m;
	}
	const size_t colon = t.m_wstrRaw.find(L':');
	if (colon == wstring::npos || colon == 0) {
		return m;
	}
	m.m_wstrName = FoldCase(t.m_wstrRaw.substr(0, colon));
	if (m.m_wstrName == L"ww") {
		m.m_wstrName = L"wholeword";
	}
	m.m_wstrValue = t.m_wstrRaw.substr(colon + 1);

	if (m.m_wstrName == L"ww" || m.m_wstrName == L"wholewords") {
		m.m_wstrName = L"wholeword";
	} else if (m.m_wstrName == L"noww" || m.m_wstrName == L"nowholewords") {
		m.m_wstrName = L"nowholeword";
	} else if (m.m_wstrName == L"wholefilename" || m.m_wstrName == L"exact") {
		m.m_wstrName = L"wfn";
	} else if (m.m_wstrName == L"nowholefilename"
		|| m.m_wstrName == L"noexact"
		|| m.m_wstrName == L"nowfn")
	{
		m.m_wstrName = L"nowfn";
	} else if (m.m_wstrName == L"files" || m.m_wstrName == L"nofileonly") {
		m.m_wstrName = L"file";
	} else if (m.m_wstrName == L"folders" || m.m_wstrName == L"nofolderonly") {
		m.m_wstrName = L"folder";
	} else if (m.m_wstrName == L"nofiles") {
		m.m_wstrName = L"nofile";
	} else if (m.m_wstrName == L"nofolders") {
		m.m_wstrName = L"nofolder";
	}
	static const wchar_t* kBool[] = {L"case",
									 L"nocase",
									 L"wholeword",
									 L"nowholeword",
									 L"path",
									 L"nopath",
									 L"file",
									 L"folder",
									 L"regex",
									 L"diacritics",
									 L"nodiacritics",
									 L"wildcards",
									 L"nowildcards",
									 L"wfn",
									 L"not",
									 L"nowfn",
									 L"nofile",
									 L"nofolder",
									 L"noregex",
									 L"ascii",
									 L"noascii",
									 L"utf8",
									 L"filtercase",
									 L"nofiltercase",
									 L"filterdiacritics",
									 L"nofilterdiacritics",
									 L"filterpath",
									 L"nofilterpath",
									 L"filterregex",
									 L"nofilterregex",
									 L"filterwholeword",
									 L"nofilterwholeword"};
	static const wchar_t* kConstraint[] = {L"ext",
										   L"size",
										   L"dm",
										   L"dc",
										   L"da",
										   L"attrib",
										   L"attributes",
										   L"attribute",
										   L"empty",
										   L"dupe",

										   L"datemodified",
										   L"datecreated",
										   L"dateaccessed",
										   L"recentchange",
										   L"len",
										   L"pathlen",
										   L"depth",
										   L"parents",
										   L"runcount",
										   L"rc",

										   L"daterun",
										   L"dr",
										   L"frn",
										   L"fsi",
										   L"type",
										   L"root",
										   L"parent",
										   L"infolder",
										   L"nosubfolders",
										   L"child",
										   L"childcount",
										   L"childfilecount",
										   L"childfoldercount",
										   L"shell",
										   L"filelist",
										   L"filelistfilename",
										   L"count",

										   L"album",
										   L"artist",
										   L"comment",
										   L"genre",
										   L"title",
										   L"year",
										   L"track",
										   L"orientation",
										   L"dimensions",
										   L"dimension",
										   L"bitdepth",
										   L"high",
										   L"height",
										   L"wide",
										   L"width",

										   L"content",
										   L"contenta",
										   L"contentw",
										   L"ansicontent",
										   L"unicodecontent",
										   L"wcharcontent",
										   L"utf8content",
										   L"utf16content",
										   L"utf16lecontent",
										   L"utf16becontent"};
	static const wchar_t* kDupeAliases[] = {L"attributesdupe", L"attributedupe",
											L"dateaccesseddupe", L"datemodifieddupe",
											L"datecreateddupe"};
	for (const wchar_t* name : kBool) {
		if (m.m_wstrName == name) {
			m.m_Kind = ModKind::Bool;
			return m;
		}
	}
	for (const wchar_t* name : kConstraint) {
		if (m.m_wstrName == name) {
			m.m_Kind = ModKind::Constraint;
			return m;
		}
	}

	static const wchar_t* kDupeNames[] = {
		L"sizedupe", L"dupesize", L"dmdupe",	   L"dupedm",	   L"dcdupe",	L"dupedc",
		L"dadupe",	 L"dupeda",	  L"attribdupe",   L"dupeattrib",  L"namedupe", L"dupename",
		L"pathdupe", L"dupepath", L"namepartdupe", L"dupenamepart"};
	for (const wchar_t* name : kDupeNames) {
		if (m.m_wstrName == name) {
			m.m_Kind = ModKind::Constraint;
			return m;
		}
	}
	for (const wchar_t* name : kDupeAliases) {
		if (m.m_wstrName == name) {
			m.m_Kind = ModKind::Constraint;
			return m;
		}
	}
	if (m.m_wstrName == L"endwith") {
		m.m_Kind = ModKind::EndWith;
		return m;
	}
	if (m.m_wstrName == L"startwith") {
		m.m_Kind = ModKind::StartWith;
		return m;
	}
	m.m_Kind = ModKind::None;
	return m;
}

struct AstParser {
	const vector<Token>& m_refTokens;
	Query& m_refQuery;
	size_t m_nPos = 0;

	AstParser(const vector<Token>& t, Query& q) : m_refTokens(t), m_refQuery(q) {}

	std::shared_ptr<const AstNode> Parse(bool bInGroup = false)
	{
		if (m_refTokens.empty()) {
			return AstNode::MakeTrue();
		}

		if (bInGroup
			&& (m_nPos >= m_refTokens.size()
			|| m_refTokens[m_nPos].m_Kind == TokKind::RAngle))
		{
			return AstNode::MakeTrue();
		}
		auto node = ParseUnary();
		while (m_refQuery.ok
			&& m_nPos < m_refTokens.size()
			&& m_refTokens[m_nPos].m_Kind != TokKind::RAngle)
		{
			if (m_refTokens[m_nPos].m_Kind == TokKind::Pipe) {
				++m_nPos;
				auto right = ParseUnary();
				if (!right) {
					if (m_refQuery.ok) {
						m_refQuery.ok = false;
						m_refQuery.error = L"expected a term after '|'";
					}
					return AstNode::MakeTrue();
				}
				if (node) {
					auto mo = std::make_shared<AstNode>();
					mo->kind = AstNode::Kind::Or;
					mo->children = {node, right};
					node = mo;
				} else {
					node = right;
				}
			} else {
				auto right = ParseUnary();
				if (!right) {
					if (m_refQuery.ok) {
						m_refQuery.ok = false;
						m_refQuery.error = L"unexpected token";
					}
					return AstNode::MakeTrue();
				}
				if (node) {
					auto ma = std::make_shared<AstNode>();
					ma->kind = AstNode::Kind::And;
					ma->children = {node, right};
					node = ma;
				} else {
					node = right;
				}
			}
		}
		return node ? node : AstNode::MakeTrue();
	}

	std::shared_ptr<const AstNode> ParseUnary()
	{
		if (m_nPos < m_refTokens.size() && m_refTokens[m_nPos].m_Kind == TokKind::Bang) {
			++m_nPos;
			auto child = ParseUnary();
			if (!child) {
				if (m_refQuery.ok) {
					m_refQuery.ok = false;
					m_refQuery.error = L"expected a term after '!'";
				}
				return AstNode::MakeTrue();
			}
			{
				auto mn = std::make_shared<AstNode>();
				mn->kind = AstNode::Kind::Not;
				mn->children.push_back(std::move(child));
				return mn;
			}
		}

		if (m_nPos < m_refTokens.size() && m_refTokens[m_nPos].m_Kind == TokKind::LAngle) {
			++m_nPos;
			auto inner = Parse(true);
			if (m_nPos < m_refTokens.size() && m_refTokens[m_nPos].m_Kind == TokKind::RAngle) {
				++m_nPos;
			}
			return inner ? inner : AstNode::MakeTrue();
		}
		if (m_nPos < m_refTokens.size() && m_refTokens[m_nPos].m_Kind == TokKind::RAngle) {
			++m_nPos;
			Token sym;
			sym.m_Kind = TokKind::Word;
			sym.m_wstrRaw = L">";
			return AstNode::MakeTerm(MakeTerm(sym));
		}

		if (m_nPos >= m_refTokens.size() || m_refTokens[m_nPos].m_Kind != TokKind::Word) {
			if (m_refQuery.ok) {
				m_refQuery.ok = false;
				m_refQuery.error = L"unexpected token";
			}
			return nullptr;
		}
		const Token& token = m_refTokens[m_nPos];
		++m_nPos;
		return AstNode::MakeTerm(MakeTerm(token));
	}

	Term MakeTerm(const Token& t)
	{
		Term term;
		term.text = t.m_wstrRaw;
		term.case_sensitive =
			t.m_nCaseOverride >= 0 ? (t.m_nCaseOverride != 0) : m_refQuery.case_sensitive;
		term.match_path = t.m_nPathOverride >= 0 ? (t.m_nPathOverride != 0) : m_refQuery.match_path;
		term.whole_word =
			t.m_nWholewordOverride >= 0 ? (t.m_nWholewordOverride != 0) : m_refQuery.whole_word;
		term.whole_filename = t.m_nWfnOverride > 0;

		const bool want_regex = t.m_bRegexTerm || m_refQuery.regex_mode;
		if (want_regex) {

			term.kind = TermKind::Regex;
			wstring regex_error;
			term.regex = RegexEngine::Compile(term.text, term.case_sensitive, &regex_error);
			if (!term.regex) {
				return term;
			}
		} else if ((t.m_nWildcardsOverride >= 0 ? (t.m_nWildcardsOverride != 0)
												: m_refQuery.wildcards)
			&& (term.text.find(L'*') != wstring::npos
			|| term.text.find(L'?') != wstring::npos))
		{
			term.kind = TermKind::Wildcard;
		} else if (t.m_bHadQuote && t.m_bLeadingQuote) {
			term.kind = TermKind::Phrase;
		} else {
			term.kind = TermKind::Literal;
		}

		bool auto_path = false;
		if (m_refQuery.match_path_when_search_contains_path_separator) {
			if (term.kind == TermKind::Regex) {

				if (term.text.find(L"\\\\") != wstring::npos) {
					auto_path = true;
				}
			} else if (term.text.find(L'\\') != wstring::npos) {
				auto_path = true;
			}
		}
		if (auto_path) {
			term.match_path = true;
		} else if (term.kind == TermKind::Literal
			&& term.text.size() == 2
			&& term.text[1] == L':'
			&& ((term.text[0] >= L'A'
			&& term.text[0] <= L'Z')
			|| (term.text[0] >= L'a'
			&& term.text[0] <= L'z')))
		{

			term.match_path = true;
		}
		m_refQuery.terms.push_back(term);
		return term;
	}
};

bool ParseNumericConstraint(wstring_view raw, bool negated, NumericConstraint& out, wstring& err)
{

	if (FoldCase(ev::core::Trim(raw)) == L"unknown") {
		out.op = CompareOp::Equal;
		out.first = 0;
		out.second = 0;
		out.negated = negated;
		return true;
	}
	wstring s = ev::core::Trim(raw);
	out.negated = negated;
	auto parse_u64 = [](const wstring& text, uint64_t& value) -> bool {
		if (text.empty()) {
			return false;
		}
		wchar_t* end = nullptr;
		const unsigned long long parsed = std::wcstoull(text.c_str(), &end, 10);
		if (!end || *end != L'\0') {
			return false;
		}
		value = static_cast<uint64_t>(parsed);
		return true;
	};
	CompareOp op = CompareOp::Equal;
	if (s.size() >= 2 && s[0] == L'>' && s[1] == L'=') {
		op = CompareOp::GreaterEqual;
		s.erase(0, 2);
	} else if (s.size() >= 2 && s[0] == L'<' && s[1] == L'=') {
		op = CompareOp::LessEqual;
		s.erase(0, 2);
	} else if (!s.empty() && s[0] == L'>') {
		op = CompareOp::Greater;
		s.erase(0, 1);
	} else if (!s.empty() && s[0] == L'<') {
		op = CompareOp::Less;
		s.erase(0, 1);
	} else if (!s.empty() && s[0] == L'=') {
		op = CompareOp::Equal;
		s.erase(0, 1);
	}
	const size_t dots = s.find(L"..");
	if (dots != wstring::npos) {
		uint64_t lo = 0;
		uint64_t hi = 0;
		if (!parse_u64(ev::core::Trim(s.substr(0, dots)), lo)
			|| !parse_u64(ev::core::Trim(s.substr(dots + 2)), hi))
		{
			err = L"invalid numeric range";
			return false;
		}
		if (lo > hi) {
			std::swap(lo, hi);
		}
		out.op = CompareOp::Range;
		out.first = lo;
		out.second = hi;
	} else {
		uint64_t value = 0;
		if (!parse_u64(ev::core::Trim(s), value)) {
			err = L"invalid numeric value";
			return false;
		}
		out.op = op;
		out.first = value;
		out.second = value;
	}
	return true;
}

bool ApplyModifier(Token& token, const Modifier& m, bool negated, Query& q, wstring& err)
{
	// A modifier written with a space ("path: windows") has no value; the
	// original drops the empty modifier and searches the following word as a
	// normal term instead of applying it to the whole query.
	if (m.m_Kind == ModKind::Bool
		&& m.m_wstrValue.empty()
		&& m.m_wstrName != L"not"
		&& m.m_wstrName != L"file"
		&& m.m_wstrName != L"folder")
	{
		return true;
	}
	bool bool_value = true;
	bool bv_ok = false;
	{
		wstring bv_s = FoldCase(ev::core::Trim(m.m_wstrValue));
		if (bv_s.empty() || bv_s == L"1" || bv_s == L"true" || bv_s == L"yes" || bv_s == L"on") {
			bool_value = true;
			bv_ok = true;
		} else if (bv_s == L"0" || bv_s == L"false" || bv_s == L"no" || bv_s == L"off") {
			bool_value = false;
			bv_ok = true;
		}
	}
	const bool is_bool_value = bv_ok;

	auto apply_bool_global = [&](bool& slot, bool invert_name) -> bool {
		if (!is_bool_value) {
			return false;
		}
		bool desired = negated ? !bool_value : bool_value;
		if (invert_name) {
			desired = !desired;
		}
		slot = desired;
		return true;
	};

	if (m.m_Kind == ModKind::Bool) {
		if (m.m_wstrName == L"diacritics" || m.m_wstrName == L"nodiacritics") {
			bool value = true;
			bool bv_ok = false;
			{
				wstring bv_s = FoldCase(ev::core::Trim(m.m_wstrValue));
				if (bv_s.empty()
					|| bv_s == L"1"
					|| bv_s == L"true"
					|| bv_s == L"yes"
					|| bv_s == L"on")
				{
					value = true;
					bv_ok = true;
				} else if (bv_s == L"0" || bv_s == L"false" || bv_s == L"no" || bv_s == L"off") {
					value = false;
					bv_ok = true;
				}
			}
			if (!bv_ok) {
				token.m_wstrRaw = m.m_wstrValue;
				bool desired = (m.m_wstrName == L"diacritics");
				if (negated) {
					desired = !desired;
				}
				q.match_diacritics = desired;
				return false;
			}
			bool desired = (m.m_wstrName == L"diacritics") ? value : !value;
			if (negated) {
				desired = !desired;
			}
			q.match_diacritics = desired;
			return true;
		}
		const bool term_form = !is_bool_value;
		if (term_form) {

			token.m_wstrRaw = m.m_wstrValue;
			if (m.m_wstrName == L"case" || m.m_wstrName == L"nocase") {
				bool desired = (m.m_wstrName == L"case");
				if (negated) {
					desired = !desired;
				}

				token.m_nCaseOverride = desired ? 1 : 0;
				return false;
			}
			if (m.m_wstrName == L"path" || m.m_wstrName == L"nopath") {
				bool desired = (m.m_wstrName == L"path");
				if (negated) {
					desired = !desired;
				}
				token.m_nPathOverride = desired ? 1 : 0;
				return false;
			}
			if (m.m_wstrName == L"wholeword" || m.m_wstrName == L"nowholeword") {
				bool desired = (m.m_wstrName == L"wholeword");
				if (negated) {
					desired = !desired;
				}
				token.m_nWholewordOverride = desired ? 1 : 0;
				return false;
			}
			if (m.m_wstrName == L"wfn") {
				token.m_nWfnOverride = negated ? 0 : 1;
				return false;
			}
			if (m.m_wstrName == L"nowfn") {
				token.m_nWfnOverride = 0;
				return false;
			}
			if (m.m_wstrName == L"noregex") {
				token.m_bRegexTerm = false;
				return false;
			}

			if (m.m_wstrName == L"ascii"
				|| m.m_wstrName == L"noascii"
				|| m.m_wstrName == L"utf8"
				|| m.m_wstrName == L"filtercase"
				|| m.m_wstrName == L"nofiltercase"
				|| m.m_wstrName == L"filterdiacritics"
				|| m.m_wstrName == L"nofilterdiacritics"
				|| m.m_wstrName == L"filterpath"
				|| m.m_wstrName == L"nofilterpath"
				|| m.m_wstrName == L"filterregex"
				|| m.m_wstrName == L"nofilterregex"
				|| m.m_wstrName == L"filterwholeword"
				|| m.m_wstrName == L"nofilterwholeword")
			{
				return false;
			}
			if (m.m_wstrName == L"nofile") {
				q.files_only = false;
				return false;
			}
			if (m.m_wstrName == L"nofolder") {
				q.folders_only = false;
				return false;
			}
			if (m.m_wstrName == L"wildcards" || m.m_wstrName == L"nowildcards") {
				token.m_wstrRaw = m.m_wstrValue;
				bool desired = (m.m_wstrName == L"wildcards");
				if (negated) {
					desired = !desired;
				}
				token.m_nWildcardsOverride = desired ? 1 : 0;
				return false;
			}
			if (m.m_wstrName == L"regex") {
				token.m_bRegexTerm = !negated;
				return false;
			}
			if (m.m_wstrName == L"file") {
				q.files_only = !negated;
				return false;
			}
			if (m.m_wstrName == L"folder") {
				q.folders_only = !negated;
				return false;
			}
		}

		if (m.m_wstrName == L"ascii" || m.m_wstrName == L"noascii" || m.m_wstrName == L"utf8") {
			bool desired = (m.m_wstrName == L"ascii");
			if (is_bool_value) {
				desired = bool_value;
			}
			if (negated) {
				desired = !desired;
			}
			q.ascii_compare = desired;
			return true;
		}

		if (m.m_wstrName.rfind(L"filter", 0) == 0 || m.m_wstrName.rfind(L"nofilter", 0) == 0) {
			bool desired = (m.m_wstrName.rfind(L"nofilter", 0) != 0);
			if (is_bool_value) {
				desired = bool_value;
			}
			if (negated) {
				desired = !desired;
			}
			const wstring& fname = m.m_wstrName;
			if (fname.find(L"filtercase") != wstring::npos) {
				q.filter_case = desired;
			} else if (fname.find(L"filterdiacritics") != wstring::npos) {
				q.filter_diacritics = desired;
			} else if (fname.find(L"filterpath") != wstring::npos) {
				q.filter_path = desired;
			} else if (fname.find(L"filterregex") != wstring::npos) {
				q.filter_regex = desired;
			} else if (fname.find(L"filterwholeword") != wstring::npos) {
				q.filter_wholeword = desired;
			}
			return true;
		}
		if (m.m_wstrName == L"wildcards" || m.m_wstrName == L"nowildcards") {

			const wstring value = FoldCase(ev::core::Trim(m.m_wstrValue));
			if (value.empty() || value == L"0" || value == L"1") {
				return true;
			}
			const bool invert = (m.m_wstrName == L"nowildcards");
			if (!apply_bool_global(q.wildcards, invert)) {
				err = L"wildcards: expects a boolean";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"case") {
			if (!apply_bool_global(q.case_sensitive, false)) {
				err = L"case: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"nocase") {
			if (!apply_bool_global(q.case_sensitive, true)) {
				err = L"nocase: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"wholeword") {
			if (!apply_bool_global(q.whole_word, false)) {
				err = L"wholeword: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"nowholeword") {
			if (!apply_bool_global(q.whole_word, true)) {
				err = L"nowholeword: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"path") {
			if (!apply_bool_global(q.match_path, false)) {
				err = L"path: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"nopath") {
			if (!apply_bool_global(q.match_path, true)) {
				err = L"nopath: expects a boolean or a term";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"regex") {
			if (!apply_bool_global(q.regex_mode, false)) {
				err = L"regex: expects a boolean or a pattern";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"noregex") {
			if (!apply_bool_global(q.regex_mode, true)) {
				err = L"noregex: expects a boolean";
				return true;
			}
			return true;
		}
		if (m.m_wstrName == L"nofile") {
			q.files_only = false;
			return true;
		}
		if (m.m_wstrName == L"nofolder") {
			q.folders_only = false;
			return true;
		}
		if (m.m_wstrName == L"file") {
			if (negated) {
				q.folders_only = true;
			} else {
				q.files_only = true;
			}
			return true;
		}
		if (m.m_wstrName == L"folder") {
			if (negated) {
				q.files_only = true;
			} else {
				q.folders_only = true;
			}
			return true;
		}
		return true;
	}

	if (m.m_wstrName == L"count") {
		const wstring v = ev::core::Trim(m.m_wstrValue);
		size_t n = 0;
		bool ok = !v.empty();
		for (wchar_t ch : v) {
			if (ch < L'0' || ch > L'9' || n > 100000000) {
				ok = false;
				break;
			}
			n = n * 10 + static_cast<size_t>(ch - L'0');
		}
		q.max_results = ok ? n : 0;
		q.has_max_results = ok;
		return true;
	}

	if (m.m_wstrName == L"type") {
		TypeConstraint c;
		c.text = ev::core::Trim(m.m_wstrValue);
		c.negated = negated;
		q.type_constraints.push_back(std::move(c));
		return true;
	}

	if (m.m_wstrName == L"parent"
		|| m.m_wstrName == L"infolder"
		|| m.m_wstrName == L"nosubfolders"
		|| m.m_wstrName == L"root"
		|| m.m_wstrName == L"shell")
	{
		StructConstraint c;
		c.negated = negated;
		if (m.m_wstrName == L"parent") {
			c.field = StructField::Parent;
			c.text = ev::core::Trim(m.m_wstrValue);
		} else if (m.m_wstrName == L"infolder") {
			c.field = StructField::InFolder;
			c.text = ev::core::Trim(m.m_wstrValue);
		} else if (m.m_wstrName == L"nosubfolders") {
			c.field = StructField::NosubFolders;
			c.text = ev::core::Trim(m.m_wstrValue);
		} else if (m.m_wstrName == L"root") {
			c.field = StructField::Root;
		} else if (m.m_wstrName == L"shell") {
			c.field = StructField::Shell;
			c.impossible = true;
		}
		if (!c.impossible && c.field != StructField::Root && c.text.empty()) {
			c.impossible = true;
		}
		q.struct_constraints.push_back(std::move(c));
		return true;
	}

	if (m.m_wstrName == L"filelist") {
		Query::FileListConstraint c;
		c.negated = negated;
		const wstring raw = ev::core::Trim(m.m_wstrValue);
		if (raw.empty()) {
			c.impossible = true;
		} else {
			size_t nStart = 0;
			while (nStart <= raw.size()) {
				const size_t nPipe = raw.find(L'|', nStart);
				wstring wstrName =
					raw.substr(nStart, nPipe == wstring::npos ? wstring::npos : nPipe - nStart);
				if (!wstrName.empty()) {
					c.names.push_back(std::move(wstrName));
				}
				if (nPipe == wstring::npos) {
					break;
				}
				nStart = nPipe + 1;
			}
			if (c.names.empty()) {
				c.impossible = true;
			}
		}
		q.file_list_constraints.push_back(std::move(c));
		return true;
	}

	if (m.m_wstrName == L"filelistfilename") {
		Query::FileListFilenameConstraint c;
		c.text = ev::core::Trim(m.m_wstrValue);
		c.negated = negated;
		c.match_all = c.text.empty();
		q.file_list_filename_constraints.push_back(std::move(c));
		return true;
	}

	if (m.m_wstrName == L"child"
		|| m.m_wstrName == L"childcount"
		|| m.m_wstrName == L"childfilecount"
		|| m.m_wstrName == L"childfoldercount")
	{
		ChildConstraint c;
		c.negated = negated;
		if (m.m_wstrName == L"child") {
			c.field = ChildField::Name;
			c.pattern = ev::core::Trim(m.m_wstrValue);
			c.impossible = c.pattern.empty();
		} else {
			c.field = (m.m_wstrName == L"childcount")		? ChildField::Count
					  : (m.m_wstrName == L"childfilecount") ? ChildField::FileCount
															: ChildField::FolderCount;
			const wstring trimmed = ev::core::Trim(m.m_wstrValue);
			NumericConstraint numeric;
			wstring numeric_error;
			if (trimmed.empty()
				|| !ParseNumericConstraint(trimmed, false, numeric, numeric_error))
			{
				c.impossible = true;
			} else {
				c.op = numeric.op;
				c.first = numeric.first;
				c.second = numeric.second;
			}
		}
		q.child_constraints.push_back(std::move(c));
		return true;
	}

	{
		static const wchar_t* kContentNames[] = {
			L"content",		 L"contenta",	 L"contentw",	  L"ansicontent",	 L"unicodecontent",
			L"wcharcontent", L"utf8content", L"utf16content", L"utf16lecontent", L"utf16becontent"};
		for (const wchar_t* name : kContentNames) {
			if (m.m_wstrName == name) {
				ContentConstraint c;
				c.text = m.m_wstrValue;
				c.negated = negated;
				c.case_sensitive =
					token.m_nCaseOverride >= 0 ? (token.m_nCaseOverride != 0) : q.case_sensitive;
				c.regex = token.m_bRegexTerm || q.regex_mode;
				c.encoding =
					(name == L"contenta" || name == L"ansicontent") ? ContentEncoding::Ansi
					: (name == L"utf8content")						? ContentEncoding::Utf8
					: (name == L"utf16lecontent")					? ContentEncoding::Utf16Le
					: (name == L"utf16becontent")					? ContentEncoding::Utf16Be
					: (name == L"utf16content")						? ContentEncoding::Utf16
					: (name == L"contentw" || name == L"unicodecontent" || name == L"wcharcontent")
						? ContentEncoding::Utf16
						: ContentEncoding::Auto;
				if (c.regex) {
					wstring regex_error;
					c.compiled = RegexEngine::Compile(c.text, c.case_sensitive, &regex_error);
				}
				q.content_constraints.push_back(std::move(c));
				return true;
			}
		}
	}

	{
		static const wchar_t* kTextMedia[] = {L"album",		 L"artist",	  L"comment",
											  L"genre",		 L"title",	  L"orientation",
											  L"dimensions", L"dimension"};
		for (const wchar_t* name : kTextMedia) {
			if (m.m_wstrName == name) {
				MediaConstraint c;
				c.field = (name == L"album")		 ? MediaField::Album
						  : (name == L"artist")		 ? MediaField::Artist
						  : (name == L"comment")	 ? MediaField::Comment
						  : (name == L"genre")		 ? MediaField::Genre
						  : (name == L"title")		 ? MediaField::Title
						  : (name == L"orientation") ? MediaField::Orientation
						  : (name == L"dimensions")	 ? MediaField::Dimensions
													 : MediaField::Dimension;
				c.text = ev::core::Trim(m.m_wstrValue);
				c.negated = negated;
				q.media_constraints.push_back(std::move(c));
				return true;
			}
		}
		static const wchar_t* kNumMedia[] = {L"year",	  L"track", L"width", L"height",
											 L"bitdepth", L"high",	L"wide"};
		for (const wchar_t* name : kNumMedia) {
			if (m.m_wstrName == name) {
				MediaConstraint c;
				c.field = (name == L"year")		  ? MediaField::Year
						  : (name == L"track")	  ? MediaField::Track
						  : (name == L"width")	  ? MediaField::Width
						  : (name == L"height")	  ? MediaField::Height
						  : (name == L"bitdepth") ? MediaField::BitDepth
						  : (name == L"high")	  ? MediaField::High
												  : MediaField::Wide;
				c.negated = negated;
				const wstring trimmed = ev::core::Trim(m.m_wstrValue);
				if (!trimmed.empty()) {
					NumericConstraint numeric;
					wstring numeric_error;
					if (ParseNumericConstraint(trimmed, false, numeric, numeric_error)) {
						c.has_number = true;
						c.op = numeric.op;
						c.first = numeric.first;
						c.second = numeric.second;
					} else {
						c.text = trimmed;
					}
				}
				q.media_constraints.push_back(std::move(c));
				return true;
			}
		}
		static const wchar_t* kNoData[] = {L"childcount", L"childfilecount", L"childfoldercount"};
		for (const wchar_t* name : kNoData) {
			if (m.m_wstrName == name) {
				AttribConstraint c;
				c.impossible = true;
				c.negated = negated;
				q.attrib_constraints.push_back(c);
				return true;
			}
		}
	}
	if (m.m_wstrName == L"ext") {
		ExtConstraint c;
		if (!ParseExtConstraint(m.m_wstrValue, negated, c, err)) {
			q.ok = false;
			q.error = err;
			return true;
		}
		q.ext_constraints.push_back(std::move(c));
		return true;
	}
	if (m.m_wstrName == L"size") {
		SizeConstraint c;
		if (!ParseSizeConstraint(m.m_wstrValue, negated, c, err)) {
			q.ok = false;
			q.error = err;
			return true;
		}
		q.size_constraints.push_back(c);
		return true;
	}
	if (m.m_wstrName == L"dm"
		|| m.m_wstrName == L"dc"
		|| m.m_wstrName == L"da"
		|| m.m_wstrName == L"datemodified"
		|| m.m_wstrName == L"datecreated"
		|| m.m_wstrName == L"dateaccessed"
		|| m.m_wstrName == L"recentchange"
		|| m.m_wstrName == L"daterun"
		|| m.m_wstrName == L"dr"
		|| m.m_wstrName == L"rc")
	{
		DateField field =
			(m.m_wstrName == L"dm" || m.m_wstrName == L"datemodified")	 ? DateField::Modified
			: (m.m_wstrName == L"dc" || m.m_wstrName == L"datecreated")	 ? DateField::Created
			: (m.m_wstrName == L"da" || m.m_wstrName == L"dateaccessed") ? DateField::Accessed
			: (m.m_wstrName == L"daterun" || m.m_wstrName == L"dr")		 ? DateField::Run
																	: DateField::RecentlyChanged;
		DateConstraint c;
		if (!ParseDateConstraint(m.m_wstrValue, field, negated, c, err)) {
			q.ok = false;
			q.error = err;
			return true;
		}
		q.date_constraints.push_back(c);
		return true;
	}
	if (m.m_wstrName == L"len"
		|| m.m_wstrName == L"pathlen"
		|| m.m_wstrName == L"depth"
		|| m.m_wstrName == L"parents"
		|| m.m_wstrName == L"runcount"
		|| m.m_wstrName == L"frn"
		|| m.m_wstrName == L"fsi")
	{
		NumericConstraint c;
		c.field = m.m_wstrName == L"len"	   ? NumericField::NameLength
				  : m.m_wstrName == L"pathlen" ? NumericField::PathLength
				  : m.m_wstrName == L"depth"   ? NumericField::Depth
				  : m.m_wstrName == L"parents" ? NumericField::Parents
				  : m.m_wstrName == L"frn"	   ? NumericField::Frn
				  : m.m_wstrName == L"fsi"	   ? NumericField::Fsi
											   : NumericField::RunCount;
		if (!ParseNumericConstraint(m.m_wstrValue, negated, c, err)) {
			q.ok = false;
			q.error = err;
			return true;
		}
		q.numeric_constraints.push_back(c);
		return true;
	}
	if (m.m_wstrName == L"attrib"
		|| m.m_wstrName == L"attributes"
		|| m.m_wstrName == L"attribute")
	{
		AttribConstraint c;
		if (!ParseAttribConstraint(m.m_wstrValue, negated, c, err)) {
			q.ok = false;
			q.error = err;
			return true;
		}
		q.attrib_constraints.push_back(c);
		return true;
	}
	if (m.m_wstrName == L"empty") {
		const wstring v = ev::core::Trim(m.m_wstrValue);
		EmptyConstraint c;
		c.negated = negated;
		q.empty_constraints.push_back(c);
		// "empty:folder" in Everything is "empty:" followed by the search
		// term "folder", not an argument to empty:.
		if (!v.empty()) {
			token.m_wstrRaw = m.m_wstrValue;
			return false;
		}
		return true;
	}

	{
		struct DupeVariantAlias {
			const wchar_t* m_pName;
			DupeField m_Field;
			bool m_bFieldOnly;
		};
		static const DupeVariantAlias kDupeVariantAliases[] = {
			{L"dupe", DupeField::Name, false},
			{L"namedupe", DupeField::Name, false},
			{L"dupename", DupeField::Name, false},
			{L"namepartdupe", DupeField::NamePart, true},
			{L"dupenamepart", DupeField::NamePart, true},
			{L"sizedupe", DupeField::Size, true},
			{L"dupesize", DupeField::Size, true},
			{L"dmdupe", DupeField::DateModified, true},
			{L"dupedm", DupeField::DateModified, true},
			{L"datemodifieddupe", DupeField::DateModified, true},

		};
		for (const DupeVariantAlias& refAlias : kDupeVariantAliases) {
			if (m.m_wstrName != refAlias.m_pName) {
				continue;
			}
			DupeConstraint c;
			c.field = refAlias.m_Field;
			c.field_only = refAlias.m_bFieldOnly;
			c.negated = negated;
			q.dupe_constraints.push_back(c);
			if (m.m_wstrValue.empty()) {
				return true;
			}
			token.m_wstrRaw = m.m_wstrValue;
			return false;
		}
	}

	if (m.m_wstrName.find(L"dupe") != wstring::npos) {
		q.no_match = true;
		return true;
	}
	return true;
}

}

std::shared_ptr<const AstNode> AstNode::MakeTrue()
{
	static const auto node = [] {
		auto n = std::make_shared<AstNode>();
		n->kind = Kind::True;
		return std::shared_ptr<const AstNode>(n);
	}();
	return node;
}

std::shared_ptr<const AstNode> AstNode::MakeTerm(Term t)
{
	auto n = std::make_shared<AstNode>();
	n->kind = Kind::Term;
	n->term = std::move(t);
	return n;
}

Query Query::Parse(wstring_view text, const Config& config, wstring* err)
{
	Query q;
	q.case_sensitive = config.match_case;
	q.match_path = config.match_path;
	q.match_path_when_search_contains_path_separator =
		config.match_path_when_search_contains_path_separator;
	q.whole_word = config.whole_word;
	q.regex_mode = config.regex;
	q.match_diacritics = config.match_diacritics;
	q.wildcards = config.wildcards;
	q.wildcards_whole_filename = config.match_whole_filename_when_using_wildcards;
	q.files_only = config.files_only;
	q.folders_only = config.folders_only;

	wstring wstrCombined;
	if (!config.filter_search.empty()) {
		wstrCombined = CombineFilterSearch(config.filter_search, text);
		text = wstrCombined;
	}

	vector<Token> raw;
	wstring lex_error;
	if (!Lex(text, raw, lex_error)) {
		q.ok = false;
		q.error = lex_error;
		if (err) {
			*err = q.error;
		}
		return q;
	}

	{
		const auto is_ext_token = [](const Token& t) -> bool {
			if (t.m_Kind != TokKind::Word) {
				return false;
			}
			const size_t colon = t.m_wstrRaw.find(L':');
			if (colon == wstring::npos || colon == 0) {
				return false;
			}
			return FoldCase(t.m_wstrRaw.substr(0, colon)) == L"ext";
		};
		for (size_t i = 0; i + 2 < raw.size();) {
			if (is_ext_token(raw[i])
				&& raw[i + 1].m_Kind == TokKind::Pipe
				&& is_ext_token(raw[i + 2]))
			{
				const size_t c1 = raw[i].m_wstrRaw.find(L':');
				const size_t c2 = raw[i + 2].m_wstrRaw.find(L':');
				wstring merged = L"ext:" + raw[i].m_wstrRaw.substr(c1 + 1) + L";" +
								 raw[i + 2].m_wstrRaw.substr(c2 + 1);
				raw[i].m_wstrRaw = std::move(merged);
				raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(i + 1),
						  raw.begin() + static_cast<std::ptrdiff_t>(i + 3));
				continue;
			}
			++i;
		}
	}

	if (!raw.empty()) {
		for (size_t i = 0; i < raw.size();) {
			bool bFileList =
				raw[i].m_Kind == TokKind::Word && raw[i].m_wstrRaw.rfind(L"filelist:", 0) == 0;
			if (!bFileList) {
				++i;
				continue;
			}
			while (i + 2 < raw.size()
				&& raw[i + 1].m_Kind == TokKind::Pipe
				&& raw[i + 2].m_Kind == TokKind::Word)
			{
				raw[i].m_wstrRaw += L"|";
				raw[i].m_wstrRaw += raw[i + 2].m_wstrRaw;
				raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(i + 1),
						  raw.begin() + static_cast<std::ptrdiff_t>(i + 3));
			}
			++i;
		}
	}

	vector<Token> filtered;
	filtered.reserve(raw.size());
	for (size_t i = 0; i < raw.size(); ++i) {
		if (raw[i].m_Kind == TokKind::Bang) {
			if (i + 1 < raw.size() && raw[i + 1].m_Kind == TokKind::Word) {
				Modifier m = Classify(raw[i + 1]);
				if (m.m_Kind != ModKind::None) {
					wstring apply_error;
					const bool consumed = ApplyModifier(raw[i + 1], m, true, q, apply_error);
					if (!q.ok) {
						if (err) {
							*err = q.error;
						}
						return q;
					}
					if (consumed) {
						++i;
						continue;
					}
					filtered.push_back(std::move(raw[i + 1]));
					++i;
					continue;
				}
			}
			filtered.push_back(std::move(raw[i]));
			continue;
		}
		if (raw[i].m_Kind == TokKind::Word) {

			bool consumed_token = false;
			for (int nGuard = 0; nGuard < 8 && !consumed_token; ++nGuard) {
				Modifier m = Classify(raw[i]);
				if (m.m_Kind == ModKind::None) {
					break;
				}

				if (m.m_Kind == ModKind::Bool && m.m_wstrName == L"not") {
					Token bang;
					bang.m_Kind = TokKind::Bang;
					filtered.push_back(std::move(bang));
					if (!m.m_wstrValue.empty()) {
						Token word;
						word.m_Kind = TokKind::Word;
						word.m_wstrRaw = m.m_wstrValue;
						word.m_bLeadingQuote = raw[i].m_bLeadingQuote;
						word.m_bHadQuote = raw[i].m_bHadQuote;
						filtered.push_back(std::move(word));
					}
					consumed_token = true;
					break;
				}
				if (m.m_Kind == ModKind::EndWith) {
					q.endwith_constraints.push_back(FoldCase(m.m_wstrValue));
					consumed_token = true;
					break;
				}
				if (m.m_Kind == ModKind::StartWith) {
					q.startwith_constraints.push_back(FoldCase(m.m_wstrValue));
					consumed_token = true;
					break;
				}
				wstring apply_error;
				const bool consumed = ApplyModifier(raw[i], m, false, q, apply_error);
				if (!q.ok) {
					if (err) {
						*err = q.error;
					}
					return q;
				}
				if (consumed) {
					consumed_token = true;
					break;
				}
			}
			if (consumed_token) {
				continue;
			}
		}
		filtered.push_back(std::move(raw[i]));
	}

	if (!q.ok) {
		if (err) {
			*err = q.error;
		}
		return q;
	}

	while (!filtered.empty() && filtered.front().m_Kind == TokKind::Pipe) {
		filtered.erase(filtered.begin());
	}
	AstParser parser(filtered, q);
	q.root = parser.Parse();
	if (!q.ok && err) {
		*err = q.error;
	}
	return q;
}

wstring FullPath(const FileEntry& entry)
{
	if (entry.path.empty()) {
		return entry.name;
	}
	if (entry.name.empty()) {
		return entry.path;
	}

	if (entry.path.size() == 2 && entry.path[1] == L':' && IEquals(entry.name, entry.path)) {
		return entry.path + L"\\";
	}
	const wchar_t last = entry.path.back();
	if (last == L'\\' || last == L'/') {
		return entry.path + entry.name;
	}
	return entry.path + L"\\" + entry.name;
}

wstring ExtensionOf(wstring_view name)
{
	const size_t slash = name.find_last_of(L"\\/");
	const size_t dot = name.find_last_of(L'.');
	if (dot == wstring_view::npos || (slash != wstring_view::npos && dot < slash)) {
		return {};
	}
	if (dot + 1 >= name.size()) {
		return {};
	}
	return FoldCase(name.substr(dot + 1));
}

wstring FoldCase(wstring_view text)
{
	if (text.empty()) {
		return {};
	}
	const int length = static_cast<int>(text.size());
	int needed = ::LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE, text.data(), length, nullptr, 0);
	if (needed > 0) {
		wstring out(static_cast<size_t>(needed), L'\0');
		const int written = ::LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE, text.data(), length,
										   out.data(), needed);
		if (written > 0) {
			out.resize(static_cast<size_t>(written));
			return out;
		}
	}
	wstring out(text);
	for (wchar_t& c : out) {
		c = static_cast<wchar_t>(::towlower(c));
	}
	return out;
}

void FoldCaseInto(wstring_view text, wstring& out)
{
	const size_t n = text.size();
	if (n == 0) {
		out.clear();
		return;
	}
	bool bAscii = true;
	for (size_t i = 0; i < n; ++i) {
		if (static_cast<unsigned>(text[i]) >= 0x80u) {
			bAscii = false;
			break;
		}
	}
	if (bAscii) {
		out.resize(n);
		for (size_t i = 0; i < n; ++i) {
			const wchar_t c = text[i];
			out[i] = (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
		}
		return;
	}
	const int length = static_cast<int>(n);
	const int needed =
		::LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE, text.data(), length, nullptr, 0);
	if (needed > 0) {
		out.resize(static_cast<size_t>(needed));
		const int written = ::LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE, text.data(), length,
										   out.data(), needed);
		if (written > 0) {
			out.resize(static_cast<size_t>(written));
			return;
		}
	}
	out.assign(text.data(), text.size());
	for (wchar_t& c : out) {
		c = static_cast<wchar_t>(::towlower(c));
	}
}

wstring FormatLocalDateTime(int64_t unix_seconds)
{
	SYSTEMTIME st{};
	bool u2st_ok = false;
	{
		if (unix_seconds >= -kEpochBiasSeconds) {
			const uint64_t u2st_ticks =
				static_cast<uint64_t>(unix_seconds + kEpochBiasSeconds) * 10000000ull;
			FILETIME u2st_ft{};
			u2st_ft.dwLowDateTime = static_cast<DWORD>(u2st_ticks & 0xffffffffull);
			u2st_ft.dwHighDateTime = static_cast<DWORD>(u2st_ticks >> 32);
			u2st_ok = ::FileTimeToSystemTime(&u2st_ft, &st) != FALSE;
		}
	}
	if (!u2st_ok) {
		return L"1970-01-01 00:00:00";
	}
	FILETIME ft{};
	if (::SystemTimeToFileTime(&st, &ft)) {
		FILETIME local{};
		if (::FileTimeToLocalFileTime(&ft, &local)) {
			SYSTEMTIME lst{};
			if (::FileTimeToSystemTime(&local, &lst)) {
				st = lst;
			}
		}
	}
	wchar_t buf[32]{};
	swprintf(buf, 32, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
			 st.wMinute, st.wSecond);
	return buf;
}

wstring FormatFileTimeUtc(int64_t unix_seconds, bool with_seconds)
{
	SYSTEMTIME st{};
	bool u2st_ok = false;
	{
		if (unix_seconds >= -kEpochBiasSeconds) {
			const uint64_t u2st_ticks =
				static_cast<uint64_t>(unix_seconds + kEpochBiasSeconds) * 10000000ull;
			FILETIME u2st_ft{};
			u2st_ft.dwLowDateTime = static_cast<DWORD>(u2st_ticks & 0xffffffffull);
			u2st_ft.dwHighDateTime = static_cast<DWORD>(u2st_ticks >> 32);
			u2st_ok = ::FileTimeToSystemTime(&u2st_ft, &st) != FALSE;
		}
	}
	if (!u2st_ok) {
		return L"1970-01-01 00:00";
	}
	wchar_t buf[32]{};
	if (with_seconds) {
		swprintf(buf, 32, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
				 st.wMinute, st.wSecond);
	} else {
		swprintf(buf, 32, L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
				 st.wMinute);
	}
	return buf;
}

}
