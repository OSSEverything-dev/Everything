#include "ev/ui.h"
#include "ev/resources.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <string>
#include <vector>

namespace ev::ui {
namespace {

constexpr wchar_t kEditorClass[] = L"EVERYTHING_EDITOR";
constexpr UINT kEditorListId = 20000;
constexpr UINT kEditorStatusId = 20001;
constexpr int kEditorDefaultWidth = 1311;
constexpr int kEditorDefaultHeight = 1045;
constexpr uint64_t kUnknownFileTime = 0xFFFFFFFFFFFFFFFFull;

HWND g_editor_window = nullptr;
bool g_editor_class_registered = false;

struct EditorRow {
	std::wstring m_wstrFilename;
	std::wstring m_wstrSizeText;
	std::wstring m_wstrDateModified;
	std::wstring m_wstrDateCreated;
	std::wstring m_wstrAttributes;
};

std::vector<EditorRow> g_rows;
std::wstring g_path;
bool g_dirty = false;

struct EditorColumn {
	const wchar_t* m_pText;
	int m_nWidth;
};
const EditorColumn kEditorColumns[] = {
	{L"Filename", 570},		 {L"Size", 114},		 {L"Extension", 77},   {L"Type", 153},
	{L"Date Modified", 158}, {L"Date Created", 148}, {L"Attributes", 100},
};
constexpr int kEditorColumnCount =
	static_cast<int>(sizeof(kEditorColumns) / sizeof(kEditorColumns[0]));

std::wstring FormatAttributes(uint32_t attributes)
{
	struct Entry {
		uint32_t m_ulBit;
		wchar_t m_wchLetter;
	};
	static const Entry kEntries[] = {
		{FILE_ATTRIBUTE_READONLY, L'R'},   {FILE_ATTRIBUTE_HIDDEN, L'H'},
		{FILE_ATTRIBUTE_SYSTEM, L'S'},	   {FILE_ATTRIBUTE_DIRECTORY, L'D'},
		{FILE_ATTRIBUTE_ARCHIVE, L'A'},	   {FILE_ATTRIBUTE_NORMAL, L'N'},
		{FILE_ATTRIBUTE_TEMPORARY, L'T'},  {FILE_ATTRIBUTE_OFFLINE, L'O'},
		{FILE_ATTRIBUTE_COMPRESSED, L'C'}, {FILE_ATTRIBUTE_ENCRYPTED, L'E'},
	};
	std::wstring text;
	for (const auto& entry : kEntries) {
		if (attributes & entry.m_ulBit) {
			text.push_back(entry.m_wchLetter);
		}
	}
	return text;
}

std::wstring FormatFileTimeText(const std::wstring& raw_ticks)
{
	if (raw_ticks.empty()) {
		return {};
	}
	const uint64_t ticks = _wcstoui64(raw_ticks.c_str(), nullptr, 10);
	if (ticks == kUnknownFileTime) {
		return {};
	}
	FILETIME utc{};
	utc.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFull);
	utc.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
	SYSTEMTIME system_time{};
	SYSTEMTIME local_time{};
	bool ok = ::FileTimeToSystemTime(&utc, &system_time) != FALSE
		&& ::SystemTimeToTzSpecificLocalTime(nullptr, &system_time, &local_time) != FALSE;
	if (!ok) {
		return {};
	}
	wchar_t date[64] = {};
	wchar_t time[64] = {};
	if (::GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &local_time, nullptr, date,
						 static_cast<int>(std::size(date))) > 0
		&& ::GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &local_time, nullptr, time,
						 static_cast<int>(std::size(time))) > 0)
	{
		return std::wstring(date) + L" " + time;
	}
	return {};
}

std::wstring ExtensionOf(const std::wstring& filename)
{
	const size_t dot = filename.rfind(L'.');
	const size_t slash = filename.find_last_of(L"\\/");
	if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
		return {};
	}
	return filename.substr(dot);
}

