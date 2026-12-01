#include "ev/net.h"
#include "ev/diag.h"

#include "ev/resources.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <limits>
#include <map>
#include <unordered_map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ev::net {
namespace {

struct StaticAsset {
	const char* m_pPath;
	int m_nResourceId;
	const char* m_pContentType;
};

const StaticAsset kStaticAssets[] = {
	{"/main.css", IDR_HTTP_CSS, "text/css"},
	{"/Everything.gif", IDR_HTTP_GIF_104, "image/gif"},
	{"/folder.gif", IDR_HTTP_GIF_106, "image/gif"},
	{"/file.gif", IDR_HTTP_GIF_105, "image/gif"},
	{"/up.gif", IDR_HTTP_GIF_107, "image/gif"},
	{"/down.gif", IDR_HTTP_GIF_108, "image/gif"},
	{"/updir.gif", IDR_HTTP_GIF_109, "image/gif"},
	{"/favicon.ico", IDR_HTTP_ICON_110, "image/x-icon"},
};

struct HttpRequest {
	std::string m_strMethod;
	std::string m_strTarget;
	std::string m_strVersion;
	std::wstring m_wstrPath = L"/";
	std::map<std::wstring, std::wstring> m_wstrQuery;
	std::map<std::string, std::string> m_strHeaders;
};

struct HttpResponse {
	int m_nStatus = 200;
	std::string m_strContentType;
	std::string m_strBody;
	bool m_bClose = true;

	bool m_bStaticFile = false;
	std::string m_strLastModified;
	bool m_bPartial = false;
	uint64_t m_ullRangeStart = 0;
	uint64_t m_ullRangeEnd = 0;
	uint64_t m_ullRangeTotal = 0;
	bool m_bAcceptRanges = false;

	bool m_bSimpleHeaders = false;

	std::vector<std::pair<std::string, std::string>> m_strHeaders;

	uint64_t m_ullRangeLength = 0;
	bool m_bHasRangeLength = false;

	std::string m_strRawExtraHeaders;
};

bool ParseBool(const wstring& refText, bool bDefaultValue)
{
	if (refText.empty()) {
		return bDefaultValue;
	}
	const wstring lower = detail::ToLowerAscii(refText);
	if (lower == L"1" || lower == L"true" || lower == L"yes" || lower == L"on") {
		return true;
	}
	if (lower == L"0" || lower == L"false" || lower == L"no" || lower == L"off") {
		return false;
	}
	return bDefaultValue;
}

bool ParseHttpNumber(wstring_view text, uint64_t& out)
{
	out = 0;
	if (text.empty()) {
		return false;
	}
	uint64_t value = 0;
	for (wchar_t c : text) {
		if (c < L'0' || c > L'9') {
			return false;
		}
		const uint64_t digit = static_cast<uint64_t>(c - L'0');
		if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10ull) {
			value = std::numeric_limits<uint64_t>::max();
			break;
		}
		value = value * 10ull + digit;
	}
	out = value;
	return true;
}

const wstring* FindParam(const std::map<std::wstring, std::wstring>& query, const wchar_t* pKey)
{
	const auto it = query.find(pKey);
	return it == query.end() ? nullptr : &it->second;
}

std::string HtmlEscape(const std::string& refUtf8)
{
	std::string strOut;
	strOut.reserve(refUtf8.size());
	for (char c : refUtf8) {
		switch (c) {
		case '&':
			strOut += "&amp;";
			break;
		case '<':
			strOut += "&lt;";
			break;
		case '>':
			strOut += "&gt;";
			break;
		case '"':
			strOut += "&quot;";
			break;
		default:
			strOut.push_back(c);
		}
	}
	return strOut;
}

std::string UrlEncode(const wstring& refText)
{
	const std::string utf8 = WideToUtf8(refText);
	std::string strOut;
	strOut.reserve(utf8.size() + 8);
	for (unsigned char c : utf8) {
		if (c == ' ') {
			strOut.push_back('+');
		} else if (c == '%'
			|| c == '&'
			|| c == '#'
			|| c == '?'
			|| c == '+'
			|| c == '='
			|| c == '<'
			|| c == '>'
			|| c == '"'
			|| c == '\''
			|| c < 0x20
			|| c == 0x7f)
		{
			static const char kHex[] = "0123456789ABCDEF";
			strOut.push_back('%');
			strOut.push_back(kHex[(c >> 4) & 0xf]);
			strOut.push_back(kHex[c & 0xf]);
		} else {
			strOut.push_back(static_cast<char>(c));
		}
	}
	return strOut;
}

std::string LoadEmbeddedResource(int nId)
{
	HMODULE hModule = ::GetModuleHandleW(nullptr);
	HRSRC found = ::FindResourceW(hModule, MAKEINTRESOURCEW(nId), MAKEINTRESOURCEW(10));
	if (!found) {
		return {};
	}
	HGLOBAL loaded = ::LoadResource(hModule, found);
	if (!loaded) {
		return {};
	}
	const void* data = ::LockResource(loaded);
	const DWORD dwSize = ::SizeofResource(hModule, found);
	if (!data || dwSize == 0) {
		return {};
	}
	return std::string(static_cast<const char*>(data), dwSize);
}

std::string HttpDateNow()
{
	SYSTEMTIME st{};
	::GetSystemTime(&st);
	static const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
									"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	char buffer[64]{};
	std::snprintf(buffer, sizeof(buffer), "%s, %02d %s %d %02d:%02d:%02d GMT",
				  kDays[st.wDayOfWeek % 7], st.wDay, kMonths[(st.wMonth - 1) % 12], st.wYear,
				  st.wHour, st.wMinute, st.wSecond);
	return buffer;
}

std::string HttpDateFromFileTime(const FILETIME& file_time)
{
	SYSTEMTIME st{};
	if (!::FileTimeToSystemTime(&file_time, &st)) {
		return HttpDateNow();
	}
	static const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
									"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	char buffer[64]{};
	std::snprintf(buffer, sizeof(buffer), "%s, %02d %s %d %02d:%02d:%02d GMT",
				  kDays[st.wDayOfWeek % 7], st.wDay, kMonths[(st.wMonth - 1) % 12], st.wYear,
				  st.wHour, st.wMinute, st.wSecond);
	return buffer;
}

void HttpLogLine(const HttpConfig& config, SOCKET hSocket, const std::string& refClientIp,
				 const std::string& refText)
{
	if (!config.logging_enabled) {
		return;
	}
	wstring wstrPath = config.log_file_name;
	if (wstrPath.empty()) {
		wstrPath = L"Logs\\HTTP_Server_Log.txt";
	}
	SYSTEMTIME st{};
	::GetLocalTime(&st);
	wchar_t wszAryTime[64]{};
	const int nHour12 = st.wHour % 12 == 0 ? 12 : st.wHour % 12;
	std::swprintf(wszAryTime, 64, L"%d/%d/%d %d:%02d %ls", st.wMonth, st.wDay, st.wYear, nHour12,
				  st.wMinute, st.wHour < 12 ? L"AM" : L"PM");
	std::string line = WideToUtf8(wszAryTime) + ": ";
	if (hSocket != INVALID_SOCKET) {
		line += std::to_string(static_cast<long long>(hSocket)) + ": ";
		if (!refClientIp.empty()) {
			line += refClientIp + ": ";
		}
	}
	line += refText + "\r\n";

	const size_t slash = wstrPath.find_last_of(L"\\/");
	if (slash != wstring::npos) {
		const wstring wstrDir = wstrPath.substr(0, slash);
		::CreateDirectoryW(wstrDir.c_str(), nullptr);
	}
	HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_READ | GENERIC_WRITE,
								 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
								 FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return;
	}
	LARGE_INTEGER nSize{};
	::GetFileSizeEx(hFile, &nSize);

	if (config.log_max_size && nSize.QuadPart + static_cast<LONGLONG>(line.size()) >
								   static_cast<LONGLONG>(config.log_max_size))
	{
		std::vector<char> vecAll(static_cast<size_t>(nSize.QuadPart));
		DWORD dwRead = 0;
		::SetFilePointer(hFile, 0, nullptr, FILE_BEGIN);
		::ReadFile(hFile, vecAll.data(), static_cast<DWORD>(vecAll.size()), &dwRead, nullptr);
		size_t nDrop = config.log_delta_size ? config.log_delta_size : 0;
		if (nDrop > vecAll.size()) {
			nDrop = vecAll.size();
		}
		while (nDrop < vecAll.size() && vecAll[nDrop] != '\n') {
			++nDrop;
		}
		if (nDrop < vecAll.size()) {
			++nDrop;
		}
		::SetFilePointer(hFile, 0, nullptr, FILE_BEGIN);
		::SetEndOfFile(hFile);
		if (nDrop < vecAll.size()) {
			DWORD dwWritten = 0;
			::WriteFile(hFile, vecAll.data() + nDrop, static_cast<DWORD>(vecAll.size() - nDrop),
						&dwWritten, nullptr);
		}
	}
	::SetFilePointer(hFile, 0, nullptr, FILE_END);
	DWORD dwWritten = 0;
	::WriteFile(hFile, line.data(), static_cast<DWORD>(line.size()), &dwWritten, nullptr);
	::CloseHandle(hFile);
}

