#pragma once
#ifndef COMMON_H32F5BEC80FB31433871B09021CEC741D
#define COMMON_H32F5BEC80FB31433871B09021CEC741D

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ev {

using std::string;
using std::string_view;
using std::wstring;
using std::wstring_view;
using std::vector;

constexpr wchar_t kAppName[] = L"Everything";
constexpr wchar_t kAppVersion[] = L"1.4.1.1032";
constexpr wchar_t kAppVendor[] = L"voidtools";
constexpr wchar_t kWindowClassName[] = L"EVERYTHING_TASKBAR_NOTIFICATION";
constexpr wchar_t kMainWindowClassName[] = L"EVERYTHING";
constexpr wchar_t kIpcPipeName[] = L"\\\\.\\pipe\\Everything";
constexpr wchar_t kIniFileName[] = L"Everything.ini";

inline wstring Utf8ToWide(string_view s)
{
	if (s.empty()) {
		return {};
	}
	int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	if (n <= 0) {
		return {};
	}
	wstring out(static_cast<size_t>(n), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
	return out;
}

inline string WideToUtf8(wstring_view s)
{
	if (s.empty()) {
		return {};
	}
	int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0,
								  nullptr, nullptr);
	if (n <= 0) {
		return {};
	}
	string out(static_cast<size_t>(n), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr,
						  nullptr);
	return out;
}

inline wstring ToLower(wstring s)
{
	std::transform(s.begin(), s.end(), s.begin(),
				   [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
	return s;
}

inline bool IEquals(wstring_view a, wstring_view b)
{
	return a.size() == b.size() && ::_wcsnicmp(a.data(), b.data(), a.size()) == 0;
}

inline bool StartsWith(wstring_view s, wstring_view p)
{
	return s.size() >= p.size() && ::_wcsnicmp(s.data(), p.data(), p.size()) == 0;
}

inline void TrimInPlace(wstring& s)
{
	const auto notSpace = [](wchar_t c) {
		return c != L' ' && c != L'\t' && c != L'\r' && c != L'\n';
	};
	auto b = std::find_if(s.begin(), s.end(), notSpace);
	auto e = std::find_if(s.rbegin(), s.rend(), notSpace).base();
	if (b >= e) {
		s.clear();
		return;
	}
	s.assign(b, e);
}

inline vector<wstring> Split(wstring_view s, wchar_t sep)
{
	vector<wstring> out;
	size_t start = 0;
	while (true) {
		size_t pos = s.find(sep, start);
		if (pos == wstring_view::npos) {
			out.emplace_back(s.substr(start));
			break;
		}
		out.emplace_back(s.substr(start, pos - start));
		start = pos + 1;
	}
	return out;
}

struct HandleCloser {

	void operator()(HANDLE h) const noexcept
	{
		if (h && h != INVALID_HANDLE_VALUE) {
			::CloseHandle(h);
		}
	}
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

struct FileCloser {

	void operator()(HANDLE h) const noexcept
	{
		if (h && h != INVALID_HANDLE_VALUE) {
			::CloseHandle(h);
		}
	}
};
using UniqueFile = std::unique_ptr<void, FileCloser>;

struct FindCloser {

	void operator()(HANDLE h) const noexcept
	{
		if (h && h != INVALID_HANDLE_VALUE) {
			::FindClose(h);
		}
	}
};
using UniqueFind = std::unique_ptr<void, FindCloser>;

}

#endif COMMON_H32F5BEC80FB31433871B09021CEC741D
