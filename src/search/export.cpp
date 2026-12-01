#include "ev/search.h"

#include <cstdio>
#include <cwchar>
#include <set>

namespace ev::search {
namespace {

constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";

uint64_t FileTimeTicks(int64_t ullUnixSeconds)
{
	if (ullUnixSeconds <= -11644473600ll) {
		return 0;
	}
	return static_cast<uint64_t>(ullUnixSeconds + 11644473600ll) * 10000000ull;
}

bool EfuUnknownSize(const FileEntry& entry)
{
	if (entry.size == 0xFFFFFFFFFFFFFFFFull) {
		return true;
	}
	return entry.is_folder && entry.size == 0;
}

wstring JsonType(const FileEntry& entry)
{
	return entry.is_folder ? L"folder" : L"file";
}

}

std::string ExportResults(const vector<const FileEntry*>& refResults, ExportFormat format)
{
	return ExportResults(refResults, format, static_cast<uint64_t>(refResults.size()));
}

std::string ExportResults(const vector<const FileEntry*>& refResults, ExportFormat format,
						  uint64_t ullTotalResults)
{
	string strOut;
	switch (format) {
	case ExportFormat::Txt:
		for (const FileEntry* entry : refResults) {
			if (!entry) {
				continue;
			}

			wstring full = FullPath(*entry);
			{
				const std::wstring_view wstrPathView = entry->path.view();
				const std::wstring_view wstrNameView = entry->name.view();
				if (wstrPathView.size() == 2
					&& wstrPathView[1] == L':'
					&& wstrNameView.size() == 2
					&& ::_wcsnicmp(wstrNameView.data(), wstrPathView.data(), 2) == 0)
				{
					full.assign(wstrPathView.data(), wstrPathView.size());
				}
			}
			strOut += WideToUtf8(full);
			strOut += "\r\n";
		}
		return strOut;

	case ExportFormat::Efu: {

		strOut.reserve(refResults.size() * 80 + 96);
		strOut += "Filename,Size,Date Modified,Date Created,Attributes\r\n";
		for (const FileEntry* entry : refResults) {
			if (!entry) {
				continue;
			}
			{
				const std::string efu_utf8 = WideToUtf8(FullPath(*entry));
				std::string strEfuQ;
				strEfuQ.reserve(efu_utf8.size() + 2);
				strEfuQ.push_back('"');
				for (char c : efu_utf8) {
					if (c == '"') {
						strEfuQ.push_back('"');
					}
					strEfuQ.push_back(c);
				}
				strEfuQ.push_back('"');
				strOut += strEfuQ;
			}
			strOut += ',';
			if (!EfuUnknownSize(*entry)) {
				strOut += std::to_string(entry->size);
			}
			strOut += ',';
			if (entry->date_modified_raw != 0) {
				strOut += std::to_string(entry->date_modified_raw);
			} else if (entry->date_modified != 0) {
				strOut += std::to_string(FileTimeTicks(entry->date_modified));
			}
			strOut += ',';
			if (entry->date_created != 0) {
				strOut += std::to_string(FileTimeTicks(entry->date_created));
			}
			strOut += ',';
			{
				wchar_t wszAryAttrBuf[16]{};
				std::swprintf(wszAryAttrBuf, 16, L"%u", entry->attributes);
				strOut += WideToUtf8(wszAryAttrBuf);
			}
			strOut += "\r\n";
		}
		return strOut;
	}

	case ExportFormat::Csv: {
		strOut.reserve(refResults.size() * 96 + 128);
		strOut += kUtf8Bom;
		strOut += "name,path,size,date_modified,date_created,attributes\r\n";
		for (const FileEntry* entry : refResults) {
			if (!entry) {
				continue;
			}
			{
				const string cq_utf8 = WideToUtf8(entry->name);
				bool bCqNeeds = false;
				for (char c : cq_utf8) {
					if (c == ',' || c == '"' || c == '\n' || c == '\r') {
						bCqNeeds = true;
						break;
					}
				}
				if (!bCqNeeds) {
					strOut += cq_utf8;
				} else {
					string strCqOut;
					strCqOut.reserve(cq_utf8.size() + 2);
					strCqOut.push_back('"');
					for (char c : cq_utf8) {
						if (c == '"') {
							strCqOut.push_back('"');
						}
						strCqOut.push_back(c);
					}
					strCqOut.push_back('"');
					strOut += strCqOut;
				}
			}
			strOut += ',';
			{
				const string cq_utf8 = WideToUtf8(entry->path);
				bool bCqNeeds = false;
				for (char c : cq_utf8) {
					if (c == ',' || c == '"' || c == '\n' || c == '\r') {
						bCqNeeds = true;
						break;
					}
				}
				if (!bCqNeeds) {
					strOut += cq_utf8;
				} else {
					string strCqOut;
					strCqOut.reserve(cq_utf8.size() + 2);
					strCqOut.push_back('"');
					for (char c : cq_utf8) {
						if (c == '"') {
							strCqOut.push_back('"');
						}
						strCqOut.push_back(c);
					}
					strCqOut.push_back('"');
					strOut += strCqOut;
				}
			}
			strOut += ',';
			strOut += std::to_string(entry->size);
			strOut += ',';
			strOut += WideToUtf8(FormatLocalDateTime(entry->date_modified));
			strOut += ',';
			strOut += WideToUtf8(FormatLocalDateTime(entry->date_created));
			strOut += ',';
			{
				wchar_t wszAryAttrBuf[16]{};
				std::swprintf(wszAryAttrBuf, 16, L"%u", entry->attributes);
				strOut += WideToUtf8(wszAryAttrBuf);
			}
			strOut += "\r\n";
		}
		return strOut;
	}

	case ExportFormat::Json: {
		strOut.reserve(refResults.size() * 160 + 64);
		strOut += "{\"totalResults\":";
		strOut += std::to_string(ullTotalResults);
		strOut += ",\"results\":[";
		bool bFirst = true;
		for (const FileEntry* entry : refResults) {
			if (!entry) {
				continue;
			}
			if (!bFirst) {
				strOut += ',';
			}
			bFirst = false;
			strOut += "{\"type\":\"";
			strOut += WideToUtf8(JsonType(*entry));
			strOut += "\",\"name\":\"";
			{
				const string aje_utf8 = WideToUtf8(entry->name);
				char cAryAjeHex[8];
				for (unsigned char c : aje_utf8) {
					switch (c) {
					case '"':
						strOut += "\\\"";
						break;
					case '\\':
						strOut += "\\\\";
						break;
					case '\b':
						strOut += "\\b";
						break;
					case '\f':
						strOut += "\\f";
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
						if (c < 0x20) {
							std::snprintf(cAryAjeHex, sizeof(cAryAjeHex), "\\u%04x",
										  static_cast<unsigned>(c));
							strOut += cAryAjeHex;
						} else {
							strOut.push_back(static_cast<char>(c));
						}
					}
				}
			}
			strOut += "\",\"path\":\"";
			{
				const string aje_utf8 = WideToUtf8(entry->path);
				char cAryAjeHex[8];
				for (unsigned char c : aje_utf8) {
					switch (c) {
					case '"':
						strOut += "\\\"";
						break;
					case '\\':
						strOut += "\\\\";
						break;
					case '\b':
						strOut += "\\b";
						break;
					case '\f':
						strOut += "\\f";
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
						if (c < 0x20) {
							std::snprintf(cAryAjeHex, sizeof(cAryAjeHex), "\\u%04x",
										  static_cast<unsigned>(c));
							strOut += cAryAjeHex;
						} else {
							strOut.push_back(static_cast<char>(c));
						}
					}
				}
			}
			strOut += "\",\"size\":";
			strOut += std::to_string(entry->size);
			strOut += ",\"date_modified\":\"";
			{
				const int64_t iso_secs = entry->date_modified;
				SYSTEMTIME iso_st{};
				bool bIsoOk = false;
				if (iso_secs >= -11644473600ll) {
					const uint64_t iso_ticks =
						static_cast<uint64_t>(iso_secs + 11644473600ll) * 10000000ull;
					FILETIME iso_ft{};
					iso_ft.dwLowDateTime = static_cast<DWORD>(iso_ticks & 0xffffffffull);
					iso_ft.dwHighDateTime = static_cast<DWORD>(iso_ticks >> 32);
					bIsoOk = ::FileTimeToSystemTime(&iso_ft, &iso_st) != FALSE;
				}
				wstring wstrIsoText = L"1970-01-01T00:00:00Z";
				if (bIsoOk) {
					wchar_t wszAryIsoBuf[32]{};
					swprintf(wszAryIsoBuf, 32, L"%04u-%02u-%02uT%02u:%02u:%02uZ", iso_st.wYear,
							 iso_st.wMonth, iso_st.wDay, iso_st.wHour, iso_st.wMinute,
							 iso_st.wSecond);
					wstrIsoText = wszAryIsoBuf;
				}
				{
					const string aje_utf8 = WideToUtf8(wstrIsoText);
					char cAryAjeHex[8];
					for (unsigned char c : aje_utf8) {
						switch (c) {
						case '"':
							strOut += "\\\"";
							break;
						case '\\':
							strOut += "\\\\";
							break;
						case '\b':
							strOut += "\\b";
							break;
						case '\f':
							strOut += "\\f";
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
							if (c < 0x20) {
								std::snprintf(cAryAjeHex, sizeof(cAryAjeHex), "\\u%04x",
											  static_cast<unsigned>(c));
								strOut += cAryAjeHex;
							} else {
								strOut.push_back(static_cast<char>(c));
							}
						}
					}
				}
			}
			strOut += "\"}";
		}
		strOut += "]}";
		return strOut;
	}
	}
	return strOut;
}

namespace {

bool ParseCsvLine(const std::string& refLine, vector<std::string>& refFields)
{
	refFields.clear();
	std::string strCur;
	bool bQuoted = false;
	for (size_t i = 0; i < refLine.size(); ++i) {
		const char c = refLine[i];
		if (bQuoted) {
			if (c == '"') {
				if (i + 1 < refLine.size() && refLine[i + 1] == '"') {
					strCur.push_back('"');
					++i;
				} else {
					bQuoted = false;
				}
			} else {
				strCur.push_back(c);
			}
		} else if (c == '"') {
			bQuoted = true;
		} else if (c == ',') {
			refFields.push_back(strCur);
			strCur.clear();
		} else {
			strCur.push_back(c);
		}
	}
	refFields.push_back(strCur);
	return !bQuoted;
}

bool ParseU64(const std::string& refText, uint64_t& refValue)
{
	if (refText.empty()) {
		return false;
	}
	uint64_t ullResult = 0;
	for (char c : refText) {
		if (c < '0' || c > '9') {
			return false;
		}
		const uint64_t digit = static_cast<uint64_t>(c - '0');
		if (ullResult > (18446744073709551615ull - digit) / 10ull) {
			return false;
		}
		ullResult = ullResult * 10ull + digit;
	}
	refValue = ullResult;
	return true;
}

bool ParseEfuTime(const std::string& text, uint64_t& ticks)
{
	if (ParseU64(text, ticks)) {
		return true;
	}
	if (text.size() < 10) {
		return false;
	}
	int values[6] = {0, 0, 0, 0, 0, 0};
	size_t pos = 0;
	for (int part = 0; part < 6; ++part) {
		size_t end = pos;
		while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
			++end;
		}
		if (end == pos) {
			break;
		}
		int value = 0;
		for (size_t i = pos; i < end; ++i) {
			value = value * 10 + (text[i] - '0');
		}
		values[part] = value;
		pos = end;
		if (pos < text.size()
			&& (text[pos] == '-'
			|| text[pos] == 'T'
			|| text[pos] == ' '
			|| text[pos] == ':'
			|| text[pos] == '.'))
		{
			++pos;
		} else {
			break;
		}
	}
	if (values[0] < 1601
		|| values[1] < 1
		|| values[1] > 12
		|| values[2] < 1
		|| values[2] > 31)
	{
		return false;
	}
	SYSTEMTIME st{};
	st.wYear = static_cast<WORD>(values[0]);
	st.wMonth = static_cast<WORD>(values[1]);
	st.wDay = static_cast<WORD>(values[2]);
	st.wHour = static_cast<WORD>(values[3]);
	st.wMinute = static_cast<WORD>(values[4]);
	st.wSecond = static_cast<WORD>(values[5]);
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&st, &ft)) {
		return false;
	}
	ULARGE_INTEGER value{};
	value.LowPart = ft.dwLowDateTime;
	value.HighPart = ft.dwHighDateTime;
	ticks = value.QuadPart;
	return true;
}

}