std::string ClientIpOf(SOCKET hSocket)
{
	sockaddr_in name{};
	int nLen = sizeof(name);
	if (::getpeername(hSocket, reinterpret_cast<sockaddr*>(&name), &nLen) != 0) {
		return std::string();
	}
	return std::string(::inet_ntoa(name.sin_addr));
}

const char* HttpStatusText(int status)
{
	switch (status) {
	case 200:
		return "OK";
	case 206:
		return "OK";
	case 400:
		return "Bad Request";
	case 401:
		return "Unauthorized";
	case 403:
		return "Forbidden";
	case 404:
		return "Not Found";
	case 405:
		return "Method Not Allowed";
	case 413:
		return "Request Entity Too Large";
	case 416:
		return "Requested Range Not Satisfiable";
	case 500:
		return "Internal Server Error";
	case 501:
		return "Not Implemented";
	case 503:
		return "Service Unavailable";
	case 505:
		return "HTTP Version Not Supported";
	default:
		return "Unknown";
	}
}

std::string FormatSizeText(uint64_t ullSize)
{
	wchar_t buffer[64]{};
	std::swprintf(buffer, 64, L"%I64u", static_cast<unsigned long long>(ullSize));
	return WideToUtf8(buffer);
}

std::string PageBegin(const std::string& refTitleHtml, const std::string& refSearchValueHtml,
					  const std::string& refHiddenInputs)
{
	std::string strPage;
	strPage.reserve(1400);
	strPage += "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\" "
			   "\"http://www.w3.org/TR/html4/loose.dtd\">\r\n";
	strPage += "<head>\r\n";
	strPage += "<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\"><meta "
			   "name=\"viewport\" content=\"width=512\"><meta name=\"robots\" "
			   "content=\"noindex, nofollow\"><title>";
	strPage += refTitleHtml;
	strPage += "</title>\r\n";
	strPage += "<link rel=\"stylesheet\" href=\"/main.css\" type=\"text/css\">\r\n";
	strPage += "<link rel=\"shortcut icon\" href=\"/favicon.ico\" type=\"image/x-icon\">\r\n";
	strPage += "</head>\r\n";
	strPage += "<body><center>\r\n";
	strPage += "<br>\r\n<br>\r\n";
	strPage += "<a href=\"/\"><img class=\"logo\" src=\"/Everything.gif\" "
			   "alt=\"Everything\"></a>\r\n";
	strPage += "<br>\r\n<br>\r\n";
	strPage += "<form id=\"searchform\" action=\"/\" method=\"get\"><input class=\"searchbox\" "
			   "style=\"width:480px\" id=\"search\" name=\"search\" type=\"text\" "
			   "onfocus=\"this.select()\" title=\"Search Everything\" value=\"";
	strPage += refSearchValueHtml;
	strPage += "\" autofocus>";
	strPage += refHiddenInputs;
	strPage += "</form>\r\n";
	strPage += "<table cellspacing=\"0\" width=\"480px\">\r\n";
	return strPage;
}

std::string PageEnd(const std::string& refNav)
{

	std::string strPage;
	strPage += "</table>\r\n</center>\r\n";
	strPage += refNav;
	strPage += "</body>";
	return strPage;
}

std::string SortUrl(bool bHasSearch, const std::string& refSearchEncoded, const char* pField,
					int nAscending)
{

	std::string strUrl;
	char buffer[192] = {};
	if (bHasSearch) {
		strUrl = "?search=";
		strUrl += refSearchEncoded;
		std::snprintf(buffer, std::size(buffer), "&amp;sort=%s&amp;ascending=%d", pField,
					  nAscending);
		strUrl += buffer;
	} else {
		std::snprintf(buffer, std::size(buffer), "?sort=%s&amp;ascending=%d", pField, nAscending);
		strUrl = buffer;
	}
	return strUrl;
}

void AppendSortHeader(std::string& refPage, const char* pCssClass, const char* pLabel,
					  const std::string& refUrl, bool bCurrent, bool bAscending)
{

	refPage += "<td class=\"";
	refPage += pCssClass;
	refPage += "\"><a href=\"/";
	refPage += refUrl;
	refPage += "\"><span class=\"nobr\"><nobr>";
	refPage += pLabel;
	if (bCurrent) {
		refPage += "<img class=\"updown\" src=\"/";
		refPage += bAscending ? "up.gif" : "down.gif";
		refPage += "\" alt=\"\">";
	}
	refPage += "</nobr></span></a></td>";
}

std::string PageUrl(const HttpRequest& request, size_t nOffset, size_t nCount, size_t nDefaultCount)
{

	std::string strUrl = "?search=";
	if (const wstring* search = FindParam(request.m_wstrQuery, L"search")) {
		strUrl += UrlEncode(*search);
	}
	char buffer[192] = {};

	std::string sort_field = "name";
	int sort_index = 0;
	if (const wstring* sort = FindParam(request.m_wstrQuery, L"sort")) {
		const std::string field = WideToUtf8(*sort);
		if (field == "path") {
			sort_index = 1;
		} else if (field == "size") {
			sort_index = 2;
		} else if (field == "date_modified") {
			sort_index = 3;
		}
		if (sort_index != 0) {
			sort_field = field;
		}
	}
	int ascending = 1;
	if (const wstring* asc = FindParam(request.m_wstrQuery, L"ascending")) {
		ascending = (*asc == L"0") ? 0 : 1;
	}
	if (sort_index != 0 || ascending == 0) {
		std::snprintf(buffer, std::size(buffer), "&amp;sort=%s&amp;ascending=%d",
					  sort_field.c_str(), ascending);
		strUrl += buffer;
	}
	if (nOffset != 0) {
		std::snprintf(buffer, std::size(buffer), "&amp;offset=%u", static_cast<unsigned>(nOffset));
		strUrl += buffer;
	}

	if (nCount != nDefaultCount) {
		std::snprintf(buffer, std::size(buffer), "&amp;count=%u", static_cast<unsigned>(nCount));
		strUrl += buffer;
	}
	auto add_flag = [&request, &strUrl](const wchar_t* key, const char* text) {
		if (const wstring* value = FindParam(request.m_wstrQuery, key)) {
			if (ParseBool(*value, false)) {
				strUrl += text;
			}
		}
	};

	add_flag(L"case", "&amp;case=1");
	add_flag(L"wholeword", "&amp;wholeword=1");
	add_flag(L"path", "&amp;path=1");
	add_flag(L"regex", "&amp;regex=1");
	add_flag(L"diacritics", "&amp;diacritics=1");
	return strUrl;
}

std::vector<std::string> SplitString(const std::string& refText, char nSep)
{
	std::vector<std::string> out;
	size_t nStart = 0;
	while (nStart <= refText.size()) {
		const size_t pos = refText.find(nSep, nStart);
		out.push_back(
			refText.substr(nStart, pos == std::string::npos ? std::string::npos : pos - nStart));
		if (pos == std::string::npos) {
			break;
		}
		nStart = pos + 1;
	}
	return out;
}

const char kRowClassOdd[] = "trdata1";
const char kRowClassEven[] = "trdata2";
const char kPathCellClass[] = "pathdata";
const char kSizeCellClass[] = "sizedata";
const char kModifiedCellClass[] = "modifieddata";

std::string IndexPathEncode(std::string_view refText);
std::string FormatIndexPageKb(uint64_t ullSize);
std::string FormatIndexPageDate(int64_t nUnixSeconds);

std::string BuildResultRows(const std::vector<const search::FileEntry*>& refResults,
							bool bIncludePath)
{
	std::string strPage;
	size_t nRow = 0;
	for (const search::FileEntry* entry : refResults) {
		if (!entry) {
			continue;
		}
		std::string name_utf8 = WideToUtf8(entry->name);
		std::string full_utf8 = WideToUtf8(search::FullPath(*entry));
		for (char& ch : full_utf8) {
			if (ch == '\\') {
				ch = '/';
			}
		}
		std::string path_display = WideToUtf8(entry->path);
		while (path_display.size() > 3 && path_display.back() == '\\') {
			path_display.pop_back();
		}
		std::string path_url = path_display;
		for (char& ch : path_url) {
			if (ch == '\\') {
				ch = '/';
			}
		}

		strPage += "<tr class=\"";
		strPage += nRow++ % 2 == 0 ? kRowClassOdd : kRowClassEven;
		strPage += "\"><td class=\"";
		strPage += entry->is_folder ? "folder" : "file";
		strPage += "\"><span class=\"nobr\"><nobr><a href=\"/";
		strPage += IndexPathEncode(full_utf8);
		strPage += "\"><img class=\"icon\" src=\"/";
		strPage += entry->is_folder ? "folder.gif" : "file.gif";
		strPage += "\" alt=\"\">";
		strPage += HtmlEscape(name_utf8);
		strPage += "</a></nobr></span></td>";
		if (bIncludePath) {
			strPage += "<td class=\"";
			strPage += kPathCellClass;
			strPage += "\"><span class=\"nobr\"><nobr><a href=\"/";
			strPage += IndexPathEncode(path_url);
			strPage += "\"><span class=\"nobr\"><nobr>";
			strPage += HtmlEscape(path_display);
			strPage += "</nobr></span></a></td>";
		}
		strPage += "<td class=\"";
		strPage += kSizeCellClass;
		strPage += "\"><span class=\"nobr\"><nobr>";
		if (!entry->is_folder) {
			strPage += FormatIndexPageKb(entry->size);
		}
		strPage += "</nobr></span></td><td class=\"";
		strPage += kModifiedCellClass;
		strPage += "\"><span class=\"nobr\"><nobr><span class=\"nobr\"><nobr>";
		strPage += FormatIndexPageDate(entry->date_modified);
		strPage += "</nobr></span></td></tr>\r\n";
	}
	return strPage;
}

