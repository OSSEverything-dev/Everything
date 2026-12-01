#include "ev/util.h"

#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>
#include <cwchar>

namespace ev::core {
namespace {

constexpr wchar_t kDefaultLogName[] = L"Everything Debug Log.txt";
constexpr wchar_t kServiceLogName[] = L"Everything Service Debug Log.txt";

constexpr int kLevelByIndex[4] = {-65536, -256, -16776961, -65281};

std::string WideToAnsi(const wstring& refText)
{
	if (refText.empty()) {
		return {};
	}
	const int n = ::WideCharToMultiByte(CP_ACP, 0, refText.data(), static_cast<int>(refText.size()),
										nullptr, 0, nullptr, nullptr);
	if (n <= 0) {
		return WideToUtf8(refText);
	}
	std::string strOut(static_cast<size_t>(n), '\0');
	::WideCharToMultiByte(CP_ACP, 0, refText.data(), static_cast<int>(refText.size()),
						  strOut.data(), n, nullptr, nullptr);
	return strOut;
}

}

wstring KnownFolder(int nCsidl)
{
	wchar_t wszAryBuf[MAX_PATH] = {0};
	if (SUCCEEDED(::SHGetFolderPathW(nullptr, nCsidl, nullptr, 0, wszAryBuf))) {
		return wstring(wszAryBuf);
	}
	return {};
}

wstring GetAppDataRoaming()
{
	wstring wstrP = KnownFolder(CSIDL_APPDATA);
	if (!wstrP.empty()) {
		return wstrP;
	}

	wstring wstrProfile = ExpandEnvironment(L"%USERPROFILE%");
	if (!wstrProfile.empty()) {
		return PathJoin(wstrProfile, L"AppData\\Roaming");
	}
	return {};
}

wstring GetAppDataLocal()
{
	wstring wstrP = KnownFolder(CSIDL_LOCAL_APPDATA);
	if (wstrP.empty()) {
		wstring wstrProfile = ExpandEnvironment(L"%USERPROFILE%");
		if (wstrProfile.empty()) {
			return {};
		}
		wstrP = PathJoin(wstrProfile, L"AppData\\Local");
	}
	return PathJoin(wstrP, L"Everything");
}

wstring ExpandEnvironment(wstring_view wstrViewIn)
{
	if (wstrViewIn.empty()) {
		return {};
	}
	const wstring wstrSrc(wstrViewIn);
	DWORD dwNeeded = ::ExpandEnvironmentStringsW(wstrSrc.c_str(), nullptr, 0);
	if (dwNeeded == 0) {
		return wstrSrc;
	}
	std::wstring wstrOut(dwNeeded, L'\0');
	const DWORD dwWritten = ::ExpandEnvironmentStringsW(wstrSrc.c_str(), wstrOut.data(), dwNeeded);
	if (dwWritten == 0 || dwWritten > dwNeeded) {
		return wstrSrc;
	}
	wstrOut.resize(dwWritten ? dwWritten - 1 : 0);
	return wstrOut;
}

wstring PathJoin(wstring_view wstrViewA, wstring_view wstrViewB)
{
	if (wstrViewA.empty()) {
		return wstring(wstrViewB);
	}
	if (wstrViewB.empty()) {
		return wstring(wstrViewA);
	}
	wstring wstrOut(wstrViewA);
	const bool bASep = wstrOut.back() == L'\\' || wstrOut.back() == L'/';
	const bool bBSep = wstrViewB.front() == L'\\' || wstrViewB.front() == L'/';
	if (bASep && bBSep) {
		wstrOut.pop_back();
		wstrOut.append(wstrViewB);
	} else if (!bASep && !bBSep) {

		const bool bUrlLike = wstrViewA.find(L"://") != wstring_view::npos;
		wstrOut.push_back(bUrlLike ? L'/' : L'\\');
		wstrOut.append(wstrViewB);
	} else {
		wstrOut.append(wstrViewB);
	}
	return wstrOut;
}

wstring PathNormalize(wstring_view wstrViewPath)
{
	if (wstrViewPath.empty()) {
		return {};
	}
	wstring wstrSrc(wstrViewPath);
	for (wchar_t& c : wstrSrc) {
		if (c == L'/') {
			c = L'\\';
		}
	}
	DWORD dwCapacity = 260;
	for (;;) {
		wstring wstrOut(dwCapacity, L'\0');
		const DWORD dwN = ::GetFullPathNameW(wstrSrc.c_str(), dwCapacity, wstrOut.data(), nullptr);
		if (dwN == 0) {
			return wstrSrc;
		}
		if (dwN < dwCapacity) {
			wstrOut.resize(dwN);
			return wstrOut;
		}
		dwCapacity = dwN + 1;
	}
}

wstring PathGetParent(wstring_view wstrViewPath)
{
	const size_t nPos = wstrViewPath.find_last_of(L"\\/");
	if (nPos == wstring_view::npos) {
		return {};
	}
	if (nPos == 0) {
		return wstring(wstrViewPath.substr(0, 1));
	}

	if (nPos == 2 && wstrViewPath.size() > 2 && wstrViewPath[1] == L':') {
		return wstring(wstrViewPath.substr(0, 3));
	}
	return wstring(wstrViewPath.substr(0, nPos));
}

bool PathExists(wstring_view wstrViewPath)
{
	if (wstrViewPath.empty()) {
		return false;
	}
	const wstring wstrP(wstrViewPath);
	const DWORD dwAttr = ::GetFileAttributesW(wstrP.c_str());
	return dwAttr != INVALID_FILE_ATTRIBUTES;
}

bool FileExists(wstring_view wstrViewPath)
{
	const wstring wstrP(wstrViewPath);
	const DWORD dwAttr = ::GetFileAttributesW(wstrP.c_str());
	return dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirectoryExists(wstring_view wstrViewPath)
{
	const wstring wstrP(wstrViewPath);
	const DWORD dwAttr = ::GetFileAttributesW(wstrP.c_str());
	return dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

uint64_t GetFileSizeOrZero(wstring_view wstrViewPath)
{
	const wstring wstrP(wstrViewPath);
	HANDLE hH = ::CreateFileW(wstrP.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
							  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hH == INVALID_HANDLE_VALUE) {
		return 0;
	}
	LARGE_INTEGER tagSize{};
	const bool bOk = ::GetFileSizeEx(hH, &tagSize) != 0;
	::CloseHandle(hH);
	return bOk ? static_cast<uint64_t>(tagSize.QuadPart) : 0;
}

bool ReadFileBytes(const wstring& refPath, std::string& refOut)
{
	refOut.clear();
	HANDLE hH = ::CreateFileW(refPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
							  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hH == INVALID_HANDLE_VALUE) {
		return false;
	}
	UniqueFile tagFile(hH);
	LARGE_INTEGER tagSize{};
	if (!::GetFileSizeEx(hH, &tagSize)) {
		return false;
	}
	if (tagSize.QuadPart < 0) {
		return false;
	}
	refOut.resize(static_cast<size_t>(tagSize.QuadPart));
	size_t nDone = 0;
	while (nDone < refOut.size()) {
		DWORD dwRead = 0;
		const DWORD dwWant = static_cast<DWORD>(std::min<size_t>(refOut.size() - nDone, 1u << 20));
		if (!::ReadFile(hH, refOut.data() + nDone, dwWant, &dwRead, nullptr)) {
			refOut.clear();
			return false;
		}
		if (dwRead == 0) {
			break;
		}
		nDone += dwRead;
	}
	refOut.resize(nDone);
	return true;
}

bool WriteFileBytes(const wstring& refPath, const void* pData, size_t nSize)
{
	HANDLE hH = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
							  FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hH == INVALID_HANDLE_VALUE) {
		return false;
	}
	UniqueFile tagFile(hH);
	const char* pP = static_cast<const char*>(pData);
	size_t nDone = 0;
	while (nDone < nSize) {
		DWORD dwWritten = 0;
		const DWORD dwWant = static_cast<DWORD>(std::min<size_t>(nSize - nDone, 1u << 20));
		if (!::WriteFile(hH, pP + nDone, dwWant, &dwWritten, nullptr)) {
			return false;
		}
		if (dwWritten == 0) {
			return false;
		}
		nDone += dwWritten;
	}
	return true;
}

wstring Format(const wchar_t* lpcwszFmt, ...)
{
	va_list tagAp;
	va_start(tagAp, lpcwszFmt);
	wstring wstrOut;
	{
		if (lpcwszFmt) {
			wchar_t wszAryFaStack[512];
			va_list tagFaCopy;
			va_copy(tagFaCopy, tagAp);
			const int nFaN = _vsnwprintf(wszAryFaStack, 511, lpcwszFmt, tagFaCopy);
			va_end(tagFaCopy);
			if (nFaN >= 0 && nFaN < 511) {
				wszAryFaStack[nFaN] = 0;
				wstrOut.assign(wszAryFaStack, static_cast<size_t>(nFaN));
			} else {
				wchar_t* pFaHeap = static_cast<wchar_t*>(
					::HeapAlloc(::GetProcessHeap(), 0, 8192 * sizeof(wchar_t)));
				if (!pFaHeap) {
					wstrOut = wszAryFaStack;
				} else {
					va_copy(tagFaCopy, tagAp);
					_vsnwprintf(pFaHeap, 8191, lpcwszFmt, tagFaCopy);
					va_end(tagFaCopy);
					pFaHeap[8191] = 0;
					wstrOut.assign(pFaHeap);
					::HeapFree(::GetProcessHeap(), 0, pFaHeap);
				}
			}
		}
	}
	va_end(tagAp);
	return wstrOut;
}

wstring FormatInt(int64_t ullV)
{
	return Format(L"%lld", static_cast<long long>(ullV));
}

bool ParseBool(wstring_view wstrViewText, bool* pOut)
{
	int64_t ullNum = 0;
	ParseInt(wstrViewText, &ullNum);
	if (pOut) {
		*pOut = ullNum != 0;
	}
	return true;
}

wstring Trim(wstring_view wstrViewS)
{
	wstring wstrOut(wstrViewS);
	TrimInPlace(wstrOut);
	return wstrOut;
}

namespace {
CriticalSection g_LogLock;
HANDLE g_hLogFile = INVALID_HANDLE_VALUE;
wstring g_wstrLogPath;

CriticalSection g_ConsoleLock;
bool g_bConsoleOpen = false;
bool g_bVerbose = false;

int LogColorAttribute(int nLevel)
{
	WORD wAttr = 8;
	if (nLevel & 0x00FF0000) {
		wAttr = 12;
	}
	if (nLevel & 0x0000FF00) {
		wAttr = static_cast<WORD>(wAttr | 2);
	}
	if (nLevel & 0x000000FF) {
		wAttr = static_cast<WORD>(wAttr | 1);
	}
	return static_cast<int>(wAttr);
}

bool TokenIsAdmin()
{
	PSID pAdmin = nullptr;
	SID_IDENTIFIER_AUTHORITY tagNtAuthority = SECURITY_NT_AUTHORITY;
	if (!::AllocateAndInitializeSid(&tagNtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
									DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &pAdmin))
	{
		return false;
	}
	BOOL bMember = FALSE;
	::CheckTokenMembership(nullptr, pAdmin, &bMember);
	::FreeSid(pAdmin);
	return bMember != FALSE;
}

void EvLogWrite(int nLevel, const wstring& refBody)
{
	SYSTEMTIME tagSt{};
	::GetLocalTime(&tagSt);
	wstring wstrLine =
		Format(L"%04u-%02u-%02u %02u:%02u:%02u.%03u: ", tagSt.wYear, tagSt.wMonth, tagSt.wDay,
			   tagSt.wHour, tagSt.wMinute, tagSt.wSecond, tagSt.wMilliseconds);
	wstrLine += refBody;
	const bool bHasCrlf =
		wstrLine.size() >= 2 && wstrLine[wstrLine.size() - 2] == L'\r' && wstrLine.back() == L'\n';
	if (!bHasCrlf && !wstrLine.empty() && wstrLine.back() == L'\n') {
		wstrLine.pop_back();
	}
	if (!bHasCrlf) {
		wstrLine += L"\r\n";
	}
	const std::string strAnsi = WideToAnsi(wstrLine);
	CriticalSection::Guard tagG(g_LogLock);
	if (g_hLogFile != INVALID_HANDLE_VALUE) {
		DWORD dwWritten = 0;
		::WriteFile(g_hLogFile, strAnsi.data(), static_cast<DWORD>(strAnsi.size()), &dwWritten,
					nullptr);
		::FlushFileBuffers(g_hLogFile);
	}
	HANDLE hStd = ::GetStdHandle(STD_OUTPUT_HANDLE);
	if (!hStd || hStd == INVALID_HANDLE_VALUE || ::GetFileType(hStd) != FILE_TYPE_CHAR) {
		return;
	}
	const bool bColored = (nLevel & 0xFF000000) != 0;
	WORD wOldAttr = 7;
	CONSOLE_SCREEN_BUFFER_INFO tagInfo{};
	if (bColored && ::GetConsoleScreenBufferInfo(hStd, &tagInfo)) {
		wOldAttr = tagInfo.wAttributes;
	}
	if (bColored) {
		::SetConsoleTextAttribute(hStd, static_cast<WORD>(LogColorAttribute(nLevel)));
	}
	DWORD dwWritten = 0;
	::WriteFile(hStd, strAnsi.data(), static_cast<DWORD>(strAnsi.size()), &dwWritten, nullptr);
	if (bColored) {
		::SetConsoleTextAttribute(hStd, wOldAttr);
	}
}

}

wstring EvLogDefaultFileName(bool bService)
{
	return bService ? wstring(kServiceLogName) : wstring(kDefaultLogName);
}

bool EvLogOpenFile(const wstring& refPath)
{
	CriticalSection::Guard tagG(g_LogLock);
	if (g_hLogFile != INVALID_HANDLE_VALUE) {
		if (IEquals(g_wstrLogPath, refPath)) {
			return true;
		}
		::CloseHandle(g_hLogFile);
		g_hLogFile = INVALID_HANDLE_VALUE;
		g_wstrLogPath.clear();
	}
	const wstring wstrDir = PathGetParent(refPath);
	if (!wstrDir.empty()) {
		auto ensure_directory = [](wstring_view wstrViewPath) -> bool {
			if (wstrViewPath.empty()) {
				return false;
			}
			const wstring wstrP = PathNormalize(wstrViewPath);
			if (DirectoryExists(wstrP)) {
				return true;
			}
			for (size_t i = 0; i < wstrP.size(); ++i) {
				if (wstrP[i] == L'\\' && i > 0) {
					const wstring wstrSub = wstrP.substr(0, i);
					if (wstrSub.size() == 2 && wstrSub[1] == L':') {
						continue;
					}
					if (!DirectoryExists(wstrSub)) {
						::CreateDirectoryW(wstrSub.c_str(), nullptr);
					}
				}
			}
			if (!DirectoryExists(wstrP)) {
				::CreateDirectoryW(wstrP.c_str(), nullptr);
			}
			return DirectoryExists(wstrP);
		};
		ensure_directory(wstrDir);
	}
	g_hLogFile = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
							   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (g_hLogFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	g_wstrLogPath = refPath;
	return true;
}

void EvLogClose()
{
	CriticalSection::Guard tagG(g_LogLock);
	if (g_hLogFile != INVALID_HANDLE_VALUE) {
		::CloseHandle(g_hLogFile);
		g_hLogFile = INVALID_HANDLE_VALUE;
	}
	g_wstrLogPath.clear();
}

bool EvLogOpenDefaultDebugLog(bool bService)
{

	wchar_t wszAryTmp[MAX_PATH + 1] = {};
	DWORD dwTmp = ::GetTempPathW(MAX_PATH, wszAryTmp);
	wstring wstrDir = dwTmp ? wstring(wszAryTmp, dwTmp) : PathGetParent(GetExePath());
	while (!wstrDir.empty() && (wstrDir.back() == L'\\' || wstrDir.back() == L'/')) {
		wstrDir.pop_back();
	}
	return EvLogOpenFile(PathJoin(wstrDir, EvLogDefaultFileName(bService)));
}

int EvLogLevelValue(int nLevelIndex)
{
	if (nLevelIndex < 0) {
		nLevelIndex = 0;
	}
	if (nLevelIndex > 3) {
		nLevelIndex = 3;
	}
	return kLevelByIndex[nLevelIndex];
}

int EvLogLevelColorAttribute(int nLevelIndex)
{
	return LogColorAttribute(EvLogLevelValue(nLevelIndex));
}

void EvLogPrintStartupHeader(int app_data, int service)
{
	EvLogWrite(0, L"Everything\n");

	EvLogWrite(0, sizeof(void*) == 4 ? L"Version 1.4.1.1032 (x86)\n" : L"Version 1.4.1.1032\n");

	OSVERSIONINFOW tagOsVi{};
	tagOsVi.dwOSVersionInfoSize = sizeof(tagOsVi);
	int nMajor = 6;
	int nMinor = 2;
	if (::GetVersionExW(&tagOsVi)) {
		nMajor = static_cast<int>(tagOsVi.dwMajorVersion);
		nMinor = static_cast<int>(tagOsVi.dwMinorVersion);
	}
	EvLogWrite(0, Format(L"Windows NT %d.%d\n", nMajor, nMinor));
	SYSTEM_INFO tagSi{};
	::GetSystemInfo(&tagSi);
	EvLogWrite(0, Format(L"Processors %d\n", static_cast<int>(tagSi.dwNumberOfProcessors)));
	EvLogWrite(0, Format(L"IsAdmin %d\n", TokenIsAdmin() ? 1 : 0));
	EvLogWrite(0, Format(L"AppData %d\n", app_data));
	EvLogWrite(0, Format(L"Service %d\n", service));
	EvLogWrite(0, Format(L"cmdline %s\n", ::GetCommandLineW()));
}

bool EvConsoleIsOpen()
{
	CriticalSection::Guard tagG(g_ConsoleLock);
	return g_bConsoleOpen;
}

bool EvConsoleOpen(int app_data, int service)
{
	DWORD dwError = 0;
	{
		CriticalSection::Guard tagG(g_ConsoleLock);
		if (g_bConsoleOpen) {
			return true;
		}

		HANDLE hOldStd = ::GetStdHandle(STD_OUTPUT_HANDLE);
		const DWORD dwOldType = (hOldStd && hOldStd != INVALID_HANDLE_VALUE)
									? ::GetFileType(hOldStd)
									: FILE_TYPE_UNKNOWN;
		::FreeConsole();
		if (!::AllocConsole()) {
			dwError = ::GetLastError();
		} else {
			if (dwOldType == FILE_TYPE_DISK || dwOldType == FILE_TYPE_PIPE) {
				::SetStdHandle(STD_OUTPUT_HANDLE, hOldStd);
			}
			HANDLE hStd = ::GetStdHandle(STD_OUTPUT_HANDLE);
			if (hStd && hStd != INVALID_HANDLE_VALUE) {
				COORD tagSize{};
				tagSize.X = 80;
				tagSize.Y = 4096;
				::SetConsoleScreenBufferSize(hStd, tagSize);
			}
			g_bConsoleOpen = true;
		}
	}
	if (dwError != 0) {
		::MessageBoxW(nullptr, Format(L"AllocConsole failed %d", static_cast<int>(dwError)).c_str(), L"Everything",
					  MB_ICONERROR);
		return false;
	}
	EvLogPrintStartupHeader(app_data, service);
	return true;
}

void EvConsoleClose()
{
	CriticalSection::Guard tagG(g_ConsoleLock);
	if (!g_bConsoleOpen) {
		return;
	}
	::FreeConsole();
	g_bConsoleOpen = false;
}

bool EvConsoleToggle(int app_data, int service)
{
	if (EvConsoleIsOpen()) {
		EvConsoleClose();
		return false;
	}
	return EvConsoleOpen(app_data, service);
}

bool EvLanguageProbe(const wstring& refDataDir, int nLanguageSetting)
{
	const wstring wstrDir = refDataDir.empty() ? PathGetParent(GetExePath()) : refDataDir;
	const wstring wstrPath = PathJoin(wstrDir, L"Everything.lng");
	HANDLE hFile = ::CreateFileW(wstrPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
								 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	EvLogWrite(0, L"lng file opened!\n");
	DWORD dwRead = 0;
	DWORD dwHeaderSize = 0;
	DWORD dwVersion = 0;
	bool bOk = ::ReadFile(hFile, &dwHeaderSize, 4, &dwRead, nullptr) != FALSE && dwRead == 4;
	if (bOk) {
		bOk = ::ReadFile(hFile, &dwVersion, 4, &dwRead, nullptr) != FALSE && dwRead == 4;
	}
	::CloseHandle(hFile);
	if (!bOk) {
		return false;
	}
	EvLogWrite(0, Format(L"header size %u\n", dwHeaderSize));
	EvLogWrite(0, Format(L"version %u\n", dwVersion));
	if (dwVersion != 1) {
		return false;
	}
	EvLogWrite(0, L"got header\n");
	const LANGID tagLangId =
		nLanguageSetting ? static_cast<LANGID>(nLanguageSetting) : ::GetSystemDefaultLangID();
	EvLogWrite(0, Format(L"system default lid %04x\n", static_cast<unsigned>(tagLangId)));
	return true;
}

void EvLog(LogLevel tagLevel, const wchar_t* lpcwszFmt, ...)
{
	va_list tagAp;
	va_start(tagAp, lpcwszFmt);
	wstring wstrBody;
	if (lpcwszFmt) {
		wchar_t wszAryFaStack[512];
		va_list tagFaCopy;
		va_copy(tagFaCopy, tagAp);
		const int nFaN = _vsnwprintf(wszAryFaStack, 511, lpcwszFmt, tagFaCopy);
		va_end(tagFaCopy);
		if (nFaN >= 0 && nFaN < 511) {
			wszAryFaStack[nFaN] = 0;
			wstrBody.assign(wszAryFaStack, static_cast<size_t>(nFaN));
		} else {
			wchar_t* pFaHeap =
				static_cast<wchar_t*>(::HeapAlloc(::GetProcessHeap(), 0, 8192 * sizeof(wchar_t)));
			if (!pFaHeap) {
				wstrBody = wszAryFaStack;
			} else {
				va_copy(tagFaCopy, tagAp);
				_vsnwprintf(pFaHeap, 8191, lpcwszFmt, tagFaCopy);
				va_end(tagFaCopy);
				pFaHeap[8191] = 0;
				wstrBody.assign(pFaHeap);
				::HeapFree(::GetProcessHeap(), 0, pFaHeap);
			}
		}
	}
	va_end(tagAp);
	if (tagLevel == LogLevel::kDebug && !g_bVerbose) {
		return;
	}
	int nIndex = static_cast<int>(tagLevel);
	if (nIndex < 0) {
		nIndex = 0;
	}
	if (nIndex > 3) {
		nIndex = 3;
	}
	EvLogWrite(kLevelByIndex[nIndex], wstrBody);
}

void EvLogSetVerbose(bool bVerbose)
{
	g_bVerbose = bVerbose;
}

bool EvLogGetVerbose()
{
	return g_bVerbose;
}

CriticalSection::CriticalSection()
{
	::InitializeCriticalSection(&m_Cs);
}

CriticalSection::~CriticalSection()
{
	::DeleteCriticalSection(&m_Cs);
}

wstring GetExePath()
{
	std::wstring wstrBuf(MAX_PATH, L'\0');
	for (;;) {
		const DWORD dwN =
			::GetModuleFileNameW(nullptr, wstrBuf.data(), static_cast<DWORD>(wstrBuf.size()));
		if (dwN == 0) {
			return {};
		}
		if (dwN < wstrBuf.size()) {
			wstrBuf.resize(dwN);
			return wstrBuf;
		}
		wstrBuf.resize(wstrBuf.size() * 2);
	}
}

bool ParseInt(wstring_view wstrViewText, int64_t* pOut)
{
	int64_t ullV = 0;
	size_t i = 0;
	bool bNeg = false;
	if (i < wstrViewText.size() && (wstrViewText[i] == L'-' || wstrViewText[i] == L'+')) {
		bNeg = (wstrViewText[i] == L'-');
		++i;
	}
	if (i + 1 < wstrViewText.size()
		&& wstrViewText[i] == L'0'
		&& (wstrViewText[i + 1] == L'x'
		|| wstrViewText[i + 1] == L'X'))
	{
		i += 2;
		while (i < wstrViewText.size()) {
			const wchar_t c = wstrViewText[i];
			int nD;
			if (c >= L'0' && c <= L'9') {
				nD = c - L'0';
			} else if (c >= L'a' && c <= L'f') {
				nD = c - L'a' + 10;
			} else if (c >= L'A' && c <= L'F') {
				nD = c - L'A' + 10;
			} else {
				break;
			}
			ullV = ullV * 16 + nD;
			++i;
		}
	} else {
		while (i < wstrViewText.size() && wstrViewText[i] >= L'0' && wstrViewText[i] <= L'9') {
			ullV = ullV * 10 + (wstrViewText[i] - L'0');
			++i;
		}
	}
	if (pOut) {
		*pOut = bNeg ? -ullV : ullV;
	}
	return true;
}

}
