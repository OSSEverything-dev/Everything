#include "ev/ui.h"
#include "ev/util.h"

#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>
#include <cwchar>
#include <map>

namespace ev::ui {
namespace {

class IniFile {

	public:
	bool Load(const std::wstring& refPath)
	{
		std::string bytes;
		bool rwfu_ok = false;
		{
			HANDLE hRwfuRaw =
				::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
							  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (hRwfuRaw != INVALID_HANDLE_VALUE) {
				UniqueFile rwfu_file(hRwfuRaw);
				LARGE_INTEGER rwfu_size{};
				if (::GetFileSizeEx(rwfu_file.get(), &rwfu_size)) {
					if (rwfu_size.QuadPart <= 0 || rwfu_size.QuadPart > (16 << 20)) {
						bytes.clear();
						rwfu_ok = (rwfu_size.QuadPart == 0);
					} else {
						bytes.resize(static_cast<size_t>(rwfu_size.QuadPart));
						DWORD dwRwfuRead = 0;
						if (::ReadFile(rwfu_file.get(), bytes.data(),
									   static_cast<DWORD>(bytes.size()), &dwRwfuRead, nullptr))
						{
							bytes.resize(dwRwfuRead);
							if (bytes.size() >= 3
								&& static_cast<unsigned char>(bytes[0]) == 0xEF
								&& static_cast<unsigned char>(bytes[1]) == 0xBB
								&& static_cast<unsigned char>(bytes[2]) == 0xBF)
							{
								bytes.erase(0, 3);
							}
							rwfu_ok = true;
						}
					}
				}
			}
		}
		if (!rwfu_ok) {
			return false;
		}
		m_vecEntries.clear();
		size_t pos = 0;
		while (pos < bytes.size()) {
			size_t end = bytes.find('\n', pos);
			if (end == std::string::npos) {
				end = bytes.size();
			}
			std::string strLine = bytes.substr(pos, end - pos);
			pos = end + 1;
			if (!strLine.empty() && strLine.back() == '\r') {
				strLine.pop_back();
			}
			const std::wstring wstrWide = Utf8ToWide(strLine);
			std::wstring wstrTrimmed = wstrWide;
			TrimInPlace(wstrTrimmed);
			if (wstrTrimmed.empty() || wstrTrimmed[0] == L';' || wstrTrimmed[0] == L'#') {
				continue;
			}
			if (wstrTrimmed[0] == L'[') {
				continue;
			}
			const size_t nEq = wstrTrimmed.find(L'=');
			if (nEq == std::wstring::npos) {
				continue;
			}
			std::wstring wstrKey = wstrTrimmed.substr(0, nEq);
			TrimInPlace(wstrKey);
			std::wstring wstrValue = wstrTrimmed.substr(nEq + 1);
			TrimInPlace(wstrValue);
			Set(wstrKey, wstrValue);
		}
		return true;
	}

	bool Save(const std::wstring& path, const std::wstring& comment) const
	{
		std::string out;
		if (!comment.empty()) {
			out += WideToUtf8(comment);
		}
		out += "[Everything]\r\n";
		for (const auto& entry : m_vecEntries) {
			out += WideToUtf8(entry.first);
			out += '=';
			out += WideToUtf8(entry.second);
			out += "\r\n";
		}
		{
			const std::wstring wwfu_dir = path.substr(0, path.find_last_of(L"\\/"));
			if (!wwfu_dir.empty()) {
				::CreateDirectoryW(wwfu_dir.c_str(), nullptr);
			}
			HANDLE wwfu_raw = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
											FILE_ATTRIBUTE_NORMAL, nullptr);
			if (wwfu_raw == INVALID_HANDLE_VALUE) {
				return false;
			}
			UniqueFile wwfu_file(wwfu_raw);
			static const unsigned char kUtf8Bom[3] = {0xEF, 0xBB, 0xBF};
			DWORD dwWwfuWritten = 0;
			::WriteFile(wwfu_file.get(), kUtf8Bom, 3, &dwWwfuWritten, nullptr);
			if (!out.empty()) {
				::WriteFile(wwfu_file.get(), out.data(), static_cast<DWORD>(out.size()),
							&dwWwfuWritten, nullptr);
			}
			return true;
		}
	}

	bool Has(const std::wstring& key) const { return Find(key) != nullptr; }

	void Set(const std::wstring& refKey, const std::wstring& refValue)
	{
		for (auto& entry : m_vecEntries) {
			if (IEquals(entry.first, refKey)) {
				entry.second = refValue;
				return;
			}
		}
		m_vecEntries.emplace_back(refKey, refValue);
	}

	int GetInt(const std::wstring& key, int fallback) const
	{
		const std::wstring* found = Find(key);
		if (!found || found->empty()) {
			return fallback;
		}
		wchar_t* end = nullptr;
		const long value = std::wcstol(found->c_str(), &end, 10);
		if (end == found->c_str()) {
			return fallback;
		}
		return static_cast<int>(value);
	}

	bool GetBool(const std::wstring& key, bool fallback) const
	{
		const std::wstring* found = Find(key);
		if (!found || found->empty()) {
			return fallback;
		}
		if (IEquals(*found, L"true")) {
			return true;
		}
		if (IEquals(*found, L"false")) {
			return false;
		}
		return GetInt(key, fallback ? 1 : 0) != 0;
	}

	void SetInt(const std::wstring& refKey, int nValue) { Set(refKey, std::to_wstring(nValue)); }

	void SetBool(const std::wstring& refKey, bool bValue) { SetInt(refKey, bValue ? 1 : 0); }

	void GetIntArray(const std::wstring& key, int* values, int count) const
	{
		const std::wstring* found = Find(key);
		if (!found) {
			return;
		}
		size_t pos = 0;
		int index = 0;
		while (pos <= found->size() && index < count) {
			while (pos < found->size() && ((*found)[pos] == L' ' || (*found)[pos] == L'\t')) {
				++pos;
			}
			if (pos >= found->size()) {
				break;
			}
			size_t end = pos;
			while (end < found->size() && (*found)[end] != L' ' && (*found)[end] != L'\t') {
				++end;
			}
			const std::wstring token = found->substr(pos, end - pos);
			wchar_t* stop = nullptr;
			const long value = std::wcstol(token.c_str(), &stop, 10);
			if (stop != token.c_str()) {
				values[index++] = static_cast<int>(value);
			}
			pos = end;
		}
	}

	private:
	public:
	const std::wstring* Find(const std::wstring& key) const
	{
		for (const auto& entry : m_vecEntries) {
			if (IEquals(entry.first, key)) {
				return &entry.second;
			}
		}
		return nullptr;
	}

	std::vector<std::pair<std::wstring, std::wstring>> m_vecEntries;
};

std::vector<std::wstring> CsvSplit(const std::wstring& refLine)
{
	std::vector<std::wstring> fields;
	std::wstring current;
	bool quoted = false;
	for (size_t i = 0; i < refLine.size(); ++i) {
		const wchar_t c = refLine[i];
		if (quoted) {
			if (c == L'"') {
				if (i + 1 < refLine.size() && refLine[i + 1] == L'"') {
					current += L'"';
					++i;
				} else {
					quoted = false;
				}
			} else {
				current += c;
			}
		} else if (c == L'"') {
			quoted = true;
		} else if (c == L',') {
			fields.push_back(current);
			current.clear();
		} else {
			current += c;
		}
	}
	fields.push_back(current);
	return fields;
}

std::vector<std::vector<std::wstring>> ReadCsv(const std::wstring& refPath)
{
	std::vector<std::vector<std::wstring>> rows;
	std::string bytes;
	bool rwfu_ok = false;
	{
		HANDLE hRwfuRaw =
			::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
						  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hRwfuRaw != INVALID_HANDLE_VALUE) {
			UniqueFile rwfu_file(hRwfuRaw);
			LARGE_INTEGER rwfu_size{};
			if (::GetFileSizeEx(rwfu_file.get(), &rwfu_size)) {
				if (rwfu_size.QuadPart <= 0 || rwfu_size.QuadPart > (16 << 20)) {
					bytes.clear();
					rwfu_ok = (rwfu_size.QuadPart == 0);
				} else {
					bytes.resize(static_cast<size_t>(rwfu_size.QuadPart));
					DWORD dwRwfuRead = 0;
					if (::ReadFile(rwfu_file.get(), bytes.data(), static_cast<DWORD>(bytes.size()),
								   &dwRwfuRead, nullptr))
					{
						bytes.resize(dwRwfuRead);
						if (bytes.size() >= 3
							&& static_cast<unsigned char>(bytes[0]) == 0xEF
							&& static_cast<unsigned char>(bytes[1]) == 0xBB
							&& static_cast<unsigned char>(bytes[2]) == 0xBF)
						{
							bytes.erase(0, 3);
						}
						rwfu_ok = true;
					}
				}
			}
		}
	}
	if (!rwfu_ok) {
		return rows;
	}
	size_t pos = 0;
	while (pos < bytes.size()) {
		size_t end = bytes.find('\n', pos);
		if (end == std::string::npos) {
			end = bytes.size();
		}
		std::string strLine = bytes.substr(pos, end - pos);
		pos = end + 1;
		if (!strLine.empty() && strLine.back() == '\r') {
			strLine.pop_back();
		}
		if (strLine.empty()) {
			continue;
		}
		rows.push_back(CsvSplit(Utf8ToWide(strLine)));
	}
	return rows;
}

bool WriteCsv(const std::wstring& refPath, const std::vector<std::wstring>& refHeader,
			  const std::vector<std::vector<std::wstring>>& rows)
{
	std::string out;
	const auto emit = [&out](const std::vector<std::wstring>& fields) {
		for (size_t i = 0; i < fields.size(); ++i) {
			if (i) {
				out += ',';
			}

			std::wstring wstrCsvField = fields[i];
			if (wstrCsvField.find_first_of(L",\"\r\n") != std::wstring::npos) {
				std::wstring wstrCsvEscaped = L"";
				for (wchar_t csv_c : wstrCsvField) {
					if (csv_c == L'"') {
						wstrCsvEscaped += L'"';
					}
					wstrCsvEscaped += csv_c;
				}
				wstrCsvEscaped += L'"';
				wstrCsvField = wstrCsvEscaped;
			}
			out += WideToUtf8(wstrCsvField);
		}
		out += "\r\n";
	};
	emit(refHeader);
	for (const auto& row : rows) {
		emit(row);
	}
	{
		const std::wstring wstrWwfuDir = refPath.substr(0, refPath.find_last_of(L"\\/"));
		if (!wstrWwfuDir.empty()) {
			::CreateDirectoryW(wstrWwfuDir.c_str(), nullptr);
		}
		HANDLE hWwfuRaw = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
										FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hWwfuRaw == INVALID_HANDLE_VALUE) {
			return false;
		}
		UniqueFile wwfu_file(hWwfuRaw);
		static const unsigned char kUtf8Bom[3] = {0xEF, 0xBB, 0xBF};
		DWORD dwWwfuWritten = 0;
		::WriteFile(wwfu_file.get(), kUtf8Bom, 3, &dwWwfuWritten, nullptr);
		if (!out.empty()) {
			::WriteFile(wwfu_file.get(), out.data(), static_cast<DWORD>(out.size()), &dwWwfuWritten,
						nullptr);
		}
		return true;
	}
}