std::string IndexPathEncode(std::string_view refText)
{
	std::string out;
	out.reserve(refText.size() + 8);
	for (unsigned char c : refText) {
		switch (c) {
		case ' ':
			out += "%20";
			break;
		case '$':
			out += "%24";
			break;
		case ':':
			out += "%3A";
			break;
		case '%':
			out += "%25";
			break;
		case '?':
			out += "%3F";
			break;
		case '#':
			out += "%23";
			break;
		case '&':
			out += "%26";
			break;
		case '=':
			out += "%3D";
			break;
		case '+':
			out += "%2B";
			break;
		case '"':
			out += "%22";
			break;
		case '<':
			out += "%3C";
			break;
		case '>':
			out += "%3E";
			break;
		case '\\':
			out += "%5C";
			break;
		default:
			out.push_back(static_cast<char>(c));
			break;
		}
	}
	return out;
}

std::string FormatIndexPageDate(int64_t nUnixSeconds)
{

	if (nUnixSeconds == 0) {
		return std::string();
	}
	ULARGE_INTEGER ullUtc{};
	ullUtc.QuadPart = static_cast<ULONGLONG>(nUnixSeconds) * 10000000ull + 116444736000000000ull;
	FILETIME ftUtc{};
	ftUtc.dwLowDateTime = ullUtc.LowPart;
	ftUtc.dwHighDateTime = ullUtc.HighPart;
	FILETIME ftLocal{};
	if (!::FileTimeToLocalFileTime(&ftUtc, &ftLocal)) {
		return std::string();
	}
	SYSTEMTIME st{};
	if (!::FileTimeToSystemTime(&ftLocal, &st)) {
		return std::string();
	}
	const unsigned nHour12 = (st.wHour % 12) == 0 ? 12u : static_cast<unsigned>(st.wHour % 12);
	char buf[64] = {};
	std::snprintf(buf, sizeof(buf), "%u/%u/%04u %u:%02u %s", static_cast<unsigned>(st.wMonth),
				  static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wYear), nHour12,
				  static_cast<unsigned>(st.wMinute), st.wHour < 12 ? "AM" : "PM");
	return buf;
}

std::string FormatIndexPageKb(uint64_t ullSize)
{
	const uint64_t ullKb = (ullSize + 1023u) / 1024u;
	const std::string digits = std::to_string(ullKb);
	std::string out;
	out.reserve(digits.size() + digits.size() / 3 + 4);
	for (size_t i = 0; i < digits.size(); ++i) {
		if (i != 0 && (digits.size() - i) % 3 == 0) {
			out.push_back(',');
		}
		out.push_back(digits[i]);
	}
	out += " KB";
	return out;
}

std::string BuildIndexRows(const std::vector<const search::FileEntry*>& refRows,
						   const std::string& refBaseUrl)
{
	std::string strPage;
	size_t nRow = 0;
	for (const search::FileEntry* entry : refRows) {
		if (!entry) {
			continue;
		}
		const bool bDir = entry->is_folder;
		const std::string name_utf8 = WideToUtf8(std::wstring(entry->name.view()));
		std::string href = refBaseUrl;
		if (href.empty() || href.back() != '/') {
			href.push_back('/');
		}
		href += IndexPathEncode(name_utf8);
		strPage += "<tr class=\"";
		strPage += nRow++ % 2 == 0 ? kRowClassOdd : kRowClassEven;
		strPage += "\">";
		strPage += bDir ? "<td class=\"folder\">" : "<td class=\"file\">";
		strPage += "<span class=\"nobr\"><nobr><a href=\"";
		strPage += href;
		strPage += "\"><img class=\"icon\" src=\"/";
		strPage += bDir ? "folder.gif" : "file.gif";
		strPage += "\" alt=\"\">";
		strPage += HtmlEscape(name_utf8);
		strPage += "</a></nobr></span></td><td class=\"";
		strPage += kSizeCellClass;
		strPage += "\"><span class=\"nobr\"><nobr>";
		if (!bDir) {
			strPage += FormatIndexPageKb(entry->size);
		}
		strPage += "</nobr></span></td><td class=\"";
		strPage += kModifiedCellClass;
		strPage += "\"><span class=\"nobr\"><nobr><span class=\"nobr\"><nobr>";
		strPage += FormatIndexPageDate(entry->date_modified);
		strPage += "</nobr></span></td></tr>\r\n";
	}
	return strPage;
}

std::string JsonEscape(const std::string& refText);

std::string BuildIndexJson(const std::vector<const search::FileEntry*>& refRows)
{
	std::string strOut;
	strOut += "{\r\n\t\"results\":[\r\n";
	size_t count = 0;
	for (const search::FileEntry* entry : refRows) {
		if (entry) {
			++count;
		}
	}
	size_t emitted = 0;
	char buffer[192] = {};
	for (const search::FileEntry* entry : refRows) {
		if (!entry) {
			continue;
		}
		++emitted;
		strOut += "\t\t{\r\n";
		std::snprintf(buffer, std::size(buffer), "\t\t\t\"type\":\"%s\",\r\n",
					  entry->is_folder ? "folder" : "file");
		strOut += buffer;
		strOut += "\t\t\t\"name\":\"";
		strOut += JsonEscape(WideToUtf8(entry->name));
		strOut += "\",\r\n\t\t\t\"size\":\"";
		if (!entry->is_folder) {
			strOut += FormatSizeText(entry->size);
		}
		strOut += "\",\r\n\t\t\t\"date_modified\":\"";
		if (entry->date_modified >= -11644473600ll) {
			const uint64_t ullTicks =
				static_cast<uint64_t>(entry->date_modified + 11644473600ll) * 10000000ull;
			strOut += FormatSizeText(ullTicks);
		}
		strOut += "\"\r\n\t\t}";
		strOut += (emitted < count) ? ",\r\n" : "\r\n";
	}
	strOut += "\t]\r\n}\r\n";
	return strOut;
}

std::string BuildIndexPage(const std::vector<const search::FileEntry*>& refRows,
						   const std::wstring& path)
{
	const std::string disp = WideToUtf8(path);

	std::string url_disp = disp;
	for (char& ch : url_disp) {
		if (ch == '\\') {
			ch = '/';
		}
	}
	const std::string base = url_disp.empty() ? std::string("/") : "/" + IndexPathEncode(url_disp);
	const std::string title =
		disp.empty() ? std::string("Everything") : (HtmlEscape(disp) + " - Everything");
	std::string strPage = PageBegin(title, "", "");
	strPage += "<tr><td colspan=\"3\"><p class=\"indexof\">Index of ";
	strPage += HtmlEscape(disp.empty() ? std::string("/") : disp);
	strPage += "</p></td></tr>\r\n";
	if (!disp.empty()) {

		std::string parent_disp = disp;
		const size_t nCut = parent_disp.find_last_of("\\/");
		std::string parent_url = "/";
		if (nCut != std::string::npos) {
			parent_disp.resize(nCut);
			for (char& ch : parent_disp) {
				if (ch == '\\') {
					ch = '/';
				}
			}
			parent_url = "/" + IndexPathEncode(parent_disp);
		}
		strPage += "<tr><td class=\"updir\" colspan=\"3\"><a href=\"";
		strPage += parent_url;
		strPage +=
			"\"><img class=\"icon\" src=\"/updir.gif\" alt=\"\">Up one directory...</a></td></tr>\r\n";
	}

	auto sort_url = [&base](const char* pField) {
		std::string u = base == "/" ? std::string() : base.substr(1);
		u += "?sort=";
		u += pField;
		u += "&amp;ascending=0";
		return u;
	};
	strPage += "<tr>";
	AppendSortHeader(strPage, "nameheader", "Name", sort_url("name"), true, true);
	AppendSortHeader(strPage, "sizeheader", "Size", sort_url("size"), false, false);
	AppendSortHeader(strPage, "modifiedheader", "Date Modified", sort_url("date_modified"), false,
					 false);
	strPage += "</tr>\r\n";
	strPage += "<tr><td colspan=\"3\" class=\"lineshadow\" height=\"1\"></td></tr>\r\n";
	strPage += BuildIndexRows(refRows, base);
	return strPage + PageEnd("");
}