bool IsFolderPath(const std::wstring& filename)
{
	const DWORD dwAttributes = ::GetFileAttributesW(filename.c_str());
	return dwAttributes != INVALID_FILE_ATTRIBUTES && (dwAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool ReadWholeFileUtf8(const std::wstring& path, std::string* bytes)
{
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
								FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER size{};
	bool ok = false;
	if (::GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= (64ll << 20)) {
		bytes->resize(static_cast<size_t>(size.QuadPart));
		DWORD dwRead = 0;
		ok = bytes->empty()
			|| (::ReadFile(file, bytes->data(), static_cast<DWORD>(bytes->size()), &dwRead, nullptr)
			&& dwRead == bytes->size());
		if (ok) {
			bytes->resize(dwRead);
		}
	}
	::CloseHandle(file);
	return ok;
}

bool WriteWholeFileUtf8(const std::wstring& path, const std::string& bytes)
{
	HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	DWORD dwWritten = 0;
	const bool ok =
		bytes.empty()
		|| (::WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &dwWritten, nullptr)
		&& dwWritten == bytes.size());
	::CloseHandle(file);
	return ok;
}

std::vector<std::wstring> SplitCsvLine(const std::wstring& line)
{
	std::vector<std::wstring> fields;
	std::wstring current;
	bool in_quotes = false;
	for (size_t i = 0; i < line.size(); ++i) {
		const wchar_t ch = line[i];
		if (in_quotes) {
			if (ch == L'"') {
				if (i + 1 < line.size() && line[i + 1] == L'"') {
					current.push_back(L'"');
					++i;
				} else {
					in_quotes = false;
				}
			} else {
				current.push_back(ch);
			}
			continue;
		}
		if (ch == L'"') {
			in_quotes = true;
		} else if (ch == L',') {
			fields.push_back(current);
			current.clear();
		} else {
			current.push_back(ch);
		}
	}
	fields.push_back(current);
	return fields;
}

std::wstring Utf8FieldToWide(const std::string& bytes)
{
	if (bytes.empty()) {
		return {};
	}
	const int length =
		::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
	if (length <= 0) {
		return {};
	}
	std::wstring text(static_cast<size_t>(length), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(),
						  length);
	return text;
}

bool ParseEfu(const std::string& bytes, std::vector<EditorRow>* rows, std::wstring* err)
{
	rows->clear();
	const std::wstring text = Utf8FieldToWide(bytes);
	size_t start = 0;
	bool first_line = true;
	while (start < text.size()) {
		size_t end = text.find(L'\n', start);
		if (end == std::wstring::npos) {
			end = text.size();
		}
		std::wstring line = text.substr(start, end - start);
		start = end + 1;
		if (!line.empty() && line.back() == L'\r') {
			line.pop_back();
		}
		if (line.empty()) {
			continue;
		}
		if (first_line) {
			first_line = false;
			if (line.rfind(L"Filename,", 0) == 0) {
				continue;
			}
		}
		const std::vector<std::wstring> fields = SplitCsvLine(line);
		if (fields.size() < 5) {
			continue;
		}
		EditorRow row;
		row.m_wstrFilename = fields[0];
		row.m_wstrSizeText = fields[1];
		row.m_wstrDateModified = fields[2];
		row.m_wstrDateCreated = fields[3];
		row.m_wstrAttributes = fields[4];
		rows->push_back(row);
	}
	if (rows->empty() && !text.empty()) {
	}
	if (err) {
		err->clear();
	}
	return true;
}

std::string WideToUtf8(const std::wstring& text)
{
	if (text.empty()) {
		return {};
	}
	const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
											 nullptr, 0, nullptr, nullptr);
	if (length <= 0) {
		return {};
	}
	std::string bytes(static_cast<size_t>(length), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(),
						  length, nullptr, nullptr);
	return bytes;
}

std::string SerializeEfu(const std::vector<EditorRow>& rows)
{
	std::string out = "Filename,Size,Date Modified,Date Created,Attributes\r\n";
	for (const auto& row : rows) {
		std::string line;
		line.push_back('"');
		for (size_t i = 0; i < row.m_wstrFilename.size(); ++i) {
			const wchar_t ch = row.m_wstrFilename[i];
			if (ch == L'"') {
				line.push_back('"');
			}
			line += WideToUtf8(std::wstring(1, ch));
		}
		line.push_back('"');
		line += ",";
		line += WideToUtf8(row.m_wstrSizeText);
		line += ",";
		line += WideToUtf8(row.m_wstrDateModified);
		line += ",";
		line += WideToUtf8(row.m_wstrDateCreated);
		line += ",";
		line += WideToUtf8(row.m_wstrAttributes);
		line += "\r\n";
		out += line;
	}
	return out;
}

