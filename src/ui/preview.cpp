#include "ev/ui.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <objidl.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shlwapi.lib")

#include "ev/util.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

namespace ev::ui {
namespace {

constexpr UINT kMsgPreviewSetItem = WM_APP + 0x154;
constexpr UINT kMsgPreviewClear = WM_APP + 0x155;
constexpr wchar_t kPreviewClass[] = L"EVERYTHING_PREVIEW";
constexpr size_t kTextPreviewBytes = 4096;

struct PreviewPaneState {
	HWND m_hWnd = nullptr;
	ResultRow m_Row;
	bool m_bHasRow = false;
	std::wstring m_wstrText;
	std::wstring m_wstrSnippet;
	int m_nSnippetLines = 0;
	HBITMAP m_hImage = nullptr;
	int m_nImageWidth = 0;
	int m_nImageHeight = 0;
	HICON m_hIcon = nullptr;
	HFONT m_hFont = nullptr;
	HFONT m_hBoldFont = nullptr;

	IPreviewHandler* m_pPreviewHandler = nullptr;
	bool m_bHandlerActive = false;
};

std::wstring FormatFileTime(const FILETIME& utc)
{
	if (utc.dwLowDateTime == 0 && utc.dwHighDateTime == 0) {
		return std::wstring();
	}
	FILETIME local = utc;
	if (!::FileTimeToLocalFileTime(&utc, &local)) {
		local = utc;
	}
	SYSTEMTIME st{};
	if (!::FileTimeToSystemTime(&local, &st)) {
		return std::wstring();
	}
	wchar_t text[64] = {};
	std::swprintf(text, std::size(text), L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth,
				  st.wDay, st.wHour, st.wMinute, st.wSecond);
	return text;
}

bool EnsureGdiplus()
{
	static std::once_flag once;
	static bool ok = false;
	std::call_once(once, [] {
		Gdiplus::GdiplusStartupInput input;
		ULONG_PTR token = 0;
		ok = Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
	});
	return ok;
}

std::wstring LowerExtension(const std::wstring& wstrName)
{
	const size_t dot = wstrName.find_last_of(L'.');
	if (dot == std::wstring::npos) {
		return std::wstring();
	}
	std::wstring ext = wstrName.substr(dot + 1);
	for (wchar_t& ch : ext) {
		ch = static_cast<wchar_t>(towlower(ch));
	}
	return ext;
}

bool IsTextExtension(const std::wstring& ext)
{
	static const wchar_t* const kText[] = {
		L"txt", L"log",	 L"ini", L"cfg",  L"md",  L"json", L"xml", L"csv", L"htm",	  L"html",
		L"c",	L"h",	 L"cpp", L"hpp",  L"cs",  L"js",   L"ts",  L"py",  L"bat",	  L"cmd",
		L"ps1", L"yaml", L"yml", L"toml", L"sql", L"reg",  L"inf", L"nfo", L"readme", L"license",
	};
	for (const wchar_t* ext_name : kText) {
		if (ext == ext_name) {
			return true;
		}
	}
	return false;
}

bool IsImageExtension(const std::wstring& ext)
{
	return ext == L"png" || ext == L"jpg" || ext == L"jpeg" || ext == L"bmp" || ext == L"gif";
}

std::wstring FileNameOf(const ResultRow& row)
{
	return row.name;
}

std::wstring FullPathOf(const ResultRow& row)
{
	if (row.path.empty()) {
		return row.name;
	}
	if (!row.path.empty() && (row.path.back() == L'\\' || row.path.back() == L'/')) {
		return row.path + row.name;
	}
	return row.path + L"\\" + row.name;
}

constexpr wchar_t kPreviewHandlerShellEx[] = L"ShellEx\\{8895b1c6-b41f-4c1c-a562-0d564250836f}";

CLSID ResolvePreviewHandlerClsid(const std::wstring& ext_with_dot)
{
	CLSID clsid{};
	if (ext_with_dot.empty()) {
		return clsid;
	}
	const std::wstring key = ext_with_dot + L"\\" + kPreviewHandlerShellEx;
	wchar_t text[64] = {};
	DWORD dwCb = sizeof(text);
	if (::RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, text,
					   &dwCb) != ERROR_SUCCESS)
	{
		return clsid;
	}
	if (FAILED(::CLSIDFromString(text, &clsid))) {
		clsid = CLSID{};
	}
	return clsid;
}

void ReleasePreviewHandler(PreviewPaneState* state)
{
	if (!state || !state->m_pPreviewHandler) {
		return;
	}
	state->m_pPreviewHandler->Unload();
	state->m_pPreviewHandler->Release();
	state->m_pPreviewHandler = nullptr;
	state->m_bHandlerActive = false;
}

bool TryCreatePreviewHandler(PreviewPaneState* state, const std::wstring& path,
							 const std::wstring& ext_with_dot)
{
	const DWORD dwStart = ::GetTickCount();
	const CLSID clsid = ResolvePreviewHandlerClsid(ext_with_dot);
	if (clsid == CLSID{}) {
		return false;
	}
	IPreviewHandler* handler = nullptr;
	if (FAILED(::CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
								  __uuidof(IPreviewHandler), reinterpret_cast<void**>(&handler)))
		|| !handler)
	{
		EV_LOG_DEBUG(L"can not instance preview CLSID");
		return false;
	}
	EV_LOG_DEBUG(L"got preview handler %f seconds",
				 static_cast<double>(::GetTickCount() - dwStart) / 1000.0);
	bool init_ok = false;