std::wstring FileListBaseName(const std::wstring& wstrPath)
{
	size_t nPos = wstrPath.find_last_of(L"\\/");
	return nPos == std::wstring::npos ? wstrPath : wstrPath.substr(nPos + 1);
}

void FileIndex::SetFileListFilename(std::wstring wstrFileListFilename)
{
	m_wstrFileListFilename = std::move(wstrFileListFilename);
}

bool ImportEfuCore(wstring_view wstrPath, FileIndex& out, std::vector<std::string>* pRawPaths,
				   wstring* pErr)
{

	std::string strText;
	bool bTextOk = false;
	{
		const std::wstring efu_file = wstring(wstrPath);
		HANDLE hTf = ::CreateFileW(efu_file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hTf != INVALID_HANDLE_VALUE) {
			LARGE_INTEGER tsz{};
			if (::GetFileSizeEx(hTf, &tsz) && tsz.QuadPart >= 0 && tsz.QuadPart <= (512ll << 20)) {
				strText.resize(static_cast<size_t>(tsz.QuadPart));
				DWORD dwTread = 0;
				bTextOk = true;
				if (!strText.empty()) {
					bTextOk = ::ReadFile(hTf, strText.data(), static_cast<DWORD>(strText.size()),
										 &dwTread, nullptr) != FALSE
						&& dwTread == strText.size();
				}
			}
			::CloseHandle(hTf);
		}
	}
	if (!bTextOk) {
		if (pErr) {
			*pErr = L"cannot open file list";
		}
		return false;
	}
	if (strText.size() >= 3
		&& static_cast<unsigned char>(strText[0]) == 0xEF
		&& static_cast<unsigned char>(strText[1]) == 0xBB
		&& static_cast<unsigned char>(strText[2]) == 0xBF)
	{
		strText.erase(0, 3);
	}
	// Plain text file lists: one path per line, no "Filename" header. The
	// Both .efu (CSV) and simple text lists are accepted.
	{
		bool bPlainText = true;
		size_t nDetectPos = 0;
		while (nDetectPos < strText.size()) {
			const size_t nDetectEnd = strText.find('\n', nDetectPos);
			std::string strFirst = strText.substr(
				nDetectPos, nDetectEnd == std::string::npos ? std::string::npos : nDetectEnd - nDetectPos);
			if (!strFirst.empty() && strFirst.back() == '\r') {
				strFirst.pop_back();
			}
			if (strFirst.empty()) {
				if (nDetectEnd == std::string::npos) {
					break;
				}
				nDetectPos = nDetectEnd + 1;
				continue;
			}
			vector<std::string> detect_fields;
			if (ParseCsvLine(strFirst, detect_fields) && !detect_fields.empty()) {
				std::string strKey = detect_fields[0];
				for (char& refLc : strKey) {
					if (refLc >= 'A' && refLc <= 'Z') {
						refLc = static_cast<char>(refLc - 'A' + 'a');
					}
				}
				bPlainText = (strKey != "filename");
			}
			break;
		}
		if (bPlainText) {
			vector<FileEntry> plain_entries;
			size_t nPlainPos = 0;
			while (nPlainPos < strText.size()) {
				const size_t nLineEnd = strText.find('\n', nPlainPos);
				std::string strLine = strText.substr(nPlainPos, nLineEnd == std::string::npos
																   ? std::string::npos
																   : nLineEnd - nPlainPos);
				if (!strLine.empty() && strLine.back() == '\r') {
					strLine.pop_back();
				}
				const size_t nFirst = strLine.find_first_not_of(" \t");
				if (nFirst != std::string::npos) {
					strLine = strLine.substr(nFirst);
					const size_t nLast = strLine.find_last_not_of(" \t");
					strLine.resize(nLast + 1);
					std::wstring wstrFull = Utf8ToWide(strLine);
					for (wchar_t& refCh : wstrFull) {
						if (refCh == L'/') {
							refCh = L'\\';
						}
					}
					FileEntry entry;
					const size_t nSlash = wstrFull.find_last_of(L'\\');
					if (nSlash == std::wstring::npos) {
						entry.name = wstrFull;
						entry.path.clear();
					} else {
						entry.name = wstrFull.substr(nSlash + 1);
						entry.path = wstrFull.substr(0, nSlash);
						if (entry.path.size() == 2 && entry.path[1] == L':' && entry.name.empty()) {
							entry.name = entry.path;
						}
					}
					if (!entry.name.empty()) {
						entry.size = 0xFFFFFFFFFFFFFFFFull;
						entry.date_modified = INT64_MIN;
						entry.date_created = INT64_MIN;
						entry.date_accessed = INT64_MIN;
						if (pRawPaths) {
							pRawPaths->push_back(strLine);
						}
						plain_entries.push_back(std::move(entry));
					}
				}
				if (nLineEnd == std::string::npos) {
					break;
				}
				nPlainPos = nLineEnd + 1;
			}
			if (plain_entries.empty()) {
				if (pErr) {
					*pErr = L"empty file list";
				}
				return false;
			}
			for (FileEntry& entry : plain_entries) {
				out.Add(std::move(entry));
			}
			out.Finalize();
			out.SetFileListFilename(FileListBaseName(std::wstring(wstrPath)));
			return true;
		}
	}

	size_t nPos = 0;
	vector<std::string> fields;
	vector<FileEntry> entries;
	bool bHeaderSeen = false;
	bool bHasCreated = false;
	bool bHasAttributes = true;
	while (nPos <= strText.size()) {
		const size_t line_end = strText.find('\n', nPos);
		std::string strLine = strText.substr(nPos, line_end == std::string::npos ? std::string::npos
																				 : line_end - nPos);
		if (!strLine.empty() && strLine.back() == '\r') {
			strLine.pop_back();
		}
		if (!strLine.empty()) {
			if (!ParseCsvLine(strLine, fields)) {
				if (pErr) {
					*pErr = L"not a valid file list";
				}
				return false;
			}
			if (!bHeaderSeen) {
				bHeaderSeen = true;

				bHasCreated = fields.size() >= 5;
				bHasAttributes = fields.size() >= 5;

				std::string strFirstLower = fields.empty() ? std::string() : fields[0];
				for (char& refLc : strFirstLower) {
					if (refLc >= 'A' && refLc <= 'Z') {
						refLc = static_cast<char>(refLc - 'A' + 'a');
					}
				}
				if (fields.empty() || strFirstLower != "filename") {
					if (pErr) {
						*pErr = L"not a valid file list";
					}
					return false;
				}
			} else {
				if (fields.empty() || fields[0].empty()) {
					if (pErr) {
						*pErr = L"not a valid file list";
					}
					return false;
				}
				FileEntry entry;

				bool bEfuOk = false;
				{
					std::wstring wstrMfFull = Utf8ToWide(fields[0]);
					for (wchar_t& refMc : wstrMfFull) {
						if (refMc == L'/') {
							refMc = L'\\';
						}
					}
					if (!wstrMfFull.empty()) {
						const size_t mf_slash = wstrMfFull.find_last_of(L'\\');
						if (mf_slash == std::wstring::npos) {
							entry.path.clear();
							entry.name = wstrMfFull;
							bEfuOk = true;
						} else {
							entry.name = wstrMfFull.substr(mf_slash + 1);
							entry.path = wstrMfFull.substr(0, mf_slash);
							if (entry.path.size() == 2
								&& entry.path[1] == L':'
								&& entry.name.empty())
							{
								entry.name = entry.path;
							}
							bEfuOk = !entry.name.empty();
						}
					}
				}
				if (!bEfuOk) {
					if (pErr) {
						*pErr = L"not a valid file list";
					}
					return false;
				}

				entry.size = 0xFFFFFFFFFFFFFFFFull;
				if (fields.size() > 1 && !fields[1].empty()) {
					uint64_t ullSize = 0;
					if (!ParseU64(fields[1], ullSize)) {
						if (pErr) {
							*pErr = L"not a valid file list";
						}
						return false;
					}
					entry.size = ullSize;
				}
				uint64_t ullAttributes = 0;
				const size_t attr_index = bHasAttributes ? 4 : 3;
				if (fields.size() > attr_index && ParseU64(fields[attr_index], ullAttributes)) {
					entry.attributes = static_cast<uint32_t>(ullAttributes);
				}
				entry.is_folder = (entry.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
				if (entry.is_folder) {
					entry.size = 0xFFFFFFFFFFFFFFFFull;
				}

				entry.date_modified = INT64_MIN;
				entry.date_modified_raw = 0;
				if (fields.size() > 2 && !fields[2].empty()) {
					uint64_t ullTicks = 0;
					if (!ParseEfuTime(fields[2], ullTicks)) {
						if (pErr) {
							*pErr = L"not a valid file list";
						}
						return false;
					}
					entry.date_modified_raw = ullTicks;
					entry.date_modified =
						static_cast<int64_t>(ullTicks / 10000000ull) - 11644473600ll;
				}

				entry.date_created = INT64_MIN;
				entry.date_accessed = INT64_MIN;
				if (bHasCreated && fields.size() > 3 && !fields[3].empty()) {
					uint64_t ullCreated = 0;
					if (!ParseEfuTime(fields[3], ullCreated)) {
						if (pErr) {
							*pErr = L"not a valid file list";
						}
						return false;
					}
					entry.date_accessed = static_cast<int64_t>(ullCreated);
					entry.date_created =
						static_cast<int64_t>(ullCreated / 10000000ull) - 11644473600ll;
				}
				if (pRawPaths) {
					pRawPaths->push_back(fields[0]);
				}
				entries.push_back(std::move(entry));
			}
		}
		if (line_end == std::string::npos) {
			break;
		}
		nPos = line_end + 1;
	}

	std::set<wstring> parents;
	for (const FileEntry& entry : entries) {
		if (entry.path.empty()) {
			continue;
		}
		parents.insert(FoldCase(entry.path));
	}
	for (FileEntry& entry : entries) {
		if (!entry.is_folder) {
			continue;
		}
		entry.empty_folder = parents.count(FoldCase(FullPath(entry))) == 0;
	}
	for (FileEntry& entry : entries) {
		out.Add(std::move(entry));
	}
	out.Finalize();
	out.SetFileListFilename(FileListBaseName(std::wstring(wstrPath)));
	return true;
}

bool ImportEfu(wstring_view wstrPath, FileIndex& out, wstring* pErr)
{
	return ImportEfuCore(wstrPath, out, nullptr, pErr);
}

bool ImportEfuWithParents(wstring_view wstrPath, FileIndex& out, wstring* pErr)
{
	FileIndex imported;
	std::vector<std::string> explicit_raw;
	if (!ImportEfuCore(wstrPath, imported, &explicit_raw, pErr)) {
		return false;
	}
	std::vector<FileEntry> entries(imported.GetEntries().begin(), imported.GetEntries().end());
	std::vector<std::string> entry_raw = std::move(explicit_raw);
	if (entry_raw.size() != entries.size()) {
		if (pErr) {
			*pErr = L"internal raw size mismatch";
		}
		return false;
	}
	std::set<wstring> existing;
	for (const FileEntry& entry : entries) {
		existing.insert(FoldCase(FullPath(entry)));
	}

	const size_t nInputCount = entries.size();
	for (size_t nEntry = 0; nEntry < nInputCount; ++nEntry) {
		wstring ancestor = FullPath(entries[nEntry]);
		std::string ancestor_raw = entry_raw[nEntry];
		for (;;) {
			const size_t slash = ancestor.find_last_of(L'\\');
			if (slash == wstring::npos) {
				break;
			}
			ancestor = ancestor.substr(0, slash);
			const size_t raw_slash = ancestor_raw.find_last_of("\\/");
			if (raw_slash != std::string::npos) {
				ancestor_raw = ancestor_raw.substr(0, raw_slash);
			}
			if (!existing.insert(FoldCase(ancestor)).second) {
				continue;
			}
			FileEntry parent;
			const size_t parent_slash = ancestor.find_last_of(L'\\');
			if (parent_slash == wstring::npos) {
				parent.name = ancestor;
				parent.path.clear();
			} else {
				parent.name = ancestor.substr(parent_slash + 1);
				parent.path = ancestor.substr(0, parent_slash);
			}
			parent.is_folder = true;
			parent.attributes = FILE_ATTRIBUTE_DIRECTORY;
			parent.size = 0xFFFFFFFFFFFFFFFFull;
			parent.date_modified = INT64_MIN;
			parent.date_created = INT64_MIN;
			parent.date_accessed = INT64_MIN;
			entries.push_back(std::move(parent));
			entry_raw.push_back(ancestor_raw);
		}
	}
	out.Clear();
	for (FileEntry& entry : entries) {
		out.Add(std::move(entry));
	}
	out.Finalize();
	out.FileListSetRawPaths(std::move(entry_raw));
	out.SetFileListFilename(FileListBaseName(std::wstring(wstrPath)));
	return true;
}

bool ImportFileListText(wstring_view wstrPath, FileIndex& out, wstring* pErr)
{
	std::string strText;
	bool bOk = false;
	{
		HANDLE hFile = ::CreateFileW(std::wstring(wstrPath).c_str(), GENERIC_READ, FILE_SHARE_READ,
									 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile != INVALID_HANDLE_VALUE) {
			LARGE_INTEGER liSize{};
			if (::GetFileSizeEx(hFile, &liSize)
				&& liSize.QuadPart >= 0
				&& liSize.QuadPart <= (512ll << 20))
			{
				strText.resize(static_cast<size_t>(liSize.QuadPart));
				DWORD dwRead = 0;
				bOk = strText.empty()
					|| (::ReadFile(hFile, strText.data(), static_cast<DWORD>(strText.size()),
								  &dwRead, nullptr) != FALSE
					&& dwRead == strText.size());
			}
			::CloseHandle(hFile);
		}
	}
	if (!bOk) {
		if (pErr) {
			*pErr = L"cannot open file list";
		}
		return false;
	}
	if (strText.size() >= 3
		&& static_cast<unsigned char>(strText[0]) == 0xEF
		&& static_cast<unsigned char>(strText[1]) == 0xBB
		&& static_cast<unsigned char>(strText[2]) == 0xBF)
	{
		strText.erase(0, 3);
	}
	std::vector<FileEntry> entries;
	size_t nPos = 0;
	while (nPos <= strText.size()) {
		const size_t nEnd = strText.find('\n', nPos);
		std::string strLine =
			strText.substr(nPos, nEnd == std::string::npos ? std::string::npos : nEnd - nPos);
		if (!strLine.empty() && strLine.back() == '\r') {
			strLine.pop_back();
		}

		while (!strLine.empty() && (strLine.front() == ' ' || strLine.front() == '\t')) {
			strLine.erase(0, 1);
		}
		while (!strLine.empty() && (strLine.back() == ' ' || strLine.back() == '\t')) {
			strLine.pop_back();
		}
		if (!strLine.empty()) {
			std::wstring wstrFull = Utf8ToWide(strLine);
			for (wchar_t& c : wstrFull) {
				if (c == L'/') {
					c = L'\\';
				}
			}
			FileEntry entry;
			const size_t nSlash = wstrFull.find_last_of(L'\\');
			if (nSlash == std::wstring::npos) {
				entry.path.clear();
				entry.name = wstrFull;
			} else {
				entry.name = wstrFull.substr(nSlash + 1);
				entry.path = wstrFull.substr(0, nSlash);
				if (entry.path.size() == 2 && entry.path[1] == L':' && entry.name.empty()) {
					entry.name = entry.path;
				}
			}
			const DWORD dwAttr = ::GetFileAttributesW(wstrFull.c_str());
			if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
				entry.is_folder = true;
				entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
				entry.size = 0xFFFFFFFFFFFFFFFFull;
			} else {
				entry.attributes = 0;
			}
			entry.date_modified = INT64_MIN;
			entry.date_created = INT64_MIN;
			entry.date_accessed = INT64_MIN;
			entries.push_back(std::move(entry));
		}
		if (nEnd == std::string::npos) {
			break;
		}
		nPos = nEnd + 1;
	}
	out.Clear();
	for (FileEntry& entry : entries) {
		out.Add(std::move(entry));
	}
	out.Finalize();
	out.SetFileListFilename(FileListBaseName(std::wstring(wstrPath)));
	return true;
}