std::string WideToAnsiCsv(const std::wstring& refText)
{
	if (refText.empty()) {
		return std::string();
	}
	const int nBytes = ::WideCharToMultiByte(
		CP_ACP, 0, refText.data(), static_cast<int>(refText.size()), nullptr, 0, nullptr, nullptr);
	if (nBytes <= 0) {
		return std::string();
	}
	std::string out(static_cast<size_t>(nBytes), 0);
	::WideCharToMultiByte(CP_ACP, 0, refText.data(), static_cast<int>(refText.size()), out.data(),
						  nBytes, nullptr, nullptr);
	return out;
}

std::wstring CsvInstanceName(const std::wstring& refIniPath)
{
	const size_t slash = refIniPath.find_last_of(L"\\/");
	const std::wstring file =
		slash == std::wstring::npos ? refIniPath : refIniPath.substr(slash + 1);
	std::wstring stem = file;
	const size_t dot = stem.find_last_of(L'.');
	if (dot != std::wstring::npos) {
		stem = stem.substr(0, dot);
	}
	static const std::wstring kPrefix = L"Everything-";
	if (stem.rfind(kPrefix, 0) == 0) {
		return stem.substr(kPrefix.size());
	}
	return std::wstring();
}

std::wstring CsvPath(const std::wstring& refDir, const wchar_t* lpcwszBase,
					 const std::wstring& refInstance)
{
	std::wstring name = lpcwszBase;
	if (!refInstance.empty()) {
		name += L"-" + refInstance;
	}
	name += L".csv";
	return ev::core::PathJoin(refDir, name);
}

std::vector<std::vector<std::wstring>> ReadCsvCompat(const std::wstring& refPath)
{
	std::vector<std::vector<std::wstring>> rows;
	std::string bytes;
	HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
								 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return rows;
	}
	UniqueFile file(hFile);
	LARGE_INTEGER liSize{};
	if (!::GetFileSizeEx(file.get(), &liSize)) {
		return rows;
	}
	if (liSize.QuadPart <= 0 || liSize.QuadPart > (16 << 20)) {
		return rows;
	}
	bytes.resize(static_cast<size_t>(liSize.QuadPart));
	DWORD dwNRead = 0;
	if (!::ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &dwNRead, nullptr)) {
		return rows;
	}
	bytes.resize(dwNRead);
	std::wstring text;
	bool bUtf8 = false;
	size_t start = 0;
	if (bytes.size() >= 3
		&& static_cast<unsigned char>(bytes[0]) == 0xEF
		&& static_cast<unsigned char>(bytes[1]) == 0xBB
		&& static_cast<unsigned char>(bytes[2]) == 0xBF)
	{
		bUtf8 = true;
		start = 3;
	}
	if (bUtf8) {
		text = Utf8ToWide(bytes.substr(start));
	} else {
		const int nChars = ::MultiByteToWideChar(
			CP_ACP, 0, bytes.data() + start, static_cast<int>(bytes.size() - start), nullptr, 0);
		if (nChars > 0) {
			text.resize(static_cast<size_t>(nChars));
			::MultiByteToWideChar(CP_ACP, 0, bytes.data() + start,
								  static_cast<int>(bytes.size() - start), text.data(), nChars);
		}
	}
	size_t pos = 0;
	while (pos < text.size()) {
		size_t end = text.find(L'\n', pos);
		if (end == std::wstring::npos) {
			end = text.size();
		}
		std::wstring line = text.substr(pos, end - pos);
		pos = end + 1;
		if (!line.empty() && line.back() == L'\r') {
			line.pop_back();
		}
		if (line.empty()) {
			continue;
		}
		rows.push_back(CsvSplit(line));
	}
	return rows;
}

bool WriteCsvCompatAtomic(const std::wstring& refPath, const std::vector<std::wstring>& refHeader,
						  const std::vector<std::vector<std::wstring>>& rows,
						  const std::vector<int>& quote_mode)
{
	std::string out;
	const auto emit = [&out, &quote_mode](const std::vector<std::wstring>& fields) {
		for (size_t i = 0; i < fields.size(); ++i) {
			if (i) {
				out += ',';
			}
			const int mode = i < quote_mode.size() ? quote_mode[i] : 1;
			const bool bQuote = mode == 1 || (mode == 2 && !fields[i].empty());
			std::string cell = WideToAnsiCsv(fields[i]);
			if (bQuote) {
				std::string escaped;
				for (char c : cell) {
					if (c == '"') {
						escaped += '"';
					}
					escaped += c;
				}
				out += '"' + escaped + '"';
			} else {
				out += cell;
			}
		}
		out += "\r\n";
	};

	for (size_t i = 0; i < refHeader.size(); ++i) {
		if (i) {
			out += ',';
		}
		out += WideToAnsiCsv(refHeader[i]);
	}
	out += "\r\n";
	for (const auto& row : rows) {
		emit(row);
	}
	const std::wstring dir = refPath.substr(0, refPath.find_last_of(L"\\/"));
	if (!dir.empty()) {
		::CreateDirectoryW(dir.c_str(), nullptr);
	}
	const std::wstring tmp = refPath + L".tmp";
	HANDLE hFile = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								 FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	{
		UniqueFile file(hFile);
		DWORD dwNWritten = 0;
		if (!out.empty()
			&& (!::WriteFile(file.get(), out.data(), static_cast<DWORD>(out.size()),
										  &dwNWritten, nullptr)
			|| dwNWritten != out.size()))
		{
			return false;
		}
	}
	return ::MoveFileExW(tmp.c_str(), refPath.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

}

const wchar_t* ColumnTitle(Column column)
{
	switch (column) {
	case Column::Name:
		return L"Name";
	case Column::Path:
		return L"Path";
	case Column::Size:
		return L"Size";
	case Column::DateModified:
		return L"Date Modified";
	case Column::DateCreated:
		return L"Date Created";
	case Column::Attributes:
		return L"Attributes";
	case Column::Extension:
		return L"Extension";
	case Column::Type:
		return L"Type";
	case Column::RunCount:
		return L"Run Count";
	case Column::DateAccessed:
		return L"Date Accessed";
	case Column::DateRecentlyChanged:
		return L"Date Recently Changed";
	case Column::FileListFilename:
		return L"File List Filename";
	default:
		return L"";
	}
}

int SortColumnFromName(const std::wstring& refName)
{
	for (int i = 0; i < kColumnCount; ++i) {
		const wchar_t* pName = ColumnTitle(static_cast<Column>(i));
		if (pName && *pName && IEquals(refName, pName)) {
			return i;
		}
	}
	return -1;
}

const wchar_t* ColumnSortName(int nColumn)
{
	if (nColumn < 0 || nColumn >= kColumnCount) {
		return L"";
	}
	return ColumnTitle(static_cast<Column>(nColumn));
}

std::wstring MakeColumnIniKey(const std::wstring& wstrStem, const std::wstring& wstrSuffix)
{
	wchar_t buffer[256] = {};
	std::swprintf(buffer, std::size(buffer), L"%s_%s", wstrStem.c_str(), wstrSuffix.c_str());
	return buffer;
}

struct ColumnIniKey {
	Column m_Column;
	const wchar_t* m_pStem;
};
constexpr ColumnIniKey kColumnIniKeys[] = {
	{Column::Name, L"name"},
	{Column::Path, L"path"},
	{Column::Size, L"size"},
	{Column::Extension, L"extension"},
	{Column::Type, L"type"},
	{Column::DateModified, L"last_write_time"},
	{Column::DateCreated, L"creation_time"},
	{Column::DateAccessed, L"date_accessed"},
	{Column::Attributes, L"attribute"},
	{Column::DateRecentlyChanged, L"date_recently_changed"},
	{Column::RunCount, L"run_count"},
	{Column::FileListFilename, L"file_list_filename"},
};

int ColumnDefaultWidth(Column column, int nDpi)
{
	int base = 120;
	switch (column) {
	case Column::Name:
		base = 320;
		break;
	case Column::Path:
		base = 320;
		break;
	case Column::Size:
		base = 120;
		break;
	case Column::DateModified:
		base = 191;
		break;
	case Column::DateCreated:
		base = 191;
		break;
	case Column::Attributes:
		base = 87;
		break;
	case Column::Extension:
		base = 120;
		break;
	case Column::Type:
		base = 120;
		break;
	case Column::RunCount:
		base = 120;
		break;
	case Column::DateAccessed:
		base = 191;
		break;
	case Column::DateRecentlyChanged:
		base = 191;
		break;
	case Column::FileListFilename:
		base = 120;
		break;
	default:
		break;
	}
	if (nDpi <= 0) {
		nDpi = 96;
	}
	return ::MulDiv(base, nDpi, 96);
}

int ColumnIndexToSortCommand(int nColumn)
{
	switch (static_cast<Column>(nColumn)) {
	case Column::Name:
		return IDM_SORT_NAME;
	case Column::Path:
		return IDM_SORT_PATH;
	case Column::Size:
		return IDM_SORT_SIZE;
	case Column::DateModified:
		return IDM_SORT_DATE_MODIFIED;
	case Column::DateCreated:
		return IDM_SORT_DATE_CREATED;
	case Column::DateAccessed:
		return IDM_SORT_DATE_ACCESSED;
	case Column::DateRecentlyChanged:
		return IDM_SORT_DATE_RECENTLY_CHANGED;
	case Column::Attributes:
		return IDM_SORT_ATTRIBUTES;
	case Column::Extension:
		return IDM_SORT_EXTENSION;
	case Column::Type:
		return IDM_SORT_TYPE;
	case Column::RunCount:
		return IDM_SORT_RUN_COUNT;
	case Column::FileListFilename:
		return IDM_SORT_FILE_LIST_FILENAME;
	default:
		return 0;
	}
}

std::wstring FormatNumber(uint64_t ullValue)
{
	wchar_t digits[32] = {};
	std::swprintf(digits, std::size(digits), L"%llu", static_cast<unsigned long long>(ullValue));

	wchar_t thousand[8] = {};
	wchar_t decimal[8] = {};
	if (::GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, thousand,
						 static_cast<int>(std::size(thousand))) == 0)
	{
		thousand[0] = L',';
		thousand[1] = L'\0';
	}
	if (::GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, decimal,
						 static_cast<int>(std::size(decimal))) == 0)
	{
		decimal[0] = L'.';
		decimal[1] = L'\0';
	}

	NUMBERFMTW format{};
	format.NumDigits = 0;
	format.LeadingZero = 0;
	format.Grouping = 3;
	format.lpDecimalSep = decimal;
	format.lpThousandSep = thousand;
	format.NegativeOrder = 1;

	wchar_t out[64] = {};
	const int written = ::GetNumberFormatW(LOCALE_USER_DEFAULT, 0, digits, &format, out,
										   static_cast<int>(std::size(out)));
	if (written > 0) {
		return std::wstring(out, static_cast<size_t>(written - 1));
	}
	return digits;
}