std::string BuildResultsPage(const HttpRequest& request, const SearchResponse& response,
							 size_t nOffset, size_t nCount, size_t nDefaultCount,
							 const search::SortSpec& sort, const std::wstring& refQueryText)
{
	const wstring* search_param = FindParam(request.m_wstrQuery, L"search");
	const bool has_search = search_param != nullptr;
	const std::string search_encoded = has_search ? UrlEncode(*search_param) : std::string();
	const std::string title = refQueryText.empty()
								  ? std::string("Everything")
								  : HtmlEscape(WideToUtf8(refQueryText)) + " - Everything";

	std::string strHiddenInputs;
	if (const wstring* sort_param = FindParam(request.m_wstrQuery, L"sort")) {
		strHiddenInputs += "<input type=\"hidden\" name=\"sort\" value=\"";
		strHiddenInputs += HtmlEscape(WideToUtf8(*sort_param));
		strHiddenInputs += "\" /><input type=\"hidden\" name=\"ascending\" value=\"";
		const wstring* ascending = FindParam(request.m_wstrQuery, L"ascending");
		strHiddenInputs += (ascending && *ascending == L"0") ? "0" : "1";
		strHiddenInputs += "\" />";
	}

	const std::string value_html =
		has_search ? HtmlEscape(WideToUtf8(*search_param)) : std::string();
	std::string strPage = PageBegin(title, value_html, strHiddenInputs);

	const size_t shown = response.results.size();
	strPage += "<tr><td colspan=\"4\"><p class=\"numresults\">";

	if (response.total == 1) {
		strPage += "1 result";
	} else if (shown == response.total || shown == 0) {
		strPage += std::to_string(response.total);
		strPage += " results";
	} else {
		strPage += std::to_string(nOffset + 1);
		strPage += " to ";
		strPage += std::to_string(nOffset + shown);
		strPage += " of ";
		strPage += std::to_string(response.total);
		strPage += " results";
	}
	strPage += "</p></td></tr>\r\n";

	const int name_asc = sort.field == search::SortField::Name ? (sort.ascending ? 0 : 1) : 1;
	const int path_asc = sort.field == search::SortField::Path ? (sort.ascending ? 0 : 1) : 1;
	const int size_asc = sort.field == search::SortField::Size ? (sort.ascending ? 0 : 1) : 0;
	const int modified_asc =
		sort.field == search::SortField::DateModified ? (sort.ascending ? 0 : 1) : 0;

	strPage += "<tr>";
	AppendSortHeader(strPage, "nameheader", "Name",
					 SortUrl(has_search, search_encoded, "name", name_asc),
					 sort.field == search::SortField::Name, sort.ascending);
	AppendSortHeader(strPage, "pathheader", "Path",
					 SortUrl(has_search, search_encoded, "path", path_asc),
					 sort.field == search::SortField::Path, sort.ascending);
	AppendSortHeader(strPage, "sizeheader", "Size",
					 SortUrl(has_search, search_encoded, "size", size_asc),
					 sort.field == search::SortField::Size, sort.ascending);
	AppendSortHeader(strPage, "modifiedheader", "Date Modified",
					 SortUrl(has_search, search_encoded, "date_modified", modified_asc),
					 sort.field == search::SortField::DateModified, sort.ascending);
	strPage += "</tr>\r\n";
	strPage += "<tr><td colspan=\"4\" class=\"lineshadow\" height=\"1\"></td></tr>\r\n";
	strPage += BuildResultRows(response.results, true);

	const size_t psize = nCount;
	std::string strNav;
	if (psize && (nOffset || response.total > psize)) {
		strNav += "<center><br><br>";
		if (nOffset) {
			const size_t previous = nOffset > psize ? nOffset - psize : 0;
			strNav += "<span class=\"prevnext\"><a href=\"/";
			strNav += PageUrl(request, previous, psize, nDefaultCount);
			strNav += "\">< Previous</a></span>";
		}
		const uint64_t total = response.total;
		const uint64_t pages = (total + psize - 1) / psize;
		const uint64_t cur_page = (psize + nOffset - 1) / psize;
		std::vector<uint64_t> vecPages;
		auto append_page = [&vecPages](uint64_t page) {
			for (uint64_t existing : vecPages) {
				if (existing == page) {
					return;
				}
			}
			vecPages.push_back(page);
		};
		if (pages > 10) {
			append_page(0);
			if (cur_page >= 1) {
				append_page(cur_page - 1);
			}
			append_page(cur_page);
			if (cur_page + 1 < pages) {
				append_page(cur_page + 1);
			}
			if (pages > 0) {
				append_page(pages - 1);
			}
		} else {
			for (uint64_t page = 0; page < pages; ++page) {
				append_page(page);
			}
		}
		for (size_t i = 0; i < vecPages.size(); ++i) {
			if (i && vecPages[i] != vecPages[i - 1] + 1) {
				strNav += "<span class=\"nav\">...</span>";
			}
			const uint64_t page = vecPages[i];
			char number[32] = {};
			std::snprintf(number, sizeof(number), "%d", static_cast<int>(page + 1));
			if (page * psize == nOffset) {
				strNav += "<span class=\"nav\"><b>";
				strNav += number;
				strNav += "</b></span>";
			} else {
				strNav += "<span class=\"nav\"><a class=num href=\"/";
				strNav += PageUrl(request, page * psize, psize, nDefaultCount);
				strNav += "\">";
				strNav += number;
				strNav += "</a></span>";
			}
		}
		if (total > nOffset && total - nOffset > psize) {
			strNav += "<span class=\"prevnext\"><a href=\"/";
			strNav += PageUrl(request, nOffset + psize, psize, nDefaultCount);
			strNav += "\">Next ></a></span>";
		}
		strNav += "</center>";
	}
	return strPage + PageEnd(strNav);
}

std::string JsonEscape(const std::string& refText)
{
	std::string strOut;
	strOut.reserve(refText.size() + 8);
	for (char ch : refText) {
		switch (ch) {
		case '\\':
			strOut += "\\\\";
			break;
		case '"':
			strOut += "\\\"";
			break;
		case '\n':
			strOut += "\\n";
			break;
		case '\r':
			strOut += "\\r";
			break;
		case '\t':
			strOut += "\\t";
			break;
		default:
			if (static_cast<unsigned char>(ch) < 0x20) {
				char cAryBuf[8];
				std::snprintf(cAryBuf, sizeof(cAryBuf), "\\u%04x", static_cast<unsigned>(ch));
				strOut += cAryBuf;
			} else {
				strOut.push_back(ch);
			}
		}
	}
	return strOut;
}

std::string BuildJson(const SearchResponse& response, const SearchRequest& request)
{
	std::string strOut;
	strOut.reserve(response.results.size() * 160 + 96);
	char buffer[192] = {};
	strOut += "{\r\n";
	std::snprintf(buffer, std::size(buffer), "\t\"totalResults\":%u,\r\n",
				  static_cast<unsigned>(response.total));
	strOut += buffer;
	strOut += "\t\"results\":[\r\n";
	size_t count = 0;
	for (const search::FileEntry* entry : response.results) {
		if (entry) {
			++count;
		}
	}
	size_t emitted = 0;
	for (const search::FileEntry* entry : response.results) {
		if (!entry) {
			continue;
		}
		++emitted;
		strOut += "\t\t{\r\n";
		std::snprintf(buffer, std::size(buffer), "\t\t\t\"type\":\"%s\",\r\n",
					  entry->is_folder ? "folder" : "file");
		strOut += buffer;
		strOut += "\t\t\t\"name\":\"";
		strOut += JsonEscape(WideToUtf8(entry->name));
		if (request.path_column) {
			strOut += "\",\r\n\t\t\t\"path\":\"";

			strOut += JsonEscape(WideToUtf8(entry->path));
		}
		if (request.size_column) {
			strOut += "\",\r\n\t\t\t\"size\":\"";
			strOut += FormatSizeText(entry->size);
		}
		if (request.date_modified_column) {
			strOut += "\",\r\n\t\t\t\"date_modified\":\"";

			const int64_t unix_seconds = entry->date_modified;
			uint64_t ullTicks = 0;
			if (unix_seconds >= -11644473600ll) {
				ullTicks = static_cast<uint64_t>(unix_seconds + 11644473600ll) * 10000000ull;
			}
			strOut += FormatSizeText(ullTicks);
		}
		strOut += "\"\r\n\t\t}";
		strOut += (emitted < count) ? "," : "";
		strOut += "\r\n";
	}
	strOut += "\t]\r\n}\r\n";
	return strOut;
}

std::string BuildErrorBody(int status)
{

	{
		wchar_t wszAryErrExe[MAX_PATH]{};
		if (::GetModuleFileNameW(nullptr, wszAryErrExe, MAX_PATH) > 0) {
			std::wstring wstrExeDir(wszAryErrExe);
			const size_t cut = wstrExeDir.find_last_of(L"\\/");
			if (cut != std::wstring::npos) {
				wstrExeDir.resize(cut);
				const std::wstring wstrPath =
					wstrExeDir + L"\\HTTP Server\\" + std::to_wstring(status) + L".html";
				HANDLE file = ::CreateFileW(wstrPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
											nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file != INVALID_HANDLE_VALUE) {
					LARGE_INTEGER size{};
					std::string body;
					if (::GetFileSizeEx(file, &size)
						&& size.QuadPart > 0
						&& size.QuadPart <= (1ll << 20))
					{
						body.resize(static_cast<size_t>(size.QuadPart));
						DWORD dwRead = 0;
						if (::ReadFile(file, body.data(), static_cast<DWORD>(body.size()), &dwRead,
									   nullptr)
							&& dwRead == body.size())
						{
							::CloseHandle(file);
							return body;
						}
					}
					::CloseHandle(file);
				}
			}
		}
	}

	std::string body;
	body.reserve(220);
	body += "<html><meta http-equiv=\"Content-Type\" content=\"text/html; "
			"charset=utf-8\"><meta name=\"viewport\" content=\"width=512\"><head><title>";
	body += std::to_string(status);
	body += " ";
	body += HttpStatusText(status);
	body += "</title></head><body>";
	body += std::to_string(status);
	body += " ";
	body += HttpStatusText(status);
	body += "</body></html>";
	return body;
}