void UpdateStatus(HWND hwnd);
void UpdateTitle(HWND hwnd);

void RenderRows(HWND hwnd)
{
	HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId));
	if (!list) {
		return;
	}
	::SendMessageW(list, WM_SETREDRAW, FALSE, 0);
	ListView_DeleteAllItems(list);
	for (size_t index = 0; index < g_rows.size(); ++index) {
		const EditorRow& row = g_rows[index];
		const bool bFolder = IsFolderPath(row.m_wstrFilename);
		const std::wstring wstrSize =
			row.m_wstrSizeText.empty()
				? std::wstring()
				: FormatNumber(_wcstoui64(row.m_wstrSizeText.c_str(), nullptr, 10));
		const std::wstring wstrModified = FormatFileTimeText(row.m_wstrDateModified);
		const std::wstring wstrCreated = FormatFileTimeText(row.m_wstrDateCreated);
		const uint32_t attributes =
			row.m_wstrAttributes.empty()
				? 0
				: static_cast<uint32_t>(_wcstoui64(row.m_wstrAttributes.c_str(), nullptr, 10));
		const std::wstring wstrExtension =
			bFolder ? std::wstring() : ExtensionOf(row.m_wstrFilename);
		const std::wstring wstrType = bFolder ? std::wstring(L"Folder") : std::wstring(L"File");
		const std::wstring wstrAttrs = FormatAttributes(attributes);
		const std::wstring* texts[kEditorColumnCount] = {
			&row.m_wstrFilename, &wstrSize,	   &wstrExtension, &wstrType,
			&wstrModified,		 &wstrCreated, &wstrAttrs};
		LVITEMW item{};
		item.mask = LVIF_TEXT;
		item.iItem = static_cast<int>(index);
		item.pszText = const_cast<wchar_t*>(texts[0]->c_str());
		const int inserted = static_cast<int>(
			::SendMessageW(list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item)));
		for (int column = 1; column < kEditorColumnCount; ++column) {
			LVITEMW sub{};
			sub.mask = LVIF_TEXT;
			sub.iItem = inserted;
			sub.iSubItem = column;
			sub.pszText = const_cast<wchar_t*>(texts[column]->c_str());
			::SendMessageW(list, LVM_SETITEMTEXTW, static_cast<WPARAM>(inserted),
						   reinterpret_cast<LPARAM>(&sub));
		}
	}
	::SendMessageW(list, WM_SETREDRAW, TRUE, 0);
	::InvalidateRect(list, nullptr, TRUE);
	g_dirty = false;
	UpdateStatus(hwnd);
	UpdateTitle(hwnd);
}

void UpdateStatus(HWND hwnd)
{
	HWND status = ::GetDlgItem(hwnd, static_cast<int>(kEditorStatusId));
	if (!status) {
		return;
	}
	const size_t count = g_rows.size();
	std::wstring text;
	if (count == 1) {
		text = L"1 object";
	} else {
		text = FormatNumber(static_cast<uint64_t>(count)) + L" objects";
	}
	::SendMessageW(status, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(text.c_str()));
}

void UpdateTitle(HWND hwnd)
{
	std::wstring title;
	if (g_path.empty()) {
		title = L"Untitled";
	} else {
		const size_t slash = g_path.find_last_of(L"\\/");
		title = slash == std::wstring::npos ? g_path : g_path.substr(slash + 1);
	}
	if (g_dirty) {
		title += L"*";
	}
	title += L" - Everything File List Editor";
	::SetWindowTextW(hwnd, title.c_str());
}

void AddPathRow(const std::wstring& path)
{
	WIN32_FILE_ATTRIBUTE_DATA data{};
	if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
		return;
	}
	EditorRow row;
	row.m_wstrFilename = path;
	const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
	row.m_wstrSizeText = std::to_wstring(size);
	row.m_wstrDateModified =
		std::to_wstring((static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
						data.ftLastWriteTime.dwLowDateTime);
	row.m_wstrDateCreated =
		std::to_wstring((static_cast<uint64_t>(data.ftCreationTime.dwHighDateTime) << 32) |
						data.ftCreationTime.dwLowDateTime);
	row.m_wstrAttributes = std::to_wstring(data.dwFileAttributes);
	g_rows.push_back(std::move(row));
	g_dirty = true;
}