	IInitializeWithStream* iws = nullptr;
	if (SUCCEEDED(handler->QueryInterface(__uuidof(IInitializeWithStream),
										  reinterpret_cast<void**>(&iws)))
		&& iws)
	{
		EV_LOG_DEBUG(L"got iws");
		IStream* stream = nullptr;
		if (SUCCEEDED(::SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE,
											   FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream))
			&& stream)
		{
			EV_LOG_DEBUG(L"got stream");
			if (SUCCEEDED(iws->Initialize(stream, STGM_READ))) {
				EV_LOG_DEBUG(L"iws initialized");
				init_ok = true;
			}
			stream->Release();
		}
		iws->Release();
	}

	if (!init_ok) {
		IInitializeWithFile* iwf = nullptr;
		if (SUCCEEDED(handler->QueryInterface(__uuidof(IInitializeWithFile),
											  reinterpret_cast<void**>(&iwf)))
			&& iwf)
		{
			EV_LOG_DEBUG(L"got iwf");
			if (SUCCEEDED(iwf->Initialize(path.c_str(), STGM_READ))) {
				EV_LOG_DEBUG(L"iwf initialized");
				init_ok = true;
			}
			iwf->Release();
		}
	}

	if (!init_ok) {
		IInitializeWithItem* iwi = nullptr;
		if (SUCCEEDED(handler->QueryInterface(__uuidof(IInitializeWithItem),
											  reinterpret_cast<void**>(&iwi)))
			&& iwi)
		{
			EV_LOG_DEBUG(L"got iwi");
			IShellItem* item = nullptr;
			if (SUCCEEDED(::SHCreateItemFromParsingName(path.c_str(), nullptr, __uuidof(IShellItem),
														reinterpret_cast<void**>(&item)))
				&& item)
			{
				EV_LOG_DEBUG(L"si %p", static_cast<const void*>(item));
				if (SUCCEEDED(iwi->Initialize(item, STGM_READ))) {
					EV_LOG_DEBUG(L"iwi initialized");
					init_ok = true;
				}
				item->Release();
			}
			iwi->Release();
		}
	}
	if (!init_ok) {
		EV_LOG_DEBUG(L"bad preview init - couldn't create source class");
		handler->Release();
		return false;
	}
	RECT rect{};
	::GetClientRect(state->m_hWnd, &rect);
	HRESULT hr = handler->SetWindow(state->m_hWnd, &rect);
	if (FAILED(hr)) {
		EV_LOG_DEBUG(L"failed to set preview window %08x", static_cast<unsigned>(hr));
		handler->Release();
		return false;
	}
	hr = handler->SetRect(&rect);
	if (FAILED(hr)) {
		EV_LOG_DEBUG(L"failed to set rect %08x", static_cast<unsigned>(hr));
	}
	hr = handler->DoPreview();
	if (FAILED(hr)) {
		EV_LOG_DEBUG(L"failed to dopreview %08x", static_cast<unsigned>(hr));
		handler->Unload();
		handler->Release();
		return false;
	}
	EV_LOG_DEBUG(L"DoPreview ok");
	state->m_pPreviewHandler = handler;
	state->m_bHandlerActive = true;
	return true;
}