namespace {

std::string QuoteRawField(const std::string& refBytes)
{
	std::string strOut;
	strOut.reserve(refBytes.size() + 2);
	strOut.push_back('"');
	for (char byte : refBytes) {
		if (byte == '"') {
			strOut.push_back('"');
		}
		strOut.push_back(byte);
	}
	strOut.push_back('"');
	return strOut;
}

void AppendDecimalBytes(std::string& refOut, uint64_t ullValue)
{
	char buffer[32] = {};
	std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(ullValue));
	refOut += buffer;
}

std::string AttributeTextBytes(uint32_t nAttributes)
{
	std::string strText;
	const auto append = [&nAttributes, &strText](uint32_t nBit, char chLetter) {
		if ((nAttributes & nBit) != 0) {
			strText.push_back(chLetter);
		}
	};
	append(0x0001, 'R');
	append(0x0002, 'H');
	append(0x0004, 'S');
	append(0x0010, 'D');
	append(0x0020, 'A');
	append(0x0040, 'V');
	append(0x0080, 'N');
	append(0x0100, 'T');
	append(0x0200, 'P');
	append(0x0400, 'L');
	append(0x0800, 'C');
	append(0x1000, 'O');
	append(0x2000, 'I');
	append(0x4000, 'E');
	return strText;
}