void AddFolderRecursive(HWND hwnd, const std::wstring& folder, int depth)
{
	AddPathRow(folder);
	if (depth > 8) {
		return;
	}
	WIN32_FIND_DATAW data{};
	const std::wstring pattern = folder + L"\\*";
	HANDLE find = ::FindFirstFileW(pattern.c_str(), &data);
	if (find == INVALID_HANDLE_VALUE) {
		return;
	}
	do {
		if (::lstrcmpW(data.cFileName, L".") == 0 || ::lstrcmpW(data.cFileName, L"..") == 0) {
			continue;
		}
		const std::wstring child = folder + L"\\" + data.cFileName;
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			AddFolderRecursive(hwnd, child, depth + 1);
		} else {
			AddPathRow(child);
		}
	} while (::FindNextFileW(find, &data));
	::FindClose(find);
}

bool BrowseForFolder(HWND owner, std::wstring* folder)
{
	BROWSEINFOW info{};
	info.hwndOwner = owner;
	info.lpszTitle = L"Add Folder";
	info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
	LPITEMIDLIST item = ::SHBrowseForFolderW(&info);
	if (!item) {
		return false;
	}
	wchar_t path[MAX_PATH] = {};
	const bool ok = ::SHGetPathFromIDListW(item, path) != FALSE;
	::ILFree(item);
	if (ok) {
		*folder = path;
	}
	return ok;
}

bool OpenFileDialog(HWND owner, std::wstring* path)
{
	wchar_t file_name[2048] = {};
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = owner;
	ofn.lpstrFilter = L"Everything File List (*.efu)\0*.efu\0All Files (*.*)\0*.*\0\0";
	ofn.lpstrFile = file_name;
	ofn.nMaxFile = static_cast<DWORD>(std::size(file_name));
	ofn.lpstrTitle = L"Open File List";
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
	if (!::GetOpenFileNameW(&ofn)) {
		return false;
	}
	*path = file_name;
	return true;
}

bool SaveFileDialog(HWND owner, std::wstring* path)
{
	wchar_t file_name[2048] = {};
	if (!path->empty()) {
		const size_t count = std::min<size_t>(path->size(), std::size(file_name) - 1);
		std::memcpy(file_name, path->c_str(), count * sizeof(wchar_t));
	}
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = owner;
	ofn.lpstrFilter = L"Everything File List (*.efu)\0*.efu\0All Files (*.*)\0*.*\0\0";
	ofn.lpstrFile = file_name;
	ofn.nMaxFile = static_cast<DWORD>(std::size(file_name));
	ofn.lpstrTitle = L"Save File List";
	ofn.lpstrDefExt = L"efu";
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_EXPLORER;
	if (!::GetSaveFileNameW(&ofn)) {
		return false;
	}
	*path = file_name;
	return true;
}

bool EnvPath(const wchar_t* name, std::wstring* path)
{
	wchar_t buffer[2048] = {};
	if (::GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer))) <= 0) {
		return false;
	}
	*path = buffer;
	return true;
}

void NewList(HWND hwnd)
{
	g_rows.clear();
	g_path.clear();
	g_dirty = false;
	RenderRows(hwnd);
}

void OpenList(HWND hwnd)
{
	std::wstring path;
	if (!EnvPath(L"EV_FILELIST_EDITOR_OPEN", &path) && !OpenFileDialog(hwnd, &path)) {
		return;
	}
	std::string bytes;
	if (!ReadWholeFileUtf8(path, &bytes)) {
		::MessageBoxW(hwnd, (L"Failed to open file list: " + path).c_str(),
					  L"Everything File List Editor", MB_OK | MB_ICONERROR);
		return;
	}
	std::vector<EditorRow> rows;
	std::wstring err;
	if (!ParseEfu(bytes, &rows, &err)) {
		::MessageBoxW(hwnd, (L"Failed to parse file list: " + path).c_str(),
					  L"Everything File List Editor", MB_OK | MB_ICONERROR);
		return;
	}
	g_rows = std::move(rows);
	g_path = path;
	g_dirty = false;
	RenderRows(hwnd);
}

