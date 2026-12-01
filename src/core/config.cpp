#include "ev/config.h"

#include "ev/util.h"

#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>
#include <cwchar>

namespace ev::core {
namespace {

constexpr wchar_t kHeaderComment1[] =
	L"; Please make sure Everything is not running before modifying this file.\r\n";
constexpr wchar_t kHeaderComment2[] =
	L"; settings stored in %APPDATA%\\Everything\\Everything.ini\r\n";
constexpr wchar_t kSectionHeader[] = L"[Everything]\r\n";

constexpr wchar_t kRegKeyUser[] = L"Software\\voidtools\\Everything";
constexpr wchar_t kRegKeyPolicy[] = L"Software\\Policies\\voidtools\\Everything";

}

const wstring* IniSection::Find(wstring_view wstrViewKey) const
{
	for (const IniEntry& refE : entries) {
		if (IEquals(refE.key, wstrViewKey)) {
			return &refE.value;
		}
	}
	return nullptr;
}

wstring* IniSection::FindMutable(wstring_view wstrViewKey)
{
	for (IniEntry& refE : entries) {
		if (IEquals(refE.key, wstrViewKey)) {
			return &refE.value;
		}
	}
	return nullptr;
}

void IniSection::Set(wstring_view wstrViewKey, wstring_view wstrViewValue)
{
	if (wstring* pSlot = FindMutable(wstrViewKey)) {
		*pSlot = wstring(wstrViewValue);
		return;
	}
	entries.push_back(IniEntry{wstring(wstrViewKey), wstring(wstrViewValue)});
}

bool IniSection::Remove(wstring_view wstrViewKey)
{
	for (auto tagIt = entries.begin(); tagIt != entries.end(); ++tagIt) {
		if (IEquals(tagIt->key, wstrViewKey)) {
			entries.erase(tagIt);
			return true;
		}
	}
	return false;
}

void IniFile::Clear()
{
	m_vecSections.clear();
	m_wstrSourcePath.clear();
	m_Encoding = IniEncoding::kAnsi;
}

bool IniFile::LoadFromFile(const wstring& refPath, bool* pMissing)
{
	if (pMissing) {
		*pMissing = false;
	}
	std::string strRaw;
	if (!ReadFileBytes(refPath, strRaw)) {
		const DWORD dwErr = ::GetLastError();
		if (pMissing && (dwErr == ERROR_FILE_NOT_FOUND || dwErr == ERROR_PATH_NOT_FOUND)) {
			*pMissing = true;
			m_wstrSourcePath = refPath;
			return false;
		}

		EV_LOG_WARN(L"failed to load config %s %u ", refPath.c_str(), dwErr);
		return false;
	}
	wstring wstrText;
	IniEncoding tagEnc = IniEncoding::kAnsi;
	if (!DecodeToText(strRaw, &wstrText, &tagEnc)) {
		return false;
	}
	if (strRaw.empty()) {

		EV_LOG_WARN(L"failed to load config empty ini ");
	}
	if (!LoadFromText(wstrText)) {
		return false;
	}
	m_Encoding = tagEnc;
	m_wstrSourcePath = refPath;
	return true;
}

bool IniFile::DecodeToText(const std::string& refRaw, wstring* pOut, IniEncoding* pEnc)
{
	if (!pOut) {
		return false;
	}
	pOut->clear();
	if (pEnc) {
		*pEnc = IniEncoding::kAnsi;
	}
	if (refRaw.empty()) {
		return true;
	}
	const int n = ::MultiByteToWideChar(CP_ACP, 0, refRaw.data(), static_cast<int>(refRaw.size()),
										nullptr, 0);
	if (n <= 0) {
		return false;
	}
	pOut->assign(static_cast<size_t>(n), L'\0');
	::MultiByteToWideChar(CP_ACP, 0, refRaw.data(), static_cast<int>(refRaw.size()), pOut->data(),
						  n);
	return true;
}

std::string IniFile::EncodeFromText(wstring_view wstrViewText, IniEncoding tagEnc)
{
	if (wstrViewText.empty()) {
		return {};
	}
	switch (tagEnc) {
	case IniEncoding::kUtf16Le: {
		std::string strOut;
		strOut.reserve(wstrViewText.size() * 2 + 2);
		strOut.push_back(static_cast<char>(0xFF));
		strOut.push_back(static_cast<char>(0xFE));
		strOut.append(reinterpret_cast<const char*>(wstrViewText.data()), wstrViewText.size() * 2);
		return strOut;
	}
	case IniEncoding::kUtf8Bom: {
		std::string strOut = WideToUtf8(wstrViewText);
		strOut.insert(0, "\xEF\xBB\xBF");
		return strOut;
	}
	case IniEncoding::kUtf8:
		return WideToUtf8(wstrViewText);
	case IniEncoding::kAnsi:
	default: {
		const int n = ::WideCharToMultiByte(CP_ACP, 0, wstrViewText.data(),
											static_cast<int>(wstrViewText.size()), nullptr, 0,
											nullptr, nullptr);
		if (n <= 0) {
			return {};
		}
		std::string strOut(static_cast<size_t>(n), '\0');
		::WideCharToMultiByte(CP_ACP, 0, wstrViewText.data(), static_cast<int>(wstrViewText.size()),
							  strOut.data(), n, nullptr, nullptr);
		return strOut;
	}
	}
}

bool IniFile::LoadFromText(wstring_view wstrViewText)
{
	m_vecSections.clear();
	IniSection* pCurrent = nullptr;
	size_t nPos = 0;
	while (nPos <= wstrViewText.size()) {
		size_t nEnd = wstrViewText.find(L'\n', nPos);
		wstring_view wstrViewLine = (nEnd == wstring_view::npos)
										? wstrViewText.substr(nPos)
										: wstrViewText.substr(nPos, nEnd - nPos);
		if (!wstrViewLine.empty() && wstrViewLine.back() == L'\r') {
			wstrViewLine.remove_suffix(1);
		}
		if (!wstrViewLine.empty()) {
			const wchar_t tagFirst = wstrViewLine[0];
			if (tagFirst == L'#' || tagFirst == L';') {

			} else if (tagFirst == L'[') {
				const size_t nClose = wstrViewLine.find(L']');
				if (nClose != wstring_view::npos) {
					IniSection tagSec;
					tagSec.name = wstring(wstrViewLine.substr(1, nClose - 1));
					m_vecSections.push_back(std::move(tagSec));
					pCurrent = &m_vecSections.back();
				}
			} else {
				const size_t nEq = wstrViewLine.find(L'=');
				if (nEq != wstring_view::npos && pCurrent) {
					const wstring wstrKey(wstrViewLine.substr(0, nEq));
					const wstring wstrValue(wstrViewLine.substr(nEq + 1));
					if (!wstrKey.empty()) {
						pCurrent->Set(wstrKey, wstrValue);
					}
				}
			}
		}
		if (nEnd == wstring_view::npos) {
			break;
		}
		nPos = nEnd + 1;
	}
	return true;
}

bool IniFile::SaveToFile(const wstring& refPath) const
{
	const wstring wstrTarget = refPath;
	const DWORD dwAttr = ::GetFileAttributesW(wstrTarget.c_str());
	if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_READONLY)) {

		EV_LOG_WARN(L"%s is readonly, abort config save ", wstrTarget.c_str());
		return false;
	}

	wstring wstrText;
	wstrText.reserve(64 * 1024);
	wstrText.append(kHeaderComment1);
	wstrText.append(kSectionHeader);
	const IniSection* pSec = FindSection(kConfigSection);
	if (pSec) {
		for (const IniEntry& refE : pSec->entries) {

			wstrText.append(refE.key).append(L"=").append(refE.value).append(L"\r\n");
		}
	}

	const wstring wstrDir = PathGetParent(wstrTarget);
	const wstring wstrTmp =
		wstrDir.empty() ? wstring(kConfigFileTemp) : PathJoin(wstrDir, kConfigFileTemp);
	const std::string strEncoded = EncodeFromText(wstrText, DefaultSaveEncoding());
	if (!WriteFileBytes(wstrTmp, strEncoded.data(), strEncoded.size())) {

		EV_LOG_ERROR(L"failed to create config file %s", wstrTmp.c_str());
		::DeleteFileW(wstrTmp.c_str());
		return false;
	}

	if (!::MoveFileExW(wstrTmp.c_str(), wstrTarget.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		const DWORD dwErr = ::GetLastError();

		EV_LOG_ERROR(L"failed to rename config file %s to %s %d ", wstrTmp.c_str(),
					 wstrTarget.c_str(), dwErr);
		::DeleteFileW(wstrTmp.c_str());
		return false;
	}
	return true;
}