constexpr int64_t kUnknownUnixSentinel = INT64_MIN / 2;
constexpr int64_t kCreatedTicksStashThreshold = 10000000000000000ll;

bool EntryModifiedTicks(const FileEntry& refEntry, uint64_t* pTicks)
{
	if (refEntry.date_modified_raw != 0) {
		*pTicks = refEntry.date_modified_raw;
		return true;
	}
	if (refEntry.date_modified <= kUnknownUnixSentinel) {
		return false;
	}
	*pTicks = static_cast<uint64_t>(refEntry.date_modified + 11644473600ll) * 10000000ull;
	return true;
}
bool EntryCreatedTicks(const FileEntry& refEntry, uint64_t* pTicks)
{
	if (refEntry.date_accessed >= kCreatedTicksStashThreshold) {
		*pTicks = static_cast<uint64_t>(refEntry.date_accessed);
		return true;
	}
	if (refEntry.date_created <= kUnknownUnixSentinel) {
		return false;
	}
	*pTicks = static_cast<uint64_t>(refEntry.date_created + 11644473600ll) * 10000000ull;
	return true;
}
bool IsUnknownTicks(uint64_t ullTicks)
{
	return ullTicks == 0xFFFFFFFFFFFFFFFFull;
}

bool LocalTextFromTicks(uint64_t ullTicks, std::string* pText)
{
	FILETIME utc{};
	utc.dwLowDateTime = static_cast<DWORD>(ullTicks & 0xFFFFFFFFull);
	utc.dwHighDateTime = static_cast<DWORD>(ullTicks >> 32);
	SYSTEMTIME system_time{};
	SYSTEMTIME local_time{};
	bool ok = ::FileTimeToSystemTime(&utc, &system_time) != FALSE
		&& ::SystemTimeToTzSpecificLocalTime(nullptr, &system_time, &local_time) != FALSE;
	if (!ok) {
		FILETIME local_file_time{};
		ok = ::FileTimeToLocalFileTime(&utc, &local_file_time) != FALSE
			&& ::FileTimeToSystemTime(&local_file_time, &local_time) != FALSE;
	}
	if (!ok) {
		return false;
	}
	char buffer[64] = {};
	std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u",
				  static_cast<unsigned>(local_time.wYear), static_cast<unsigned>(local_time.wMonth),
				  static_cast<unsigned>(local_time.wDay), static_cast<unsigned>(local_time.wHour),
				  static_cast<unsigned>(local_time.wMinute),
				  static_cast<unsigned>(local_time.wSecond));
	*pText = buffer;
	return true;
}