HFONT CreateFontForDpi(int nDpi, bool bold)
{
	LOGFONTW lf{};
	lf.lfHeight = ::MulDiv(bold ? 14 : 13, nDpi, 96);
	lf.lfWeight = bold ? FW_SEMIBOLD : FW_NORMAL;
	lf.lfCharSet = DEFAULT_CHARSET;
	lf.lfQuality = CLEARTYPE_QUALITY;
	::wcscpy_s(lf.lfFaceName, L"Segoe UI");
	return ::CreateFontIndirectW(&lf);
}

int DpiOf(HWND wnd)
{
	typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
	HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
	if (user32) {
		auto fn = reinterpret_cast<GetDpiForWindowFn>(
			reinterpret_cast<void*>(::GetProcAddress(user32, "GetDpiForWindow")));
		if (fn && wnd) {
			const UINT dpi = fn(wnd);
			if (dpi) {
				return static_cast<int>(dpi);
			}
		}
	}
	return 96;
}

void ClearImage(PreviewPaneState* state)
{
	if (state->m_hImage) {
		::DeleteObject(state->m_hImage);
		state->m_hImage = nullptr;
	}
	state->m_nImageWidth = 0;
	state->m_nImageHeight = 0;
}

void LoadImagePreview(PreviewPaneState* state, const std::wstring& wstrPath)
{
	if (!EnsureGdiplus()) {
		return;
	}
	Gdiplus::Bitmap* bitmap = Gdiplus::Bitmap::FromFile(wstrPath.c_str());
	if (!bitmap) {
		return;
	}
	if (bitmap->GetLastStatus() != Gdiplus::Ok) {
		delete bitmap;
		return;
	}
	HBITMAP hbmp = nullptr;
	if (bitmap->GetHBITMAP(Gdiplus::Color(255, 255, 255), &hbmp) == Gdiplus::Ok && hbmp) {
		state->m_hImage = hbmp;
		state->m_nImageWidth = static_cast<int>(bitmap->GetWidth());
		state->m_nImageHeight = static_cast<int>(bitmap->GetHeight());
	}
	delete bitmap;
}

namespace {

const GUID kIID_IFilterShim = {
	0x89BCB740, 0x6119, 0x101A, {0xBC, 0xB7, 0x00, 0xDD, 0x01, 0x06, 0x55, 0xAF}};

struct IFilterShim : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE Init(ULONG grfFlags, ULONG cAttributes,
										   const void* aAttributes, ULONG* pFlags) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetChunk(ULONG* pFlags) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetText(ULONG* pcwcBuffer, WCHAR* awcBuffer) = 0;
};

using PfnLoadIFilter = HRESULT(WINAPI*)(LPCWSTR path, IUnknown* outer, void** out);

PfnLoadIFilter ResolveLoadIFilter()
{
	static PfnLoadIFilter s_pfn = []() -> PfnLoadIFilter {
		HMODULE query = ::LoadLibraryW(L"query.dll");
		if (!query) {
			return nullptr;
		}
		auto pfn = reinterpret_cast<PfnLoadIFilter>(::GetProcAddress(query, "LoadIFilterW"));
		if (!pfn) {
			pfn = reinterpret_cast<PfnLoadIFilter>(::GetProcAddress(query, "LoadIFilter"));
		}

		return pfn;
	}();
	return s_pfn;
}