IniSection& IniFile::GetOrAddSection(wstring_view wstrViewName)
{
	for (IniSection& refSec : m_vecSections) {
		if (IEquals(refSec.name, wstrViewName)) {
			return refSec;
		}
	}
	m_vecSections.push_back(IniSection{wstring(wstrViewName), {}});
	return m_vecSections.back();
}

const IniSection* IniFile::FindSection(wstring_view wstrViewName) const
{
	for (const IniSection& refSec : m_vecSections) {
		if (IEquals(refSec.name, wstrViewName)) {
			return &refSec;
		}
	}
	return nullptr;
}

bool IniFile::HasKey(wstring_view wstrViewSection, wstring_view wstrViewKey) const
{
	const IniSection* pSec = FindSection(wstrViewSection);
	if (!pSec) {
		return false;
	}
	return pSec->Find(wstrViewKey) != nullptr;
}

wstring IniFile::GetString(wstring_view wstrViewSection, wstring_view wstrViewKey,
						   wstring_view wstrViewDef) const
{
	const IniSection* pSec = FindSection(wstrViewSection);
	if (!pSec) {
		return wstring(wstrViewDef);
	}
	const wstring* pV = pSec->Find(wstrViewKey);
	return pV ? *pV : wstring(wstrViewDef);
}