std::string BuildResponseBytes(const HttpResponse& response, bool head_only)
{
	std::string strOut;
	strOut.reserve(512 + response.m_strBody.size());
	strOut += "HTTP/1.0 ";
	strOut += std::to_string(response.m_nStatus);
	strOut += " ";
	strOut += HttpStatusText(response.m_nStatus);
	strOut += "\r\n";
	if (!response.m_bSimpleHeaders) {
		strOut += "Server: Everything HTTP Server\r\n";
	}
	for (const auto& item : response.m_strHeaders) {
		strOut += item.first;
		strOut += ": ";
		strOut += item.second;
		strOut += "\r\n";
	}
	strOut += "Content-Type: ";
	strOut += response.m_strContentType;
	strOut += "\r\n";
	if (response.m_bStaticFile) {
		strOut += "Content-Length: ";
		strOut += (response.m_bHasRangeLength) ? std::to_string(response.m_ullRangeLength)
											   : std::to_string(response.m_strBody.size());
		strOut += "\r\n";
		if (response.m_bPartial) {
			if (response.m_bAcceptRanges) {
				strOut += "Accept-Ranges: bytes\r\n";
			}
			strOut += "Content-Range: bytes ";
			strOut += std::to_string(response.m_ullRangeStart);
			strOut += "-";
			strOut += std::to_string(response.m_ullRangeEnd);
			strOut += "/";
			strOut += std::to_string(response.m_ullRangeTotal);
			strOut += "\r\n";
		}
		strOut += "Date: ";
		strOut += HttpDateNow();
		strOut += "\r\n";
		strOut += "Last-Modified: ";
		strOut += response.m_strLastModified.empty() ? HttpDateNow() : response.m_strLastModified;
		strOut += "\r\n";
		strOut += "Cache-Control: private, max-age=3600\r\n";
	} else if (!response.m_bSimpleHeaders) {
		strOut += "Date: ";
		strOut += HttpDateNow();
		strOut += "\r\n";
		strOut += "Cache-Control: no-cache, no-store, must-revalidate\r\n";
		strOut += "Pragma: no-cache\r\n";
		strOut += "Expires: 0\r\n";
	}
	if (!response.m_bSimpleHeaders) {
		strOut += "Connection: Close\r\n";
	}
	if (!response.m_strRawExtraHeaders.empty()) {
		strOut += response.m_strRawExtraHeaders;
		if (strOut.size() < 2 || strOut.compare(strOut.size() - 2, 2, "\r\n") != 0) {
			strOut += "\r\n";
		}
	}
	strOut += "\r\n";
	if (!head_only && !response.m_strBody.empty()) {
		strOut += response.m_strBody;
	}
	return strOut;
}

bool ParseRequestLine(const std::string& refBlock, HttpRequest& request)
{
	const size_t line_end = refBlock.find("\r\n");
	const std::string line = refBlock.substr(0, line_end);
	const size_t first = line.find(' ');
	if (first == std::string::npos) {
		return false;
	}
	const size_t second = line.find(' ', first + 1);
	if (second == std::string::npos) {
		return false;
	}
	request.m_strMethod = line.substr(0, first);
	request.m_strTarget = line.substr(first + 1, second - first - 1);
	request.m_strVersion = line.substr(second + 1);
	return !request.m_strMethod.empty()
		&& !request.m_strTarget.empty()
		&& !request.m_strVersion.empty();
}

bool ParseTarget(HttpRequest& request, int nMaxBytes)
{
	std::string target = request.m_strTarget;
	if (target.rfind("http://", 0) == 0 || target.rfind("https://", 0) == 0) {
		const size_t scheme = target.find("://");
		const size_t slash = target.find('/', scheme + 3);
		target = slash == std::string::npos ? "/" : target.substr(slash);
	}
	if (target.empty() || target[0] != '/') {
		return false;
	}
	const size_t hash = target.find('#');
	if (hash != std::string::npos) {
		target.erase(hash);
	}
	const size_t question = target.find('?');
	std::string strPathPart = question == std::string::npos ? target : target.substr(0, question);
	std::string strQueryPart = question == std::string::npos ? "" : target.substr(question + 1);
	if (strPathPart.size() + strQueryPart.size() > static_cast<size_t>(nMaxBytes)) {
		return false;
	}
	if (!detail::UrlDecodeToWide(strPathPart, request.m_wstrPath)) {
		return false;
	}

	for (const std::string& pair : SplitString(strQueryPart, '&')) {
		if (pair.empty()) {
			continue;
		}
		const size_t eq = pair.find('=');
		std::string strKeyBytes = eq == std::string::npos ? pair : pair.substr(0, eq);
		std::string strValueBytes = eq == std::string::npos ? "" : pair.substr(eq + 1);
		std::string strKeyDecoded;
		std::string strValueDecoded;
		if (!detail::PercentDecode(strKeyBytes, strKeyDecoded)
			|| !detail::PercentDecode(strValueBytes, strValueDecoded))
		{
			return false;
		}
		wstring wstrKey = detail::ToLowerAscii(Utf8ToWide(strKeyDecoded));
		request.m_wstrQuery[wstrKey] = Utf8ToWide(strValueDecoded);
	}
	return true;
}

bool CheckAuth(const HttpRequest& request, const HttpConfig& config, HttpResponse& response)
{
	if (config.username.empty() && config.password.empty()) {
		return true;
	}
	const auto it = request.m_strHeaders.find("authorization");
	bool bOk = false;
	if (it != request.m_strHeaders.end()) {
		const std::string& value = it->second;
		if (value.size() > 6 && detail::ToLowerAscii(value.substr(0, 6)) == "basic ") {
			std::string strDecoded;
			if (detail::Base64Decode(value.substr(6), strDecoded)) {
				const size_t colon = strDecoded.find(':');
				if (colon != std::string::npos) {
					const wstring user = Utf8ToWide(strDecoded.substr(0, colon));
					const wstring password = Utf8ToWide(strDecoded.substr(colon + 1));
					bOk = (user == config.username && password == config.password);
				}
			}
		}
	}
	if (bOk) {
		return true;
	}
	response.m_nStatus = 401;
	response.m_strContentType = "text/html; charset=UTF-8";
	response.m_strBody = BuildErrorBody(401);
	response.m_bSimpleHeaders = true;
	response.m_strHeaders.emplace_back("WWW-Authenticate",
									   "Basic realm=\"" + WideToUtf8(config.realm) + "\"");
	return false;
}

int ParseBufferedRequest(std::string& buffer, HttpRequest& request, const HttpConfig& config,
						 HttpResponse& error_response)
{
	const size_t nHeaderEnd = buffer.find("\r\n\r\n");
	if (nHeaderEnd == std::string::npos) {
		if (buffer.size() > config.max_request_bytes) {
			error_response.m_nStatus = 413;
			error_response.m_strContentType = "text/html; charset=UTF-8";
			error_response.m_strBody = BuildErrorBody(413);
			error_response.m_bSimpleHeaders = true;
			error_response.m_bClose = true;
			return -1;
		}
		return 0;
	}
	if (nHeaderEnd + 4 > config.max_request_bytes) {
		error_response.m_nStatus = 413;
		error_response.m_strContentType = "text/html; charset=UTF-8";
		error_response.m_strBody = BuildErrorBody(413);
		error_response.m_bSimpleHeaders = true;
		error_response.m_bClose = true;
		return -1;
	}
	const std::string header_block = buffer.substr(0, nHeaderEnd);
	if (!ParseRequestLine(header_block, request)) {
		error_response.m_nStatus = 400;
		error_response.m_strContentType = "text/html; charset=UTF-8";
		error_response.m_strBody = BuildErrorBody(400);
		error_response.m_bSimpleHeaders = true;
		error_response.m_bClose = true;
		return -1;
	}
	size_t nLineStart = header_block.find("\r\n");
	if (nLineStart != std::string::npos) {
		nLineStart += 2;
	} else {
		nLineStart = header_block.size();
	}
	while (nLineStart < header_block.size()) {
		const size_t line_end = header_block.find("\r\n", nLineStart);
		const std::string line = header_block.substr(
			nLineStart, line_end == std::string::npos ? std::string::npos : line_end - nLineStart);
		const size_t colon = line.find(':');
		if (colon != std::string::npos) {
			std::string strName = detail::ToLowerAscii(line.substr(0, colon));
			std::string strValue = line.substr(colon + 1);
			while (!strValue.empty() && (strValue.front() == ' ' || strValue.front() == '\t')) {
				strValue.erase(strValue.begin());
			}
			while (!strValue.empty() && (strValue.back() == ' ' || strValue.back() == '\t')) {
				strValue.pop_back();
			}
			request.m_strHeaders[strName] = strValue;
		}
		if (line_end == std::string::npos) {
			break;
		}
		nLineStart = line_end + 2;
	}
	buffer.erase(0, nHeaderEnd + 4);
	if (request.m_strVersion != "HTTP/1.1" && request.m_strVersion != "HTTP/1.0") {
		error_response.m_nStatus = 505;
		error_response.m_strContentType = "text/html; charset=UTF-8";
		error_response.m_strBody = BuildErrorBody(505);
		error_response.m_bSimpleHeaders = true;
		error_response.m_bClose = true;
		return -1;
	}
	if (request.m_strMethod != "GET" && request.m_strMethod != "HEAD") {
		error_response.m_nStatus = 400;
		error_response.m_strContentType = "text/html; charset=UTF-8";
		error_response.m_strBody = BuildErrorBody(400);
		error_response.m_bSimpleHeaders = true;
		error_response.m_bClose = true;
		return -1;
	}
	return 1;
}