std::wstring FormatSelectionStatus(uint64_t ullSelected, uint64_t ullTotal)
{
	if (ullSelected == 0) {

		return ullTotal == 1 ? std::wstring(L"1 object")
							 : FormatNumber(ullTotal) + std::wstring(L" objects");
	}
	if (ullSelected == ullTotal) {
		if (ullSelected == 1) {
			return L"1 object selected";
		}
		return FormatNumber(ullSelected) + L" objects selected";
	}
	if (ullSelected == 1 && ullTotal == 1) {
		return L"1 of 1 objects selected";
	}
	return FormatNumber(ullSelected) + L" of " + FormatNumber(ullTotal) + L" objects selected";
}

std::wstring Settings::DefaultDataDirectory()
{

	std::wstring exe_dir;
	{
		wchar_t ed_buffer[MAX_PATH * 2] = {};
		const DWORD dwEdN =
			::GetModuleFileNameW(nullptr, ed_buffer, static_cast<DWORD>(std::size(ed_buffer)));
		if (dwEdN != 0) {
			const std::wstring wstrEdPath = std::wstring(ed_buffer, dwEdN);
			const size_t nEdSlash = wstrEdPath.find_last_of(L"\\/");
			exe_dir =
				nEdSlash == std::wstring::npos ? std::wstring() : wstrEdPath.substr(0, nEdSlash);
		}
	}
	if (!exe_dir.empty()) {
		const std::wstring portable = ev::core::PathJoin(exe_dir, kIniFileName);
		if (::PathFileExistsW(portable.c_str())) {
			return exe_dir;
		}
	}
	wchar_t appdata[MAX_PATH * 2] = {};
	if (SUCCEEDED(::SHGetFolderPathW(nullptr, CSIDL_APPDATA | CSIDL_FLAG_CREATE, nullptr,
									 SHGFP_TYPE_CURRENT, appdata)))
	{
		return ev::core::PathJoin(appdata, L"Everything");
	}
	return exe_dir;
}

std::wstring Settings::DefaultIniPath()
{
	const std::wstring dir = DefaultDataDirectory();
	if (dir.empty()) {
		return kIniFileName;
	}
	const std::wstring candidate = ev::core::PathJoin(dir, kIniFileName);

	std::wstring exe_dir;
	{
		wchar_t ed_buffer[MAX_PATH * 2] = {};
		const DWORD dwEdN =
			::GetModuleFileNameW(nullptr, ed_buffer, static_cast<DWORD>(std::size(ed_buffer)));
		if (dwEdN != 0) {
			const std::wstring wstrEdPath = std::wstring(ed_buffer, dwEdN);
			const size_t nEdSlash = wstrEdPath.find_last_of(L"\\/");
			exe_dir =
				nEdSlash == std::wstring::npos ? std::wstring() : wstrEdPath.substr(0, nEdSlash);
		}
	}
	if (!exe_dir.empty() && exe_dir == dir) {
		return candidate;
	}
	return candidate;
}

std::vector<SearchEntry> DefaultFilters()
{
	std::vector<SearchEntry> out;
	auto add = [&out](const wchar_t* name, const wchar_t* search, const wchar_t* macro,
					  bool diacritics) {
		SearchEntry e;
		e.name = name;
		e.search = search;
		e.macro = macro;
		e.diacritics = diacritics;
		out.push_back(std::move(e));
	};
	add(L"Everything", L"", L"", false);
	add(L"Audio",
		L"ext:aac;ac3;aif;aifc;aiff;au;cda;dts;fla;flac;it;m1a;m2a;m3u;m4a;m4b;m4p;mid;midi;mka;mod;mp2;mp3;mpa;ogg;ra;rmi;snd;spc;umx;voc;wav;wma;xm",
		L"audio", true);
	add(L"Compressed",
		L"ext:7z;ace;arj;bz2;cab;gz;gzip;jar;r00;r01;r02;r03;r04;r05;r06;r07;r08;r09;r10;r11;r12;r13;r14;r15;r16;r17;r18;r19;r20;r21;r22;r23;r24;r25;r26;r27;r28;r29;rar;tar;tgz;z;zip",
		L"zip", true);
	add(L"Document",
		L"ext:c;chm;cpp;csv;cxx;doc;docm;docx;dot;dotm;dotx;h;hpp;htm;html;hxx;ini;java;lua;mht;mhtml;odt;pdf;potx;potm;ppam;ppsm;ppsx;pps;ppt;pptm;pptx;rtf;sldm;sldx;thmx;txt;vsd;wpd;wps;wri;xlam;xls;xlsb;xlsm;xlsx;xltm;xltx;xml",
		L"doc", true);
	add(L"Executable", L"ext:bat;cmd;exe;msi;msp;scr", L"exe", true);
	add(L"Folder", L"folder:", L"", true);
	add(L"Picture", L"ext:ani;bmp;gif;ico;jpe;jpeg;jpg;pcx;png;psd;tga;tif;tiff;webp;wmf", L"pic",
		true);
	add(L"Video",
		L"ext:3g2;3gp;3gp2;3gpp;amr;amv;asf;avi;bdmv;bik;d2v;divx;drc;dsa;dsm;dss;dsv;evo;f4v;flc;fli;flic;flv;hdmov;ifo;ivf;m1v;m2p;m2t;m2ts;m2v;m4v;mkv;mp2v;mp4;mp4v;mpe;mpeg;mpg;mpls;mpv2;mpv4;mov;mts;ogm;ogv;pss;pva;qt;ram;ratdvd;rm;rmm;rmvb;roq;rpm;smil;smk;swf;tp;tpr;ts;vob;vp6;webm;wm;wmp;wmv",
		L"video", true);
	return out;
}

void Settings::ApplyDefaults()
{
	*this = Settings{};
	filters = DefaultFilters();

	command_keys.clear();
	for (int command_id : KeyboardCommandIds()) {
		command_keys[command_id] = KeyboardCommandDefaultKeys(command_id);
	}
}

void Settings::Sanitize()
{
	const int dpi = 96;
	for (int i = 0; i < kColumnCount; ++i) {
		if (column_width[i] <= 0) {
			column_width[i] = ColumnDefaultWidth(static_cast<Column>(i), dpi);
		}
		if (column_width[i] > 4000) {
			column_width[i] = 4000;
		}
		if (column_pos[i] < 0) {
			column_pos[i] = i;
		}
	}
	for (int i = 0; i < kDefaultVisibleColumns; ++i) {
		column_visible[i] = true;
	}

	{
		int visible_count = 0;
		for (int i = 0; i < kColumnCount; ++i) {
			if (column_visible[i]) {
				++visible_count;
			}
		}
		bool used[kColumnCount] = {};
		bool bNeedFix = false;
		for (int i = 0; i < kColumnCount && !bNeedFix; ++i) {
			if (!column_visible[i]) {
				continue;
			}
			const int pos = column_pos[i];
			if (pos < 0 || pos >= visible_count || used[pos]) {
				bNeedFix = true;
			} else {
				used[pos] = true;
			}
		}
		if (bNeedFix && visible_count > 0) {

			bool assigned[kColumnCount] = {};
			for (int i = 0; i < kColumnCount; ++i) {
				used[i] = false;
			}
			for (int i = 0; i < kColumnCount; ++i) {
				if (!column_visible[i]) {
					continue;
				}
				const int pos = column_pos[i];
				if (pos >= 0 && pos < visible_count && !used[pos]) {
					used[pos] = true;
					assigned[i] = true;
				}
			}
			int next_free = 0;
			for (int i = 0; i < kColumnCount; ++i) {
				if (!column_visible[i] || assigned[i]) {
					continue;
				}
				while (next_free < visible_count && used[next_free]) {
					++next_free;
				}
				if (next_free >= visible_count) {
					break;
				}
				column_pos[i] = next_free;
				used[next_free] = true;
			}
		}
	}
	if (sort_column < 0 || sort_column >= kColumnCount) {
		sort_column = 0;
	}
	if (window_wide < 320) {
		window_wide = 320;
	}
	if (window_high < 200) {
		window_high = 200;
	}
	if (http_server_port <= 0 || http_server_port > 65535) {
		http_server_port = 80;
	}
	if (etp_server_port <= 0 || etp_server_port > 65535) {
		etp_server_port = 21;
	}

	if (last_options_page < 0 || last_options_page > 17) {
		last_options_page = 0;
	}
	if (search_history_sort < 0 || search_history_sort > 2) {
		search_history_sort = 0;
	}
	if (font_point_size != 0 && (font_point_size < 6 || font_point_size > 24)) {
		font_point_size = 0;
	}

	if (service_pipe_name.empty()) {
		service_pipe_name = kIpcPipeName;
	}
	while (search_history.size() > 64) {
		search_history.erase(search_history.begin());
	}
}

void Settings::AddSearchHistory(const std::wstring& refText)
{
	std::wstring value = refText;
	TrimInPlace(value);
	if (value.empty()) {
		return;
	}
	for (size_t i = 0; i < search_history.size(); ++i) {
		if (IEquals(search_history[i], value)) {
			search_history.erase(search_history.begin() + static_cast<std::ptrdiff_t>(i));
			break;
		}
	}
	search_history.insert(search_history.begin(), value);
	while (search_history.size() > 64) {
		search_history.pop_back();
	}

	std::wstring key = value;
	for (wchar_t& ch : key) {
		ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
	}
	uint64_t& date = search_history_meta[key].second;
	const uint32_t count = search_history_meta[key].first;
	FILETIME now{};
	::GetSystemTimeAsFileTime(&now);
	ULARGE_INTEGER ull{};
	ull.LowPart = now.dwLowDateTime;
	ull.HighPart = now.dwHighDateTime;
	search_history_meta[key] = {count + 1, ull.QuadPart};
	(void)date;
}

static std::wstring EncodeQuotedVolumeList(const std::vector<std::wstring>& values)
{
	std::wstring out;
	for (size_t i = 0; i < values.size(); ++i) {
		if (i) {
			out += L",";
		}
		out += L"\"";
		for (wchar_t ch : values[i]) {
			if (ch == L'\\') {
				out += L"\\\\";
			} else {
				out += ch;
			}
		}
		out += L"\"";
	}
	return out;
}

static std::vector<std::wstring> DecodeQuotedVolumeList(const std::wstring& text)
{
	std::vector<std::wstring> out;
	size_t i = 0;
	while (i < text.size()) {
		if (text[i] != L'"') {
			++i;
			continue;
		}
		++i;
		std::wstring item;
		while (i < text.size() && text[i] != L'"') {
			if (text[i] == L'\\' && i + 1 < text.size() && text[i + 1] == L'\\') {
				item += L'\\';
				i += 2;
			} else {
				item += text[i];
				++i;
			}
		}
		if (i < text.size()) {
			++i;
		}
		out.push_back(item);
	}
	return out;
}