bool IniFile::GetBool(wstring_view wstrViewSection, wstring_view wstrViewKey, bool bDef) const
{
	const IniSection* pSec = FindSection(wstrViewSection);
	if (!pSec) {
		return bDef;
	}
	const wstring* pV = pSec->Find(wstrViewKey);
	if (!pV) {
		return bDef;
	}
	int64_t ullNum = 0;
	ParseInt(*pV, &ullNum);
	return ullNum != 0;
}

int IniFile::GetInt(wstring_view wstrViewSection, wstring_view wstrViewKey, int nDef) const
{
	const IniSection* pSec = FindSection(wstrViewSection);
	if (!pSec) {
		return nDef;
	}
	const wstring* pV = pSec->Find(wstrViewKey);
	if (!pV) {
		return nDef;
	}
	int64_t ullNum = 0;
	ParseInt(*pV, &ullNum);
	return static_cast<int>(ullNum);
}

uint32_t IniFile::GetUInt(wstring_view wstrViewSection, wstring_view wstrViewKey,
						  uint32_t ulDef) const
{
	const IniSection* pSec = FindSection(wstrViewSection);
	if (!pSec) {
		return ulDef;
	}
	const wstring* pV = pSec->Find(wstrViewKey);
	if (!pV) {
		return ulDef;
	}
	int64_t ullNum = 0;
	ParseInt(*pV, &ullNum);
	return static_cast<uint32_t>(ullNum);
}

int8_t IniFile::GetChar(wstring_view wstrViewSection, wstring_view wstrViewKey, int8_t tagDef) const
{
	return static_cast<int8_t>(GetInt(wstrViewSection, wstrViewKey, tagDef));
}

uint32_t IniFile::GetHex(wstring_view wstrViewSection, wstring_view wstrViewKey,
						 uint32_t ulDef) const
{
	return static_cast<uint32_t>(GetInt(wstrViewSection, wstrViewKey, static_cast<int>(ulDef)));
}

void IniFile::SetString(wstring_view wstrViewSection, wstring_view wstrViewKey,
						wstring_view wstrViewValue)
{
	GetOrAddSection(wstrViewSection).Set(wstrViewKey, wstrViewValue);
}

void IniFile::SetBool(wstring_view wstrViewSection, wstring_view wstrViewKey, bool bValue)
{
	SetString(wstrViewSection, wstrViewKey, bValue ? L"1" : L"0");
}

void IniFile::SetInt(wstring_view wstrViewSection, wstring_view wstrViewKey, int nValue)
{
	SetString(wstrViewSection, wstrViewKey, FormatInt(nValue));
}

