#include "ev/cmdline.h"
#include "ev/config.h"
#include "ev/index.h"
#include "ev/util.h"

#include <cstring>

namespace ev::core {
namespace {

wstring TempDir()
{
	wchar_t wszAryTmpBuf[MAX_PATH + 1] = {0};
	const DWORD dwTmpN = ::GetTempPathW(MAX_PATH, wszAryTmpBuf);
	wstring wstrTmpDir(wszAryTmpBuf, dwTmpN);
	while (!wstrTmpDir.empty() && (wstrTmpDir.back() == L'\\' || wstrTmpDir.back() == L'/')) {
		wstrTmpDir.pop_back();
	}
	const wstring wstrBase = wstrTmpDir;
	return PathJoin(wstrBase.empty() ? L"." : wstrBase, L"ev_core_selftest");
}

wstring g_wstrSelfTestDetail;

int Fail(int nCode, const wchar_t* lpcwszWhat)
{
	wstring wstrLine = L"[core] case ";
	wstrLine += FormatInt(nCode);
	wstrLine += L" failed: ";
	wstrLine += (lpcwszWhat ? lpcwszWhat : L"");
	g_wstrSelfTestDetail += wstrLine;
	g_wstrSelfTestDetail.push_back(L'\n');
	OutputDebugStringW(wstrLine.c_str());
	OutputDebugStringW(L"\n");
	return nCode;
}

}

const wstring& SelfTestDetail()
{
	return g_wstrSelfTestDetail;
}

int SelfTest()
{
	g_wstrSelfTestDetail.clear();
	const wstring wstrDir = TempDir();
	{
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
		if (!ensure_directory(wstrDir)) {
			return Fail(1, L"EnsureDirectory(temp dir)");
		}
	}
	const wstring wstrIniPath = PathJoin(wstrDir, L"Everything.ini");
	::DeleteFileW(wstrIniPath.c_str());
	::DeleteFileW((wstrIniPath + L".tmp").c_str());

	if (PathJoin(L"C:\\a", L"b") != L"C:\\a\\b") {
		return Fail(2, L"PathJoin abs");
	}
	if (PathJoin(L"C:\\a\\", L"\\b") != L"C:\\a\\b") {
		return Fail(3, L"PathJoin sep collapse");
	}
	if (PathJoin(L"http://host", L"p") != L"http://host/p") {
		return Fail(4, L"PathJoin url-like");
	}
	{
		wstring_view wstrViewP = L"C:\\a\\b\\c.txt";
		size_t nSl = wstrViewP.find_last_of(L"\\/");
		wstring wstrNm =
			nSl == wstring_view::npos ? wstring(wstrViewP) : wstring(wstrViewP.substr(nSl + 1));
		if (wstrNm != L"c.txt") {
			return Fail(5, L"PathGetFileName");
		}
	}
	{
		wstring_view wstrViewPx = L"C:\\a\\b\\c.txt";
		size_t nPs = wstrViewPx.find_last_of(L"\\/");
		wstring wstrPn =
			nPs == wstring_view::npos ? wstring(wstrViewPx) : wstring(wstrViewPx.substr(nPs + 1));
		size_t nPd = wstrPn.find_last_of(L'.');
		wstring wstrPe = (nPd == wstring::npos || nPd == 0) ? wstring() : wstrPn.substr(nPd);
		if (wstrPe != L".txt") {
			return Fail(6, L"PathGetExtension");
		}
	}
	if (PathGetParent(L"C:\\a\\b\\c.txt") != L"C:\\a\\b") {
		return Fail(8, L"PathGetParent");
	}
	{
		const wstring wstrExpanded = ExpandEnvironment(L"%SystemDrive%\\x");
		if (wstrExpanded.empty() || wstrExpanded.find(L"%SystemDrive%") != wstring::npos) {
			return Fail(9, L"ExpandEnvironment");
		}
	}
	{
		const wstring wstrExe = GetExePath();
		if (wstrExe.empty() || !FileExists(wstrExe)) {
			return Fail(10, L"GetExePath/FileExists");
		}
		const wstring wstrExeDir = PathGetParent(GetExePath());
		if (wstrExeDir.empty() || !DirectoryExists(wstrExeDir)) {
			return Fail(11, L"GetExeDir/DirectoryExists");
		}
	}
	{
		wchar_t wszAryTmpBuf2[MAX_PATH + 1] = {0};
		const DWORD dwTmpN2 = ::GetTempPathW(MAX_PATH, wszAryTmpBuf2);
		wstring wstrTmp2(wszAryTmpBuf2, dwTmpN2);
		while (!wstrTmp2.empty() && (wstrTmp2.back() == L'\\' || wstrTmp2.back() == L'/')) {
			wstrTmp2.pop_back();
		}
		const wstring wstrTmp = wstrTmp2;
		if (wstrTmp.empty() || !DirectoryExists(wstrTmp)) {
			return Fail(12, L"GetTempDir");
		}
	}

	if (PathNormalize(L"C:\\a\\..\\b") != L"C:\\b") {
		return Fail(13, L"PathNormalize dotdot");
	}

	{
		int64_t ullV = 0;
		if (!ParseInt(L"0x1F", &ullV) || ullV != 31) {
			return Fail(14, L"ParseInt hex");
		}
		if (!ParseInt(L"12abc", &ullV) || ullV != 12) {
			return Fail(15, L"ParseInt trailing garbage");
		}
		if (!ParseInt(L"-7", &ullV) || ullV != -7) {
			return Fail(16, L"ParseInt negative");
		}
		if (!ParseInt(L" 5", &ullV) || ullV != 0) {
			return Fail(17, L"ParseInt no-trim");
		}
	}

	if (IniFile::DefaultSaveEncoding() != IniEncoding::kAnsi) {
		return Fail(18, L"DefaultSaveEncoding==kAnsi");
	}
	{
		const wstring wstrText = L"[Everything]\r\ninstance_name=abc\r\n";
		const std::string strEncoded = IniFile::EncodeFromText(wstrText, IniEncoding::kAnsi);
		wstring wstrDecoded;
		IniEncoding tagEnc = IniEncoding::kUtf16Le;
		if (!IniFile::DecodeToText(strEncoded, &wstrDecoded, &tagEnc)) {
			return Fail(19, L"DecodeToText(ANSI)");
		}
		if (tagEnc != IniEncoding::kAnsi || wstrDecoded != wstrText) {
			return Fail(20, L"ANSI round-trip");
		}
	}
	{
		const std::string strU16 = IniFile::EncodeFromText(L"A", IniEncoding::kUtf16Le);
		if (strU16.size() != 4
			|| static_cast<unsigned char>(strU16[0]) != 0xFF
			|| static_cast<unsigned char>(strU16[1]) != 0xFE
			|| strU16[2] != 'A'
			|| strU16[3] != 0)
		{
			return Fail(21, L"EncodeFromText(UTF-16LE) bytes");
		}
	}
	{
		const std::string strB = IniFile::EncodeFromText(L"A", IniEncoding::kUtf8Bom);
		if (strB.size() != 4
			|| static_cast<unsigned char>(strB[0]) != 0xEF
			|| static_cast<unsigned char>(strB[1]) != 0xBB
			|| static_cast<unsigned char>(strB[2]) != 0xBF
			|| strB[3] != 'A')
		{
			return Fail(22, L"EncodeFromText(UTF-8 BOM) bytes");
		}
	}

	{
		IniFile tagIni;
		tagIni.SetString(kConfigSection, L"instance_name", L"abc");
		tagIni.SetInt(kConfigSection, L"http_server_port", 8080);
		tagIni.SetString(L"Other", L"keep_me", L"yes");
		if (!tagIni.SaveToFile(wstrIniPath)) {
			return Fail(23, L"SaveToFile");
		}
		if (!FileExists(wstrIniPath)) {
			return Fail(24, L"ini exists");
		}
		if (FileExists(wstrIniPath + L".tmp")) {
			return Fail(25, L"tmp renamed");
		}
		std::string strRaw;
		if (!ReadFileBytes(wstrIniPath, strRaw)) {
			return Fail(26, L"ReadFileBytes(ini)");
		}
		const std::string strHeader1 =
			"; Please make sure Everything is not running before modifying this file.\r\n";
		if (strRaw.compare(0, strHeader1.size(), strHeader1) != 0) {
			return Fail(27, L"header1 prefix");
		}
		if (strRaw.find("[Everything]\r\n") == std::string::npos) {
			return Fail(28, L"[Everything] header");
		}
		if (strRaw.find("keep_me") != std::string::npos) {
			return Fail(29, L"unknown section dropped");
		}
	}
	{
		IniFile tagLoad;
		bool bMissing = true;
		if (!tagLoad.LoadFromFile(wstrIniPath, &bMissing) || bMissing) {
			return Fail(30, L"LoadFromFile");
		}
		if (tagLoad.Encoding() != IniEncoding::kAnsi) {
			return Fail(31, L"LoadFromFile encoding");
		}
		if (tagLoad.GetString(kConfigSection, L"instance_name", L"") != L"abc") {
			return Fail(32, L"GetString");
		}
		if (tagLoad.GetInt(kConfigSection, L"http_server_port", 0) != 8080) {
			return Fail(33, L"GetInt");
		}
		if (tagLoad.HasKey(kConfigSection, L"run_as_admin")) {
			return Fail(34, L"HasKey false");
		}
		if (!tagLoad.GetString(L"Other", L"keep_me", L"").empty()) {
			return Fail(35, L"unknown section loaded");
		}

		IniFile tagExtra;
		tagExtra.SetString(kConfigSection, L"alpha", L"255");
		tagExtra.SetString(kConfigSection, L"preview_context", L"0x1f");
		if (tagExtra.GetChar(kConfigSection, L"alpha", 0) != static_cast<int8_t>(-1)) {
			return Fail(36, L"GetChar int8 semantics");
		}
		if (tagExtra.GetHex(kConfigSection, L"preview_context", 0) != 31u) {
			return Fail(37, L"GetHex 0x prefix");
		}
	}

	{
		Config tagCfg;
		if (tagCfg.allow_multiple_instances != 0) {
			return Fail(38, L"Reset default");
		}
		tagCfg.instance_name = L"MainInstance";
		tagCfg.http_server_port = 1234;
		tagCfg.index_date_modified = 1;
		IniFile tagIni;
		if (!tagIni.LoadFromFile(wstrIniPath)) {
			return Fail(39, L"Config load base ini");
		}
		tagCfg.Save(tagIni, true);
		if (!tagIni.SaveToFile(wstrIniPath)) {
			return Fail(40, L"Config SaveToFile");
		}
		IniFile tagReloaded;
		if (!tagReloaded.LoadFromFile(wstrIniPath)) {
			return Fail(41, L"Config reload");
		}
		Config tagCfg2;
		tagCfg2.Load(tagReloaded);
		if (tagCfg2.instance_name != L"MainInstance") {
			return Fail(42, L"cfg.instance_name round-trip");
		}
		if (tagCfg2.http_server_port != 1234) {
			return Fail(43, L"cfg.http_server_port round-trip");
		}
		if (tagCfg2.index_date_modified == 0) {
			return Fail(44, L"cfg.index_date_modified round-trip");
		}
		if (!tagReloaded.HasKey(kConfigSection, L"run_as_admin")) {
			return Fail(45, L"full rewrite run_as_admin");
		}
		if (tagReloaded.GetString(kConfigSection, L"run_as_admin", L"") != L"0") {
			return Fail(46, L"run_as_admin value");
		}
		if (tagReloaded.HasKey(kConfigSection, L"app_data")) {
			return Fail(48, L"app_data removed when 0");
		}
	}

	{
		wchar_t wszAryExe[MAX_PATH] = {};
		::GetModuleFileNameW(nullptr, wszAryExe, static_cast<DWORD>(std::size(wszAryExe)));
		wstring wstrOrigIni738 = wszAryExe;
		const size_t nExeDirPos = wstrOrigIni738.find_last_of(L"\\/");
		if (nExeDirPos != wstring::npos) {
			wstrOrigIni738.resize(nExeDirPos + 1);
		}
		wstrOrigIni738 += L"Everything.ini";
		if (!FileExists(wstrOrigIni738.c_str())) {
			return 0;
		}
		if (kConfigKeyCount != 738) {
			return Fail(911, L"ini738: kConfigKeyCount != 738");
		}
		if (kConfigTableKeyCount != 397) {
			return Fail(912, L"ini738: table count != 397");
		}
		if (kConfigExtraKeyCount != 341) {
			return Fail(913, L"ini738: extra count != 341");
		}
		IniFile tagIniOrig;
		if (!tagIniOrig.LoadFromFile(wstrOrigIni738)) {
			return Fail(914, L"ini738: LoadFromFile original");
		}
		const IniSection* pOrigSec = tagIniOrig.FindSection(kConfigSection);
		if (pOrigSec == nullptr || pOrigSec->entries.size() != 738) {
			return Fail(915, L"ini738: original [Everything] key count != 738");
		}
		Config tagCfg738;
		tagCfg738.Load(tagIniOrig);

		auto ini_string = [&](const wchar_t* key, wstring* out) -> bool {
			wstring value = tagIniOrig.GetString(kConfigSection, key, L"\x01");
			if (value == L"\x01") {
				return false;
			}
			*out = value;
			return true;
		};
		auto ini_int = [&](const wchar_t* key, int64_t def) -> int64_t {
			wstring value;
			if (!ini_string(key, &value)) {
				return def;
			}
			int64_t parsed = 0;
			return ParseInt(value, &parsed) ? parsed : def;
		};
		if (ini_int(L"window_x", tagCfg738.window_x) != tagCfg738.window_x) {
			return Fail(916, L"ini738: window_x");
		}
		if (ini_int(L"window_wide", tagCfg738.window_wide) != tagCfg738.window_wide) {
			return Fail(917, L"ini738: window_wide");
		}
		if (ini_int(L"window_high", tagCfg738.window_high) != tagCfg738.window_high) {
			return Fail(918, L"ini738: window_high");
		}
		if (ini_int(L"alpha", tagCfg738.alpha) != tagCfg738.alpha) {
			return Fail(919, L"ini738: alpha");
		}
		if (ini_int(L"run_as_admin", tagCfg738.run_as_admin) != tagCfg738.run_as_admin) {
			return Fail(920, L"ini738: run_as_admin");
		}
		if (ini_int(L"allow_http_server", tagCfg738.allow_http_server) !=
			tagCfg738.allow_http_server)
		{
			return Fail(921, L"ini738: allow_*_server");
		}
		{
			wstring sort_value;
			if (ini_string(L"sort", &sort_value) && sort_value != tagCfg738.sort) {
				return Fail(922, L"ini738: sort");
			}
		}

		if (ini_int(L"name_column_width", tagCfg738.name_column_width) !=
			tagCfg738.name_column_width)
		{
			return Fail(923, L"ini738: extra name_column_width");
		}
		{
			wstring keys_value;
			if (ini_string(L"file_new_search_window_keys", &keys_value)
				&& keys_value != tagCfg738.file_new_search_window_keys)
			{
				return Fail(924, L"ini738: extra *_keys raw");
			}
		}
		{
			wstring color_value;
			if (ini_string(L"translucent_selection_rectangle_background_color", &color_value)
				&& color_value != tagCfg738.translucent_selection_rectangle_background_color)
			{
				return Fail(925, L"ini738: extra empty color");
			}
		}
		{
			wstring guids_value;
			if (ini_string(L"ntfs_volume_guids", &guids_value) && !guids_value.empty()) {
				if (tagCfg738.ntfs_volume_guids.empty()
					|| tagCfg738.ntfs_volume_guids.front() != L'"'
					|| tagCfg738.ntfs_volume_guids.back() != L'"')
				{
					return Fail(926, L"ini738: ntfs_volume_guids raw quoted");
				}
			}
		}
		IniFile tagIniOut;
		tagCfg738.Save(tagIniOut, false);
		const IniSection* pOutSec = tagIniOut.FindSection(kConfigSection);
		if (pOutSec == nullptr || pOutSec->entries.size() != 738) {
			return Fail(927, L"ini738: saved key count != 738");
		}
		size_t nOrderMismatch = 0, nValueMismatch = 0, nRawEqual = 0;
		for (size_t i = 0; i < pOrigSec->entries.size(); ++i) {
			const IniEntry& tagA = pOrigSec->entries[i];
			const IniEntry& tagB = pOutSec->entries[i];
			if (tagA.key != tagB.key) {
				++nOrderMismatch;
				continue;
			}
			if (tagA.value == tagB.value) {
				++nRawEqual;
				continue;
			}
			int64_t ullA = 0, ullB = 0;
			if (ParseInt(tagA.value, &ullA) && ParseInt(tagB.value, &ullB) && ullA == ullB) {
				++nRawEqual;
				continue;
			}
			++nValueMismatch;
		}
		if (nOrderMismatch != 0) {
			return Fail(928, L"ini738: key order/set changed");
		}
		if (nValueMismatch != 0) {
			return Fail(929, L"ini738: value changed");
		}
		if (nRawEqual != 738) {
			return Fail(930, L"ini738: raw value mismatch");
		}

		if (!tagIniOut.SaveToFile(wstrIniPath)) {
			return Fail(931, L"ini738: SaveToFile");
		}
		IniFile tagIniReload;
		if (!tagIniReload.LoadFromFile(wstrIniPath)) {
			return Fail(932, L"ini738: reload");
		}
		const IniSection* pRelSec = tagIniReload.FindSection(kConfigSection);
		if (pRelSec == nullptr || pRelSec->entries.size() != 738) {
			return Fail(933, L"ini738: reload key count != 738");
		}
		Config tagCfgReload;
		tagCfgReload.Load(tagIniReload);
		if (tagCfgReload.sort != tagCfg738.sort) {
			return Fail(934, L"ini738: reload sort");
		}
		if (tagCfgReload.name_column_width != tagCfg738.name_column_width) {
			return Fail(935, L"ini738: reload extra int");
		}
	}

	{
		const CommandLine tagCl = CommandLine::Parse(
			L"-search \"\u62A5\u544A 2026\" -sort size -noww -instance \"\u4E3B\u5B9E\u4F8B\" C:\\data");
		if (tagCl.Value(SwitchId::Search) != L"\u62A5\u544A 2026") {
			return Fail(49, L"Value(Search)");
		}
		if (tagCl.Value(SwitchId::Sort) != L"size") {
			return Fail(50, L"Value(Sort)");
		}
		if (!tagCl.Has(SwitchId::WholeWord, SwitchPrefix::kNo)) {
			return Fail(51, L"HasNegated(no-ww)");
		}
		if (tagCl.Value(SwitchId::Instance) != L"\u4E3B\u5B9E\u4F8B") {
			return Fail(52, L"Value(Instance)");
		}
		if (tagCl.Files().size() != 1 || tagCl.Files()[0] != L"C:\\data") {
			return Fail(53, L"Files()");
		}
		if (!tagCl.Value(SwitchId::Config).empty()) {
			return Fail(54, L"Value(Config) empty");
		}
		if (tagCl.HasError()) {
			return Fail(55, L"valid parse has no error");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(L"-noapp-data");
		if (!tagCl.Has(SwitchId::AppData, SwitchPrefix::kNo)) {
			return Fail(56, L"prefix no-");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(L"-enable-run-as-admin");
		if (!tagCl.Has(SwitchId::RunAsAdmin, SwitchPrefix::kEnable)) {
			return Fail(57, L"prefix enable-");
		}
	}
	{

		const CommandLine tagCl = CommandLine::Parse(L"-case=1");
		if (!tagCl.HasError()
			|| tagCl.UnknownSwitches().size() != 1
			|| tagCl.UnknownSwitches()[0] != L"-case=1")
		{
			return Fail(58, L"-name=value rejected");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(L"-not-a-real-switch -search");
		if (tagCl.UnknownSwitches().size() != 1 || tagCl.Errors().size() != 1 || !tagCl.HasError()) {
			return Fail(60, L"unknown switch stops parse");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(L"-search");
		if (!tagCl.HasError()
			|| tagCl.Errors().size() != 1
			|| !tagCl.Value(SwitchId::Search).empty())
		{
			return Fail(61, L"missing argument error");
		}
	}
	if (CommandLine::Parse(L"--search abc").Value(SwitchId::Search) != L"abc") {
		return Fail(62, L"-- double dash");
	}
	if (CommandLine::Parse(L"/search abc").Value(SwitchId::Search) != L"abc") {
		return Fail(63, L"/ prefix");
	}
	if (!CommandLine::Parse(L"-whole_word").Has(SwitchId::WholeWord)) {
		return Fail(64, L"underscore == dash");
	}
	if (!CommandLine::Parse(L"-wholeword").Has(SwitchId::WholeWord)) {
		return Fail(65, L"table dash skippable");
	}
	if (CommandLine::Parse(L"-s abc").Value(SwitchId::Search) != L"abc") {
		return Fail(66, L"-s alias");
	}
	if (CommandLine::Parse(L"-p x").Value(SwitchId::Path) != L"x") {
		return Fail(67, L"-p alias");
	}
	if (CommandLine::Parse(L"-url es://a%20b").Value(SwitchId::Search) != L"a b") {
		return Fail(68, L"-url %XX decode");
	}
	if (CommandLine::Parse(L"-url es://a+b").Value(SwitchId::Search) != L"a+b") {
		return Fail(69, L"-url + preserved");
	}
	if (CommandLine::Parse(L"-url hello").Value(SwitchId::Search) != L"hello") {
		return Fail(70, L"-url plain text");
	}
	if (CommandLine::Parse(L"-search a -search b").Value(SwitchId::Search) != L"b") {
		return Fail(71, L"last occurrence wins");
	}

	{
		EsUrl tagUrl;
		if (!ParseEsUrl(L"es://a%20b?x=1", &tagUrl)) {
			return Fail(72, L"ParseEsUrl return");
		}
		if (tagUrl.search != L"a b?x=1") {
			return Fail(73, L"ParseEsUrl es:// + %XX only");
		}
		EsUrl tagUrl2;
		if (!ParseEsUrl(L"es:search?search=abc&case=1", &tagUrl2)) {
			return Fail(74, L"ParseEsUrl no scheme");
		}
		if (tagUrl2.search != L"es:search?search=abc&case=1") {
			return Fail(75, L"ParseEsUrl does not parse query");
		}
		EsUrl tagUrl3;
		if (!ParseEsUrl(L"hello", &tagUrl3) || tagUrl3.search != L"hello") {
			return Fail(76, L"ParseEsUrl plain");
		}
	}
	{
		EsUrl tagU;
		tagU.search = L"abc";
		if (BuildEsUrl(tagU) != L"?search=abc") {
			return Fail(77, L"BuildEsUrl minimal");
		}
		EsUrl tagU2;
		tagU2.search = L"a b";
		if (BuildEsUrl(tagU2) != L"?search=a%20b") {
			return Fail(78, L"BuildEsUrl urlencode space");
		}
		EsUrl tagU3;
		tagU3.search = L"abc";
		tagU3.match_case = true;
		if (BuildEsUrl(tagU3) != L"?search=abc&case=1") {
			return Fail(79, L"BuildEsUrl case");
		}
		EsUrl tagU4;
		tagU4.search = L"abc";
		tagU4.sort = L"size";
		tagU4.has_sort = true;
		tagU4.ascending = true;
		if (BuildEsUrl(tagU4) != L"?search=abc&sort=size&ascending=1") {
			return Fail(80, L"BuildEsUrl sort size");
		}
		EsUrl tagU5;
		tagU5.search = L"abc";
		tagU5.sort = L"Name";
		tagU5.has_sort = true;
		if (BuildEsUrl(tagU5) != L"?search=abc&sort=name&ascending=0") {
			return Fail(81, L"BuildEsUrl sort name");
		}
		EsUrl tagU6;
		tagU6.search = L"abc";
		tagU6.offset = 5;
		tagU6.max_results = 64;
		if (BuildEsUrl(tagU6) != L"?search=abc&offset=5&count=64") {
			return Fail(82, L"BuildEsUrl offset/count");
		}
		EsUrl tagU7;
		tagU7.search = L"abc";
		tagU7.max_results = 32;
		if (BuildEsUrl(tagU7) != L"?search=abc") {
			return Fail(83, L"BuildEsUrl default count omitted");
		}
		EsUrl tagU8;
		tagU8.search = L"abc";
		tagU8.match_case = true;
		tagU8.match_whole_word = true;
		tagU8.match_path = true;
		tagU8.regex = true;
		tagU8.match_diacritics = true;
		if (BuildEsUrl(tagU8) != L"?search=abc&case=1&wholeword=1&path=1&regex=1&diacritics=1") {
			return Fail(84, L"BuildEsUrl match flags");
		}
		if (BuildEsUrl(tagU8).find(L"es:") != wstring::npos) {
			return Fail(85, L"BuildEsUrl no es: prefix");
		}
	}

	{
		if (SortNameToType(L"size", false) != 2) {
			return Fail(86, L"SortNameToType size");
		}
		if (SortNameToType(L"Size", true) != 2) {
			return Fail(87, L"SortNameToType case-insensitive");
		}
		if (SortNameToType(L"Date Modified", true) != 5) {
			return Fail(88, L"SortNameToType display name");
		}
		if (SortNameToType(L"date-modified", true) != -1) {
			return Fail(89, L"SortNameToType no separator normalization");
		}
		if (SortNameToType(L"nonsense", true) != -1) {
			return Fail(90, L"SortNameToType unknown");
		}
		if (SortTypeToName(0) != L"NAME_ASCENDING") {
			return Fail(91, L"SortTypeToName 0");
		}
		if (SortTypeToName(2) != L"PATH_ASCENDING") {
			return Fail(92, L"SortTypeToName 2");
		}
		if (SortTypeToName(20) != L"DATE_RECENTLY_CHANGED_ASCENDING") {
			return Fail(93, L"SortTypeToName 20");
		}
		if (SortTypeToName(8) != L"NAME_ASCENDING") {
			return Fail(94, L"SortTypeToName type unsupported");
		}
		if (SortTypeToName(22) != L"NAME_ASCENDING") {
			return Fail(95, L"SortTypeToName out of range");
		}
	}

	if (NormalizeSwitchName(L"-Whole_Word") != L"Whole-Word") {
		return Fail(101, L"NormalizeSwitchName");
	}
	if (NormalizeSwitchName(L"--help") != L"help") {
		return Fail(102, L"NormalizeSwitchName double dash");
	}
	if (kConfigKeyCount != 738) {
		return Fail(105, L"kConfigKeyCount==738");
	}
	if (kConfigTableKeyCount != 397) {
		return Fail(700, L"kConfigTableKeyCount==397");
	}
	if (kConfigExtraKeyCount != 341) {
		return Fail(701, L"kConfigExtraKeyCount==341");
	}

	{
		const ConfigLocation tagLoc = ResolveConfigLocation(wstrIniPath, L"", true, true);
		if (tagLoc.ini_path != wstrIniPath) {
			return Fail(106, L"ResolveConfigLocation -config path");
		}
		if (tagLoc.data_dir != PathGetParent(wstrIniPath)) {
			return Fail(107, L"ResolveConfigLocation data_dir");
		}
		if (!tagLoc.no_db || !tagLoc.read_only) {
			return Fail(108, L"ResolveConfigLocation flags");
		}
	}

	{
		if (InstanceSuffixedName(L"Everything", L"") != L"Everything") {
			return Fail(126, L"InstanceSuffixedName empty");
		}
		if (InstanceSuffixedName(L"Everything", L"X1") != L"Everything-X1") {
			return Fail(127, L"InstanceSuffixedName suffix");
		}
		if (BuildDatabasePath(L"C:\\d", false, L"", L"", L"") != L"C:\\d\\Everything.db") {
			return Fail(128, L"BuildDatabasePath default");
		}
		if (BuildDatabasePath(L"C:\\d", false, L"", L"", L"X1") != L"C:\\d\\Everything-X1.db") {
			return Fail(129, L"BuildDatabasePath instance");
		}
		const ConfigLocation tagLocX = ResolveConfigLocation(L"", L"X1", false, true);
		if (tagLocX.ini_path.find(L"Everything-X1.ini") == wstring::npos) {
			return Fail(130, L"ResolveConfigLocation instance ini");
		}
		if (tagLocX.db_path.find(L"Everything-X1.db") == wstring::npos) {
			return Fail(131, L"ResolveConfigLocation instance db");
		}
	}

	{
		const CommandLine tagCl = CommandLine::Parse(L"-config C:\\x\\a.ini");
		if (tagCl.Value(SwitchId::Config) != L"C:\\x\\a.ini") {
			return Fail(109, L"Value(Config)");
		}
		if (tagCl.HasError()) {
			return Fail(110, L"-config valid no error");
		}
	}
	{

		const CommandLine tagCl = CommandLine::Parse(L"-config");
		if (!tagCl.HasError()
			|| tagCl.Errors().size() != 1
			|| !tagCl.Value(SwitchId::Config).empty())
		{
			return Fail(111, L"-config missing argument error");
		}
	}
	{
		const CommandLine tagCl =
			CommandLine::Parse(L"-instance a -config C:\\x\\a.ini -search abc");
		if (tagCl.Value(SwitchId::Config) != L"C:\\x\\a.ini") {
			return Fail(112, L"-config after -instance");
		}
		if (tagCl.Value(SwitchId::Search) != L"abc") {
			return Fail(113, L"-config preserves following switches");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(L"-config \"C:\\dir with space\\a.ini\"");
		if (tagCl.Value(SwitchId::Config) != L"C:\\dir with space\\a.ini") {
			return Fail(114, L"-config quoted path with spaces");
		}
	}
	{

		const CommandLine tagCl = CommandLine::Parse(L"-config=C:\\x\\a.ini");
		if (!tagCl.HasError() || !tagCl.Value(SwitchId::Config).empty()) {
			return Fail(115, L"-config=path rejected");
		}
	}
	{

		const CommandLine tagCl = CommandLine::Parse(L"-bogus -config C:\\x\\a.ini");
		if (!tagCl.HasError() || !tagCl.Value(SwitchId::Config).empty()) {
			return Fail(116, L"unknown switch before -config aborts parse");
		}
	}

	{
		const CommandLine tagCl = CommandLine::Parse(L"-file-list C:\\x\\a.efu");
		if (tagCl.Value(SwitchId::FileList) != L"C:\\x\\a.efu") {
			return Fail(117, L"Value(FileList)");
		}
		if (tagCl.HasError()) {
			return Fail(118, L"-file-list valid no error");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(
			L"-config C:\\x\\a.ini -instance FLX -no-elevate -file-list C:\\x\\a.efu");
		if (tagCl.HasError()) {
			return Fail(119, L"-no-elevate must not abort parse");
		}
		if (tagCl.Value(SwitchId::Config) != L"C:\\x\\a.ini") {
			return Fail(120, L"Config before compat flag");
		}
		if (tagCl.Value(SwitchId::Instance) != L"FLX") {
			return Fail(121, L"Instance before compat flag");
		}
		if (tagCl.Value(SwitchId::FileList) != L"C:\\x\\a.efu") {
			return Fail(122, L"FileList after compat flag");
		}
	}
	{
		const CommandLine tagCl = CommandLine::Parse(
			L"-no-ipc -demo-index -folder-index C:\\dir -file-list C:\\x\\a.efu");
		if (tagCl.HasError()) {
			return Fail(123, L"compat flags must not error");
		}
		if (tagCl.Value(SwitchId::FolderIndex) != L"C:\\dir") {
			return Fail(124, L"FolderIndex value");
		}
		if (tagCl.Value(SwitchId::FileList) != L"C:\\x\\a.efu") {
			return Fail(125, L"FileList after folder-index");
		}
	}
	{
	}

	{
		IniFile tagIni;
		if (!tagIni.LoadFromText(
				L"[Everything]\r\nallow_multiple_instances=1\r\nsearch=ini_search\r\n"))
		{
			return Fail(132, L"policy: load ini text");
		}
		Config tagIniOnly;
		tagIniOnly.Load(tagIni);
		if (tagIniOnly.allow_multiple_instances != 1) {
			return Fail(133, L"policy: ini baseline allow_multiple_instances");
		}
		if (tagIniOnly.search != L"ini_search") {
			return Fail(134, L"policy: ini baseline search");
		}
		vector<std::pair<wstring, wstring>> vecPolicy;
		vecPolicy.emplace_back(L"allow_multiple_instances", L"0");
		vecPolicy.emplace_back(L"search", L"policy_search");
		vecPolicy.emplace_back(L"unrelated_policy_key", L"x");
		SetPolicyEntriesForTest(&vecPolicy);
		Config tagWithPolicy;
		tagWithPolicy.Load(tagIni);
		SetPolicyEntriesForTest(nullptr);
		if (tagWithPolicy.allow_multiple_instances != 0) {
			return Fail(135, L"policy: policy overrides ini (bool)");
		}
		if (tagWithPolicy.search != L"policy_search") {
			return Fail(136, L"policy: policy overrides ini (string)");
		}
		if (tagWithPolicy.allow_multiple_instances == tagIniOnly.allow_multiple_instances) {
			return Fail(137, L"policy: precedence changed");
		}

		Config tagNoPolicy;
		tagNoPolicy.Load(tagIni);
		if (tagNoPolicy.search != L"ini_search") {
			return Fail(138, L"policy: fallback to ini when no policy");
		}
	}

	{
		const wstring wstrMuIniPath = PathJoin(wstrDir, L"Everything.mu.ini");
		IniFile tagMuIni;
		tagMuIni.GetOrAddSection(kConfigSection).Set(L"db_multi_user_filename", L"1");
		if (!tagMuIni.SaveToFile(wstrMuIniPath)) {
			return Fail(139, L"multiuser: save ini");
		}
		const ConfigLocation tagMuLoc = ResolveConfigLocation(wstrMuIniPath, L"", false, true);
		wchar_t wszAryMachine[MAX_COMPUTERNAME_LENGTH + 1] = {};
		DWORD dwMachine = static_cast<DWORD>(std::size(wszAryMachine));
		wchar_t wszAryUser[257] = {};
		DWORD dwUser = static_cast<DWORD>(std::size(wszAryUser));
		const bool bMachineOk = ::GetComputerNameW(wszAryMachine, &dwMachine) != FALSE;
		const bool bUserOk = ::GetUserNameW(wszAryUser, &dwUser) != FALSE;
		if (tagMuLoc.db_path.find(L"Everything.") == wstring::npos) {
			return Fail(140, L"multiuser: db name prefix");
		}
		if (tagMuLoc.db_path.find(L".db") == wstring::npos) {
			return Fail(141, L"multiuser: db name suffix");
		}
		if (bMachineOk
			&& dwMachine
			&& tagMuLoc.db_path.find(wstring(wszAryMachine, dwMachine)) == wstring::npos)
		{
			return Fail(142, L"multiuser: db name contains machine name");
		}
		if (bUserOk
			&& dwUser > 1
			&& tagMuLoc.db_path.find(wstring(wszAryUser, dwUser - 1)) == wstring::npos)
		{
			return Fail(143, L"multiuser: db name contains user name");
		}
		::DeleteFileW(wstrMuIniPath.c_str());
	}

	{
		wchar_t wszAryDiagDb[1024] = {};
		if (::GetEnvironmentVariableW(L"EV_DIAG_DB", wszAryDiagDb,
									  static_cast<DWORD>(std::size(wszAryDiagDb))) != 0
			&& wszAryDiagDb[0])
		{
			ev::index::Index tagDiagIndex;
			ev::index::DbSaveInfo tagDiagInfo;
			std::string strDiagErr;
			const bool bDiagOk =
				ev::index::db::Load(&tagDiagIndex, wszAryDiagDb, &tagDiagInfo, &strDiagErr);
			std::string strDiagOut;
			strDiagOut += bDiagOk ? "LOAD_OK\n" : "LOAD_FAIL\n";
			strDiagOut += "entries=" + std::to_string(tagDiagIndex.Count()) + "\n";
			strDiagOut += "volumes=" + std::to_string(tagDiagIndex.VolumeCount()) + "\n";
			strDiagOut += "error=" + strDiagErr + "\n";
			wchar_t wszAryDiagOut[1024] = {};
			if (::GetEnvironmentVariableW(L"EV_DIAG_OUT", wszAryDiagOut,
										  static_cast<DWORD>(std::size(wszAryDiagOut))) != 0
				&& wszAryDiagOut[0])
			{
				WriteFileBytes(wszAryDiagOut, strDiagOut.data(), strDiagOut.size());
			}
			OutputDebugStringA(strDiagOut.c_str());
		}
	}

	{
		const wstring wstrLogPath = PathJoin(wstrDir, L"ev_selftest_debug.log");
		::DeleteFileW(wstrLogPath.c_str());
		if (!EvLogOpenFile(wstrLogPath)) {
			return Fail(144, L"log: open temp debug log");
		}
		EvLog(LogLevel::kInfo, L"line_one %d", 7);
		EvLog(LogLevel::kError, L"line_two\n");
		EvLog(LogLevel::kWarning, L"line_three\r\n");
		EvLogClose();
		std::string strLogRaw;
		if (!ReadFileBytes(wstrLogPath, strLogRaw)) {
			return Fail(145, L"log: read back");
		}
		vector<std::string> vecLines;
		{
			size_t nPos = 0;
			while (nPos <= strLogRaw.size()) {
				const size_t nEnd = strLogRaw.find("\r\n", nPos);
				if (nEnd == std::string::npos) {
					vecLines.push_back(strLogRaw.substr(nPos));
					break;
				}
				vecLines.push_back(strLogRaw.substr(nPos, nEnd - nPos));
				nPos = nEnd + 2;
			}
			if (!vecLines.empty() && vecLines.back().empty()) {
				vecLines.pop_back();
			}
		}
		auto has_prefix = [](const std::string& refLine) -> bool {
			if (refLine.size() < 26) {
				return false;
			}
			for (int i = 0; i < 4; ++i) {
				if (refLine[i] < '0' || refLine[i] > '9') {
					return false;
				}
			}
			return refLine[4] == '-'
				&& refLine[7] == '-'
				&& refLine[10] == ' '
				&& refLine[13] == ':'
				&& refLine[16] == ':'
				&& refLine[19] == '.'
				&& refLine[23] == ':'
				&& refLine[24] == ' ';
		};
		if (vecLines.size() != 3) {
			return Fail(146, L"log: 3 lines");
		}
		if (!has_prefix(vecLines[0]) || vecLines[0].substr(25) != "line_one 7") {
			return Fail(147, L"log: timestamp prefix + body");
		}
		if (!has_prefix(vecLines[1]) || vecLines[1].substr(25) != "line_two") {
			return Fail(148, L"log: trailing LF normalized to CRLF");
		}
		if (!has_prefix(vecLines[2]) || vecLines[2].substr(25) != "line_three") {
			return Fail(149, L"log: trailing CRLF not doubled");
		}
		if (EvLogLevelValue(0) != -65536
			|| EvLogLevelValue(1) != -256
			|| EvLogLevelValue(2) != -16776961
			|| EvLogLevelValue(3) != -65281)
		{
			return Fail(150, L"log: level values");
		}

		if (EvLogLevelColorAttribute(0) != 12
			|| EvLogLevelColorAttribute(1) != 14
			|| EvLogLevelColorAttribute(2) != 9
			|| EvLogLevelColorAttribute(3) != 13)
		{
			return Fail(151, L"log: console color attributes");
		}
		if (EvLogDefaultFileName(false) != L"Everything Debug Log.txt"
			|| EvLogDefaultFileName(true) != L"Everything Service Debug Log.txt")
		{
			return Fail(152, L"log: default file names");
		}
	}

	::DeleteFileW(wstrIniPath.c_str());
	::DeleteFileW((wstrIniPath + L".tmp").c_str());
	::RemoveDirectoryW(wstrDir.c_str());
	return 0;
}

}