bool SaveList(HWND hwnd, bool save_as)
{
	std::wstring path = g_path;
	if (save_as || path.empty()) {
		if (!EnvPath(L"EV_FILELIST_EDITOR_SAVE", &path) && !SaveFileDialog(hwnd, &path)) {
			return false;
		}
	}
	if (!WriteWholeFileUtf8(path, SerializeEfu(g_rows))) {
		::MessageBoxW(hwnd, (L"Failed to save file list: " + path).c_str(),
					  L"Everything File List Editor", MB_OK | MB_ICONERROR);
		return false;
	}
	g_path = path;
	g_dirty = false;
	UpdateTitle(hwnd);
	UpdateStatus(hwnd);

	NotifyFileListChanged(path);
	return true;
}

void AddFilesDialog(HWND hwnd)
{
	std::wstring test_path;
	if (EnvPath(L"EV_FILELIST_EDITOR_ADD_FILE", &test_path)) {
		AddPathRow(test_path);
		RenderRows(hwnd);
		return;
	}
	std::vector<wchar_t> buffer(32768, 0);
	OPENFILENAMEW ofn{};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = hwnd;
	ofn.lpstrFilter = L"All Files (*.*)\0*.*\0\0";
	ofn.lpstrFile = buffer.data();
	ofn.nMaxFile = static_cast<DWORD>(buffer.size());
	ofn.lpstrTitle = L"Add File(s)";
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
	if (!::GetOpenFileNameW(&ofn)) {
		return;
	}
	const wchar_t* first = buffer.data();
	const size_t first_length = ::lstrlenW(first);
	const wchar_t* second = first + first_length + 1;
	if (*second == L'\0') {
		AddPathRow(first);
	} else {
		const std::wstring folder = first;
		for (const wchar_t* name = second; *name; name += ::lstrlenW(name) + 1) {
			AddPathRow(folder + L"\\" + name);
		}
	}
	RenderRows(hwnd);
}

void AddFolderDialog(HWND hwnd)
{
	std::wstring folder;
	if (!BrowseForFolder(hwnd, &folder)) {
		return;
	}
	AddFolderRecursive(hwnd, folder, 0);
	RenderRows(hwnd);
}