HRESULT SafeLoadIFilter(PfnLoadIFilter pfn, LPCWSTR path, IUnknown** out)
{
	__try {
		return pfn(path, nullptr, reinterpret_cast<void**>(out));
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		EV_LOG_DEBUG(L"LoadIFilter exception %08x", static_cast<unsigned>(::GetExceptionCode()));
		return E_FAIL;
	}
}

std::wstring NormalizeSnippet(const std::wstring& text, int* line_count)
{
	std::wstring normalized;
	normalized.reserve(text.size());
	int lines = 0;
	for (size_t i = 0; i < text.size() && lines < 12; ++i) {
		const wchar_t ch = text[i];
		if (ch == L'\r') {
			continue;
		}
		if (ch == L'\n') {
			++lines;
			if (lines >= 12) {
				break;
			}
			normalized.push_back(L'\n');
		} else if (ch == L'\t') {
			normalized += L"    ";
		} else if (ch >= L' ' || ch == L'\n') {
			normalized.push_back(ch);
		}
	}
	if (line_count) {
		*line_count = lines + 1;
	}
	return normalized;
}

bool ExtractTextWithIFilter(const std::wstring& path, std::wstring* out_text, int* out_lines)
{
	out_text->clear();
	if (out_lines) {
		*out_lines = 0;
	}
	PfnLoadIFilter load = ResolveLoadIFilter();
	if (!load) {
		EV_LOG_DEBUG(L"No iFilter for %s", path.c_str());
		return false;
	}
	IStream* stream = nullptr;
	if (FAILED(::SHCreateStreamOnFileW(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, &stream))
		|| !stream)
	{
		EV_LOG_DEBUG(L"create stream from %s failed", path.c_str());
		return false;
	}
	IUnknown* filter_unknown = nullptr;
	HRESULT hr = SafeLoadIFilter(load, path.c_str(), &filter_unknown);
	EV_LOG_DEBUG(L"IFilter %08x", static_cast<unsigned>(hr));
	if (FAILED(hr) || !filter_unknown) {
		stream->Release();
		EV_LOG_DEBUG(L"No iFilter for %s", path.c_str());
		return false;
	}
	IPersistStream* persist = nullptr;
	hr = filter_unknown->QueryInterface(IID_IPersistStream, reinterpret_cast<void**>(&persist));
	if (FAILED(hr) || !persist) {
		EV_LOG_DEBUG(L"failed to get IID_IPersistStream from stream");
		filter_unknown->Release();
		stream->Release();
		return false;
	}
	hr = persist->Load(stream);
	persist->Release();
	stream->Release();
	if (FAILED(hr)) {
		EV_LOG_DEBUG(L"failed to load stream");
		filter_unknown->Release();
		return false;
	}
	IFilterShim* filter = nullptr;
	hr = filter_unknown->QueryInterface(kIID_IFilterShim, reinterpret_cast<void**>(&filter));
	filter_unknown->Release();
	if (FAILED(hr) || !filter) {
		EV_LOG_DEBUG(L"No iFilter for %s", path.c_str());
		return false;
	}
	ULONG init_flags = 0;
	hr = filter->Init(0, 0, nullptr, &init_flags);
	if (FAILED(hr)) {
		EV_LOG_DEBUG(L"failed to init ifilter");
		filter->Release();
		return false;
	}
	std::wstring collected;
	wchar_t chunk_text[0x8000] = {};
	bool first_chunk = true;
	for (int chunk = 0; chunk < 256 && collected.size() < 128 * 1024; ++chunk) {
		ULONG chunk_flags = 0;
		EV_LOG_DEBUG(L"get chunk");
		hr = filter->GetChunk(&chunk_flags);
		if (hr != S_OK) {
			break;
		}
		for (int round = 0; round < 4096 && collected.size() < 128 * 1024; ++round) {
			ULONG count = static_cast<ULONG>(std::size(chunk_text));
			EV_LOG_DEBUG(L"get Text");
			hr = filter->GetText(&count, chunk_text);
			if (hr != S_OK || count == 0) {
				break;
			}
			if (!first_chunk) {
				collected.push_back(L'\n');
			}
			collected.append(chunk_text, count);
			first_chunk = false;
		}
	}
	filter->Release();
	if (collected.empty()) {
		return false;
	}
	*out_text = NormalizeSnippet(collected, out_lines);
	return !out_text->empty();
}

}

