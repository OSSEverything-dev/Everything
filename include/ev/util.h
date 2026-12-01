#pragma once
#ifndef UTIL_HBB96E329A29776FB6C0F8E87021A6483
#define UTIL_HBB96E329A29776FB6C0F8E87021A6483

#include "ev/common.h"

#include <cstdarg>
#include <cstdint>
#include <deque>
#include <utility>

namespace ev::core {

wstring GetExePath();
wstring GetAppDataRoaming();
wstring GetAppDataLocal();

wstring ExpandEnvironment(wstring_view in);
wstring PathJoin(wstring_view a, wstring_view b);
wstring PathNormalize(wstring_view path);
wstring PathGetParent(wstring_view path);

bool PathExists(wstring_view path);
bool FileExists(wstring_view path);
bool DirectoryExists(wstring_view path);

bool ReadFileBytes(const wstring& path, std::string& out);
bool WriteFileBytes(const wstring& path, const void* data, size_t size);
uint64_t GetFileSizeOrZero(wstring_view path);

wstring Format(const wchar_t* fmt, ...);
wstring FormatInt(int64_t v);
bool ParseInt(wstring_view text, int64_t* out);
bool ParseBool(wstring_view text, bool* out);
wstring Trim(wstring_view s);

enum class LogLevel { kError = 0, kWarning = 1, kInfo = 2, kDebug = 3 };

bool EvLogOpenFile(const wstring& path);
void EvLog(LogLevel level, const wchar_t* fmt, ...);

void EvLogSetVerbose(bool verbose);
bool EvLogGetVerbose();

bool EvConsoleIsOpen();
bool EvConsoleOpen(int app_data, int service);
void EvConsoleClose();
bool EvConsoleToggle(int app_data, int service);

#define EV_LOG_ERROR(...) ::ev::core::EvLog(::ev::core::LogLevel::kError, __VA_ARGS__)
#define EV_LOG_WARN(...) ::ev::core::EvLog(::ev::core::LogLevel::kWarning, __VA_ARGS__)
#define EV_LOG_INFO(...) ::ev::core::EvLog(::ev::core::LogLevel::kInfo, __VA_ARGS__)
#define EV_LOG_DEBUG(...) ::ev::core::EvLog(::ev::core::LogLevel::kDebug, __VA_ARGS__)

class CriticalSection {
	public:
	CriticalSection();
	~CriticalSection();
	CriticalSection(const CriticalSection&) = delete;
	CriticalSection& operator=(const CriticalSection&) = delete;

	struct Guard {

		explicit Guard(CriticalSection& refCriticalSection)
			: m_pCriticalSection(&refCriticalSection)
		{
			::EnterCriticalSection(&m_pCriticalSection->m_Cs);
		}

		~Guard()
		{
			if (m_pCriticalSection) {
				::LeaveCriticalSection(&m_pCriticalSection->m_Cs);
			}
		}
		Guard(const Guard&) = delete;
		Guard& operator=(const Guard&) = delete;

	   private:
		CriticalSection* m_pCriticalSection;
	};

	private:
	CRITICAL_SECTION m_Cs;
};

}

#endif UTIL_HBB96E329A29776FB6C0F8E87021A6483