void RemoveSelected(HWND hwnd)
{
	HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId));
	if (!list) {
		return;
	}
	std::vector<int> selected;
	int index = -1;
	while ((index = static_cast<int>(::SendMessageW(
				list, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		selected.push_back(index);
	}
	if (selected.empty()) {
		return;
	}
	std::sort(selected.rbegin(), selected.rend());
	for (int item : selected) {
		if (item >= 0 && static_cast<size_t>(item) < g_rows.size()) {
			g_rows.erase(g_rows.begin() + item);
		}
	}
	RenderRows(hwnd);
}

void ReadExtendedInformation(HWND hwnd)
{
	HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId));
	if (!list) {
		return;
	}
	int index = -1;
	bool changed = false;
	while ((index = static_cast<int>(::SendMessageW(
				list, LVM_GETNEXTITEM, static_cast<WPARAM>(index), LVNI_SELECTED))) != -1)
	{
		if (index < 0 || static_cast<size_t>(index) >= g_rows.size()) {
			continue;
		}
		EditorRow& row = g_rows[static_cast<size_t>(index)];
		WIN32_FILE_ATTRIBUTE_DATA data{};
		if (!::GetFileAttributesExW(row.m_wstrFilename.c_str(), GetFileExInfoStandard, &data)) {
			continue;
		}
		row.m_wstrSizeText =
			std::to_wstring((static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow);
		row.m_wstrDateModified =
			std::to_wstring((static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
							data.ftLastWriteTime.dwLowDateTime);
		row.m_wstrDateCreated =
			std::to_wstring((static_cast<uint64_t>(data.ftCreationTime.dwHighDateTime) << 32) |
							data.ftCreationTime.dwLowDateTime);
		row.m_wstrAttributes = std::to_wstring(data.dwFileAttributes);
		changed = true;
	}
	if (changed) {
		g_dirty = true;
		RenderRows(hwnd);
	}
}

HMENU CreateEditorMenu()
{
	HMENU menu = ::CreateMenu();
	HMENU file = ::CreatePopupMenu();
	::AppendMenuW(file, MF_STRING, IDM_EDITOR_FILE_NEW, L"&New\tCtrl+N");
	::AppendMenuW(file, MF_STRING, IDM_EDITOR_FILE_OPEN, L"&Open...\tCtrl+O");
	::AppendMenuW(file, MF_STRING, IDM_EDITOR_FILE_SAVE, L"&Save\tCtrl+S");
	::AppendMenuW(file, MF_STRING, IDM_EDITOR_FILE_SAVE_AS, L"Save &As...");
	::AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(file, MF_STRING, IDM_EDITOR_FILE_CLOSE, L"&Close\tCtrl+W");
	::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"&File");

	HMENU edit = ::CreatePopupMenu();
	::AppendMenuW(edit, MF_STRING | MF_GRAYED, IDM_EDITOR_EDIT_REMOVE, L"&Remove\tDelete");
	::AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(edit, MF_STRING, IDM_EDITOR_EDIT_ADD_FOLDER, L"Add F&older...");
	::AppendMenuW(edit, MF_STRING, IDM_EDITOR_EDIT_ADD_FILE, L"Add F&ile(s)...");
	::AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(edit, MF_STRING | MF_GRAYED, IDM_EDITOR_EDIT_READ_EXTENDED,
				  L"Read Extended &Information\tCtrl+E");
	::AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(edit, MF_STRING, IDM_EDITOR_EDIT_SELECT_ALL, L"Select &All\tCtrl+A");
	::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"&Edit");

	HMENU help = ::CreatePopupMenu();
	::AppendMenuW(help, MF_STRING, IDM_EDITOR_HELP_TOPICS, L"&Help Topics\tF1");
	::AppendMenuW(help, MF_SEPARATOR, 0, nullptr);
	::AppendMenuW(help, MF_STRING, IDM_EDITOR_HELP_ABOUT,
				  L"&About Everything File List Editor\tCtrl+F1");
	::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(help), L"&Help");
	return menu;
}

void ResizeEditorColumns(HWND list);

void LayoutEditor(HWND hwnd)
{
	RECT client{};
	::GetClientRect(hwnd, &client);

	HWND status = ::GetDlgItem(hwnd, static_cast<int>(kEditorStatusId));
	int status_height = 0;
	if (status) {
		::SendMessageW(status, WM_SIZE, 0, 0);
		RECT status_rect{};
		if (::GetWindowRect(status, &status_rect)) {
			status_height = status_rect.bottom - status_rect.top;
		}
	}

	HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId));
	if (list) {
		::SetWindowPos(list, nullptr, 0, 0, client.right, client.bottom - status_height,
					   SWP_NOZORDER);
		ResizeEditorColumns(list);
	}
}

void InsertEditorColumns(HWND list)
{
	for (int index = 0; index < kEditorColumnCount; ++index) {
		LVCOLUMNW column{};
		column.mask = LVCF_FMT | LVCF_WIDTH | LVCF_TEXT;
		column.fmt = LVCFMT_LEFT;
		column.cx = kEditorColumns[index].m_nWidth;
		column.pszText = const_cast<wchar_t*>(kEditorColumns[index].m_pText);
		ListView_InsertColumn(list, index, &column);
	}
}

void ResizeEditorColumns(HWND list)
{
	if (!list) {
		return;
	}
	RECT client{};
	::GetClientRect(list, &client);
	int used = 0;
	for (int index = 0; index < kEditorColumnCount - 1; ++index) {
		used += kEditorColumns[index].m_nWidth;
	}
	const int last = client.right - used - 2;
	ListView_SetColumnWidth(list, kEditorColumnCount - 1, last > 60 ? last : 60);
}

WNDPROC g_pEditorListViewProc = nullptr;