bool EntrySizeUnknown(const FileEntry& refEntry)
{
	return refEntry.size == 0xFFFFFFFFFFFFFFFFull || (refEntry.is_folder && refEntry.size == 0);
}

std::string EntryRawPathBytes(const FileIndex& refIndex, size_t nEntry)
{
	const FileEntry& entry = refIndex.GetEntries()[nEntry];
	std::string strRaw;
	if (refIndex.FileListGetRawPath(nEntry, &strRaw)) {
		return strRaw;
	}
	return WideToUtf8(FullPath(entry));
}

void SplitRawPathBytes(const std::string& refRawPath, std::string* pName, std::string* pPath)
{
	const size_t pos = refRawPath.find_last_of("\\/");
	if (pos == std::string::npos) {
		*pName = refRawPath;
		pPath->clear();
		return;
	}
	*pName = refRawPath.substr(pos + 1);
	*pPath = refRawPath.substr(0, pos);
}

}

void FileIndex::FileListSetRawPaths(std::vector<std::string>&& refRawPaths)
{
	m_vecFileListRawOffsets.clear();
	m_strFileListRawBlob.clear();
	if (refRawPaths.empty()) {
		return;
	}
	m_vecFileListRawOffsets.reserve(refRawPaths.size());
	for (const std::string& strRaw : refRawPaths) {
		if (strRaw.empty()) {
			m_vecFileListRawOffsets.push_back(0xFFFFFFFFu);
			continue;
		}
		if (m_strFileListRawBlob.size() + strRaw.size() > 0xFFFFFFFEull) {

			m_vecFileListRawOffsets.clear();
			m_strFileListRawBlob.clear();
			return;
		}
		m_vecFileListRawOffsets.push_back(static_cast<uint32_t>(m_strFileListRawBlob.size()));
		m_strFileListRawBlob.append(strRaw);
	}
}
bool FileIndex::FileListGetRawPath(size_t nEntry, std::string* pRawPath) const
{
	if (!pRawPath) {
		return false;
	}
	if (nEntry >= m_vecFileListRawOffsets.size()) {
		return false;
	}
	const uint32_t nOffset = m_vecFileListRawOffsets[nEntry];
	if (nOffset == 0xFFFFFFFFu) {
		return false;
	}
	const size_t nNext = nEntry + 1 < m_vecFileListRawOffsets.size()
							 ? m_vecFileListRawOffsets[nEntry + 1]
							 : static_cast<uint32_t>(m_strFileListRawBlob.size());
	if (nNext == 0xFFFFFFFFu || nNext > m_strFileListRawBlob.size() || nNext < nOffset) {
		pRawPath->clear();
		return true;
	}
	pRawPath->assign(m_strFileListRawBlob.data() + nOffset, nNext - nOffset);
	return true;
}
void FileIndex::FileListClearRawPaths()
{
	m_vecFileListRawOffsets.clear();
	m_strFileListRawBlob.clear();
}