void LoadTextSnippet(PreviewPaneState* state, const std::wstring& wstrPath)
{
	HANDLE file = ::CreateFileW(wstrPath.c_str(), GENERIC_READ,
								FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return;
	}
	char buffer[kTextPreviewBytes] = {};
	DWORD dwRead = 0;
	const bool ok = ::ReadFile(file, buffer, sizeof(buffer) - 1, &dwRead, nullptr) != FALSE;
	::CloseHandle(file);
	if (!ok || dwRead == 0) {
		return;
	}
	std::string bytes(buffer, buffer + dwRead);

	std::wstring text;
	const int wide_len = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
											   static_cast<int>(bytes.size()), nullptr, 0);
	if (wide_len > 0) {
		text.resize(static_cast<size_t>(wide_len));
		::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(),
							  wide_len);
	} else {
		const int acp_len = ::MultiByteToWideChar(CP_ACP, 0, bytes.data(),
												  static_cast<int>(bytes.size()), nullptr, 0);
		if (acp_len <= 0) {
			return;
		}
		text.resize(static_cast<size_t>(acp_len));
		::MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(),
							  acp_len);
	}

	std::wstring normalized;
	normalized.reserve(text.size());
	int lines = 0;
	for (size_t i = 0; i < text.size() && lines < 12; ++i) {
		const wchar_t ch = text[i];
		if (ch == L'\r') {
			continue;
		}
		if (ch == L'\n') {
			++lines;
			if (lines >= 12) {
				break;
			}
			normalized.push_back(L'\n');
		} else if (ch == L'\t') {
			normalized += L"    ";
		} else {
			normalized.push_back(ch);
		}
	}
	state->m_wstrSnippet = normalized;
	state->m_nSnippetLines = lines + 1;
}