bool ParseRangeHeader(const std::string& refValue, uint64_t& refStart, uint64_t& refEnd,
					  bool* pOpenEnded = nullptr)
{
	if (refValue.rfind("bytes=", 0) != 0) {
		return false;
	}
	const std::string spec = refValue.substr(6);
	const size_t dash = spec.find('-');
	if (dash == std::string::npos) {
		return false;
	}
	const std::string first = spec.substr(0, dash);
	const std::string second = spec.substr(dash + 1);
	if (first.empty()) {
		return false;
	}
	uint64_t a = 0;
	for (char c : first) {
		if (c < '0' || c > '9') {
			return false;
		}
		a = a * 10 + static_cast<uint64_t>(c - '0');
	}
	uint64_t b = ~0ull;
	if (!second.empty()) {
		b = 0;
		for (char c : second) {
			if (c < '0' || c > '9') {
				return false;
			}
			b = b * 10 + static_cast<uint64_t>(c - '0');
		}
	}
	refStart = a;
	refEnd = b;
	if (pOpenEnded) {
		*pOpenEnded = second.empty();
	}
	return true;
}

std::vector<const search::FileEntry*> ListChildren(const search::FileIndex& index,
												   const std::wstring& refVirtualPath)
{
	std::vector<const search::FileEntry*> out;
	const wstring local = detail::NormalizeVirtualPath(refVirtualPath);
	if (local.empty()) {
		return out;
	}
	const wstring prefix = search::FoldCase(local + L"\\");
	for (const search::FileEntry& entry : index.GetEntries()) {
		const wstring full = search::FoldCase(search::FullPath(entry));
		if (full.size() <= prefix.size() || full.compare(0, prefix.size(), prefix) != 0) {
			continue;
		}
		const wstring remainder = full.substr(prefix.size());
		if (remainder.find(L'\\') != wstring::npos) {
			continue;
		}
		out.push_back(&entry);
	}

	std::sort(out.begin(), out.end(), [](const search::FileEntry* a, const search::FileEntry* b) {
		if (a->is_folder != b->is_folder) {
			return a->is_folder;
		}
		return search::FoldCase(a->name) < search::FoldCase(b->name);
	});
	return out;
}