bool FileIndex::BuildFileListRawExport(const std::vector<size_t>& vecOrder,
									   FileListRawFormat format, std::string* pOut,
									   std::wstring* pErr) const
{
	if (!pOut) {
		if (pErr) {
			*pErr = L"null output";
		}
		return false;
	}
	std::string strOut;
	strOut.reserve(vecOrder.size() * 96 + 128);
	if (format == FileListRawFormat::Efu) {
		strOut += "Filename,Size,Date Modified,Date Created,Attributes\r\n";
		for (size_t nEntry : vecOrder) {
			if (nEntry >= m_vecEntries.size()) {
				if (pErr) {
					*pErr = L"bad entry index";
				}
				return false;
			}
			const FileEntry& entry = m_vecEntries[nEntry];
			strOut += QuoteRawField(EntryRawPathBytes(*this, nEntry));
			strOut.push_back(',');
			if (!EntrySizeUnknown(entry)) {
				AppendDecimalBytes(strOut, entry.size);
			}
			strOut.push_back(',');
			uint64_t ullTicks = 0;
			if (EntryModifiedTicks(entry, &ullTicks) && !IsUnknownTicks(ullTicks)) {
				AppendDecimalBytes(strOut, ullTicks);
			}
			strOut.push_back(',');
			if (EntryCreatedTicks(entry, &ullTicks) && !IsUnknownTicks(ullTicks)) {
				AppendDecimalBytes(strOut, ullTicks);
			}
			strOut.push_back(',');
			AppendDecimalBytes(strOut, entry.attributes);
			strOut += "\r\n";
		}
	} else if (format == FileListRawFormat::Txt) {
		for (size_t nEntry : vecOrder) {
			if (nEntry >= m_vecEntries.size()) {
				if (pErr) {
					*pErr = L"bad entry index";
				}
				return false;
			}
			strOut += EntryRawPathBytes(*this, nEntry);
			strOut += "\r\n";
		}
	} else {
		strOut +=
			"\"Name\",\"Path\",\"Size\",\"Date Modified\",\"Date Created\",\"Attributes\"\r\n";
		for (size_t nEntry : vecOrder) {
			if (nEntry >= m_vecEntries.size()) {
				if (pErr) {
					*pErr = L"bad entry index";
				}
				return false;
			}
			const FileEntry& entry = m_vecEntries[nEntry];
			std::string strName;
			std::string strPath;
			SplitRawPathBytes(EntryRawPathBytes(*this, nEntry), &strName, &strPath);
			strOut += QuoteRawField(strName);
			strOut.push_back(',');
			strOut += QuoteRawField(strPath);
			strOut.push_back(',');
			if (!EntrySizeUnknown(entry)) {
				AppendDecimalBytes(strOut, entry.size);
			}
			strOut.push_back(',');
			uint64_t ullTicks = 0;
			if (EntryModifiedTicks(entry, &ullTicks) && !IsUnknownTicks(ullTicks)) {
				std::string strText;
				if (LocalTextFromTicks(ullTicks, &strText)) {
					strOut += strText;
				}
			}
			strOut.push_back(',');
			if (EntryCreatedTicks(entry, &ullTicks) && !IsUnknownTicks(ullTicks)) {
				std::string strText;
				if (LocalTextFromTicks(ullTicks, &strText)) {
					strOut += strText;
				}
			}
			strOut.push_back(',');
			strOut += QuoteRawField(AttributeTextBytes(entry.attributes));
			strOut += "\r\n";
		}
	}
	*pOut = std::move(strOut);
	return true;
}

}