static std::wstring EncodeIntList(const std::vector<int>& values)
{
	std::wstring out;
	for (size_t i = 0; i < values.size(); ++i) {
		if (i) {
			out += L",";
		}
		out += std::to_wstring(values[i]);
	}
	return out;
}

static std::vector<int> DecodeIntList(const std::wstring& text, int default_value)
{
	std::vector<int> out;
	size_t start = 0;
	while (start <= text.size()) {
		const size_t comma = text.find(L',', start);
		const std::wstring part =
			text.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
		if (!part.empty()) {
			wchar_t* end = nullptr;
			const long v = std::wcstol(part.c_str(), &end, 10);
			out.push_back((end && end != part.c_str()) ? static_cast<int>(v) : default_value);
		} else {
			out.push_back(default_value);
		}
		if (comma == std::wstring::npos) {
			break;
		}
		start = comma + 1;
	}
	if (text.empty()) {
		out.clear();
	}
	return out;
}

const wchar_t* const kItemStateNames[kItemStateCount] = {
	L"Normal",
	L"Highlighted",
	L"Current Sort",
	L"Current Sort (Highlighted)",
	L"Selected",
	L"Selected (Highlighted)",
	L"Inactive Selected",
	L"Inactive Selected (Highlighted)",
	L"Drop Target",
	L"Drop Target (Highlighted)",
	L"Mouseover",
	L"Mouseover (Highlighted)",
	L"Current Sort Mouseover",
	L"Current Sort Mouseover (Highlighted)",
	L"Alternate Row",
	L"Alternate Row (Highlighted)",
	L"Current Sort Alternate Row",
	L"Current Sort Alternate Row (Highlighted)",
	L"Hot",
	L"Hot (Highlighted)",
	L"Hot Selected",
	L"Hot Selected (Highlighted)",
	L"Hot Inactive Selected",
	L"Hot Inactive Selected (Highlighted)",
	L"Thumbnail Mouseover",
	L"Thumbnail Mouseover (Highlighted)",
};

const wchar_t* const kItemStatePrefixes[kItemStateCount] = {
	L"normal",						  L"highlighted",
	L"current_sort",				  L"current_sort_highlighted",
	L"selected",					  L"selected_highlighted",
	L"selected_inactive",			  L"selected_inactive_highlighted",
	L"drop_target",					  L"drop_target_highlighted",
	L"mouseover",					  L"mouseover_highlighted",
	L"mouseover_current_sort",		  L"mouseover_current_sort_highlighted",
	L"alternate_row",				  L"alternate_row_highlighted",
	L"current_sort_alternate_row",	  L"current_sort_alternate_row_highlighted",
	L"hot",							  L"hot_highlighted",
	L"selected_hot",				  L"selected_hot_highlighted",
	L"selected_inactive_hot",		  L"selected_inactive_hot_highlighted",
	L"thumbnail_mouseover",			  L"thumbnail_mouseover_highlighted",
};

namespace {

std::wstring ItemStateIniKey(size_t nIndex, const wchar_t* lpcwszSuffix)
{
	std::wstring key(kItemStatePrefixes[nIndex]);
	key += lpcwszSuffix;
	return key;
}

void LoadItemStateStyles(IniFile& refIni, Settings* pSettings)
{
	if (!pSettings) {
		return;
	}
	for (size_t i = 0; i < kItemStateCount; ++i) {
		ItemStateStyle& refStyle = pSettings->item_state[i];
		if (const std::wstring* pValue = refIni.Find(ItemStateIniKey(i, L"_foreground_color"))) {
			refStyle.foreground = *pValue;
		}
		if (const std::wstring* pValue = refIni.Find(ItemStateIniKey(i, L"_background_color"))) {
			refStyle.background = *pValue;
		}
		if (const std::wstring* pValue = refIni.Find(ItemStateIniKey(i, L"_bold"))) {
			const std::wstring& refText = *pValue;
			if (!refText.empty()) {
				refStyle.bold_custom = true;
				refStyle.bold = refText != L"0";
			}
		}
	}
}

void SaveItemStateStyles(IniFile& refIni, const Settings& refSettings)
{
	for (size_t i = 0; i < kItemStateCount; ++i) {
		const ItemStateStyle& refStyle = refSettings.item_state[i];
		refIni.Set(ItemStateIniKey(i, L"_foreground_color"), refStyle.foreground);
		refIni.Set(ItemStateIniKey(i, L"_background_color"), refStyle.background);
		refIni.Set(ItemStateIniKey(i, L"_bold"),
				   refStyle.bold_custom ? (refStyle.bold ? L"1" : L"0") : L"");
	}
}

} // namespace

bool ParseColorValue(const std::wstring& refText, COLORREF* pColor)
{
	if (!pColor) {
		return false;
	}
	const size_t nFirst = refText.find_first_not_of(L" \t");
	if (nFirst == std::wstring::npos || refText[nFirst] != L'#') {
		return false;
	}
	std::wstring digits = refText.substr(nFirst + 1);
	const size_t nLast = digits.find_last_not_of(L" \t");
	if (nLast == std::wstring::npos) {
		return false;
	}
	digits.resize(nLast + 1);
	auto hex = [](wchar_t ch) -> int {
		if (ch >= L'0' && ch <= L'9') {
			return static_cast<int>(ch - L'0');
		}
		if (ch >= L'a' && ch <= L'f') {
			return static_cast<int>(ch - L'a') + 10;
		}
		if (ch >= L'A' && ch <= L'F') {
			return static_cast<int>(ch - L'A') + 10;
		}
		return -1;
	};
	if (digits.size() != 3 && digits.size() != 6) {
		return false;
	}
	const size_t nStep = digits.size() / 3;
	int nPart[3] = {};
	for (size_t i = 0; i < 3; ++i) {
		const std::wstring part = digits.substr(i * nStep, nStep);
		int nValue = 0;
		for (wchar_t ch : part) {
			const int nDigit = hex(ch);
			if (nDigit < 0) {
				return false;
			}
			nValue = nValue * 16 + nDigit;
		}
		nPart[i] = nStep == 1 ? nValue * 17 : nValue;
	}
	*pColor = RGB(nPart[0], nPart[1], nPart[2]);
	return true;
}