HttpResponse HandleRoute(const HttpRequest& request, QueryService& service,
						 const HttpConfig& config)
{
	HttpResponse response;

	if (!config.home.empty() && request.m_wstrPath.size() > 1) {
		std::wstring wstrRel = request.m_wstrPath.substr(1);
		for (wchar_t& ch : wstrRel) {
			if (ch == L'/') {
				ch = L'\\';
			}
		}
		if (wstrRel.find(L"..") == std::wstring::npos) {
			const std::wstring wstrLocal = config.home + L"\\" + wstrRel;
			WIN32_FILE_ATTRIBUTE_DATA attr{};
			if (::GetFileAttributesExW(wstrLocal.c_str(), GetFileExInfoStandard, &attr)
				&& (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
			{
				HANDLE file = ::CreateFileW(wstrLocal.c_str(), GENERIC_READ, FILE_SHARE_READ,
											nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file != INVALID_HANDLE_VALUE) {
					LARGE_INTEGER size{};
					std::string body;
					bool ok = ::GetFileSizeEx(file, &size)
						&& size.QuadPart >= 0
						&& size.QuadPart <= (64ll << 20);
					if (ok) {
						body.resize(static_cast<size_t>(size.QuadPart));
						DWORD dwRead = 0;
						ok = body.empty()
							|| (::ReadFile(file, body.data(), static_cast<DWORD>(body.size()), &dwRead,
										 nullptr)
							&& dwRead == body.size());
					}
					::CloseHandle(file);
					if (ok) {
						const size_t dot = wstrRel.find_last_of(L'.');
						const std::wstring ext =
							dot == std::wstring::npos ? L"" : wstrRel.substr(dot);
						response.m_strContentType = ext == L".html" || ext == L".htm" ? "text/html"
													: ext == L".css"				  ? "text/css"
													: ext == L".txt"				  ? "text/plain"
													: ext == L".gif"				  ? "image/gif"
													: ext == L".ico" ? "image/x-icon"
													: ext == L".png" ? "image/png"
																	 : "application/octet-stream";
						response.m_bStaticFile = true;
						response.m_bAcceptRanges = true;
						response.m_strBody = std::move(body);
						return response;
					}
				}
			}
		}
	}

	const StaticAsset* asset = nullptr;
	{
		const std::string fa_utf8 = WideToUtf8(request.m_wstrPath);
		for (const StaticAsset& sa : kStaticAssets) {

			if (_stricmp(fa_utf8.c_str(), sa.m_pPath) == 0) {
				asset = &sa;
				break;
			}
		}
	}
	if (asset) {
		response.m_strContentType = asset->m_pContentType;
		response.m_strBody = LoadEmbeddedResource(asset->m_nResourceId);
		if (response.m_strBody.empty()) {
			response.m_nStatus = 404;
			response.m_strContentType = "text/html; charset=UTF-8";
			response.m_strBody = BuildErrorBody(404);
			return response;
		}
		response.m_bStaticFile = true;

		{
			wchar_t wszAryMlmPath[MAX_PATH]{};
			if (::GetModuleFileNameW(nullptr, wszAryMlmPath, MAX_PATH) == 0) {
				response.m_strLastModified = HttpDateNow();
			} else {
				UniqueFile mlm_file(::CreateFileW(wszAryMlmPath, GENERIC_READ,
												  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
												  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
				FILETIME mlm_create{}, mlm_access{}, mlm_write{};
				if (!mlm_file
					|| !::GetFileTime(mlm_file.get(), &mlm_create, &mlm_access, &mlm_write))
				{
					response.m_strLastModified = HttpDateNow();
				} else {
					response.m_strLastModified = HttpDateFromFileTime(mlm_write);
				}
			}
		}
		return response;
	}

	const std::wstring wstrReqNorm = detail::NormalizeVirtualPath(request.m_wstrPath);
	if (!wstrReqNorm.empty()) {
		bool bIsFolder = false;
		const bool bDriveRoot = wstrReqNorm.size() == 2 && wstrReqNorm[1] == L':';
		if (bDriveRoot) {
			bIsFolder = true;
		} else {
			const search::FileEntry* pEntry = service.FindByPath(wstrReqNorm);
			bIsFolder = (pEntry != nullptr && pEntry->is_folder);
		}
		if (!bIsFolder) {
			response.m_nStatus = 404;
			response.m_strContentType = "text/html; charset=UTF-8";
			response.m_strBody = BuildErrorBody(404);
			response.m_bSimpleHeaders = true;
			return response;
		}
	}

	if (!(request.m_wstrQuery.find(L"search") != request.m_wstrQuery.end())) {
		response.m_strContentType = "text/html; charset=UTF-8";

		std::vector<search::FileEntry> vecRootRows;
		std::vector<const search::FileEntry*> vecRows = ListChildren(service.GetIndex(), wstrReqNorm);
		if (wstrReqNorm.empty()) {

			for (const search::FileIndex::VolumeRoot& root : service.GetIndex().VolumeRoots()) {
				search::FileEntry synthetic;
				synthetic.name = root.name;
				synthetic.path = std::wstring();
				synthetic.is_folder = true;
				synthetic.attributes = FILE_ATTRIBUTE_DIRECTORY;
				synthetic.date_modified =
					root.filetime == 0
						? -11644473600ll
						: static_cast<int64_t>(root.filetime / 10000000ull) - 11644473600ll;
				vecRootRows.push_back(std::move(synthetic));
			}
			if (vecRootRows.empty()) {
				std::set<std::wstring> setSeen;
				for (const search::FileEntry& entry : service.GetIndex().GetEntries()) {
					const std::wstring full = search::FullPath(entry);
					const size_t slash = full.find(L'\\');
					const std::wstring drive =
						slash == std::wstring::npos ? full : full.substr(0, slash);
					if (drive.size() != 2
						|| drive[1] != L':'
						|| !setSeen.insert(search::FoldCase(drive)).second)
					{
						continue;
					}
					search::FileEntry synthetic;
					synthetic.name = drive;
					synthetic.path = std::wstring();
					synthetic.is_folder = true;
					synthetic.attributes = FILE_ATTRIBUTE_DIRECTORY;
					WIN32_FILE_ATTRIBUTE_DATA fad{};
					const std::wstring wstrRoot = drive + L"\\";
					if (::GetFileAttributesExW(wstrRoot.c_str(), GetFileExInfoStandard, &fad)) {
						ULARGE_INTEGER ull{};
						ull.LowPart = fad.ftLastWriteTime.dwLowDateTime;
						ull.HighPart = fad.ftLastWriteTime.dwHighDateTime;
						if (ull.QuadPart >= 116444736000000000ull) {
							synthetic.date_modified = static_cast<int64_t>(
								(ull.QuadPart - 116444736000000000ull) / 10000000ull);
						}
					}
					vecRootRows.push_back(std::move(synthetic));
				}
			}
			std::sort(vecRootRows.begin(), vecRootRows.end(),
					  [](const search::FileEntry& a, const search::FileEntry& b) {
						  return search::FoldCase(a.name) < search::FoldCase(b.name);
					  });
			vecRows.clear();
			vecRows.reserve(vecRootRows.size());
			for (const search::FileEntry& entry : vecRootRows) {
				vecRows.push_back(&entry);
			}
		}

		const bool bJson = (request.m_wstrQuery.find(L"json") != request.m_wstrQuery.end())
			&& ParseBool(*FindParam(request.m_wstrQuery, L"json"), false);
		if (bJson) {
			response.m_strContentType = "application/json";
			response.m_strBody = BuildIndexJson(vecRows);
		} else {
			response.m_strBody = BuildIndexPage(vecRows, wstrReqNorm);
		}
		return response;
	}

	search::Config search_config;
	search::SortSpec sort;
	sort.field = search::SortField::Name;
	sort.ascending = true;

	if (const wstring* value = FindParam(request.m_wstrQuery, L"sort")) {
		search::SortField field = search::SortField::Name;

		{
			const std::wstring sort_key = search::FoldCase(*value);
			if (sort_key == L"name") {
				sort.field = search::SortField::Name;
			} else if (sort_key == L"path") {
				sort.field = search::SortField::Path;
			} else if (sort_key == L"size") {
				sort.field = search::SortField::Size;
			} else if (sort_key == L"date_modified") {
				sort.field = search::SortField::DateModified;
			}
		}
	}
	if (const wstring* value = FindParam(request.m_wstrQuery, L"ascending")) {
		sort.ascending = ParseBool(*value, true);
	}
	search_config.match_case = (request.m_wstrQuery.find(L"case") != request.m_wstrQuery.end())
		&& ParseBool(*FindParam(request.m_wstrQuery, L"case"), false);
	search_config.whole_word =
		(request.m_wstrQuery.find(L"wholeword") != request.m_wstrQuery.end())
		&& ParseBool(*FindParam(request.m_wstrQuery, L"wholeword"), false);
	search_config.regex = (request.m_wstrQuery.find(L"regex") != request.m_wstrQuery.end())
		&& ParseBool(*FindParam(request.m_wstrQuery, L"regex"), false);
	search_config.match_diacritics =
		(request.m_wstrQuery.find(L"diacritics") != request.m_wstrQuery.end())
		&& ParseBool(*FindParam(request.m_wstrQuery, L"diacritics"), false);
	if (const wstring* value = FindParam(request.m_wstrQuery, L"path")) {
		search_config.match_path = ParseBool(*value, false);
	}

	const size_t nDefaultCount =
		config.items_per_page > 0 ? static_cast<size_t>(config.items_per_page) : 32;
	size_t nCount = nDefaultCount;
	if (const wstring* value = FindParam(request.m_wstrQuery, L"count")) {
		uint64_t parsed = 0;
		if (!ParseHttpNumber(*value, parsed)) {
			parsed = 0;
		}
		nCount = parsed > static_cast<uint64_t>(std::numeric_limits<size_t>::max())
					 ? std::numeric_limits<size_t>::max()
					 : static_cast<size_t>(parsed);
	}
	const bool zero_count = (nCount == 0);
	size_t nOffset = 0;
	if (const wstring* value = FindParam(request.m_wstrQuery, L"offset")) {
		uint64_t parsed = 0;
		if (!ParseHttpNumber(*value, parsed)) {
			parsed = 0;
		}
		nOffset = parsed > static_cast<uint64_t>(std::numeric_limits<size_t>::max())
					  ? std::numeric_limits<size_t>::max()
					  : static_cast<size_t>(parsed);
	}

	const wstring query_text = *FindParam(request.m_wstrQuery, L"search");
	SearchRequest search_request;
	search_request.config = search_config;
	search_request.sort = sort;
	search_request.offset = nOffset;
	search_request.count = zero_count ? 1 : nCount;

	if (const wstring* v = FindParam(request.m_wstrQuery, L"path_column")) {
		search_request.path_column = ParseBool(*v, true);
	}
	if (const wstring* v = FindParam(request.m_wstrQuery, L"size_column")) {
		search_request.size_column = ParseBool(*v, true);
	}
	if (const wstring* v = FindParam(request.m_wstrQuery, L"date_modified_column")) {
		search_request.date_modified_column = ParseBool(*v, true);
	}

	if (query_text == L"__diag__") {
		char body[1600];
		char cAryPerr[200];
		const int perr_len = ev::diag::LastParseErrLen().load();
		const char* perr_src = ev::diag::LastParseErrBuf();
		for (int nPi = 0; nPi < perr_len && nPi < 190; ++nPi) {
			cAryPerr[nPi] = perr_src[nPi];
		}
		cAryPerr[perr_len < 190 ? perr_len : 190] = 0;
		std::snprintf(
			body, sizeof(body),
			"{\n\t\"applied\":%llu,\n\t\"deleted\":%llu,\n\t\"remove_ok\":%llu,\n"
			"\t\"loops\":%llu,\n\t\"last_reason\":%lld,\n\t\"noname\":%llu,\n"
			"\t\"reads\":%llu,\n\t\"records\":%llu,\n\t\"dseen\":%llu,\n\t\"gap0\":%llu,\n"
			"\t\"parse_fails\":%llu,\n\t\"parse_err\":\"%s\",\n"
			"\t\"last_start\":%lld,\n\t\"last_next\":%lld,\n\t\"last_recs\":%llu,\n"
			"\t\"snap\":%llu\n}\r\n",
			static_cast<unsigned long long>(ev::diag::Applied().load()),
			static_cast<unsigned long long>(ev::diag::Deleted().load()),
			static_cast<unsigned long long>(ev::diag::RemoveOk().load()),
			static_cast<unsigned long long>(ev::diag::Loops().load()),
			static_cast<long long>(ev::diag::LastReason().load()),
			static_cast<unsigned long long>(ev::diag::NoName().load()),
			static_cast<unsigned long long>(ev::diag::ReadCalls().load()),
			static_cast<unsigned long long>(ev::diag::RecordsSeen().load()),
			static_cast<unsigned long long>(ev::diag::DeleteSeen().load()),
			static_cast<unsigned long long>(ev::diag::GapNoRecords().load()),
			static_cast<unsigned long long>(ev::diag::ParseFails().load()), cAryPerr,
			static_cast<long long>(ev::diag::LastStart().load()),
			static_cast<long long>(ev::diag::LastNext().load()),
			static_cast<unsigned long long>(ev::diag::LastRecords().load()),
			static_cast<unsigned long long>(service.GetIndex().size()));
		response.m_nStatus = 200;
		response.m_strContentType = "application/json";
		response.m_strBody = body;
		return response;
	}

	SearchResponse search_response;
	wstring wstrError;
	if (!service.Search(query_text, search_request, search_response, &wstrError)) {
		response.m_nStatus = 400;
		response.m_strContentType = "text/html; charset=UTF-8";
		response.m_strBody = BuildErrorBody(400);
		response.m_bSimpleHeaders = true;
		return response;
	}
	if (zero_count) {
		search_response.results.clear();
	}

	if ((request.m_wstrQuery.find(L"json") != request.m_wstrQuery.end())
		&& ParseBool(*FindParam(request.m_wstrQuery, L"json"), false))
	{
		response.m_strContentType = "application/json";
		response.m_strBody = BuildJson(search_response, search_request);
	} else {
		response.m_strContentType = "text/html; charset=UTF-8";
		response.m_strBody = BuildResultsPage(request, search_response, nOffset, nCount,
											  nDefaultCount, sort, query_text);
	}
	return response;
}

}

struct HttpServer::Impl {
	HttpConfig m_Config;
	QueryService* m_pService = nullptr;
	Socket m_Listener;

	detail::AsyncAcceptWindow m_AcceptWindow;

	struct Session {
		std::string in;
		std::string out;
		std::string ip;
		SOCKET sock = INVALID_SOCKET;
		bool parsed = false;
		bool close_after_flush = false;
	};
	std::unordered_map<SOCKET, Session> m_Sessions;
	std::atomic<bool> m_bRunning{false};
	uint16_t m_ulBoundPort = 0;
	wstring m_wstrBoundAddress;

	Impl(HttpConfig cfg, QueryService& svc) : m_Config(std::move(cfg)), m_pService(&svc) {}

	bool Bind(int port, wstring* err)
	{
		m_Listener.close();
		Socket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (!socket.IsValid()) {
			if (err) {
				wchar_t wsa_buf[256]{};
				std::swprintf(wsa_buf, 256, L"socket failed %d", ::WSAGetLastError());
				*err = wsa_buf;
			}
			return false;
		}
		BOOL reuse = TRUE;
		::setsockopt(socket.get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
					 sizeof(reuse));

		wstring wstrBindIp = m_Config.bind_address;
		{
			const size_t nSep = wstrBindIp.find_first_of(L",; ");
			wstrBindIp = nSep == wstring::npos ? wstrBindIp : wstrBindIp.substr(0, nSep);
			const size_t nColon = wstrBindIp.rfind(L':');
			if (nColon != wstring::npos) {
				const int nBindPort = std::wcstol(wstrBindIp.c_str() + nColon + 1, nullptr, 10);
				wstrBindIp = wstrBindIp.substr(0, nColon);
				if (nBindPort > 0 && nBindPort <= 65535) {
					port = static_cast<uint16_t>(nBindPort);
				}
			}
		}
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_port = ::htons(static_cast<u_short>(port));
		const std::string bind_utf8 = WideToUtf8(wstrBindIp);
		if (wstrBindIp.empty() || wstrBindIp == L"0.0.0.0") {
			address.sin_addr.s_addr = INADDR_ANY;
		} else {
			address.sin_addr.s_addr = ::inet_addr(bind_utf8.c_str());
			if (address.sin_addr.s_addr == INADDR_NONE) {
				if (err) {
					*err = L"invalid bind address (IPv4 dotted quad expected)";
				}
				return false;
			}
		}
		if (::bind(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) !=
			0)
		{
			if (err) {
				wchar_t wsa_buf[256]{};
				std::swprintf(wsa_buf, 256, L"bind failed %d", ::WSAGetLastError());
				*err = wsa_buf;
			}
			return false;
		}
		if (::listen(socket.get(), SOMAXCONN) != 0) {
			if (err) {
				wchar_t wsa_buf[256]{};
				std::swprintf(wsa_buf, 256, L"listen failed %d", ::WSAGetLastError());
				*err = wsa_buf;
			}
			return false;
		}
		sockaddr_in actual{};
		int length = sizeof(actual);
		if (::getsockname(socket.get(), reinterpret_cast<sockaddr*>(&actual), &length) == 0) {
			m_ulBoundPort = ::ntohs(actual.sin_port);
			char text[32]{};
			std::snprintf(text, sizeof(text), "%u.%u.%u.%u", actual.sin_addr.s_addr & 0xff,
						  (actual.sin_addr.s_addr >> 8) & 0xff,
						  (actual.sin_addr.s_addr >> 16) & 0xff,
						  (actual.sin_addr.s_addr >> 24) & 0xff);
			m_wstrBoundAddress = Utf8ToWide(text);
		}
		m_Listener = std::move(socket);
		return true;
	}

	bool StartAcceptWindow()
	{
		std::function<void(int, int)> onEvent;
		auto onAccept = [this] { AcceptAllOnce(); };
		auto onClientEvent = [this](SOCKET client, int event, int error) {
			OnClientEvent(client, event, error);
		};
		return m_AcceptWindow.Start(m_Listener.get(), L"EVERYTHING_HTTP_SERVER", onAccept, onEvent,
									onClientEvent);
	}

	void AcceptAllOnce()
	{
		for (;;) {
			sockaddr_in peer{};
			int length = sizeof(peer);
			const SOCKET client =
				::accept(m_Listener.get(), reinterpret_cast<sockaddr*>(&peer), &length);
			if (client == INVALID_SOCKET) {
				const int code = ::WSAGetLastError();
				if (!m_bRunning.load()
					|| code == WSAEINTR
					|| code == WSAENOTSOCK
					|| code == WSAEWOULDBLOCK)
				{
					break;
				}
				break;
			}
			Session& session = m_Sessions[client];
			session.sock = client;
			session.ip = ClientIpOf(client);
			if (!m_AcceptWindow.RegisterClient(client)) {
				::closesocket(client);
				m_Sessions.erase(client);
			}
		}
	}

	void OnClientEvent(SOCKET client, int event, int error)
	{
		auto it = m_Sessions.find(client);
		if (it == m_Sessions.end()) {
			::closesocket(client);
			return;
		}
		Session& session = it->second;
		if (error != 0) {
			CloseSession(it);
			return;
		}

		if (event == FD_READ) {
			char buffer[4096];
			bool bEof = false;
			for (;;) {
				const int n = ::recv(client, buffer, sizeof(buffer), 0);
				if (n > 0) {
					session.in.append(buffer, static_cast<size_t>(n));
					if (session.in.size() > m_Config.max_request_bytes) {
						break;
					}
					continue;
				}
				if (n == 0) {
					bEof = true;
					break;
				}
				if (::WSAGetLastError() == WSAEWOULDBLOCK) {
					break;
				}
				CloseSession(it);
				return;
			}
			if (!session.parsed && session.in.find("\r\n\r\n") != std::string::npos) {
				session.parsed = true;
				BuildSessionResponse(session);
			} else if (!session.parsed && session.in.size() > m_Config.max_request_bytes) {
				HttpResponse too_large;
				too_large.m_nStatus = 413;
				too_large.m_strContentType = "text/html; charset=UTF-8";
				too_large.m_strBody = BuildErrorBody(413);
				too_large.m_bSimpleHeaders = true;
				too_large.m_bClose = true;
				session.parsed = true;
				session.out = BuildResponseBytes(too_large, false);
			}
			if (bEof) {
				session.close_after_flush = true;
			}
		} else if (event == FD_CLOSE) {
			session.close_after_flush = true;
		}
		FlushSession(it);
	}

	void BuildSessionResponse(Session& session)
	{
		HttpRequest request;
		HttpResponse error_response;
		const int parsed = ParseBufferedRequest(session.in, request, m_Config, error_response);
		if (parsed == 0) {
			return;
		}
		HttpResponse response;
		if (parsed < 0) {
			response = error_response;
		} else if (!ParseTarget(request, static_cast<int>(m_Config.max_request_bytes))) {
			response.m_nStatus = 400;
			response.m_strContentType = "text/html; charset=UTF-8";
			response.m_strBody = BuildErrorBody(400);
			response.m_bSimpleHeaders = true;
		} else if (request.m_strMethod != "GET") {

			response.m_nStatus = 400;
			response.m_strContentType = "text/html; charset=UTF-8";
			response.m_strBody = BuildErrorBody(400);
			response.m_bSimpleHeaders = true;
			if (!m_Config.header.empty()) {
				response.m_strRawExtraHeaders = WideToUtf8(m_Config.header);
			}
		} else {
			HttpLogLine(m_Config, session.sock, session.ip,
						request.m_strMethod + " " + request.m_strTarget);
			if (!CheckAuth(request, m_Config, response)) {
				HttpLogLine(m_Config, session.sock, session.ip,
							std::to_string(response.m_nStatus) + " " +
								HttpStatusText(response.m_nStatus));
			} else {
				response = HandleRoute(request, *m_pService, m_Config);
				if (!m_Config.header.empty()) {
					response.m_strRawExtraHeaders = WideToUtf8(m_Config.header);
				}
				HttpLogLine(m_Config, session.sock, session.ip,
							std::to_string(response.m_nStatus) + " " +
								HttpStatusText(response.m_nStatus));
			}
		}
		session.out = BuildResponseBytes(response, false);
		session.close_after_flush = true;
	}

	void FlushSession(std::unordered_map<SOCKET, Session>::iterator it)
	{
		const SOCKET client = it->first;
		Session& session = it->second;
		while (!session.out.empty()) {
			const int n =
				::send(client, session.out.data(), static_cast<int>(session.out.size()), 0);
			if (n > 0) {
				session.out.erase(0, static_cast<size_t>(n));
				continue;
			}
			if (n == SOCKET_ERROR && ::WSAGetLastError() == WSAEWOULDBLOCK) {
				return;
			}
			CloseSession(it);
			return;
		}
		if (session.parsed || session.close_after_flush) {
			CloseSession(it);
		}
	}

	void CloseSession(std::unordered_map<SOCKET, Session>::iterator it)
	{
		::closesocket(it->first);
		m_Sessions.erase(it);
	}

	void Stop()
	{
		if (!m_bRunning.exchange(false)) {
			m_Listener.close();
			return;
		}

		HttpLogLine(m_Config, INVALID_SOCKET, std::string(), "HTTP server offline.");
		m_Listener.ShutdownBoth();
		m_Listener.close();
		m_AcceptWindow.Stop();

		for (const auto& item : m_Sessions) {
			::shutdown(item.first, SD_BOTH);
		}
		for (const auto& item : m_Sessions) {
			::closesocket(item.first);
		}
		m_Sessions.clear();
	}
};

HttpServer::HttpServer(HttpConfig config, QueryService& service)
	: m_pImpl(std::make_unique<Impl>(std::move(config), service))
{}

HttpServer::~HttpServer()
{
	Stop();
}

bool HttpServer::Start(wstring* pErr)
{
	if (m_pImpl->m_bRunning.load()) {
		return true;
	}
	wstring wstrWinsockError;
	if (!detail::EnsureWinsock(&wstrWinsockError)) {
		if (pErr) {
			*pErr = wstrWinsockError;
		}
		return false;
	}
	wstring wstrFirstError;
	if (m_pImpl->Bind(m_pImpl->m_Config.port, &wstrFirstError)) {
		m_pImpl->m_bRunning.store(true);

		HttpLogLine(m_pImpl->m_Config, INVALID_SOCKET, std::string(), "HTTP server online.");
		if (!m_pImpl->StartAcceptWindow()) {
			if (pErr) {
				*pErr = L"listen window create failed";
			}
			m_pImpl->m_bRunning.store(false);
			m_pImpl->m_Listener.close();
			return false;
		}
		return true;
	}

	if (pErr) {
		*pErr = wstrFirstError;
	}
	return false;
}

void HttpServer::Stop()
{
	m_pImpl->Stop();
}

bool HttpServer::IsRunning() const
{
	return m_pImpl->m_bRunning.load();
}

uint16_t HttpServer::GetPort() const
{
	return m_pImpl->m_ulBoundPort;
}

}