namespace {

const wchar_t kPolicySubkey[] = L"Software\\Policies\\voidtools\\Everything";
const vector<std::pair<wstring, wstring>>* g_pPolicyEntriesForTest = nullptr;

void SetPolicyEntriesForTestImpl(const vector<std::pair<wstring, wstring>>* entries)
{
	g_pPolicyEntriesForTest = entries;
}

bool EnumeratePolicyEntriesImpl(vector<std::pair<wstring, wstring>>* out)
{
	if (!out) {
		return false;
	}
	out->clear();
	if (g_pPolicyEntriesForTest) {
		*out = *g_pPolicyEntriesForTest;
		return !out->empty();
	}
	HKEY hKey = nullptr;
	if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPolicySubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
		return false;
	}
	for (DWORD dwIndex = 0;; ++dwIndex) {
		wchar_t wszAryName[256] = {};
		DWORD dwName = static_cast<DWORD>(std::size(wszAryName));
		BYTE pData[1024] = {};
		DWORD dwData = sizeof(pData);
		DWORD dwType = 0;
		const LONG nRc =
			::RegEnumValueW(hKey, dwIndex, wszAryName, &dwName, nullptr, &dwType, pData, &dwData);
		if (nRc == ERROR_NO_MORE_ITEMS) {
			break;
		}
		if (nRc != ERROR_SUCCESS) {
			break;
		}
		if (dwType != REG_SZ || dwName == 0 || dwData < sizeof(wchar_t)) {
			continue;
		}
		wstring wstrValue(reinterpret_cast<const wchar_t*>(pData), dwData / sizeof(wchar_t));
		while (!wstrValue.empty() && wstrValue.back() == L'\0') {
			wstrValue.pop_back();
		}
		out->emplace_back(wstring(wszAryName, dwName), std::move(wstrValue));
	}
	::RegCloseKey(hKey);
	return !out->empty();
}

bool GetMachineNameForDb(wstring* out)
{
	wchar_t wszAryBuf[MAX_COMPUTERNAME_LENGTH + 1] = {};
	DWORD dwSize = static_cast<DWORD>(std::size(wszAryBuf));
	if (!::GetComputerNameW(wszAryBuf, &dwSize) || dwSize == 0) {
		return false;
	}
	out->assign(wszAryBuf, dwSize);
	return true;
}

bool GetUserNameForDb(wstring* out)
{
	wchar_t wszAryBuf[257] = {};
	DWORD dwSize = static_cast<DWORD>(std::size(wszAryBuf));
	if (!::GetUserNameW(wszAryBuf, &dwSize) || dwSize == 0) {
		return false;
	}
	out->assign(wszAryBuf, dwSize > 0 ? dwSize - 1 : 0);
	return true;
}

template <typename T> T ParsePolicyText(const wstring& text, T def);
template <> wstring ParsePolicyText<wstring>(const wstring& text, wstring def)
{
	return text;
}
long long PolicyToInt(const wstring& text)
{
	wchar_t* pEnd = nullptr;
	const long long nValue = ::wcstoll(text.c_str(), &pEnd, 0);
	return pEnd && pEnd != text.c_str() ? nValue : 0;
}
template <> bool ParsePolicyText<bool>(const wstring& text, bool def)
{
	(void)def;
	return PolicyToInt(text) != 0;
}
template <> int ParsePolicyText<int>(const wstring& text, int def)
{
	(void)def;
	return static_cast<int>(PolicyToInt(text));
}
template <> uint32_t ParsePolicyText<uint32_t>(const wstring& text, uint32_t def)
{
	(void)def;
	return static_cast<uint32_t>(PolicyToInt(text));
}
template <> int8_t ParsePolicyText<int8_t>(const wstring& text, int8_t def)
{
	(void)def;
	return static_cast<int8_t>(PolicyToInt(text));
}

const wstring* FindPolicyEntry(const vector<std::pair<wstring, wstring>>& refEntries,
							   const wchar_t* lpcwszName)
{
	for (const auto& refEntry : refEntries) {
		if (IEquals(refEntry.first, lpcwszName)) {
			return &refEntry.second;
		}
	}
	return nullptr;
}

}

bool EnumeratePolicyEntries(vector<std::pair<wstring, wstring>>* out)
{
	return EnumeratePolicyEntriesImpl(out);
}

void SetPolicyEntriesForTest(const vector<std::pair<wstring, wstring>>* entries)
{
	SetPolicyEntriesForTestImpl(entries);
}