bool Settings::Load(const std::wstring& refIniPath)
{

	const std::wstring saved_instance_name = instance_name;
	ApplyDefaults();
	instance_name = saved_instance_name;
	IniFile ini;
	const bool existed = ini.Load(refIniPath);

	window_x = ini.GetInt(L"window_x", window_x);
	window_y = ini.GetInt(L"window_y", window_y);
	window_wide = ini.GetInt(L"window_wide", window_wide);
	window_high = ini.GetInt(L"window_high", window_high);
	maximized = ini.GetBool(L"maximized", maximized);

	{
		const std::wstring* pSortName = ini.Find(L"sort");
		const int nParsed = pSortName ? SortColumnFromName(*pSortName) : -1;
		sort_column = (nParsed >= 0) ? nParsed : static_cast<int>(Column::RunCount);
		sort_ascending = ini.GetBool(L"sort_ascending", false);
	}

	bool has_legacy_column_keys = false;
	for (const auto& key : kColumnIniKeys) {
		const int index = static_cast<int>(key.m_Column);
		const std::wstring wstrStem = key.m_pStem;

		if (key.m_Column != Column::Name) {
			const std::wstring wstrVisibleKey = MakeColumnIniKey(wstrStem, L"column_visible");
			if (ini.Has(wstrVisibleKey)) {
				column_visible[index] = ini.GetBool(wstrVisibleKey, column_visible[index]);
				has_legacy_column_keys = true;
			}
		}
		const std::wstring pos_key = MakeColumnIniKey(wstrStem, L"column_pos");
		if (ini.Has(pos_key)) {
			column_pos[index] = ini.GetInt(pos_key, column_pos[index]);
			has_legacy_column_keys = true;
		}
		const std::wstring width_key = MakeColumnIniKey(wstrStem, L"column_width");
		if (ini.Has(width_key)) {
			column_width[index] = ini.GetInt(width_key, column_width[index]);
			has_legacy_column_keys = true;
		}
	}
	if (!has_legacy_column_keys) {

		ini.GetIntArray(L"column_width", column_width, kColumnCount);
		ini.GetIntArray(L"column_pos", column_pos, kColumnCount);

		{
			int gba_scratch[64] = {};
			const int nGbaN = kColumnCount < 64 ? kColumnCount : 64;
			ini.GetIntArray(L"column_visible", gba_scratch, nGbaN);
			for (int gba_i = 0; gba_i < nGbaN; ++gba_i) {
				column_visible[gba_i] = gba_scratch[gba_i] != 0;
			}
		}
	}
	auto_column_widths = ini.GetBool(L"auto_column_widths", auto_column_widths);

	query.match_case = ini.GetBool(L"match_case", query.match_case);
	query.match_whole_word = ini.GetBool(L"match_whole_word", query.match_whole_word);
	query.match_path = ini.GetBool(L"match_path", query.match_path);
	query.match_regex = ini.GetBool(L"match_regex", query.match_regex);
	query.match_diacritics = ini.GetBool(L"match_diacritics", query.match_diacritics);
	search_as_you_type = ini.GetBool(L"search_as_you_type", search_as_you_type);
	fast_ascii_search = ini.GetBool(L"fast_ascii_search", fast_ascii_search);
	match_path_when_search_contains_path_separator =
		ini.GetBool(L"match_path_when_search_contains_path_separator",
					match_path_when_search_contains_path_separator);
	match_whole_filename_when_using_wildcards =
		ini.GetBool(L"match_whole_filename_when_using_wildcards",
					match_whole_filename_when_using_wildcards);
	allow_literal_operators = ini.GetBool(L"allow_literal_operators", allow_literal_operators);
	allow_round_bracket_parenthesis =
		ini.GetBool(L"allow_round_bracket_parenthesis", allow_round_bracket_parenthesis);
	expand_environment_variables =
		ini.GetBool(L"expand_environment_variables", expand_environment_variables);
	convert_forward_slash_to_backslash =
		ini.GetBool(L"convert_forward_slash_to_backslash", convert_forward_slash_to_backslash);
	operator_precedence = ini.GetInt(L"operator_precedence", operator_precedence);

	run_history_enabled = ini.GetBool(L"run_history_enabled", run_history_enabled);
	run_history_keep_forever = ini.GetBool(L"run_history_keep_forever", run_history_keep_forever);
	run_history_days_to_keep = ini.GetInt(L"run_history_days_to_keep", run_history_days_to_keep);
	if (ini.Has(L"search_history_enabled")) {
		search_history_add = ini.GetBool(L"search_history_enabled", search_history_add);
	} else {
		search_history_add = ini.GetBool(L"search_history_add", search_history_add);
	}
	search_history_always_suggest =
		ini.GetBool(L"search_history_always_suggest", search_history_always_suggest);
	search_history_sort = ini.GetInt(L"search_history_sort", search_history_sort);

	new_window_key = ini.GetInt(L"new_window_key", new_window_key);
	show_window_key = ini.GetInt(L"show_window_key", show_window_key);
	toggle_window_key = ini.GetInt(L"toggle_window_key", toggle_window_key);

	command_keys.clear();
	for (int command_id : KeyboardCommandIds()) {
		const std::wstring key_name = KeyboardCommandIniKey(command_id);
		if (key_name.empty()) {
			continue;
		}
		const std::wstring default_value = KeyboardCommandDefaultKeys(command_id);

		command_keys[command_id] = default_value;
		const std::wstring* pValue = ini.Find(key_name);
		if (pValue) {
			command_keys[command_id] = *pValue;
		}
	}

	show_preview = ini.GetBool(L"preview_visible", show_preview);

	show_tray_icon = ini.GetBool(L"show_tray_icon", show_tray_icon);
	single_click_tray = ini.GetBool(L"single_click_tray", single_click_tray);
	minimize_to_tray = ini.GetBool(L"minimize_to_tray", minimize_to_tray);
	allow_multiple_windows_from_tray =
		ini.GetBool(L"allow_multiple_windows_from_tray", allow_multiple_windows_from_tray);
	run_in_background = ini.GetBool(L"run_in_background", run_in_background);
	allow_multiple_windows = ini.GetBool(L"allow_multiple_windows", allow_multiple_windows);
	select_search_on_mouse_click =
		ini.GetBool(L"select_search_on_mouse_click", select_search_on_mouse_click);
	focus_search_on_activate =
		ini.GetBool(L"focus_search_on_activate", focus_search_on_activate);
	single_click_open = ini.GetInt(L"single_click_open", single_click_open);
	underline_icon_titles = ini.GetInt(L"underline_icon_titles", underline_icon_titles);

	run_as_admin = ini.GetBool(L"run_as_admin", run_as_admin);
	check_for_updates_on_startup =
		ini.GetBool(L"check_for_updates_on_startup", check_for_updates_on_startup);

	language = ini.GetInt(L"language", language);
	window_title_format = (ini.Find(L"window_title_format") ? *ini.Find(L"window_title_format")
															: window_title_format);

	full_row_select = ini.GetBool(L"full_row_select", full_row_select);
	alternate_row = ini.GetBool(L"alternate_row_color",
								ini.GetBool(L"alternate_row", alternate_row));
	double_buffer = ini.GetBool(L"double_buffer", double_buffer);
	show_mouseover = ini.GetBool(L"show_mouseover", show_mouseover);
	show_highlighted_search_terms =
		ini.GetBool(L"show_highlighted_search_terms", show_highlighted_search_terms);
	show_number_of_results_with_selection =
		ini.GetBool(L"show_number_of_results_with_selection",
					show_number_of_results_with_selection);
	tooltips = ini.GetBool(L"tooltips", tooltips);
	update_display_after_scroll =
		ini.GetBool(L"update_display_after_scroll", update_display_after_scroll);
	size_format = ini.GetInt(L"size_format", size_format);
	alpha_select = ini.GetInt(L"alpha_select", alpha_select);
	font_point_size = ini.GetInt(L"result_list_font_size", font_point_size);
	font_face = (ini.Find(L"result_list_font") ? *ini.Find(L"result_list_font") : font_face);
	LoadItemStateStyles(ini, this);
	filters_visible = ini.GetBool(L"filters_visible", filters_visible);

	show_selected_item_in_statusbar =
		ini.GetBool(L"show_selected_item_in_statusbar", show_selected_item_in_statusbar);
	{
		const std::wstring* pFmt = ini.Find(L"statusbar_selected_item_format");
		statusbar_selected_item_format = pFmt ? *pFmt : std::wstring();
	}
	show_size_in_statusbar = ini.GetBool(L"show_size_in_statusbar", show_size_in_statusbar);
	{
		const std::wstring* pFmt = ini.Find(L"statusbar_size_format");
		statusbar_size_format = pFmt ? *pFmt : L"0";
	}
	filters_wide = ini.GetInt(L"filters_wide", filters_wide);
	last_options_page = ini.GetInt(L"last_options_page", last_options_page);

	index_size = ini.GetBool(L"index_size", index_size);
	index_folder_size = ini.GetBool(L"index_folder_size", index_folder_size);
	index_date_created = ini.GetBool(L"index_date_created", index_date_created);
	index_date_modified = ini.GetBool(L"index_date_modified", index_date_modified);
	index_date_accessed = ini.GetBool(L"index_date_accessed", index_date_accessed);
	index_attributes = ini.GetBool(L"index_attributes", index_attributes);
	index_recent_changes = ini.GetBool(L"index_recent_changes", index_recent_changes);
	db_location = (ini.Find(L"db_location") ? *ini.Find(L"db_location") : db_location);
	fast_size_sort = ini.GetBool(L"fast_size_sort", fast_size_sort);
	fast_date_created_sort = ini.GetBool(L"fast_date_created_sort", fast_date_created_sort);
	fast_date_modified_sort = ini.GetBool(L"fast_date_modified_sort", fast_date_modified_sort);
	fast_date_accessed_sort = ini.GetBool(L"fast_date_accessed_sort", fast_date_accessed_sort);
	fast_attributes_sort = ini.GetBool(L"fast_attributes_sort", fast_attributes_sort);
	fast_path_sort = ini.GetBool(L"fast_path_sort", fast_path_sort);
	fast_extension_sort = ini.GetBool(L"fast_extension_sort", fast_extension_sort);

	http_server_enabled = ini.GetBool(L"http_server_enabled", http_server_enabled);
	http_server_port = ini.GetInt(L"http_server_port", http_server_port);
	debug_api_enabled = ini.GetBool(L"debug_api_enabled", debug_api_enabled);
	debug_api_port = ini.GetInt(L"debug_api_port", debug_api_port);
	if (debug_api_port < 0 || debug_api_port > 65535) {
		debug_api_port = 17891;
	}
	http_server_username = (ini.Find(L"http_server_username") ? *ini.Find(L"http_server_username")
															  : http_server_username);
	http_server_password = (ini.Find(L"http_server_password") ? *ini.Find(L"http_server_password")
															  : http_server_password);
	http_server_allow_file_download =
		ini.GetBool(L"http_server_allow_file_download", http_server_allow_file_download);
	http_server_home =
		(ini.Find(L"http_server_home") ? *ini.Find(L"http_server_home") : http_server_home);

	etp_server_enabled = ini.GetBool(L"etp_server_enabled", etp_server_enabled);
	etp_server_port = ini.GetInt(L"etp_server_port", etp_server_port);
	etp_server_username = (ini.Find(L"etp_server_username") ? *ini.Find(L"etp_server_username")
															: etp_server_username);
	etp_server_password = (ini.Find(L"etp_server_password") ? *ini.Find(L"etp_server_password")
															: etp_server_password);
	etp_server_allow_file_download =
		ini.GetBool(L"etp_server_allow_file_download", etp_server_allow_file_download);
	etp_server_welcome_message =
		(ini.Find(L"etp_server_welcome_message") ? *ini.Find(L"etp_server_welcome_message")
												 : etp_server_welcome_message);

	const std::wstring folders_value =
		(ini.Find(L"folders") ? *ini.Find(L"folders") : std::wstring());
	if (!folders_value.empty()) {
		folders.clear();
		for (auto& item : Split(folders_value, L';')) {
			std::wstring wstrTrimmed = item;
			TrimInPlace(wstrTrimmed);
			if (!wstrTrimmed.empty()) {
				folders.push_back(wstrTrimmed);
			}
		}
	}
	const std::wstring exclude_files_value =
		(ini.Find(L"exclude_files") ? *ini.Find(L"exclude_files") : std::wstring());
	if (!exclude_files_value.empty()) {
		exclude_files.clear();
		for (auto& item : Split(exclude_files_value, L';')) {
			std::wstring trimmed = item;
			TrimInPlace(trimmed);
			if (!trimmed.empty()) {
				exclude_files.push_back(trimmed);
			}
		}
	}
	const std::wstring exclude_folders_value =
		(ini.Find(L"exclude_folders") ? *ini.Find(L"exclude_folders") : std::wstring());
	if (!exclude_folders_value.empty()) {
		exclude_folders.clear();
		for (auto& item : Split(exclude_folders_value, L';')) {
			std::wstring trimmed = item;
			TrimInPlace(trimmed);
			if (!trimmed.empty()) {
				exclude_folders.push_back(trimmed);
			}
		}
	}
	exclude_list_enabled = ini.GetBool(L"exclude_list_enabled", exclude_list_enabled);
	exclude_hidden_files_and_folders =
		ini.GetBool(L"exclude_hidden_files_and_folders", exclude_hidden_files_and_folders);
	exclude_system_files_and_folders =
		ini.GetBool(L"exclude_system_files_and_folders", exclude_system_files_and_folders);

	auto kAuto = [&](const wchar_t* key, bool& out) { out = ini.GetBool(key, out); };
	kAuto(L"auto_include_fixed_volumes", auto_include_fixed_volumes);
	kAuto(L"auto_include_removable_volumes", auto_include_removable_volumes);
	kAuto(L"auto_remove_offline_ntfs_volumes", auto_remove_offline_ntfs_volumes);
	kAuto(L"auto_remove_moved_ntfs_volumes", auto_remove_moved_ntfs_volumes);
	kAuto(L"auto_include_fixed_refs_volumes", auto_include_fixed_refs_volumes);
	kAuto(L"auto_include_removable_refs_volumes", auto_include_removable_refs_volumes);
	kAuto(L"auto_remove_offline_refs_volumes", auto_remove_offline_refs_volumes);
	kAuto(L"auto_remove_moved_refs_volumes", auto_remove_moved_refs_volumes);
	auto get_quoted = [&](const wchar_t* key, std::vector<std::wstring>& out) {
		if (const std::wstring* v = ini.Find(key)) {
			out = DecodeQuotedVolumeList(*v);
		}
	};
	auto get_ints = [&](const wchar_t* key, std::vector<int>& out, int def) {
		if (const std::wstring* v = ini.Find(key)) {
			out = DecodeIntList(*v, def);
		}
	};
	get_quoted(L"ntfs_volume_guids", ntfs_volume_guids);
	get_quoted(L"ntfs_volume_paths", ntfs_volume_paths);
	get_quoted(L"ntfs_volume_roots", ntfs_volume_roots);
	get_quoted(L"ntfs_volume_include_onlys", ntfs_volume_include_onlys);
	get_ints(L"ntfs_volume_includes", ntfs_volume_includes, 1);
	get_ints(L"ntfs_volume_monitors", ntfs_volume_monitors, 1);
	get_ints(L"ntfs_volume_load_recent_changes", ntfs_volume_load_recent_changes, 0);
	get_quoted(L"refs_volume_guids", refs_volume_guids);
	get_quoted(L"refs_volume_paths", refs_volume_paths);
	get_quoted(L"refs_volume_roots", refs_volume_roots);
	get_quoted(L"refs_volume_include_onlys", refs_volume_include_onlys);
	get_ints(L"refs_volume_includes", refs_volume_includes, 1);
	get_ints(L"refs_volume_monitors", refs_volume_monitors, 1);
	get_ints(L"refs_volume_load_recent_changes", refs_volume_load_recent_changes, 0);
	get_quoted(L"filelists", filelists);
	get_ints(L"filelist_monitor_changes", filelist_monitor_changes, 0);

	service_pipe_name =
		(ini.Find(L"service_pipe_name") ? *ini.Find(L"service_pipe_name") : service_pipe_name);
	service_allow_untrusted_connections =
		ini.GetBool(L"service_allow_untrusted_connections", service_allow_untrusted_connections);

	home_match_case = ini.GetInt(L"home_match_case", home_match_case);
	home_match_whole_word = ini.GetInt(L"home_match_whole_word", home_match_whole_word);
	home_match_path = ini.GetInt(L"home_match_path", home_match_path);
	home_match_diacritics = ini.GetInt(L"home_match_diacritics", home_match_diacritics);
	home_regex = ini.GetInt(L"home_regex", home_regex);
	home_custom = ini.GetInt(L"home_search", home_custom);
	home_filter = ini.GetInt(L"home_filter", home_filter);
	home_sort = ini.GetInt(L"home_sort", home_sort);
	home_view = ini.GetInt(L"home_view", home_view);
	home_index = ini.GetInt(L"home_index", home_index);
	if (const std::wstring* value = ini.Find(L"index_file_list")) {
		index_file_list = *value;
	}
	if (const std::wstring* value = ini.Find(L"index_etp_server")) {
		index_etp_server = *value;
	}
	index_link_type = ini.GetInt(L"index_link_type", index_link_type);
	if (const std::wstring* value = ini.Find(L"filter")) {
		filter = *value;
	}
	index = ini.GetInt(L"index", index);
	view = ini.GetInt(L"view", view);
	thumbnail_size = ini.GetInt(L"thumbnail_size", thumbnail_size);
	hide_results_when_search_is_empty =
		ini.GetBool(L"hide_empty_search_results", hide_results_when_search_is_empty);
	clear_selection_on_search =
		ini.GetBool(L"clear_selection_on_search", clear_selection_on_search);
	close_window_on_execute = ini.GetBool(L"close_on_execute", close_window_on_execute);
	open_path_with_double_click = ini.GetBool(L"double_click_path", open_path_with_double_click);
	auto_scroll_view = ini.GetBool(L"auto_scroll_view", auto_scroll_view);
	double_quote_copy_as_path =
		ini.GetBool(L"double_quote_copy_as_path", double_quote_copy_as_path);
	// These three are stored with a tri-state convention in Everything:
	// 0/1 = enabled, 2 = disabled.  0 is what older configs (including the
	// shipped defaults) contain, and Everything still shows the box checked.
	const auto load_tri_bool = [&ini](const wchar_t* key, bool bDefault) {
		return ini.GetInt(key, bDefault ? 1 : 2) != 2;
	};
	do_not_select_extension_when_renaming =
		load_tri_bool(L"rename_select_filepart_only", true);
	sort_date_descending_first = load_tri_bool(L"date_descending_first", true);
	sort_size_descending_first = load_tri_bool(L"size_descending_first", true);
	wrap_focus = ini.GetInt(L"wrap_focus", wrap_focus);
	load_icon_priority = ini.GetInt(L"load_icon_priority", load_icon_priority);
	load_thumbnail_priority = ini.GetInt(L"load_thumbnail_priority", load_thumbnail_priority);
	load_fileinfo_priority = ini.GetInt(L"load_fileinfo_priority", load_fileinfo_priority);
	context_menu_type = ini.GetInt(L"context_menu_type", context_menu_type);
	context_menu_shell_extensions =
		ini.GetInt(L"context_menu_shell_extensions", context_menu_shell_extensions);

	if (const std::wstring* value = ini.Find(L"search_command_prefix")) {
		if (!value->empty()) {
			search_command_prefix = *value;
		}
	}

	// Everything stores these under the *_command2 names; read those first and
	// fall back to the unsuffixed names written by older rebuilds.
	const auto load_command = [&ini](const wchar_t* primary, const wchar_t* legacy,
									 std::wstring* out) {
		if (const std::wstring* value = ini.Find(primary)) {
			*out = *value;
		} else if (const std::wstring* old = ini.Find(legacy)) {
			*out = *old;
		}
	};
	load_command(L"open_file_command2", L"open_file_command", &open_file_command);
	load_command(L"open_folder_command2", L"open_folder_command", &open_folder_command);
	load_command(L"open_path_command2", L"open_folder_path_command", &open_folder_path_command);
	load_command(L"explore_command2", L"explore_command", &explore_command);
	load_command(L"explore_path_command2", L"explore_path_command", &explore_path_command);

	for (int i = 0; i < 12; ++i) {
		wchar_t key[32] = {};
		std::swprintf(key, std::size(key), L"custom_verb%02d", i + 1);
		if (const std::wstring* value = ini.Find(key)) {
			custom_verb[i] = *value;
		}
	}

	const size_t do_slash = refIniPath.find_last_of(L"\\/");
	const std::wstring dir =
		do_slash == std::wstring::npos ? std::wstring() : refIniPath.substr(0, do_slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(refIniPath);
	bookmarks.clear();
	{
		std::vector<std::vector<std::wstring>> rows =
			ReadCsvCompat(CsvPath(dir, L"Bookmarks", instance));
		if (rows.empty()) {
			rows = ReadCsv(ev::core::PathJoin(dir, L"Bookmarks.csv"));
		}
		for (const auto& row : rows) {
			if (row.empty() || IEquals(row[0], L"Name") || IEquals(row[0], L"name")) {
				continue;
			}
			Bookmark entry;
			entry.name = row[0];
			if (row.size() >= 17) {
				auto flag = [&row](size_t i) { return row[i] == L"1" || IEquals(row[i], L"true"); };
				entry.case_sensitive = flag(1);
				entry.whole_word = flag(2);
				entry.path_match = flag(3);
				entry.diacritics = flag(4);
				entry.regex = flag(5);
				entry.sort = row[6];
				entry.descending = flag(7);
				entry.filter = row[8];
				entry.search = row[9];
				entry.index = ::_wtoi(row[10].c_str());
				entry.file_list = row[11];
				entry.host = row[12];
				entry.link_type = ::_wtoi(row[13].c_str());
				entry.macro = row[14];
				entry.key_text = row[15];
				entry.view = ::_wtoi(row[16].c_str());
			} else {
				if (row.size() > 1) {
					entry.search = row[1];
				}
				if (row.size() > 2) {
					entry.macro = row[2];
				}
			}
			if (!entry.name.empty()) {
				bookmarks.push_back(std::move(entry));
			}
		}
	}
	filters.clear();
	{
		std::vector<std::vector<std::wstring>> rows =
			ReadCsvCompat(CsvPath(dir, L"Filters", instance));
		if (rows.empty()) {
			rows = ReadCsvCompat(ev::core::PathJoin(dir, L"Filters.csv"));
		}
		for (const auto& row : rows) {
			if (row.empty() || IEquals(row[0], L"Name") || IEquals(row[0], L"name")) {
				continue;
			}
			FilterEntry entry;
			entry.name = row[0];
			if (row.size() >= 9) {
				auto flag = [&row](size_t i) { return row[i] == L"1" || IEquals(row[i], L"true"); };
				entry.case_sensitive = flag(1);
				entry.whole_word = flag(2);
				entry.path_match = flag(3);
				entry.diacritics = flag(4);
				entry.regex = flag(5);
				entry.search = row[6];
				entry.macro = row[7];
				entry.key_text = row[8];
			} else {
				if (row.size() > 1) {
					entry.search = row[1];
				}
				if (row.size() > 2) {
					entry.macro = row[2];
				}
			}
			if (!entry.name.empty()) {
				filters.push_back(std::move(entry));
			}
		}
		if (filters.empty()) {
			filters = DefaultFilters();
		}
	}

	search_history.clear();
	search_history_meta.clear();
	{
		std::vector<std::vector<std::wstring>> rows =
			ReadCsvCompat(CsvPath(dir, L"Search History", instance));
		if (rows.empty()) {
			for (const auto& row : ReadCsv(ev::core::PathJoin(dir, L"History.csv"))) {
				if (row.empty() || IEquals(row[0], L"search")) {
					continue;
				}
				if (!row[0].empty()) {
					search_history.push_back(row[0]);
				}
			}
		} else {
			for (const auto& row : rows) {
				if (row.empty() || IEquals(row[0], L"Search")) {
					continue;
				}
				if (row[0].empty()) {
					continue;
				}
				search_history.push_back(row[0]);
				if (row.size() >= 3) {
					std::wstring key = row[0];
					for (wchar_t& ch : key) {
						ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
					}
					search_history_meta[key] = {static_cast<uint32_t>(::_wtoi(row[1].c_str())),
												::_wcstoui64(row[2].c_str(), nullptr, 10)};
				}
			}
		}
	}
	while (search_history.size() > 64) {
		search_history.pop_back();
	}

	run_history.clear();
	{
		std::vector<std::vector<std::wstring>> rows =
			ReadCsvCompat(CsvPath(dir, L"Run History", instance));
		for (const auto& row : rows) {
			if (row.empty() || IEquals(row[0], L"Filename")) {
				continue;
			}
			if (row[0].empty()) {
				continue;
			}
			uint64_t date = row.size() >= 3 ? ::_wcstoui64(row[2].c_str(), nullptr, 10) : 0;
			uint32_t count = row.size() >= 2 ? static_cast<uint32_t>(::_wtoi(row[1].c_str())) : 0;
			run_history[row[0]] = {count, date};
		}

		if (!run_history_keep_forever && run_history_days_to_keep > 0) {
			FILETIME now_ft{};
			::GetSystemTimeAsFileTime(&now_ft);
			ULARGE_INTEGER now{};
			now.LowPart = now_ft.dwLowDateTime;
			now.HighPart = now_ft.dwHighDateTime;
			const uint64_t ullCutoff =
				now.QuadPart > static_cast<uint64_t>(run_history_days_to_keep) * 864000000000ull
					? now.QuadPart -
						  static_cast<uint64_t>(run_history_days_to_keep) * 864000000000ull
					: 0;
			for (auto it = run_history.begin(); it != run_history.end();) {

				if (it->second.second < ullCutoff) {
					it = run_history.erase(it);
				} else {
					++it;
				}
			}
		}
	}

	Sanitize();
	return existed;
}

bool Settings::Save(const std::wstring& ini_path) const
{
	IniFile ini;

	ini.Load(ini_path);
	ini.SetInt(L"window_x", window_x);
	ini.SetInt(L"window_y", window_y);
	ini.SetInt(L"window_wide", window_wide);
	ini.SetInt(L"window_high", window_high);
	ini.SetBool(L"maximized", maximized);

	ini.Set(L"sort", std::wstring(ColumnSortName(sort_column)));
	ini.SetBool(L"sort_ascending", sort_ascending);

	for (const auto& key : kColumnIniKeys) {
		const int index = static_cast<int>(key.m_Column);
		const std::wstring stem = key.m_pStem;
		if (key.m_Column != Column::Name) {
			ini.SetBool(MakeColumnIniKey(stem, L"column_visible"), column_visible[index]);
		}
		ini.SetInt(MakeColumnIniKey(stem, L"column_pos"), column_pos[index]);
		ini.SetInt(MakeColumnIniKey(stem, L"column_width"), column_width[index]);
	}
	ini.SetBool(L"auto_column_widths", auto_column_widths);

	ini.SetBool(L"match_case", query.match_case);
	ini.SetBool(L"match_whole_word", query.match_whole_word);
	ini.SetBool(L"match_path", query.match_path);
	ini.SetBool(L"match_regex", query.match_regex);
	ini.SetBool(L"match_diacritics", query.match_diacritics);
	ini.SetBool(L"search_as_you_type", search_as_you_type);
	ini.SetBool(L"fast_ascii_search", fast_ascii_search);
	ini.SetBool(L"match_path_when_search_contains_path_separator",
				match_path_when_search_contains_path_separator);
	ini.SetBool(L"match_whole_filename_when_using_wildcards",
				match_whole_filename_when_using_wildcards);
	ini.SetBool(L"allow_literal_operators", allow_literal_operators);
	ini.SetBool(L"allow_round_bracket_parenthesis", allow_round_bracket_parenthesis);
	ini.SetBool(L"expand_environment_variables", expand_environment_variables);
	ini.SetBool(L"convert_forward_slash_to_backslash", convert_forward_slash_to_backslash);
	ini.SetInt(L"operator_precedence", operator_precedence);
	ini.SetBool(L"search_history_enabled", search_history_add);
	ini.SetBool(L"run_history_enabled", run_history_enabled);
	ini.SetBool(L"run_history_keep_forever", run_history_keep_forever);
	ini.SetInt(L"run_history_days_to_keep", run_history_days_to_keep);
	ini.SetBool(L"search_history_always_suggest", search_history_always_suggest);
	ini.SetInt(L"search_history_sort", search_history_sort);

	ini.SetInt(L"new_window_key", new_window_key);
	ini.SetInt(L"show_window_key", show_window_key);
	ini.SetInt(L"toggle_window_key", toggle_window_key);

	for (int command_id : KeyboardCommandIds()) {
		const std::wstring key_name = KeyboardCommandIniKey(command_id);
		if (key_name.empty()) {
			continue;
		}
		const auto it = command_keys.find(command_id);
		ini.Set(key_name, it == command_keys.end() ? std::wstring() : it->second);
	}
	ini.SetBool(L"preview_visible", show_preview);

	ini.SetBool(L"show_tray_icon", show_tray_icon);
	ini.SetBool(L"single_click_tray", single_click_tray);
	ini.SetBool(L"minimize_to_tray", minimize_to_tray);
	ini.SetBool(L"allow_multiple_windows_from_tray", allow_multiple_windows_from_tray);
	ini.SetBool(L"run_in_background", run_in_background);
	ini.SetBool(L"allow_multiple_windows", allow_multiple_windows);
	ini.SetBool(L"select_search_on_mouse_click", select_search_on_mouse_click);
	ini.SetBool(L"focus_search_on_activate", focus_search_on_activate);
	ini.SetInt(L"single_click_open", single_click_open);
	ini.SetInt(L"underline_icon_titles", underline_icon_titles);

	ini.SetBool(L"run_as_admin", run_as_admin);
	ini.SetBool(L"check_for_updates_on_startup", check_for_updates_on_startup);

	ini.SetInt(L"language", language);
	ini.Set(L"window_title_format", window_title_format);

	ini.SetBool(L"full_row_select", full_row_select);
	ini.SetBool(L"alternate_row_color", alternate_row);
	ini.SetBool(L"double_buffer", double_buffer);
	ini.SetBool(L"show_mouseover", show_mouseover);
	ini.SetBool(L"show_highlighted_search_terms", show_highlighted_search_terms);
	ini.SetBool(L"show_number_of_results_with_selection",
				show_number_of_results_with_selection);
	ini.SetBool(L"tooltips", tooltips);
	ini.SetBool(L"update_display_after_scroll", update_display_after_scroll);
	ini.SetInt(L"size_format", size_format);
	ini.SetInt(L"alpha_select", alpha_select);
	ini.Set(L"result_list_font_size",
			font_point_size == 0 ? std::wstring() : std::to_wstring(font_point_size));
	ini.Set(L"result_list_font", font_face);
	SaveItemStateStyles(ini, *this);
	ini.SetBool(L"filters_visible", filters_visible);

	ini.SetBool(L"show_selected_item_in_statusbar", show_selected_item_in_statusbar);
	ini.Set(L"statusbar_selected_item_format", statusbar_selected_item_format);
	ini.SetBool(L"show_size_in_statusbar", show_size_in_statusbar);
	ini.Set(L"statusbar_size_format", statusbar_size_format);
	ini.SetInt(L"filters_wide", filters_wide);
	ini.SetInt(L"last_options_page", last_options_page);

	ini.SetBool(L"index_size", index_size);
	ini.SetBool(L"index_folder_size", index_folder_size);
	ini.SetBool(L"index_date_created", index_date_created);
	ini.SetBool(L"index_date_modified", index_date_modified);
	ini.SetBool(L"index_date_accessed", index_date_accessed);
	ini.SetBool(L"index_attributes", index_attributes);
	ini.SetBool(L"index_recent_changes", index_recent_changes);
	ini.Set(L"db_location", db_location);
	ini.SetBool(L"fast_size_sort", fast_size_sort);
	ini.SetBool(L"fast_date_created_sort", fast_date_created_sort);
	ini.SetBool(L"fast_date_modified_sort", fast_date_modified_sort);
	ini.SetBool(L"fast_date_accessed_sort", fast_date_accessed_sort);
	ini.SetBool(L"fast_attributes_sort", fast_attributes_sort);
	ini.SetBool(L"fast_path_sort", fast_path_sort);
	ini.SetBool(L"fast_extension_sort", fast_extension_sort);

	ini.SetBool(L"http_server_enabled", http_server_enabled);
	ini.SetInt(L"http_server_port", http_server_port);
	ini.SetBool(L"debug_api_enabled", debug_api_enabled);
	ini.SetInt(L"debug_api_port", debug_api_port);
	ini.Set(L"http_server_username", http_server_username);
	ini.Set(L"http_server_password", http_server_password);
	ini.SetBool(L"http_server_allow_file_download", http_server_allow_file_download);
	ini.Set(L"http_server_home", http_server_home);

	ini.SetBool(L"etp_server_enabled", etp_server_enabled);
	ini.SetInt(L"etp_server_port", etp_server_port);
	ini.Set(L"etp_server_username", etp_server_username);
	ini.Set(L"etp_server_password", etp_server_password);
	ini.SetBool(L"etp_server_allow_file_download", etp_server_allow_file_download);
	ini.Set(L"etp_server_welcome_message", etp_server_welcome_message);

	{
		std::wstring joined;
		for (const auto& folder : folders) {
			if (!joined.empty()) {
				joined += L';';
			}
			joined += folder;
		}
		ini.Set(L"folders", joined);
	}
	{
		std::wstring joined;
		for (const auto& pattern : exclude_files) {
			if (!joined.empty()) {
				joined += L';';
			}
			joined += pattern;
		}
		ini.Set(L"exclude_files", joined);
	}
	{
		std::wstring joined;
		for (const auto& pattern : exclude_folders) {
			if (!joined.empty()) {
				joined += L';';
			}
			joined += pattern;
		}
		ini.Set(L"exclude_folders", joined);
	}
	ini.SetBool(L"exclude_list_enabled", exclude_list_enabled);
	ini.SetBool(L"exclude_hidden_files_and_folders", exclude_hidden_files_and_folders);
	ini.SetBool(L"exclude_system_files_and_folders", exclude_system_files_and_folders);

	ini.SetBool(L"auto_include_fixed_volumes", auto_include_fixed_volumes);
	ini.SetBool(L"auto_include_removable_volumes", auto_include_removable_volumes);
	ini.SetBool(L"auto_remove_offline_ntfs_volumes", auto_remove_offline_ntfs_volumes);
	ini.SetBool(L"auto_remove_moved_ntfs_volumes", auto_remove_moved_ntfs_volumes);
	ini.SetBool(L"auto_include_fixed_refs_volumes", auto_include_fixed_refs_volumes);
	ini.SetBool(L"auto_include_removable_refs_volumes", auto_include_removable_refs_volumes);
	ini.SetBool(L"auto_remove_offline_refs_volumes", auto_remove_offline_refs_volumes);
	ini.SetBool(L"auto_remove_moved_refs_volumes", auto_remove_moved_refs_volumes);
	ini.Set(L"ntfs_volume_guids", EncodeQuotedVolumeList(ntfs_volume_guids));
	ini.Set(L"ntfs_volume_paths", EncodeQuotedVolumeList(ntfs_volume_paths));
	ini.Set(L"ntfs_volume_roots", EncodeQuotedVolumeList(ntfs_volume_roots));
	ini.Set(L"ntfs_volume_include_onlys", EncodeQuotedVolumeList(ntfs_volume_include_onlys));
	ini.Set(L"ntfs_volume_includes", EncodeIntList(ntfs_volume_includes));
	ini.Set(L"ntfs_volume_monitors", EncodeIntList(ntfs_volume_monitors));
	ini.Set(L"ntfs_volume_load_recent_changes", EncodeIntList(ntfs_volume_load_recent_changes));
	ini.Set(L"refs_volume_guids", EncodeQuotedVolumeList(refs_volume_guids));
	ini.Set(L"refs_volume_paths", EncodeQuotedVolumeList(refs_volume_paths));
	ini.Set(L"refs_volume_roots", EncodeQuotedVolumeList(refs_volume_roots));
	ini.Set(L"refs_volume_include_onlys", EncodeQuotedVolumeList(refs_volume_include_onlys));
	ini.Set(L"refs_volume_includes", EncodeIntList(refs_volume_includes));
	ini.Set(L"refs_volume_monitors", EncodeIntList(refs_volume_monitors));
	ini.Set(L"refs_volume_load_recent_changes", EncodeIntList(refs_volume_load_recent_changes));
	ini.Set(L"filelists", EncodeQuotedVolumeList(filelists));
	ini.Set(L"filelist_monitor_changes", EncodeIntList(filelist_monitor_changes));

	ini.Set(L"service_pipe_name", service_pipe_name == kIpcPipeName ? L"" : service_pipe_name);
	ini.SetBool(L"service_allow_untrusted_connections", service_allow_untrusted_connections);

	ini.Set(L"search_command_prefix", search_command_prefix == L"/" ? L"" : search_command_prefix);
	ini.Set(L"open_file_command2", open_file_command);
	ini.Set(L"open_folder_command2", open_folder_command);
	ini.Set(L"open_path_command2", open_folder_path_command);
	ini.Set(L"explore_command2", explore_command);
	ini.Set(L"explore_path_command2", explore_path_command);
	for (int i = 0; i < 12; ++i) {
		wchar_t key[32] = {};
		std::swprintf(key, std::size(key), L"custom_verb%02d", i + 1);
		ini.Set(key, custom_verb[i]);
	}

	static const wchar_t kComment[] =
		L"; Please make sure Everything is not running before modifying this file.\r\n";

	ini.SetInt(L"home_match_case", home_match_case);
	ini.SetInt(L"home_match_whole_word", home_match_whole_word);
	ini.SetInt(L"home_match_path", home_match_path);
	ini.SetInt(L"home_match_diacritics", home_match_diacritics);
	ini.SetInt(L"home_regex", home_regex);
	ini.SetInt(L"home_search", home_custom);
	ini.SetInt(L"home_filter", home_filter);
	ini.SetInt(L"home_sort", home_sort);
	ini.SetInt(L"home_view", home_view);
	ini.SetInt(L"home_index", home_index);
	ini.Set(L"index_file_list", index_file_list);
	ini.Set(L"index_etp_server", index_etp_server);
	ini.SetInt(L"index_link_type", index_link_type);
	ini.Set(L"filter", filter);
	ini.SetInt(L"index", index);
	ini.SetInt(L"view", view);
	ini.SetInt(L"thumbnail_size", thumbnail_size);
	ini.SetBool(L"hide_empty_search_results", hide_results_when_search_is_empty);
	ini.SetBool(L"clear_selection_on_search", clear_selection_on_search);
	ini.SetBool(L"close_on_execute", close_window_on_execute);
	ini.SetInt(L"double_click_path", open_path_with_double_click ? 1 : 0);
	ini.SetBool(L"auto_scroll_view", auto_scroll_view);
	ini.SetBool(L"double_quote_copy_as_path", double_quote_copy_as_path);
	const auto save_tri_bool = [&ini](const wchar_t* key, bool bValue) {
		// Everything stores 0 for the enabled state and 2 for disabled.
		ini.SetInt(key, bValue ? 0 : 2);
	};
	save_tri_bool(L"rename_select_filepart_only", do_not_select_extension_when_renaming);
	save_tri_bool(L"date_descending_first", sort_date_descending_first);
	save_tri_bool(L"size_descending_first", sort_size_descending_first);
	ini.SetInt(L"wrap_focus", wrap_focus);
	ini.SetInt(L"load_icon_priority", load_icon_priority);
	ini.SetInt(L"load_thumbnail_priority", load_thumbnail_priority);
	ini.SetInt(L"load_fileinfo_priority", load_fileinfo_priority);
	ini.SetInt(L"context_menu_type", context_menu_type);
	ini.SetInt(L"context_menu_shell_extensions", context_menu_shell_extensions);
	bool ok = ini.Save(ini_path, kComment);
	const size_t do_slash = ini_path.find_last_of(L"\\/");
	const std::wstring dir =
		do_slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, do_slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(ini_path);
	const auto b2s = [](bool b) { return std::wstring(b ? L"1" : L"0"); };
	const auto n2s = [](int n) { return std::to_wstring(n); };

	if (bookmarks_dirty) {
		ok = SaveBookmarksCsv(ini_path) && ok;
	}
	if (filters_dirty) {
		ok = SaveFiltersCsv(ini_path) && ok;
	}

	if (!search_history.empty()) {
		std::vector<std::vector<std::wstring>> rows;
		rows.reserve(search_history.size());
		for (const auto& entry : search_history) {
			std::wstring key = entry;
			for (wchar_t& ch : key) {
				ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
			}
			uint32_t count = 0;
			uint64_t date = 0;
			const auto it = search_history_meta.find(key);
			if (it != search_history_meta.end()) {
				count = it->second.first;
				date = it->second.second;
			}
			rows.push_back({entry, std::to_wstring(count), std::to_wstring(date)});
		}
		const std::vector<std::wstring> header = {L"Search", L"Search Count", L"Last Search Date"};
		const std::vector<int> quote_mode = {1, 0, 0};
		ok = WriteCsvCompatAtomic(CsvPath(dir, L"Search History", instance), header, rows,
								  quote_mode)
			&& ok;
	}
	return ok;
}

bool Settings::SaveBookmarksCsv(const std::wstring& ini_path) const
{

	const size_t slash = ini_path.find_last_of(L"\\/");
	const std::wstring dir =
		slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(ini_path);
	const auto b2s = [](bool b) { return std::wstring(b ? L"1" : L"0"); };
	const auto n2s = [](int n) { return std::to_wstring(n); };
	std::vector<std::vector<std::wstring>> rows;
	rows.reserve(bookmarks.size());
	for (const auto& entry : bookmarks) {
		rows.push_back({entry.name, b2s(entry.case_sensitive), b2s(entry.whole_word),
						b2s(entry.path_match), b2s(entry.diacritics), b2s(entry.regex), entry.sort,
						b2s(entry.descending), entry.filter, entry.search, n2s(entry.index),
						entry.file_list, entry.host, n2s(entry.link_type), entry.macro,
						entry.key_text, n2s(entry.view)});
	}
	const std::vector<std::wstring> header = {
		L"Name", L"Case",		L"Whole Word", L"Path",	  L"Diacritic", L"Regex",
		L"Sort", L"Descending", L"Filter",	   L"Search", L"Index",		L"File List",
		L"Host", L"Link Type",	L"Macro",	   L"Key",	  L"View"};
	const std::vector<int> quote_mode = {1, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 1, 0, 2, 0, 0};
	return WriteCsvCompatAtomic(CsvPath(dir, L"Bookmarks", instance), header, rows, quote_mode);
}

bool Settings::SaveFiltersCsv(const std::wstring& ini_path) const
{

	const size_t slash = ini_path.find_last_of(L"\\/");
	const std::wstring dir =
		slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(ini_path);
	const auto b2s = [](bool b) { return std::wstring(b ? L"1" : L"0"); };
	std::vector<std::vector<std::wstring>> rows;
	rows.reserve(filters.size());
	for (const auto& entry : filters) {
		rows.push_back({entry.name, b2s(entry.case_sensitive), b2s(entry.whole_word),
						b2s(entry.path_match), b2s(entry.diacritics), b2s(entry.regex),
						entry.search, entry.macro, entry.key_text});
	}
	const std::vector<std::wstring> header = {L"Name",	 L"Case",		L"Whole Word",
											  L"Path",	 L"Diacritics", L"Regex",
											  L"Search", L"Macro",		L"Key"};
	const std::vector<int> quote_mode = {1, 0, 0, 0, 0, 0, 1, 2, 0};
	return WriteCsvCompatAtomic(CsvPath(dir, L"Filters", instance), header, rows, quote_mode);
}

bool Settings::SaveRunHistoryCsv(const std::wstring& ini_path)
{

	if (!run_history_enabled) {
		return true;
	}
	if (!run_history_dirty) {
		return true;
	}
	if (run_history.empty()) {
		run_history_dirty = false;
		return true;
	}
	const size_t slash = ini_path.find_last_of(L"\\/");
	const std::wstring dir =
		slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(ini_path);
	std::vector<std::vector<std::wstring>> rows;
	rows.reserve(run_history.size());
	for (const auto& entry : run_history) {
		rows.push_back({entry.first, std::to_wstring(entry.second.first),
						std::to_wstring(entry.second.second)});
	}
	const std::vector<std::wstring> header = {L"Filename", L"Run Count", L"Last Run Date"};
	const std::vector<int> quote_mode = {1, 0, 0};
	const bool ok =
		WriteCsvCompatAtomic(CsvPath(dir, L"Run History", instance), header, rows, quote_mode);
	if (ok) {
		run_history_dirty = false;
	}
	return ok;
}

bool Settings::EnsureDataFiles(const std::wstring& ini_path)
{
	const size_t slash = ini_path.find_last_of(L"\\/");
	const std::wstring dir =
		slash == std::wstring::npos ? std::wstring() : ini_path.substr(0, slash);
	const std::wstring instance =
		!instance_name.empty() ? instance_name : CsvInstanceName(ini_path);
	const auto missing = [](const std::wstring& path) {
		return ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
	};

	bool ok = true;
	if (missing(CsvPath(dir, L"Bookmarks", instance))) {
		ok = SaveBookmarksCsv(ini_path) && ok;
	}
	if (missing(CsvPath(dir, L"Filters", instance))) {
		ok = SaveFiltersCsv(ini_path) && ok;
	}

	const std::wstring history_path = CsvPath(dir, L"Search History", instance);
	if (missing(history_path)) {
		std::vector<std::vector<std::wstring>> rows;
		rows.reserve(search_history.size());
		for (const auto& entry : search_history) {
			std::wstring key = entry;
			for (wchar_t& ch : key) {
				ch = static_cast<wchar_t>(::towlower(static_cast<wint_t>(ch)));
			}
			uint32_t count = 0;
			uint64_t date = 0;
			const auto it = search_history_meta.find(key);
			if (it != search_history_meta.end()) {
				count = it->second.first;
				date = it->second.second;
			}
			rows.push_back({entry, std::to_wstring(count), std::to_wstring(date)});
		}
		const std::vector<std::wstring> header = {L"Search", L"Search Count",
												  L"Last Search Date"};
		const std::vector<int> quote_mode = {1, 0, 0};
		ok = WriteCsvCompatAtomic(history_path, header, rows, quote_mode) && ok;
	}

	if (run_history_enabled) {
		const std::wstring run_path = CsvPath(dir, L"Run History", instance);
		if (missing(run_path)) {
			std::vector<std::vector<std::wstring>> rows;
			rows.reserve(run_history.size());
			for (const auto& entry : run_history) {
				rows.push_back({entry.first, std::to_wstring(entry.second.first),
								std::to_wstring(entry.second.second)});
			}
			const std::vector<std::wstring> header = {L"Filename", L"Run Count",
													  L"Last Run Date"};
			const std::vector<int> quote_mode = {1, 0, 0};
			ok = WriteCsvCompatAtomic(run_path, header, rows, quote_mode) && ok;
		}
	}
	return ok;
}

void IniSetString(const std::wstring& refPath, const wchar_t* lpcwszKey,
				  const std::wstring& refValue)
{
	IniFile ini;
	ini.Load(refPath);
	ini.Set(lpcwszKey, refValue);
	ini.Save(refPath, L"");
}

}