LRESULT CALLBACK EditorListViewProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	if (g_pEditorListViewProc) {
		return ::CallWindowProcW(g_pEditorListViewProc, hwnd, msg, wparam, lparam);
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

void EnsureEditorListViewClass(HINSTANCE instance)
{
	static bool registered = false;
	if (registered) {
		return;
	}
	WNDCLASSEXW listview{};
	listview.cbSize = sizeof(listview);
	if (!::GetClassInfoExW(::GetModuleHandleW(L"comctl32.dll"), WC_LISTVIEWW, &listview)) {
		return;
	}
	g_pEditorListViewProc = listview.lpfnWndProc;
	WNDCLASSEXW window_class = listview;
	window_class.hInstance = instance;
	window_class.lpfnWndProc = EditorListViewProc;
	window_class.lpszClassName = L"EVERYTHING_UI_EDITOR_LISTVIEW";
	if (::RegisterClassExW(&window_class) || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		registered = true;
	} else {
		g_pEditorListViewProc = nullptr;
	}
}

LRESULT CALLBACK EditorProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_CREATE: {
		HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
		EnsureEditorListViewClass(instance);
		HICON icon = reinterpret_cast<HICON>(::LoadImageW(
			instance, MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
		if (icon) {
			::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
			::SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
						   reinterpret_cast<LPARAM>(::LoadImageW(
							   instance, MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON, 16, 16, 0)));
		}
		::SetMenu(hwnd, CreateEditorMenu());

		HWND list = ::CreateWindowExW(0, L"EVERYTHING_UI_EDITOR_LISTVIEW", L"",
									  WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN |
										  LVS_REPORT | LVS_SHOWSELALWAYS,
									  0, 0, 10, 10, hwnd,
									  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditorListId)),
									  instance, nullptr);
		if (list) {
			::SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
						   LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
			InsertEditorColumns(list);
		}

		HWND status = ::CreateWindowExW(
			0, STATUSCLASSNAMEW, L"0 objects",
			WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SBARS_SIZEGRIP, 0, 0, 10, 10, hwnd,
			reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditorStatusId)), instance, nullptr);
		if (status) {
			const int parts[1] = {-1};
			::SendMessageW(status, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(parts));
			const int status_height = 24 - 2 * ::GetSystemMetrics(SM_CYBORDER);
			::SendMessageW(status, SB_SETMINHEIGHT, status_height, 0);
		}
		LayoutEditor(hwnd);

		std::wstring wstrInitial;
		if (EnvPath(L"EV_FILELIST_EDITOR_OPEN", &wstrInitial)) {
			std::string bytes;
			if (ReadWholeFileUtf8(wstrInitial, &bytes)) {
				std::vector<EditorRow> rows;
				std::wstring err;
				if (ParseEfu(bytes, &rows, &err)) {
					g_rows = std::move(rows);
					g_path = wstrInitial;
					RenderRows(hwnd);
				}
			}
		}
		::DragAcceptFiles(hwnd, TRUE);
		return 0;
	}
	case WM_SIZE:
		LayoutEditor(hwnd);
		return 0;
	case WM_INITMENU: {
		HMENU menu = reinterpret_cast<HMENU>(wparam);
		HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId));
		const int selected =
			list ? static_cast<int>(::SendMessageW(list, LVM_GETSELECTEDCOUNT, 0, 0)) : 0;
		::EnableMenuItem(menu, IDM_EDITOR_EDIT_REMOVE,
						 MF_BYCOMMAND | (selected > 0 ? MF_ENABLED : MF_GRAYED));
		::EnableMenuItem(menu, IDM_EDITOR_EDIT_READ_EXTENDED,
						 MF_BYCOMMAND | (selected > 0 ? MF_ENABLED : MF_GRAYED));
		return 0;
	}
	case WM_COMMAND: {
		const WORD id = LOWORD(wparam);
		switch (id) {
		case IDM_EDITOR_FILE_NEW:
			NewList(hwnd);
			return 0;
		case IDM_EDITOR_FILE_OPEN:
			OpenList(hwnd);
			return 0;
		case IDM_EDITOR_FILE_SAVE:
			SaveList(hwnd, false);
			return 0;
		case IDM_EDITOR_FILE_SAVE_AS:
			SaveList(hwnd, true);
			return 0;
		case IDM_EDITOR_FILE_CLOSE:
			::DestroyWindow(hwnd);
			return 0;
		case IDM_EDITOR_EDIT_REMOVE:
			RemoveSelected(hwnd);
			return 0;
		case IDM_EDITOR_EDIT_ADD_FOLDER:
			AddFolderDialog(hwnd);
			return 0;
		case IDM_EDITOR_EDIT_ADD_FILE:
			AddFilesDialog(hwnd);
			return 0;
		case IDM_EDITOR_EDIT_READ_EXTENDED:
			ReadExtendedInformation(hwnd);
			return 0;
		case IDM_EDITOR_EDIT_SELECT_ALL: {
			if (HWND list = ::GetDlgItem(hwnd, static_cast<int>(kEditorListId))) {
				ListView_SetItemState(list, -1, LVIS_SELECTED, LVIS_SELECTED);
			}
			return 0;
		}
		case IDM_EDITOR_HELP_TOPICS:
			::MessageBoxW(hwnd,
						  L"File list editor help is available in the Everything documentation "
						  L"(file_lists.md).",
						  L"Everything File List Editor", MB_OK | MB_ICONINFORMATION);
			return 0;
		case IDM_EDITOR_HELP_ABOUT:
			ShowAbout(hwnd);
			return 0;
		default:
			return 0;
		}
	}
	case WM_NOTIFY: {
		auto* header = reinterpret_cast<NMHDR*>(lparam);
		if (header && header->code == LVN_KEYDOWN) {
			auto* key = reinterpret_cast<NMLVKEYDOWN*>(lparam);
			if (key->wVKey == VK_DELETE) {
				RemoveSelected(hwnd);
				return 0;
			}
		}
		break;
	}
	case WM_DROPFILES: {
		HDROP drop = reinterpret_cast<HDROP>(wparam);
		const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
		for (UINT index = 0; index < count; ++index) {
			const UINT length = ::DragQueryFileW(drop, index, nullptr, 0);
			std::wstring path(static_cast<size_t>(length) + 1, L'\0');
			::DragQueryFileW(drop, index, path.data(), length + 1);
			path.resize(length);
			const DWORD dwAttributes = ::GetFileAttributesW(path.c_str());
			if (dwAttributes != INVALID_FILE_ATTRIBUTES
				&& (dwAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
			{
				AddFolderRecursive(hwnd, path, 0);
			} else {
				AddPathRow(path);
			}
		}
		::DragFinish(drop);
		RenderRows(hwnd);
		return 0;
	}
	case WM_CLOSE:
		::DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		if (g_editor_window == hwnd) {
			g_editor_window = nullptr;
		}
		return 0;
	default:
		break;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}

bool ShowFileListEditor(HWND owner)
{
	HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetModuleHandleW(nullptr));
	if (!g_editor_class_registered) {
		WNDCLASSEXW window_class{};
		window_class.cbSize = sizeof(window_class);
		window_class.style = CS_HREDRAW | CS_VREDRAW;
		window_class.lpfnWndProc = EditorProc;
		window_class.hInstance = instance;
		window_class.hIcon = reinterpret_cast<HICON>(::LoadImageW(
			instance, MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
		window_class.hIconSm = reinterpret_cast<HICON>(
			::LoadImageW(instance, MAKEINTRESOURCEW(IDI_EVERYTHING), IMAGE_ICON, 16, 16, 0));
		window_class.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
		window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
		window_class.lpszClassName = kEditorClass;
		if (!::RegisterClassExW(&window_class)) {
			return false;
		}
		g_editor_class_registered = true;
	}

	if (g_editor_window && ::IsWindow(g_editor_window)) {
		::ShowWindow(g_editor_window, SW_SHOW);
		::SetForegroundWindow(g_editor_window);
		return true;
	}

	g_path.clear();
	g_rows.clear();
	g_dirty = false;
	g_editor_window = ::CreateWindowExW(0, kEditorClass, L"Untitled - Everything File List Editor",
										WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
										CW_USEDEFAULT, kEditorDefaultWidth, kEditorDefaultHeight,
										owner, nullptr, instance, nullptr);
	if (!g_editor_window) {
		return false;
	}
	::ShowWindow(g_editor_window, SW_SHOW);
	::UpdateWindow(g_editor_window);
	::SetForegroundWindow(g_editor_window);
	return true;
}

}