void RebuildContent(PreviewPaneState* state)
{
	if (!state) {
		return;
	}
	ClearImage(state);
	ReleasePreviewHandler(state);
	if (state->m_hIcon) {
		::DestroyIcon(state->m_hIcon);
		state->m_hIcon = nullptr;
	}
	state->m_wstrText.clear();
	state->m_wstrSnippet.clear();
	state->m_nSnippetLines = 0;
	if (!state->m_bHasRow) {
		return;
	}

	const ResultRow& row = state->m_Row;
	const std::wstring wstrPath = FullPathOf(row);
	const std::wstring ext = LowerExtension(row.name);

	SHFILEINFOW info{};
	if (::SHGetFileInfoW(wstrPath.c_str(), row.is_folder ? FILE_ATTRIBUTE_DIRECTORY : 0, &info,
						 sizeof(info), SHGFI_ICON | SHGFI_SMALLICON))
	{
		state->m_hIcon = info.hIcon;
	}

	std::wstring text = row.name;
	text += L"\r\n";
	text += L"Path: " + wstrPath + L"\r\n";
	if (row.is_folder) {
		text += L"Type: Folder\r\n";
	} else {
		wchar_t size_text[64] = {};
		std::swprintf(size_text, std::size(size_text), L"Size: %llu bytes",
					  static_cast<unsigned long long>(row.size));
		text += size_text;
		text += L"\r\n";
	}
	const std::wstring modified = FormatFileTime(row.date_modified);
	if (!modified.empty()) {
		text += L"Date Modified: " + modified + L"\r\n";
	}
	const std::wstring created = FormatFileTime(row.date_created);
	if (!created.empty()) {
		text += L"Date Created: " + created + L"\r\n";
	}
	wchar_t attr[32] = {};
	std::swprintf(attr, std::size(attr), L"Attributes: 0x%08X", row.attributes);
	text += attr;

	if (!row.is_folder && !wstrPath.empty()) {
		const std::wstring ext_dot = ext.empty() ? std::wstring() : (L"." + ext);
		TryCreatePreviewHandler(state, wstrPath, ext_dot);
	}
	if (!state->m_bHandlerActive && !row.is_folder && !wstrPath.empty()) {
		if (IsImageExtension(ext)) {
			LoadImagePreview(state, wstrPath);
		} else if (IsTextExtension(ext) && row.size <= 4 * 1024 * 1024) {
			LoadTextSnippet(state, wstrPath);
		} else if (row.size > 0 && row.size <= 512ull * 1024ull * 1024ull) {

			std::wstring ifilter_text;
			int ifilter_lines = 0;
			if (ExtractTextWithIFilter(wstrPath, &ifilter_text, &ifilter_lines)) {
				state->m_wstrSnippet = std::move(ifilter_text);
				state->m_nSnippetLines = ifilter_lines;
			}
		}
		if (!state->m_wstrSnippet.empty()) {
			text += L"\r\n\r\n";
			text += state->m_wstrSnippet;
		} else if (state->m_hImage) {
			text += L"\r\n\r\n[Image] ";
			text += std::to_wstring(state->m_nImageWidth) + L" x " +
					std::to_wstring(state->m_nImageHeight);
		}
	}
	state->m_wstrText = std::move(text);
}