void Config::Load(const IniFile& refIni, const wchar_t* lpcwszSection)
{

	vector<std::pair<wstring, wstring>> vecPolicyEntries;
	EnumeratePolicyEntriesImpl(&vecPolicyEntries);
#define L_(x) L##x
#define EV_CFG_LOAD(kind, name, def)                                                               \
	do {                                                                                           \
		const wstring* pPolicyValue = FindPolicyEntry(vecPolicyEntries, L_(#name));                \
		if (pPolicyValue) {                                                                        \
			name = ParsePolicyText<EV_CFG_T(kind)>(*pPolicyValue, name);                           \
		} else if (refIni.HasKey(lpcwszSection, L_(#name))) {                                      \
			name = static_cast<EV_CFG_T(kind)>(                                                    \
				refIni.EV_CFG_GET(kind)(lpcwszSection, L_(#name), name));                          \
		}                                                                                          \
	} while (0);
	EV_CONFIG_KEYS(EV_CFG_LOAD)
	EV_CONFIG_EXTRA_KEYS(EV_CFG_LOAD)
#undef EV_CFG_LOAD
#undef L_

	if (const wstring* pAppData = FindPolicyEntry(vecPolicyEntries, L"app_data")) {
		app_data = ParsePolicyText<int8_t>(*pAppData, app_data);
	} else if (refIni.HasKey(lpcwszSection, L"app_data")) {
		app_data = refIni.GetChar(lpcwszSection, L"app_data", app_data);
	}
	if (const wstring* pAllowIndex = FindPolicyEntry(vecPolicyEntries, L"allow_index_change")) {
		allow_index_change = ParsePolicyText<int8_t>(*pAllowIndex, allow_index_change);
	} else if (refIni.HasKey(lpcwszSection, L"allow_index_change")) {
		allow_index_change =
			refIni.GetChar(lpcwszSection, L"allow_index_change", allow_index_change);
	}
}

void Config::Save(IniFile& refIni, bool bOnlyChanged, const wchar_t* lpcwszSection) const
{
	(void)bOnlyChanged;
	IniSection& refSec = refIni.GetOrAddSection(lpcwszSection);
	refSec.entries.clear();

#define EV_CFG_FMT_INT(v) FormatInt(v)
#define EV_CFG_FMT_UINT(v) Format(L"%llu", static_cast<unsigned long long>(v))
#define EV_CFG_FMT_CHAR(v) FormatInt(static_cast<int>(v))
#define EV_CFG_FMT_HEX(v) Format(L"0x%08x", v)
#define EV_CFG_FMT_STRING(v) wstring(v)

	if (app_data != 0) {
		refSec.Set(L"app_data", EV_CFG_FMT_CHAR(app_data));
	}
	refSec.Set(L"run_as_admin", EV_CFG_FMT_CHAR(run_as_admin));
	refSec.Set(L"allow_http_server", EV_CFG_FMT_CHAR(allow_http_server));
	refSec.Set(L"allow_etp_server", EV_CFG_FMT_CHAR(allow_etp_server));
#define EV_CFG_SAVE(kind, name, def) refSec.Set(L"" #name, EV_CFG_FMT_##kind(name));
	EV_CONFIG_KEYS(EV_CFG_SAVE)
	EV_CONFIG_EXTRA_KEYS(EV_CFG_SAVE)
#undef EV_CFG_SAVE
#undef EV_CFG_FMT_INT
#undef EV_CFG_FMT_UINT
#undef EV_CFG_FMT_CHAR
#undef EV_CFG_FMT_HEX
#undef EV_CFG_FMT_STRING

	if (app_data == 0) {
		refSec.Remove(L"app_data");
	}
}

bool ReadRegistryString(HKEY hRoot, const wchar_t* lpcwszSubkey, const wchar_t* lpcwszValue,
						wstring* pOut)
{
	HKEY hKey = nullptr;
	if (::RegOpenKeyExW(hRoot, lpcwszSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
		return false;
	}
	DWORD dwType = 0;
	DWORD dwBytes = 0;
	LONG nRc = ::RegQueryValueExW(hKey, lpcwszValue, nullptr, &dwType, nullptr, &dwBytes);
	if (nRc != ERROR_SUCCESS || dwType != REG_SZ || dwBytes < sizeof(wchar_t)) {
		::RegCloseKey(hKey);
		return false;
	}
	std::wstring wstrBuf(dwBytes / sizeof(wchar_t) + 1, L'\0');
	nRc = ::RegQueryValueExW(hKey, lpcwszValue, nullptr, &dwType,
							 reinterpret_cast<LPBYTE>(wstrBuf.data()), &dwBytes);
	::RegCloseKey(hKey);
	if (nRc != ERROR_SUCCESS || dwType != REG_SZ) {
		return false;
	}
	wstrBuf.resize(wcslen(wstrBuf.c_str()));
	if (pOut) {
		*pOut = wstrBuf;
	}
	return true;
}

bool ReadRegistryDword(HKEY hRoot, const wchar_t* lpcwszSubkey, const wchar_t* lpcwszValue,
					   DWORD* dwPOut)
{
	static const REGSAM pKViews[] = {0, KEY_WOW64_64KEY, KEY_WOW64_32KEY};
	for (REGSAM tagView : pKViews) {
		HKEY hKey = nullptr;
		if (::RegOpenKeyExW(hRoot, lpcwszSubkey, 0, KEY_READ | tagView, &hKey) != ERROR_SUCCESS) {
			continue;
		}
		BYTE pBuffer[0x100] = {0};
		DWORD dwType = 0;
		DWORD dwBytes = sizeof(pBuffer);
		const LONG nRc = ::RegQueryValueExW(hKey, lpcwszValue, nullptr, &dwType, pBuffer, &dwBytes);
		::RegCloseKey(hKey);
		if (nRc != ERROR_SUCCESS) {
			continue;
		}
		if (dwType == REG_DWORD && dwBytes >= sizeof(DWORD)) {
			if (dwPOut) {
				memcpy(dwPOut, pBuffer, sizeof(DWORD));
			}
			return true;
		}

		if (dwBytes >= sizeof(DWORD)) {
			if (dwPOut) {
				memcpy(dwPOut, pBuffer, sizeof(DWORD));
			}
			return true;
		}
	}
	return false;
}

bool WriteRegistryString(HKEY hRoot, const wchar_t* lpcwszSubkey, const wchar_t* lpcwszValue,
						 wstring_view wstrViewData)
{
	HKEY hKey = nullptr;
	DWORD dwDisp = 0;
	if (::RegCreateKeyExW(hRoot, lpcwszSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, &dwDisp) !=
		ERROR_SUCCESS)
	{
		return false;
	}
	const DWORD dwBytes = static_cast<DWORD>((wstrViewData.size() + 1) * sizeof(wchar_t));
	const LONG nRc = ::RegSetValueExW(hKey, lpcwszValue, 0, REG_SZ,
									  reinterpret_cast<const BYTE*>(wstrViewData.data()), dwBytes);
	::RegCloseKey(hKey);
	return nRc == ERROR_SUCCESS;
}

bool WriteRegistryDword(HKEY hRoot, const wchar_t* lpcwszSubkey, const wchar_t* lpcwszValue,
						DWORD dwData)
{
	HKEY hKey = nullptr;
	DWORD dwDisp = 0;
	if (::RegCreateKeyExW(hRoot, lpcwszSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, &dwDisp) !=
		ERROR_SUCCESS)
	{
		return false;
	}
	const LONG nRc = ::RegSetValueExW(hKey, lpcwszValue, 0, REG_DWORD,
									  reinterpret_cast<const BYTE*>(&dwData), sizeof(dwData));
	::RegCloseKey(hKey);
	return nRc == ERROR_SUCCESS;
}

namespace {

wstring AppDataConfigDir()
{
	const wstring wstrAppdata = GetAppDataRoaming();
	if (wstrAppdata.empty()) {
		return {};
	}
	return PathJoin(wstrAppdata, L"Everything");
}

}

wstring InstanceSuffixedName(const wstring& refBase, const wstring& refInstance)
{
	if (refInstance.empty()) {
		return refBase;
	}
	return refBase + L"-" + refInstance;
}

wstring BuildDatabasePath(const wstring& refDataDir, bool bMultiUser, const wstring& refMachineName,
						  const wstring& refUserName, const wstring& refInstanceName)
{
	if (refDataDir.empty()) {
		return {};
	}
	if (bMultiUser) {

		return PathJoin(refDataDir, Format(L"Everything.%s.%s.db", refMachineName.c_str(),
										   refUserName.c_str()));
	}

	wstring wstrName = InstanceSuffixedName(L"Everything", refInstanceName);
	wstrName += L".db";
	return PathJoin(refDataDir, wstrName);
}

ConfigLocation ResolveConfigLocation(const wstring& refConfigOverride,
									 const wstring& refInstanceName, bool bNoDb, bool bReadOnly)
{

	const wstring wstrConfigFile = InstanceSuffixedName(L"Everything", refInstanceName) + L".ini";
	ConfigLocation tagLoc;
	tagLoc.no_db = bNoDb;
	tagLoc.read_only = bReadOnly;

	const wstring wstrExeDir = PathGetParent(GetExePath());
	if (!refConfigOverride.empty()) {

		tagLoc.ini_path = refConfigOverride;
		tagLoc.data_dir = PathGetParent(tagLoc.ini_path);
		tagLoc.is_portable = IEquals(tagLoc.data_dir, wstrExeDir);
	} else {

		tagLoc.ini_path = PathJoin(wstrExeDir, wstrConfigFile);
		tagLoc.data_dir = wstrExeDir;
		tagLoc.is_portable = true;

		std::string strRaw;
		if (ReadFileBytes(tagLoc.ini_path, strRaw) && !strRaw.empty()) {
			wstring wstrText;
			IniEncoding tagEnc = IniEncoding::kAnsi;
			if (IniFile::DecodeToText(strRaw, &wstrText, &tagEnc)) {
				IniFile tagPeek;
				if (tagPeek.LoadFromText(wstrText)
					&& tagPeek.GetBool(kConfigSection, L"app_data", false))
				{
					const wstring wstrDir = AppDataConfigDir();
					if (!wstrDir.empty()) {
						tagLoc.data_dir = wstrDir;
						tagLoc.ini_path = PathJoin(wstrDir, wstrConfigFile);
						tagLoc.is_portable = false;
						tagLoc.from_registry = true;
					}
				}
			}
		}
	}

	std::string strRaw;
	if (!bNoDb
		&& !tagLoc.ini_path.empty()
		&& ReadFileBytes(tagLoc.ini_path, strRaw)
		&& !strRaw.empty())
	{
		wstring wstrText;
		IniEncoding tagEnc = IniEncoding::kAnsi;
		if (IniFile::DecodeToText(strRaw, &wstrText, &tagEnc)) {
			IniFile tagTmp;
			if (tagTmp.LoadFromText(wstrText)) {
				const wstring wstrDbLocation =
					tagTmp.GetString(kConfigSection, L"db_location", L"");
				const bool bMultiUser =
					tagTmp.GetBool(kConfigSection, L"db_multi_user_filename", false);
				if (!wstrDbLocation.empty()) {
					tagLoc.db_path = wstrDbLocation;

					std::wstring wstrDbExt;
					{
						const size_t nDbSlash = tagLoc.db_path.find_last_of(L"\\/");
						const std::wstring wstrDbName = nDbSlash == std::wstring::npos
															? tagLoc.db_path
															: tagLoc.db_path.substr(nDbSlash + 1);
						const size_t nDbDot = wstrDbName.find_last_of(L'.');
						if (nDbDot != std::wstring::npos && nDbDot != 0) {
							wstrDbExt = wstrDbName.substr(nDbDot);
						}
					}

					wstring wstrMachine;
					wstring wstrUser;
					if (bMultiUser) {
						GetMachineNameForDb(&wstrMachine);
						GetUserNameForDb(&wstrUser);
					}
					if (!IEquals(wstrDbExt, L".db")) {
						tagLoc.db_path = BuildDatabasePath(tagLoc.db_path, bMultiUser, wstrMachine,
														   wstrUser, refInstanceName);
					}
				} else {
					wstring wstrMachine;
					wstring wstrUser;
					if (bMultiUser) {
						GetMachineNameForDb(&wstrMachine);
						GetUserNameForDb(&wstrUser);
					}
					tagLoc.db_path = BuildDatabasePath(tagLoc.data_dir, bMultiUser, wstrMachine,
													   wstrUser, refInstanceName);
				}
			}
		}
	}
	if (tagLoc.db_path.empty() && !bNoDb) {
		tagLoc.db_path = BuildDatabasePath(tagLoc.data_dir, false, L"", L"", refInstanceName);
	}
	return tagLoc;
}

}