void PaintPane(PreviewPaneState* state, HDC hdc)
{
	RECT client{};
	::GetClientRect(state->m_hWnd, &client);
	::FillRect(hdc, &client, ::GetSysColorBrush(COLOR_WINDOW));

	if (state->m_bHandlerActive) {
		return;
	}
	const int dpi = DpiOf(state->m_hWnd);
	const int pad = ::MulDiv(10, dpi, 96);
	int y = pad;
	if (!state->m_hFont) {
		state->m_hFont = CreateFontForDpi(dpi, false);
		state->m_hBoldFont = CreateFontForDpi(dpi, true);
	}
	if (!state->m_bHasRow) {

		return;
	}
	const int icon_size = ::MulDiv(16, dpi, 96) * 2;
	if (state->m_hIcon) {
		::DrawIconEx(hdc, pad, y, state->m_hIcon, icon_size, icon_size, 0, nullptr, DI_NORMAL);
	}
	const int text_left = pad + icon_size + ::MulDiv(8, dpi, 96);
	HGDIOBJ old_font = state->m_hBoldFont ? ::SelectObject(hdc, state->m_hBoldFont) : nullptr;
	RECT name_rect{text_left, y, client.right - pad, y + ::MulDiv(22, dpi, 96)};
	::DrawTextW(hdc, state->m_Row.name.c_str(), -1, &name_rect,
				DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
	if (old_font) {
		::SelectObject(hdc, old_font);
	}
	y = std::max<int>(y + icon_size, static_cast<int>(name_rect.bottom)) + ::MulDiv(6, dpi, 96);

	if (state->m_hFont) {
		::SelectObject(hdc, state->m_hFont);
	}
	const std::wstring modified = FormatFileTime(state->m_Row.date_modified);
	const std::wstring created = FormatFileTime(state->m_Row.date_created);
	std::wstring fields;
	fields += L"Path: " + FullPathOf(state->m_Row) + L"\r\n";
	if (state->m_Row.is_folder) {
		fields += L"Type: Folder\r\n";
	} else {
		fields += L"Size: " + std::to_wstring(state->m_Row.size) + L" bytes\r\n";
	}
	if (!modified.empty()) {
		fields += L"Date Modified: " + modified + L"\r\n";
	}
	if (!created.empty()) {
		fields += L"Date Created: " + created + L"\r\n";
	}
	wchar_t attr[32] = {};
	std::swprintf(attr, std::size(attr), L"Attributes: 0x%08X", state->m_Row.attributes);
	fields += attr;
	RECT fields_rect{pad, y, client.right - pad, client.bottom - pad};
	::DrawTextW(hdc, fields.c_str(), -1, &fields_rect, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
	y = fields_rect.top + ::MulDiv(20, dpi, 96) * 7;
	if (y > client.bottom - ::MulDiv(40, dpi, 96)) {
		y = client.bottom - ::MulDiv(40, dpi, 96);
	}

	const int content_top = y + ::MulDiv(4, dpi, 96);
	const int content_left = pad;
	const int content_right = client.right - pad;
	if (state->m_hImage && content_right > content_left) {
		const int avail_w = content_right - content_left;
		const int avail_h = client.bottom - content_top - pad;
		if (avail_w > 0 && avail_h > 0) {
			double scale = 1.0;
			if (state->m_nImageWidth > 0 && state->m_nImageHeight > 0) {
				scale = std::min(static_cast<double>(avail_w) / state->m_nImageWidth,
								 static_cast<double>(avail_h) / state->m_nImageHeight);
			}
			const int draw_w = std::max(1, static_cast<int>(state->m_nImageWidth * scale));
			const int draw_h = std::max(1, static_cast<int>(state->m_nImageHeight * scale));
			HDC mem = ::CreateCompatibleDC(hdc);
			if (mem) {
				HGDIOBJ old_bmp = ::SelectObject(mem, state->m_hImage);
				::SetStretchBltMode(hdc, HALFTONE);
				::StretchBlt(hdc, content_left, content_top, draw_w, draw_h, mem, 0, 0,
							 state->m_nImageWidth, state->m_nImageHeight, SRCCOPY);
				::SelectObject(mem, old_bmp);
				::DeleteDC(mem);
			}
		}
	} else if (!state->m_wstrSnippet.empty()) {
		RECT snippet_rect{pad, content_top, content_right, client.bottom - pad};
		::DrawTextW(hdc, state->m_wstrSnippet.c_str(), -1, &snippet_rect,
					DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
	}
}

LRESULT CALLBACK PreviewPaneProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	auto* state = reinterpret_cast<PreviewPaneState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	switch (msg) {
	case WM_NCCREATE: {
		auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
		state = new PreviewPaneState();
		state->m_hWnd = hwnd;
		::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
		(void)create;
		return TRUE;
	}
	case WM_NCDESTROY: {
		if (state) {
			ReleasePreviewHandler(state);
			ClearImage(state);
			if (state->m_hIcon) {
				::DestroyIcon(state->m_hIcon);
			}
			if (state->m_hFont) {
				::DeleteObject(state->m_hFont);
			}
			if (state->m_hBoldFont) {
				::DeleteObject(state->m_hBoldFont);
			}
			::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
			delete state;
		}
		return ::DefWindowProcW(hwnd, msg, wparam, lparam);
	}
	case WM_ERASEBKGND:
		return 1;
	case kMsgPreviewSetItem: {
		if (!state) {
			return 0;
		}
		auto* row = reinterpret_cast<const ResultRow*>(lparam);
		if (row) {
			state->m_Row = *row;
			state->m_bHasRow = true;
			RebuildContent(state);
		} else {
			state->m_bHasRow = false;
			RebuildContent(state);
		}
		::InvalidateRect(hwnd, nullptr, TRUE);
		return 0;
	}
	case kMsgPreviewClear:
		if (state) {
			state->m_bHasRow = false;
			RebuildContent(state);
			::InvalidateRect(hwnd, nullptr, TRUE);
		}
		return 0;
	case WM_GETTEXT: {
		const size_t capacity = static_cast<size_t>(wparam);
		wchar_t* buffer = reinterpret_cast<wchar_t*>(lparam);
		if (!buffer || capacity == 0) {
			return 0;
		}
		const std::wstring& text = state ? state->m_wstrText : std::wstring();
		const size_t copy = std::min(capacity - 1, text.size());
		std::wmemcpy(buffer, text.c_str(), copy);
		buffer[copy] = L'\0';
		return static_cast<LRESULT>(copy);
	}
	case WM_GETTEXTLENGTH:
		return static_cast<LRESULT>(state ? state->m_wstrText.size() : 0);
	case WM_PAINT: {
		PAINTSTRUCT ps{};
		HDC hdc = ::BeginPaint(hwnd, &ps);
		if (hdc && state) {
			PaintPane(state, hdc);
		}
		::EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_SIZE:

		if (state && state->m_pPreviewHandler) {
			RECT rect{};
			::GetClientRect(hwnd, &rect);
			state->m_pPreviewHandler->SetRect(&rect);
		}
		::InvalidateRect(hwnd, nullptr, TRUE);
		return 0;
	default:
		break;
	}
	return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}

bool RegisterPreviewWindowClass(HINSTANCE instance)
{
	static bool registered = false;
	if (registered) {
		return true;
	}
	WNDCLASSEXW window_class{};
	window_class.cbSize = sizeof(window_class);
	window_class.style = CS_HREDRAW | CS_VREDRAW;
	window_class.lpfnWndProc = PreviewPaneProc;
	window_class.hInstance = instance;
	window_class.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
	window_class.hbrBackground = nullptr;
	window_class.lpszClassName = kPreviewClass;
	if (!::RegisterClassExW(&window_class)) {
		if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			return false;
		}
	}
	registered = true;
	return true;
}

HWND CreatePreviewPane(HWND parent, int control_id)
{
	HINSTANCE instance = reinterpret_cast<HINSTANCE>(::GetModuleHandleW(nullptr));
	if (!RegisterPreviewWindowClass(instance)) {
		return nullptr;
	}

	return ::CreateWindowExW(
		0, kPreviewClass, L"Preview", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 10, 10,
		parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(control_id)), instance, nullptr);
}

void SetPreviewPaneRow(HWND pane, const ResultRow* row)
{
	if (!pane || !::IsWindow(pane)) {
		return;
	}
	::SendMessageW(pane, kMsgPreviewSetItem, 0, reinterpret_cast<LPARAM>(row));
}

std::wstring PreviewPaneText(HWND pane)
{
	if (!pane || !::IsWindow(pane)) {
		return std::wstring();
	}
	const LRESULT length = ::SendMessageW(pane, WM_GETTEXTLENGTH, 0, 0);
	if (length <= 0) {
		return std::wstring();
	}
	std::wstring text(static_cast<size_t>(length) + 1, L'\0');
	const LRESULT copied =
		::SendMessageW(pane, WM_GETTEXT, length + 1, reinterpret_cast<LPARAM>(text.data()));
	if (copied <= 0) {
		return std::wstring();
	}
	text.resize(static_cast<size_t>(copied));
	return text;
}

class ModernPreviewHost final : public PreviewHost {
	public:
	bool Attach(HWND pane) override
	{
		m_hPane = pane;
		return pane != nullptr;
	}
	void ShowItem(const ResultRow* row) override { SetPreviewPaneRow(m_hPane, row); }
	void Clear() override
	{
		if (m_hPane && ::IsWindow(m_hPane)) {
			::SendMessageW(m_hPane, kMsgPreviewClear, 0, 0);
		}
	}

	private:
	HWND m_hPane = nullptr;
};

PreviewHost* CreateTextPreviewHost()
{
	return new ModernPreviewHost();
}

void DestroyPreviewHost(PreviewHost* host)
{
	delete host;
}

}
