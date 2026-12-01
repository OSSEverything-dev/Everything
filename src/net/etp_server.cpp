#include "ev/net.h"
#include "ev/common.h"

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

enum SessionLoginState {
	kLoginNone = 0,
	kLoginUserGiven = 1,
	kLoginPassPending = 2,
	kLoginLoggedOn = 3,
};

struct EtpEverythingState {
	wstring m_wstrSearch;
	wstring m_wstrFilterSearch;
	int m_nCaseFlag = 0;
	int m_nWholeWord = 0;
	int m_nPath = 0;
	int m_nDiacritics = 0;
	int m_nRegex = 0;
	int m_nHideEmptySearchResults = 0;
	int m_nFilterFlags = 0;
	int m_nSortCode = 0;
	int64_t m_nOffset = 0;
	int64_t m_nCount = 32;
	int m_nSizeColumn = 0;
	int m_nAttributesColumn = 0;
	int m_nDateModifiedColumn = 0;
	int m_nDateCreatedColumn = 0;
	int m_nPathColumn = 0;
	int m_nFileListFilenameColumn = 0;
	int m_nDateRecentlyChangedColumn = 0;
};

struct Session {
	Socket m_Control;
	const EtpConfig* m_pConfig = nullptr;
	std::string m_strClientIp;
	wstring m_wstrUser;
	int m_nLoginState = kLoginNone;
	bool m_bUtf8 = true;
	wstring m_wstrCwd;
	bool m_bActiveMode = false;
	sockaddr_in m_ActiveAddress{};
	uint16_t m_ulActivePort = 0;
	Socket m_PassiveListener;
	bool m_bPassiveMode = false;
	uint16_t m_ulPassivePort = 0;
	uint64_t m_ullRestOffset = 0;
	unsigned long m_nDataState = 0;
	EtpEverythingState m_Everything;
	std::string m_strInput;
};

void EtpLogAppend(const EtpConfig& config, SOCKET hSocket, const std::string& refClientIp,
				  const std::string& refText)
{
	if (!config.logging_enabled) {
		return;
	}
	wstring wstrPath = config.log_file_name;
	if (wstrPath.empty()) {
		wstrPath = L"Logs\\ETP_Server_Log.txt";
	}
	SYSTEMTIME st{};
	::GetLocalTime(&st);
	const int nHour12 = st.wHour % 12 == 0 ? 12 : st.wHour % 12;
	wchar_t wszAryTime[64]{};
	std::swprintf(wszAryTime, 64, L"%d/%d/%d %d:%02d %ls", st.wMonth, st.wDay, st.wYear, nHour12,
				  st.wMinute, st.wHour < 12 ? L"AM" : L"PM");
	std::string line = WideToUtf8(wszAryTime) + ": ";
	if (hSocket != INVALID_SOCKET) {
		line += std::to_string(static_cast<long long>(hSocket)) + ": ";
		if (!refClientIp.empty()) {
			line += refClientIp + ": ";
		}
	}
	line += refText;
	if (line.size() < 2 || line.compare(line.size() - 2, 2, "\r\n") != 0) {
		line += "\r\n";
	}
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

void EtpLog(const EtpConfig& config, const std::string& refText)
{
	EtpLogAppend(config, INVALID_SOCKET, std::string(), refText);
}

bool SendLine(Session& session, const std::string& line)
{
	std::string strData = line;
	strData += "\r\n";

	const bool log_reply = line.size() >= 4 && line[0] != ' ' && line[3] == ' ';
	if (log_reply && session.m_pConfig) {
		EtpLogAppend(*session.m_pConfig, session.m_Control.get(), session.m_strClientIp, line);
	}
	return detail::SendAll(session.m_Control.get(), strData.data(), strData.size());
}

bool ParseUint64(const wstring& refText, uint64_t& refValue)
{
	wstring s = detail::Trim(refText);
	if (s.empty()) {
		return false;
	}
	uint64_t ullResult = 0;
	for (wchar_t c : s) {
		if (c < L'0' || c > L'9') {
			return false;
		}
		ullResult = ullResult * 10 + static_cast<uint64_t>(c - L'0');
	}
	refValue = ullResult;
	return true;
}

wstring ToVirtualPath(const wstring& refLocalPath)
{
	if (refLocalPath.empty()) {
		return L"/";
	}
	wstring wstrOut;
	wstrOut.reserve(refLocalPath.size() + 1);
	wstrOut.push_back(L'/');
	for (wchar_t c : refLocalPath) {
		wstrOut.push_back(c == L'\\' ? L'/' : c);
	}
	return wstrOut;
}

wstring ResolveTarget(const Session& session, const wstring& argument)
{
	if (argument.empty()) {
		return detail::NormalizeVirtualPath(session.m_wstrCwd);
	}
	if (argument.front() == L'/' || argument.front() == L'\\') {
		return detail::NormalizeVirtualPath(argument);
	}
	return detail::JoinVirtualPath(session.m_wstrCwd, argument);
}

bool FileTimeToLocalSystemTime(const FILETIME& ft, SYSTEMTIME& out)
{
	SYSTEMTIME utc{};
	if (::FileTimeToSystemTime(&ft, &utc)) {
		if (::SystemTimeToTzSpecificLocalTime(nullptr, &utc, &out)) {
			return true;
		}
	}
	FILETIME local{};
	if (!::FileTimeToLocalFileTime(&ft, &local)) {
		return false;
	}
	return ::FileTimeToSystemTime(&local, &out) != FALSE;
}

bool UnixToLocalSystemTime(int64_t ullUnixSeconds, SYSTEMTIME& out)
{
	if (ullUnixSeconds < -11644473600ll) {
		return false;
	}
	const uint64_t ticks = static_cast<uint64_t>(ullUnixSeconds + 11644473600ll) * 10000000ull;
	FILETIME ft{};
	ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xffffffffull);
	ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
	return FileTimeToLocalSystemTime(ft, out);
}

bool UnixToUtcSystemTime(int64_t ullUnixSeconds, SYSTEMTIME& out)
{
	if (ullUnixSeconds < -11644473600ll) {
		return false;
	}
	const uint64_t ticks = static_cast<uint64_t>(ullUnixSeconds + 11644473600ll) * 10000000ull;
	FILETIME ft{};
	ft.dwLowDateTime = static_cast<DWORD>(ticks & 0xffffffffull);
	ft.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
	return ::FileTimeToSystemTime(&ft, &out) != FALSE;
}

int64_t VolumeRootFiletimeToUnix(uint64_t ullFiletime)
{
	if (ullFiletime == 0) {
		return -11644473600ll;
	}
	return static_cast<int64_t>(ullFiletime / 10000000ull) - 11644473600ll;
}

const search::FileIndex::VolumeRoot* FindVolumeRoot(const search::FileIndex& index,
													const wstring& refDrive)
{
	for (const search::FileIndex::VolumeRoot& root : index.VolumeRoots()) {
		if (search::FoldCase(root.name) == search::FoldCase(refDrive)) {
			return &root;
		}
	}
	return nullptr;
}

wstring FormatListDate(int64_t ullUnixSeconds)
{
	SYSTEMTIME st{};
	static const wchar_t* kMonths[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
									   L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
	if (!UnixToLocalSystemTime(ullUnixSeconds, st)) {
		return L"Jan 01  1970";
	}
	wchar_t wszAryBuffer[32]{};

	if (st.wYear < 1900) {
		st.wYear = 1900;
	}
	const int month = st.wMonth >= 1 && st.wMonth <= 12 ? st.wMonth - 1 : 0;

	std::swprintf(wszAryBuffer, 32, L"%5d", st.wYear);
	wchar_t wszAryResult[48]{};
	std::swprintf(wszAryResult, 48, L"%ls %02u %ls", kMonths[month], st.wDay, wszAryBuffer);
	return wszAryResult;
}

bool FormatFtpModifyParts(int64_t ullUnixSeconds, int* pParts)
{
	SYSTEMTIME st{};
	if (!UnixToLocalSystemTime(ullUnixSeconds, st)) {
		const int kFallback[6] = {1970, 1, 1, 0, 0, 0};
		for (int i = 0; i < 6; ++i) {
			pParts[i] = kFallback[i];
		}
		return false;
	}
	pParts[0] = st.wYear;
	pParts[1] = st.wMonth;
	pParts[2] = st.wDay;
	pParts[3] = st.wHour;
	pParts[4] = st.wMinute;
	pParts[5] = st.wSecond;
	return true;
}

wstring FormatFtpModify(int64_t ullUnixSeconds)
{
	int parts[6] = {};
	FormatFtpModifyParts(ullUnixSeconds, parts);
	wchar_t wszAryBuffer[32]{};
	std::swprintf(wszAryBuffer, 32, L"%04d%02d%02d%02d%02d%02d", parts[0], parts[1], parts[2],
				  parts[3], parts[4], parts[5]);
	return wszAryBuffer;
}

std::string EntryNameText(const std::wstring& refName, bool bUtf8)
{
	if (bUtf8) {
		return WideToUtf8(refName);
	}
	if (refName.empty()) {
		return std::string();
	}
	const int nWide = static_cast<int>(refName.size());
	const int nBytes =
		::WideCharToMultiByte(CP_ACP, 0, refName.data(), nWide, nullptr, 0, nullptr, nullptr);
	if (nBytes <= 0) {
		return std::string();
	}
	std::string out(static_cast<size_t>(nBytes), '?');
	::WideCharToMultiByte(CP_ACP, 0, refName.data(), nWide, out.data(), nBytes, "?", nullptr);
	return out;
}

std::string ListLine(const search::FileEntry& entry, bool bUtf8)
{
	std::string line;

	line += entry.is_folder ? "dr--r--r-- 1 ftp ftp " : "-r--r--r-- 1 ftp ftp ";
	wchar_t wszArySizeText[32]{};
	std::swprintf(wszArySizeText, 32, L"%13I64u",
				  entry.is_folder ? 0ull : static_cast<unsigned long long>(entry.size));
	line += WideToUtf8(wszArySizeText);
	line += " ";
	line += WideToUtf8(FormatListDate(entry.date_modified));
	line += " ";

	line += EntryNameText(std::wstring(entry.name.view()), bUtf8);
	return line;
}

std::string MlsxLine(const search::FileEntry& entry)
{

	std::string line;
	char buffer[64] = {};
	std::snprintf(buffer, std::size(buffer), "type=%s;", entry.is_folder ? "dir" : "file");
	line += buffer;

	if (entry.date_modified != 0) {
		int parts[6] = {};
		FormatFtpModifyParts(entry.date_modified, parts);
		std::snprintf(buffer, std::size(buffer), "modify=%04d%02d%02d%02d%02d%02d;", parts[0],
					  parts[1], parts[2], parts[3], parts[4], parts[5]);
		line += buffer;
	}
	if (!entry.is_folder) {
		std::snprintf(buffer, std::size(buffer), "size=%I64u;",
					  static_cast<unsigned long long>(entry.size));
		line += buffer;
	}
	line += " ";

	line += WideToUtf8(std::wstring(entry.name.view()));
	return line;
}

vector<search::FileEntry> ListDirectory(const search::FileIndex& index, const wstring& refDir,
										bool& refExists)
{
	refExists = false;
	vector<search::FileEntry> out;
	const wstring normalized = detail::NormalizeVirtualPath(refDir);
	if (normalized.empty()) {

		for (const search::FileIndex::VolumeRoot& root : index.VolumeRoots()) {
			search::FileEntry synthetic;
			synthetic.name = root.name;
			synthetic.is_folder = true;
			synthetic.attributes = FILE_ATTRIBUTE_DIRECTORY;
			synthetic.date_modified = VolumeRootFiletimeToUnix(root.filetime);
			out.push_back(std::move(synthetic));
		}
		if (out.empty()) {
			std::set<wstring> seen;
			for (const search::FileEntry& entry : index.GetEntries()) {
				const wstring full = search::FullPath(entry);
				const size_t slash = full.find(L'\\');
				const wstring drive = slash == wstring::npos ? full : full.substr(0, slash);
				if (drive.size() >= 2
					&& drive[1] == L':'
					&& seen.insert(search::FoldCase(drive)).second)
				{
					search::FileEntry synthetic;
					synthetic.name = drive;
					synthetic.is_folder = true;
					synthetic.attributes = FILE_ATTRIBUTE_DIRECTORY;
					synthetic.date_modified = entry.date_modified;
					out.push_back(std::move(synthetic));
				}
			}
		}
		refExists = true;
		return out;
	}

	const search::FileEntry* self = index.FindByFullPath(normalized);
	if (self && !self->is_folder) {
		refExists = true;
		out.push_back(*self);
		return out;
	}
	const wstring prefix = search::FoldCase(normalized + L"\\");
	for (const search::FileEntry& entry : index.GetEntries()) {
		const wstring full = search::FullPath(entry);
		const wstring folded = search::FoldCase(full);
		if (folded.size() <= prefix.size() || folded.compare(0, prefix.size(), prefix) != 0) {
			continue;
		}
		const wstring remainder = full.substr(prefix.size());
		if (remainder.find(L'\\') != wstring::npos) {
			continue;
		}
		out.push_back(entry);
	}
	refExists = (self && self->is_folder) || !out.empty();

	std::sort(out.begin(), out.end(), [](const search::FileEntry& a, const search::FileEntry& b) {
		if (a.is_folder != b.is_folder) {
			return a.is_folder;
		}
		return search::FoldCase(a.name) < search::FoldCase(b.name);
	});
	return out;
}

bool CreatePassiveListener(Session& session, wstring& refError)
{
	session.m_PassiveListener.close();
	session.m_bPassiveMode = false;
	sockaddr_in local{};
	int length = sizeof(local);
	if (::getsockname(session.m_Control.get(), reinterpret_cast<sockaddr*>(&local), &length) != 0) {
		refError = L"control getsockname error";
		return false;
	}
	local.sin_port = 0;
	Socket listener(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (!listener.IsValid()) {
		refError = L"socket failed";
		return false;
	}
	BOOL reuse = TRUE;
	::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
				 sizeof(reuse));
	if (::bind(listener.get(), reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) {
		refError = L"bind failed";
		return false;
	}
	if (::listen(listener.get(), 1) != 0) {
		refError = L"socket listen failed";
		return false;
	}
	sockaddr_in actual{};
	length = sizeof(actual);
	if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&actual), &length) != 0) {
		refError = L"getsockname failed";
		return false;
	}
	session.m_PassiveListener = std::move(listener);
	session.m_bPassiveMode = true;
	session.m_ulPassivePort = ::ntohs(actual.sin_port);
	session.m_bActiveMode = false;
	return true;
}

bool OpenEpsv(Session& session)
{
	wstring wstrError;
	if (!CreatePassiveListener(session, wstrError)) {
		wchar_t wszAryBuffer[160]{};
		std::swprintf(wszAryBuffer, 160, L"500 Failed to enter passive mode, %ls",
					  wstrError.c_str());
		SendLine(session, WideToUtf8(wszAryBuffer));
		return false;
	}
	wchar_t wszAryReply[96]{};
	std::swprintf(wszAryReply, 96, L"229 Entering Extended Passive Mode (|||%d|)",
				  session.m_ulPassivePort);
	SendLine(session, WideToUtf8(wszAryReply));
	return true;
}

bool OpenPasv(Session& session)
{
	wstring wstrError;
	if (!CreatePassiveListener(session, wstrError)) {
		wchar_t wszAryBuffer[160]{};
		std::swprintf(wszAryBuffer, 160, L"500 Failed to enter passive mode, %ls",
					  wstrError.c_str());
		SendLine(session, WideToUtf8(wszAryBuffer));
		return false;
	}
	sockaddr_in local{};
	int length = sizeof(local);
	if (::getsockname(session.m_PassiveListener.get(), reinterpret_cast<sockaddr*>(&local),
					  &length) != 0)
	{
		SendLine(session, "500 Failed to enter passive mode, pasv getsockname error.");
		return false;
	}
	in_addr address = local.sin_addr;
	if (address.s_addr == INADDR_ANY) {
		address.s_addr = ::inet_addr("127.0.0.1");
	}
	const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&address.s_addr);
	wchar_t wszAryReply[160]{};
	std::swprintf(wszAryReply, 160, L"227 Entering Passive Mode. (%d,%d,%d,%d,%d,%d)", bytes[0],
				  bytes[1], bytes[2], bytes[3], session.m_ulPassivePort >> 8,
				  session.m_ulPassivePort & 0xff);
	SendLine(session, WideToUtf8(wszAryReply));
	return true;
}

bool OpenDataConnection(Session& session, Socket& data, std::string& refFailure)
{
	if (session.m_bActiveMode && session.m_ActiveAddress.sin_port != 0) {

		Socket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (!socket.IsValid()) {
			wchar_t wszAryBuffer[96]{};
			std::swprintf(wszAryBuffer, 96, L"500 Failed to create port socket %d",
						  ::WSAGetLastError());
			refFailure = WideToUtf8(wszAryBuffer);
			return false;
		}
		if (!detail::ConnectWithTimeout(socket.get(), session.m_ActiveAddress,
										session.m_pConfig ? session.m_pConfig->data_timeout_ms
														  : 15000))
		{
			wchar_t wszAryBuffer[96]{};
			std::swprintf(wszAryBuffer, 96, L"500 Failed to connect to port %d",
						  static_cast<int>(session.m_ulActivePort));
			refFailure = WideToUtf8(wszAryBuffer);
			return false;
		}
		session.m_bActiveMode = false;
		data = std::move(socket);
		return true;
	}
	if (session.m_PassiveListener.IsValid()) {
		sockaddr_in peer{};
		int length = sizeof(peer);
		const SOCKET accepted =
			::accept(session.m_PassiveListener.get(), reinterpret_cast<sockaddr*>(&peer), &length);
		if (accepted == INVALID_SOCKET) {
			wchar_t wszAryBuffer[96]{};
			std::swprintf(wszAryBuffer, 96, L"426 Unable to connect to port %d",
						  session.m_ulPassivePort);
			refFailure = WideToUtf8(wszAryBuffer);
			session.m_PassiveListener.close();
			session.m_bPassiveMode = false;
			return false;
		}
		session.m_PassiveListener.close();
		session.m_bPassiveMode = false;
		detail::SetTimeout(accepted, session.m_pConfig ? session.m_pConfig->io_timeout_ms : 60000);
		data = Socket(accepted);
		return true;
	}
	refFailure = "503 Invalid sequence of commands.";
	return false;
}

bool BeginTransfer(Session& session, Socket& data)
{
	std::string strFailure;
	if (!OpenDataConnection(session, data, strFailure)) {
		SendLine(session, strFailure);
		return false;
	}
	SendLine(session, "150 Data connection accepted; transfer starting.");
	return true;
}

bool ParsePortCommand(Session& session, const wstring& argument)
{
	const vector<wstring> parts = Split(argument, L',');
	if (parts.size() != 6) {
		SendLine(session, "500 Failed to connect to IP.");
		return false;
	}
	int nValues[6]{};
	for (int i = 0; i < 6; ++i) {

		bool bPivOk = false;
		{
			int nPivResult = 0;
			const wstring& piv_text = parts[static_cast<size_t>(i)];
			if (!piv_text.empty()) {
				bPivOk = true;
				for (wchar_t nPivC : piv_text) {
					if (nPivC < L'0' || nPivC > L'9') {
						bPivOk = false;
						break;
					}
					nPivResult = nPivResult * 10 + static_cast<int>(nPivC - L'0');
					if (nPivResult > 255) {
						bPivOk = false;
						break;
					}
				}
				if (bPivOk && (nPivResult < 0 || nPivResult > 255)) {
					bPivOk = false;
				}
				if (bPivOk) {
					nValues[i] = nPivResult;
				}
			}
		}
		if (!bPivOk) {
			SendLine(session, "500 Failed to connect to IP.");
			return false;
		}
	}
	const std::string ip = std::to_string(nValues[0]) + "." + std::to_string(nValues[1]) + "." +
						   std::to_string(nValues[2]) + "." + std::to_string(nValues[3]);
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = ::htons(static_cast<u_short>((nValues[4] << 8) | nValues[5]));
	address.sin_addr.s_addr = ::inet_addr(ip.c_str());
	if (address.sin_addr.s_addr == INADDR_NONE) {
		SendLine(session, "500 Failed to get port address.");
		return false;
	}
	session.m_PassiveListener.close();
	session.m_bPassiveMode = false;
	session.m_ActiveAddress = address;
	session.m_ulActivePort = static_cast<uint16_t>((nValues[4] << 8) | nValues[5]);
	session.m_bActiveMode = true;
	SendLine(session, "200 Port command successful.");
	return true;
}

bool ParseEprtCommand(Session& session, const wstring& argument)
{
	const vector<wstring> parts = Split(argument, L'|');
	if (parts.size() < 5) {
		SendLine(session, "500 Failed to connect to IP.");
		return false;
	}
	const wstring& family = parts[1];
	const wstring& host = parts[2];
	int nPort = 0;

	bool bPivOk = false;
	{
		int nPivResult = 0;
		const wstring& piv_text = parts[3];
		if (!piv_text.empty()) {
			bPivOk = true;
			for (wchar_t nPivC : piv_text) {
				if (nPivC < L'0' || nPivC > L'9') {
					bPivOk = false;
					break;
				}
				nPivResult = nPivResult * 10 + static_cast<int>(nPivC - L'0');
				if (nPivResult > 65535) {
					bPivOk = false;
					break;
				}
			}
			if (bPivOk && (nPivResult < 1 || nPivResult > 65535)) {
				bPivOk = false;
			}
			if (bPivOk) {
				nPort = nPivResult;
			}
		}
	}
	if (!bPivOk) {

		SendLine(session, "500 Failed to connect to IP.");
		return false;
	}
	if (family != L"1") {
		if (family == L"2") {

			SendLine(session, "500 Failed to connect to IP.");
		} else {
			SendLine(session,
					 "522 Extended Port Failure - unknown network protocol. Supported protocols: "
					 "(1,2)");
		}
		return false;
	}
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = ::htons(static_cast<u_short>(nPort));
	address.sin_addr.s_addr = ::inet_addr(WideToUtf8(host).c_str());
	if (address.sin_addr.s_addr == INADDR_NONE) {
		SendLine(session, "500 Failed to connect to IP.");
		return false;
	}
	session.m_PassiveListener.close();
	session.m_bPassiveMode = false;
	session.m_ActiveAddress = address;
	session.m_ulActivePort = static_cast<uint16_t>(nPort);
	session.m_bActiveMode = true;
	SendLine(session, "200 Port command successful.");
	return true;
}

bool IsDriveRootPath(const wstring& refVirtualPath);

bool HandleMlst(QueryService& service, Session& session, const wstring& argument)
{
	const wstring target = ResolveTarget(session, argument);
	if (detail::HasParentTraversal(target)) {
		SendLine(session, "550 File or Directory not found.");
		return true;
	}

	const wstring normalized_target = detail::NormalizeVirtualPath(target);
	if (normalized_target.empty()) {
		SendLine(session, "250-Listing /");
		SendLine(session, " type=dir; /");
		SendLine(session, "250 End.");
		return true;
	}
	const search::FileEntry* entry = service.FindByPath(target);
	search::FileEntry synthetic;
	if (!entry && IsDriveRootPath(target)) {
		const wstring normalized = detail::NormalizeVirtualPath(target);
		synthetic.name = normalized;
		synthetic.is_folder = true;
		synthetic.attributes = FILE_ATTRIBUTE_DIRECTORY;

		const search::FileIndex::VolumeRoot* pRoot = FindVolumeRoot(service.GetIndex(), normalized);
		if (pRoot) {
			synthetic.date_modified = VolumeRootFiletimeToUnix(pRoot->filetime);
		} else {
			wchar_t wszRoot[MAX_PATH]{};
			std::swprintf(wszRoot, MAX_PATH, L"%ls\\", normalized.c_str());
			WIN32_FILE_ATTRIBUTE_DATA fad{};
			if (::GetFileAttributesExW(wszRoot, GetFileExInfoStandard, &fad)) {
				ULARGE_INTEGER ull{};
				ull.LowPart = fad.ftLastWriteTime.dwLowDateTime;
				ull.HighPart = fad.ftLastWriteTime.dwHighDateTime;
				synthetic.date_modified =
					static_cast<int64_t>(ull.QuadPart / 10000000ull) - 11644473600ll;
			}
		}
		entry = &synthetic;
	}
	if (!entry) {
		SendLine(session, "550 File or Directory not found.");
		return true;
	}
	const wstring virtual_path = ToVirtualPath(target);
	SendLine(session, WideToUtf8(L"250-Listing " + virtual_path));

	std::wstring line;
	wchar_t wszAryBuf[64] = {};
	std::swprintf(wszAryBuf, std::size(wszAryBuf), L" type=%s;",
				  entry->is_folder ? L"dir" : L"file");
	line += wszAryBuf;
	if (entry->date_modified != 0) {
		int parts[6] = {};
		FormatFtpModifyParts(entry->date_modified, parts);
		std::swprintf(wszAryBuf, std::size(wszAryBuf), L"modify=%04d%02d%02d%02d%02d%02d;",
					  parts[0], parts[1], parts[2], parts[3], parts[4], parts[5]);
		line += wszAryBuf;
	}
	if (!entry->is_folder) {
		std::swprintf(wszAryBuf, std::size(wszAryBuf), L"size=%I64u;",
					  static_cast<unsigned long long>(entry->size));
		line += wszAryBuf;
	}
	line += L" ";
	line += virtual_path;
	SendLine(session, WideToUtf8(line));
	SendLine(session, "250 End.");
	return true;
}

bool HandleList(QueryService& service, Session& session, const wstring& argument, bool bMachine)
{
	wstring wstrTarget = ResolveTarget(session, argument);

	if (!wstrTarget.empty() && wstrTarget.front() == L'-') {
		wstrTarget = detail::NormalizeVirtualPath(session.m_wstrCwd);
	}
	if (detail::HasParentTraversal(wstrTarget)) {
		SendLine(session, "550 Directory not found.");
		return true;
	}
	const search::FileEntry* self = service.FindByPath(wstrTarget);
	if (self && !self->is_folder) {

		SendLine(session, "550 Directory not found.");
		return true;
	}
	bool bExists = false;
	vector<search::FileEntry> entries = ListDirectory(service.GetIndex(), wstrTarget, bExists);
	if (!bExists) {
		SendLine(session, "550 Directory not found.");
		return true;
	}
	Socket data;
	if (!BeginTransfer(session, data)) {
		return true;
	}
	session.m_nDataState = bMachine ? 3 : 1;
	bool bOk = true;
	for (const search::FileEntry& entry : entries) {
		const std::string line = bMachine ? MlsxLine(entry) : ListLine(entry, session.m_bUtf8);
		std::string strPayload = line;
		strPayload += "\r\n";
		if (!detail::SendAll(data.get(), strPayload.data(), strPayload.size())) {
			bOk = false;
			break;
		}
	}
	data.close();
	session.m_nDataState = 0;
	if (!bOk) {
		SendLine(session, "426 Connection closed; transfer aborted.");
		return true;
	}
	SendLine(session, "226 Transfer complete.");
	return true;
}

bool HandleRetr(QueryService& service, Session& session, const EtpConfig& config,
				const wstring& argument)
{
	if (!config.allow_download) {
		SendLine(session, "550 File download is disabled.");
		return true;
	}
	const wstring target = ResolveTarget(session, argument);
	if (detail::HasParentTraversal(target)) {
		SendLine(session, "550 File not found.");
		return true;
	}
	const search::FileEntry* entry = service.FindByPath(target);
	if (!entry || entry->is_folder) {
		SendLine(session, "550 File not found.");
		return true;
	}
	wstring wstrLocalPath;
	if (!service.ResolveLocalPath(*entry, wstrLocalPath, nullptr)) {
		SendLine(session, "550 File not found.");
		return true;
	}
	UniqueFile file(::CreateFileW(wstrLocalPath.c_str(), GENERIC_READ,
								  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
	if (!file) {
		SendLine(session, "550 File not found.");
		return true;
	}
	// The sample answers REST with "350 Restarting at N." but still sends the whole
	// file (verified against Everything 1.4.1.1032), so the offset is accepted and
	// then ignored to keep the transfer identical.
	Socket data;
	if (!BeginTransfer(session, data)) {
		session.m_ullRestOffset = 0;
		return true;
	}
	session.m_nDataState = 2;
	char cAryBuffer[65536];
	bool bOk = true;
	while (true) {
		DWORD dwRead = 0;
		if (!::ReadFile(file.get(), cAryBuffer, sizeof(cAryBuffer), &dwRead, nullptr)) {
			SendLine(session, "451 Transfer aborted: read error.");
			bOk = false;
			break;
		}
		if (dwRead == 0) {
			break;
		}
		if (!detail::SendAll(data.get(), cAryBuffer, dwRead)) {
			bOk = false;
			break;
		}
	}
	data.close();
	session.m_nDataState = 0;
	session.m_ullRestOffset = 0;
	if (!bOk) {
		SendLine(session, "426 Connection closed; transfer aborted.");
		return true;
	}
	SendLine(session, "226 Transfer complete.");
	return true;
}

bool HandleSize(QueryService& service, Session& session, const wstring& argument)
{
	const wstring target = ResolveTarget(session, argument);
	const search::FileEntry* entry = service.FindByPath(target);
	if (!entry || entry->is_folder) {
		SendLine(session, "550 File not found.");
		return true;
	}
	wchar_t wszAryReply[64]{};
	std::swprintf(wszAryReply, 64, L"200 %I64u", static_cast<unsigned long long>(entry->size));
	SendLine(session, WideToUtf8(wszAryReply));
	return true;
}

bool HandleMdtm(QueryService& service, Session& session, const wstring& argument)
{
	const wstring target = ResolveTarget(session, argument);
	const search::FileEntry* entry = service.FindByPath(target);
	if (!entry) {
		SendLine(session, "550 File not found.");
		return true;
	}
	SYSTEMTIME st{};
	if (!UnixToLocalSystemTime(entry->date_modified, st)) {
		SendLine(session, "550 File not found.");
		return true;
	}
	wchar_t wszAryReply[96]{};
	std::swprintf(wszAryReply, 96, L"213 %04d%02d%02d%02d%02d%02d.%03d", st.wYear, st.wMonth,
				  st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
	SendLine(session, WideToUtf8(wszAryReply));
	return true;
}

wstring NormalizeDotSegments(const wstring& refPath)
{
	std::vector<wstring> vecParts;
	size_t nPos = 0;
	while (nPos <= refPath.size()) {
		size_t nSep = refPath.find_first_of(L"\\/", nPos);
		if (nSep == wstring::npos) {
			nSep = refPath.size();
		}
		wstring wstrPart = refPath.substr(nPos, nSep - nPos);
		if (!wstrPart.empty()) {
			if (wstrPart == L".") {

			} else if (wstrPart == L"..") {
				if (!vecParts.empty()) {
					vecParts.pop_back();
				}
			} else {
				vecParts.push_back(std::move(wstrPart));
			}
		}
		if (nSep == refPath.size()) {
			break;
		}
		nPos = nSep + 1;
	}
	wstring wstrOut;
	for (const wstring& wstrPart : vecParts) {
		if (!wstrOut.empty()) {
			wstrOut.push_back(L'\\');
		}
		wstrOut += wstrPart;
	}
	return wstrOut;
}

wstring BuildCwdTarget(const wstring& refCwd, const wstring& refArgument)
{
	wstring wstrPath;
	if (!refArgument.empty() && refArgument[0] == L'/') {
		wstrPath = refArgument.substr(1);
	} else if (refCwd.empty()) {
		wstrPath = refArgument;
	} else if (refArgument.empty()) {
		wstrPath = refCwd;
	} else {
		wstrPath = refCwd + L"\\" + refArgument;
	}
	return NormalizeDotSegments(wstrPath);
}

bool IsDriveRootPath(const wstring& refVirtualPath)
{
	const wstring s = detail::NormalizeVirtualPath(refVirtualPath);
	return s.size() == 2
		&& ((s[0] >= L'A'
		&& s[0] <= L'Z')
		|| (s[0] >= L'a'
		&& s[0] <= L'z'))
		&& s[1] == L':';
}

bool HandleCwd(QueryService& service, Session& session, const wstring& argument)
{
	const wstring target = BuildCwdTarget(session.m_wstrCwd, argument);
	if (!target.empty()) {
		const search::FileEntry* entry = service.FindByPath(target);

		bool bVolumeRootExists = false;
		if (!entry || !entry->is_folder) {
			if (!IsDriveRootPath(target)) {
				SendLine(session, "550 Directory not found.");
				return true;
			}
			(void)ListDirectory(service.GetIndex(), target, bVolumeRootExists);
			if (!bVolumeRootExists) {
				SendLine(session, "550 Directory not found.");
				return true;
			}
		}
	}
	session.m_wstrCwd = target;
	SendLine(session, WideToUtf8(L"250 CWD successful. \"" + ToVirtualPath(session.m_wstrCwd) +
								 L"\" is current directory."));
	return true;
}

bool HandleCdup(Session& session)
{
	session.m_wstrCwd = BuildCwdTarget(session.m_wstrCwd, L"..");
	SendLine(session, WideToUtf8(L"250 CDUP successful. \"" + ToVirtualPath(session.m_wstrCwd) +
								 L"\" is current directory."));
	return true;
}

struct EtpSortName {
	const wchar_t* m_pName;
	int m_nCode;
};
const EtpSortName kEtpSortNames[] = {
	{L"name_ascending", 0},
	{L"name_descending", 1},
	{L"path_ascending", 2},
	{L"path_descending", 3},
	{L"size_ascending", 4},
	{L"size_descending", 5},
	{L"inverse_size_ascending", 4},
	{L"inverse_size_descending", 5},
	{L"extension_ascending", 6},
	{L"extension_descending", 7},
	{L"date_created_ascending", 10},
	{L"date_created_descending", 11},
	{L"date_modified_ascending", 12},
	{L"date_modified_descending", 13},
	{L"attributes_ascending", 14},
	{L"attributes_descending", 15},
	{L"file_list_filename_ascending", 16},
	{L"file_list_filename_descending", 17},
	{L"date_recently_changed_ascending", 20},
	{L"date_recently_changed_descending", 21},
};

int ParseEverythingInt(const wstring& text)
{
	int nValue = 0;
	bool bNegative = false;
	size_t i = 0;
	if (i < text.size() && (text[i] == L'-' || text[i] == L'+')) {
		bNegative = text[i] == L'-';
		++i;
	}
	bool bAny = false;
	for (; i < text.size(); ++i) {
		if (text[i] < L'0' || text[i] > L'9') {
			break;
		}
		nValue = nValue * 10 + static_cast<int>(text[i] - L'0');
		bAny = true;
	}
	if (!bAny) {
		return 0;
	}
	return bNegative ? -nValue : nValue;
}

int64_t ParseEverythingInt64(const wstring& text)
{
	uint64_t value = 0;
	bool negative = false;
	size_t i = 0;
	if (i < text.size() && (text[i] == L'-' || text[i] == L'+')) {
		negative = text[i] == L'-';
		++i;
	}
	bool any = false;
	for (; i < text.size(); ++i) {
		if (text[i] < L'0' || text[i] > L'9') {
			break;
		}
		const uint64_t digit = static_cast<uint64_t>(text[i] - L'0');
		if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10ull) {
			value = std::numeric_limits<uint64_t>::max();
			any = true;
			break;
		}
		value = value * 10ull + digit;
		any = true;
	}
	if (!any) {
		return 0;
	}
	if (negative) {
		return 0;
	}
	if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
		return std::numeric_limits<int64_t>::max();
	}
	return static_cast<int64_t>(value);
}

void ApplyEtpSort(Session& session, search::SortSpec* sort)
{
	const int code = session.m_Everything.m_nSortCode;
	sort->ascending = (code % 2) == 0;
	switch (code) {
	case 0:
	case 1:
		sort->field = search::SortField::Name;
		break;
	case 2:
	case 3:
		sort->field = search::SortField::Path;
		break;
	case 4:
	case 5:
		sort->field = search::SortField::Size;
		break;
	case 6:
	case 7:
		sort->field = search::SortField::Extension;
		break;
	case 10:
	case 11:
		sort->field = search::SortField::DateCreated;
		break;
	case 12:
	case 13:
		sort->field = search::SortField::DateModified;
		break;
	case 14:
	case 15:
		sort->field = search::SortField::Attributes;
		break;
	case 16:
	case 17:
		sort->field = search::SortField::FileListFilename;
		break;
	case 20:
	case 21:
		sort->field = search::SortField::DateRecentlyChanged;
		break;
	default:
		sort->field = search::SortField::Name;
		break;
	}
}

uint64_t FileTimeFromUnixSeconds(int64_t nUnixSeconds)
{
	if (nUnixSeconds <= 0) {
		return 0;
	}
	return static_cast<uint64_t>(nUnixSeconds + 11644473600ll) * 10000000ull;
}

bool HasPendingControlInput(const Session& session)
{
	SOCKET s = session.m_Control.get();
	fd_set read_set;
	FD_ZERO(&read_set);
	FD_SET(s, &read_set);
	timeval timeout{};
	timeout.tv_sec = 0;
	timeout.tv_usec = 0;
	return ::select(0, &read_set, nullptr, nullptr, &timeout) > 0;
}

void SendEverythingResults(Session& session, const SearchResponse& response)
{
	const EtpEverythingState& st = session.m_Everything;
	SendLine(session, "200-Query results");
	{
		wchar_t wszAryBuf[64]{};
		std::swprintf(wszAryBuf, 64, L" RESULT_COUNT %u", static_cast<unsigned>(response.total));
		SendLine(session, WideToUtf8(wszAryBuf));
	}
	for (const search::FileEntry* pEntry : response.results) {
		if (!pEntry) {
			continue;
		}

		if (HasPendingControlInput(session)) {
			SendLine(session, "426 query aborted.");
			return;
		}
		const wstring wstrName(pEntry->name);
		const wstring wstrPath(pEntry->path);
		if (st.m_nPathColumn) {
			SendLine(session, WideToUtf8(L" PATH " + wstrPath));
		}
		if (st.m_nAttributesColumn) {
			wchar_t wszAryBuf[64]{};
			std::swprintf(wszAryBuf, 64, L" ATTRIBUTES %u", pEntry->attributes);
			SendLine(session, WideToUtf8(wszAryBuf));
		}
		if (st.m_nSizeColumn) {
			wchar_t wszAryBuf[64]{};
			if (pEntry->is_folder) {
				std::swprintf(wszAryBuf, 64, L" SIZE -1");
			} else {
				std::swprintf(wszAryBuf, 64, L" SIZE %llu",
							  static_cast<unsigned long long>(pEntry->size));
			}
			SendLine(session, WideToUtf8(wszAryBuf));
		}
		if (st.m_nDateModifiedColumn) {
			const uint64_t ullFileTime = pEntry->date_modified_raw
											 ? pEntry->date_modified_raw
											 : FileTimeFromUnixSeconds(pEntry->date_modified);
			wchar_t wszAryBuf[64]{};
			std::swprintf(wszAryBuf, 64, L" DATE_MODIFIED %llu",
						  static_cast<unsigned long long>(ullFileTime));
			SendLine(session, WideToUtf8(wszAryBuf));
		}
		if (st.m_nDateCreatedColumn) {
			const uint64_t ullFileTime = FileTimeFromUnixSeconds(pEntry->date_created);
			wchar_t wszAryBuf[64]{};
			std::swprintf(wszAryBuf, 64, L" DATE_CREATED %llu",
						  static_cast<unsigned long long>(ullFileTime));
			SendLine(session, WideToUtf8(wszAryBuf));
		}
		if (st.m_nFileListFilenameColumn) {
			SendLine(session, " FILE_LIST_FILENAME ");
		}
		if (st.m_nDateRecentlyChangedColumn) {
			SendLine(session, " DATE_RECENTLY_CHANGED 0");
		}
		SendLine(session,
				 WideToUtf8(pEntry->is_folder ? L" FOLDER " + wstrName : L" FILE " + wstrName));
	}
	SendLine(session, "200 End.");
}

namespace {

struct EtpBoolSetting {
	const wchar_t* m_pKey;
	int EtpEverythingState::*m_pField;
	const wchar_t* m_pLabel;
};

const EtpBoolSetting kEtpBoolSettings[] = {
	{L"case", &EtpEverythingState::m_nCaseFlag, L"Case"},
	{L"whole_word", &EtpEverythingState::m_nWholeWord, L"Whole word"},
	{L"path", &EtpEverythingState::m_nPath, L"Path"},
	{L"diacritics", &EtpEverythingState::m_nDiacritics, L"Diacritics"},
	{L"regex", &EtpEverythingState::m_nRegex, L"Regex"},
	{L"hide_empty_search_results", &EtpEverythingState::m_nHideEmptySearchResults,
	 L"Hide empty search results"},
};

struct EtpTextSetting {
	const wchar_t* m_pKey;
	wstring EtpEverythingState::*m_pField;
	const wchar_t* m_pLabel;
};

const EtpTextSetting kEtpTextSettings[] = {
	{L"search", &EtpEverythingState::m_wstrSearch, L"Search"},
	{L"filter_search", &EtpEverythingState::m_wstrFilterSearch, L"Filter search"},
};

struct EtpFilterSetting {
	const wchar_t* m_pKey;
	int m_nMask;
	const wchar_t* m_pLabel;
};

const EtpFilterSetting kEtpFilterSettings[] = {
	{L"filter_case", 1, L"Filter case"},
	{L"filter_whole_word", 2, L"Filter whole word"},
	{L"filter_path", 4, L"Filter path"},
	{L"filter_diacritics", 8, L"Filter diactritics"},
	{L"filter_regex", 0x10, L"Filter regex"},
};

struct EtpColumnSetting {
	const wchar_t* m_pKey;
	int EtpEverythingState::*m_pField;
	const wchar_t* m_pLabel;
};

const EtpColumnSetting kEtpColumnSettings[] = {
	{L"size_column", &EtpEverythingState::m_nSizeColumn, L"Size column"},
	{L"attributes_column", &EtpEverythingState::m_nAttributesColumn, L"Attributes column"},
	{L"date_modified_column", &EtpEverythingState::m_nDateModifiedColumn, L"Date modified column"},
	{L"date_created_column", &EtpEverythingState::m_nDateCreatedColumn, L"Date created column"},
	{L"path_column", &EtpEverythingState::m_nPathColumn, L"Path column"},
	{L"file_list_filename_column", &EtpEverythingState::m_nFileListFilenameColumn,
	 L"File list filename column"},
	{L"date_recently_changed_column", &EtpEverythingState::m_nDateRecentlyChangedColumn,
	 L"Date recently changed column"},
};

} // namespace

bool HandleEverything(QueryService& service, Session& session, const wstring& argument)
{
	EtpEverythingState& st = session.m_Everything;
	const size_t space = argument.find_first_of(L" \t");
	const wstring key =
		detail::ToLowerAscii(space == wstring::npos ? argument : argument.substr(0, space));
	size_t value_start = space == wstring::npos ? argument.size() : space + 1;
	while (value_start < argument.size()
		&& (argument[value_start] == L' '
		|| argument[value_start] == L'\t'))
	{
		++value_start;
	}
	const wstring value = value_start < argument.size() ? argument.substr(value_start) : wstring();
	auto reply_set = [&](const wchar_t* label, int nValue) {
		wchar_t wszAryBuf[512]{};
		std::swprintf(wszAryBuf, 512, L"200 %ls set to (%d).", label, nValue);
		SendLine(session, WideToUtf8(wszAryBuf));
	};
	auto reply_set_text = [&](const wchar_t* label, const wstring& text) {
		SendLine(session, WideToUtf8(wstring(L"200 ") + label + L" set to (" + text + L")."));
	};
	for (const EtpBoolSetting& setting : kEtpBoolSettings) {
		if (key != setting.m_pKey) {
			continue;
		}
		st.*setting.m_pField = ParseEverythingInt(value) != 0;
		reply_set(setting.m_pLabel, st.*setting.m_pField);
		return true;
	}
	for (const EtpTextSetting& setting : kEtpTextSettings) {
		if (key != setting.m_pKey) {
			continue;
		}
		st.*setting.m_pField = value;
		reply_set_text(setting.m_pLabel, value);
		return true;
	}
	for (const EtpFilterSetting& setting : kEtpFilterSettings) {
		if (key != setting.m_pKey) {
			continue;
		}
		const int flag = ParseEverythingInt(value) != 0 ? setting.m_nMask : 0;
		st.m_nFilterFlags = (st.m_nFilterFlags & ~setting.m_nMask) | flag;
		reply_set(setting.m_pLabel, (st.m_nFilterFlags & setting.m_nMask) != 0 ? 1 : 0);
		return true;
	}
	if (key == L"offset" || key == L"count") {
		const int64_t nValue = ParseEverythingInt64(value);
		if (key == L"offset") {
			st.m_nOffset = nValue;
			wchar_t wszAryBuf[64]{};
			std::swprintf(wszAryBuf, 64, L"200 Offset set to (%lld).",
						  static_cast<long long>(nValue));
			SendLine(session, WideToUtf8(wszAryBuf));
		} else {
			st.m_nCount = nValue;
			wchar_t wszAryBuf[64]{};
			std::swprintf(wszAryBuf, 64, L"200 Count set to (%lld).",
						  static_cast<long long>(nValue));
			SendLine(session, WideToUtf8(wszAryBuf));
		}
		return true;
	}
	for (const EtpColumnSetting& setting : kEtpColumnSettings) {
		if (key != setting.m_pKey) {
			continue;
		}
		const int nValue = std::max(0, ParseEverythingInt(value));
		st.*setting.m_pField = nValue;
		wchar_t wszAryBuf[64]{};
		std::swprintf(wszAryBuf, 64, L"200 %ls set to (%u).", setting.m_pLabel,
					  static_cast<unsigned>(nValue));
		SendLine(session, WideToUtf8(wszAryBuf));
		return true;
	}
	if (key == L"sort") {
		const int code = EtpSortCodeFromName(value);
		if (code < 0) {
			SendLine(session, "500 Unknown sort type.");
			return true;
		}
		st.m_nSortCode = code;
		reply_set_text(L"Sort", value);
		return true;
	}
	if (key == L"query") {
		SearchRequest request;
		search::Config config;
		config.match_case = st.m_nCaseFlag != 0 || (st.m_nFilterFlags & 1) != 0;
		config.whole_word = st.m_nWholeWord != 0 || (st.m_nFilterFlags & 2) != 0;
		config.match_path = st.m_nPath != 0 || (st.m_nFilterFlags & 4) != 0;
		config.regex = st.m_nRegex != 0 || (st.m_nFilterFlags & 0x10) != 0;
		config.match_diacritics = st.m_nDiacritics != 0 || (st.m_nFilterFlags & 8) != 0;
		request.config = config;
		ApplyEtpSort(session, &request.sort);
		request.offset = st.m_nOffset < 0 ? 0 : static_cast<size_t>(st.m_nOffset);
		const size_t nCount =
			st.m_nCount <= 0 ? 32u : static_cast<size_t>(st.m_nCount);
		request.count = nCount;
		wstring query_text = st.m_wstrSearch;
		if (!st.m_wstrFilterSearch.empty()) {
			if (!query_text.empty()) {
				query_text += L" ";
			}
			query_text += st.m_wstrFilterSearch;
		}
		SearchResponse response;
		wstring wstrError;
		if (!service.Search(query_text, request, response, &wstrError)) {
			SendLine(session, "500 Search failed.");
			return true;
		}
		SendEverythingResults(session, response);
		return true;
	}
	SendLine(session, "500 Unknown Everything command.");
	return true;
}

struct EtpCommandContext {
	Session& m_refSession;
	const EtpConfig& m_refConfig;
	QueryService& m_refService;
	std::wstring m_wstrCommand;
	std::wstring m_wstrArgument;
};

bool HandleCommand(EtpCommandContext& context)
{
	Session& session = context.m_refSession;
	const EtpConfig& config = context.m_refConfig;
	const wstring& command = context.m_wstrCommand;
	const wstring& argument = context.m_wstrArgument;
	const bool logged_on = session.m_nLoginState == kLoginLoggedOn;

	if (command == L"USER") {
		if (!config.username.empty() && argument != config.username) {
			SendLine(session, WideToUtf8(L"331 Password required for " + argument));
			session.m_nLoginState = kLoginUserGiven;
			return true;
		}
		session.m_wstrUser = argument;
		if (!config.password.empty()) {
			SendLine(session, WideToUtf8(L"331 Password required for " + argument));
			session.m_nLoginState = kLoginPassPending;
		} else {
			SendLine(session, "230 Logged on.");
			session.m_nLoginState = kLoginLoggedOn;
		}
		return true;
	}

	if (command == L"PASS") {
		if (session.m_nLoginState == kLoginPassPending) {
			if (argument == config.password) {
				session.m_nLoginState = kLoginLoggedOn;
				SendLine(session, "230 Logged on.");
			} else {
				SendLine(session, "530 Login or password incorrect!");
			}
		} else if (session.m_nLoginState == kLoginUserGiven) {
			SendLine(session, "530 Login or password incorrect!");
		} else if (session.m_nLoginState == kLoginLoggedOn) {
			SendLine(session, "503 Invalid sequence of commands.");
		} else {
			SendLine(session, "530 Not logged on.");
		}
		return true;
	}

	static const wchar_t* const kKnownCommands[] = {
		L"user", L"pass", L"syst", L"feat", L"opts", L"pwd",  L"cwd",		L"cdup", L"type",
		L"pasv", L"epsv", L"port", L"eprt", L"list", L"mlsd", L"mlst",		L"size", L"mdtm",
		L"rest", L"retr", L"quit", L"noop", L"mode", L"stru", L"everything"};
	bool bKnown = false;
	for (const wchar_t* pName : kKnownCommands) {
		if (::_wcsicmp(command.c_str(), pName) == 0) {
			bKnown = true;
			break;
		}
	}
	if (!bKnown) {
		SendLine(session, "500 Syntax error, command unrecognized.");
		return true;
	}
	if (command == L"QUIT") {
		SendLine(session, "221 Goodbye.");
		return false;
	}
	if (command == L"NOOP") {
		SendLine(session, "200 OK.");
		return true;
	}

	if (!logged_on) {
		SendLine(session, "530 Not logged on.");
		return true;
	}

	if (command == L"FEAT") {
		SendLine(session, "211-Features:\r\n MDTM\r\n REST STREAM\r\n SIZE\r\n MLST "
						  "type*;size*;modify*;\r\n MLSD\r\n UTF8\r\n EVERYTHING\r\n211 End");
		return true;
	}
	if (command == L"SYST") {
		SendLine(session, "215 UNIX emulated by Everything");
		return true;
	}
	if (command == L"CDUP") {
		return HandleCdup(session);
	}
	if (command == L"REST") {
		uint64_t ullOffset = 0;
		if (!ParseUint64(argument, ullOffset)) {
			ullOffset = 0;
		}
		session.m_ullRestOffset = ullOffset;
		wchar_t wszAryReply[96]{};
		std::swprintf(wszAryReply, 96, L"350 Restarting at %I64u.",
					  static_cast<unsigned long long>(ullOffset));
		SendLine(session, WideToUtf8(wszAryReply));
		return true;
	}
	if (command == L"OPTS") {
		const wstring lower = detail::ToLowerAscii(argument);
		if (lower == L"utf8 on") {
			session.m_bUtf8 = true;
			SendLine(session, "200 UTF8 mode enabled.");
		} else if (lower == L"utf8 off") {
			session.m_bUtf8 = false;
			SendLine(session, "200 UTF8 mode disabled.");
		} else {
			SendLine(session, "501 Invalid option.");
		}
		return true;
	}
	if (command == L"PORT") {
		return ParsePortCommand(session, argument) || true;
	}
	if (command == L"EPRT") {
		return ParseEprtCommand(session, argument) || true;
	}
	if (command == L"MODE") {
		const wstring lower = detail::ToLowerAscii(detail::Trim(argument));
		if (lower == L"s" || lower == L"b" || lower == L"c") {
			SendLine(session, WideToUtf8(L"504 Mode " + argument + L" not implemented."));
		} else {
			SendLine(session, WideToUtf8(L"501 Invalid mode " + argument + L"."));
		}
		return true;
	}
	if (command == L"STRU") {
		const wstring lower = detail::ToLowerAscii(detail::Trim(argument));
		if (lower == L"f" || lower == L"r" || lower == L"p") {
			SendLine(session, WideToUtf8(L"504 File structure " + argument + L" not implemented."));
		} else {
			SendLine(session, WideToUtf8(L"501 Invalid file structure " + argument + L"."));
		}
		return true;
	}
	if (command == L"NOOP") {
		SendLine(session, "200 OK.");
		return true;
	}
	if (command == L"SIZE") {
		return HandleSize(context.m_refService, session, argument);
	}
	if (command == L"MDTM") {
		return HandleMdtm(context.m_refService, session, argument);
	}
	if (command == L"RETR") {
		return HandleRetr(context.m_refService, session, config, argument);
	}
	if (command == L"LIST") {
		return HandleList(context.m_refService, session, argument, false);
	}
	if (command == L"MLSD") {
		return HandleList(context.m_refService, session, argument, true);
	}
	if (command == L"MLST") {
		return HandleMlst(context.m_refService, session, argument);
	}
	if (command == L"PASV") {
		return OpenPasv(session);
	}
	if (command == L"EPSV") {
		return OpenEpsv(session);
	}
	if (command == L"TYPE") {
		const wstring lower = detail::ToLowerAscii(detail::Trim(argument));
		if (lower == L"a") {
			SendLine(session, "200 Type set to ASCII (A).");
		} else if (lower == L"i") {
			SendLine(session, "200 Type set to Image (I).");
		} else if (lower == L"e") {
			SendLine(session, "504 Type E not implemented.");
		} else {
			SendLine(session, WideToUtf8(L"500 Type " + argument + L" not supported."));
		}
		return true;
	}
	if (command == L"CWD") {
		return HandleCwd(context.m_refService, session, argument);
	}
	if (command == L"PWD") {
		SendLine(session, WideToUtf8(L"257 \"" + ToVirtualPath(session.m_wstrCwd) +
									 L"\" is current directory."));
		return true;
	}
	if (command == L"EVERYTHING") {
		return HandleEverything(context.m_refService, session, argument);
	}

	SendLine(session, "500 Syntax error, command unrecognized.");
	return true;
}

}

int EtpSortCodeFromName(wstring_view name)
{
	const wstring lower = detail::ToLowerAscii(wstring(name));
	for (const EtpSortName& entry : kEtpSortNames) {
		if (lower == entry.m_pName) {
			return entry.m_nCode;
		}
	}
	return -1;
}

struct EtpServer::Impl {
	EtpConfig m_Config;
	QueryService* m_pService = nullptr;
	Socket m_Listener;

	detail::AsyncAcceptWindow m_AcceptWindow;

	std::unordered_map<SOCKET, std::unique_ptr<Session>> m_Sessions;
	std::atomic<bool> m_bRunning{false};
	uint16_t m_ulBoundPort = 0;
	wstring m_wstrBoundAddress;

	Impl(EtpConfig cfg, QueryService& svc) : m_Config(std::move(cfg)), m_pService(&svc) {}

	bool Bind(int port, wstring* err)
	{
		m_Listener.close();
		Socket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (!socket.IsValid()) {
			if (err) {
				*err = L"socket failed";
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
				wchar_t buffer[128]{};
				std::swprintf(buffer, 128, L"bind failed %d", ::WSAGetLastError());
				*err = buffer;
			}
			return false;
		}
		if (::listen(socket.get(), SOMAXCONN) != 0) {
			if (err) {
				wchar_t wszListenError[128]{};
				std::swprintf(wszListenError, 128, L"listen failed %d", ::WSAGetLastError());
				*err = wszListenError;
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
		return m_AcceptWindow.Start(m_Listener.get(), L"EVERYTHING_ETP_SERVER", onAccept, onEvent,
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

			std::unique_ptr<Session> pSession(new Session());
			pSession->m_pConfig = &m_Config;
			pSession->m_Control = Socket(client);
			{
				sockaddr_in name{};
				int nLen = sizeof(name);
				if (::getpeername(client, reinterpret_cast<sockaddr*>(&name), &nLen) == 0) {
					pSession->m_strClientIp = ::inet_ntoa(name.sin_addr);
				}
			}

			std::wstring wstrGreeting;
			{
				const std::wstring& msg = m_Config.welcome_message;
				const std::wstring text =
					msg.empty() ? std::wstring(L"Welcome to Everything ETP/FTP") : msg;
				const std::wstring ver = std::wstring(kAppVersion) +
#ifdef _WIN64
										 L" (x64)";
#else
										 L" (x86)";
#endif
				std::vector<std::wstring> lines;
				std::wstring cur;
				for (size_t i = 0; i < text.size(); ++i) {
					const wchar_t ch = text[i];

					if (ch == L'\r' || ch == L'\n') {
						continue;
					}
					if (ch != L'%') {
						cur.push_back(ch);
						continue;
					}
					if (i + 1 >= text.size()) {

						break;
					}
					const wchar_t next = text[i + 1];
					if (next == L'n') {
						lines.push_back(cur);
						cur.clear();
						++i;
					} else if (next == L'v') {
						cur += ver;
						++i;
					} else if (next == L'%') {
						cur.push_back(L'%');
						++i;
					} else {

						++i;
					}
				}
				lines.push_back(cur);
				for (size_t i = 0; i < lines.size(); ++i) {
					wstrGreeting += (i + 1 == lines.size()) ? L"220 " : L"220-";
					wstrGreeting += lines[i];
					wstrGreeting += L"\r\n";
				}
			}
			const std::string greeting = WideToUtf8(wstrGreeting);
			if (!detail::SendAll(client, greeting.data(), greeting.size())
				|| !m_AcceptWindow.RegisterClient(client))
			{
				::closesocket(client);
				continue;
			}
			EtpLogAppend(m_Config, client, pSession->m_strClientIp, "Connected.");
			const SOCKET key = client;
			m_Sessions[key] = std::move(pSession);
		}
	}

	void OnClientEvent(SOCKET client, int event, int error)
	{
		auto it = m_Sessions.find(client);
		if (it == m_Sessions.end()) {
			::closesocket(client);
			return;
		}
		Session& session = *it->second;
		if (error != 0) {
			CloseSession(it);
			return;
		}

		if (event == FD_READ) {
			char buffer[4096];
			for (;;) {
				const int n = ::recv(client, buffer, sizeof(buffer), 0);
				if (n > 0) {
					session.m_strInput.append(buffer, static_cast<size_t>(n));
					if (session.m_strInput.size() > 65536) {
						CloseSession(it);
						return;
					}
					continue;
				}
				if (n == 0) {
					CloseSession(it);
					return;
				}
				if (::WSAGetLastError() == WSAEWOULDBLOCK) {
					break;
				}
				CloseSession(it);
				return;
			}
			for (;;) {
				const size_t eol = session.m_strInput.find("\r\n");
				if (eol == std::string::npos) {
					break;
				}
				const std::string line = session.m_strInput.substr(0, eol);
				session.m_strInput.erase(0, eol + 2);
				if (!ProcessLine(session, line)) {
					CloseSession(it);
					return;
				}
			}
		} else if (event == FD_CLOSE) {
			CloseSession(it);
		}
	}

	bool ProcessLine(Session& session, const std::string& line)
	{
		if (line.empty()) {
			return true;
		}

		{
			const size_t sep = line.find_first_of(" \t");
			const std::string token = sep == std::string::npos ? line : line.substr(0, sep);
			std::string arg = sep == std::string::npos ? std::string() : line.substr(sep + 1);
			const size_t arg_begin = arg.find_first_not_of(" \t");
			arg = arg_begin == std::string::npos ? std::string() : arg.substr(arg_begin);
			const size_t arg_end = arg.find_last_not_of(" \t");
			if (arg_end != std::string::npos) {
				arg = arg.substr(0, arg_end + 1);
			}
			EtpLogAppend(m_Config, session.m_Control.get(), session.m_strClientIp,
						 token + " " + arg);
		}
		size_t pos = 0;
		while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t') {
			++pos;
		}
		std::string command = line.substr(0, pos);
		std::string argument = pos < line.size() ? line.substr(pos + 1) : std::string();
		for (char& c : command) {
			if (c >= 'a' && c <= 'z') {
				c = static_cast<char>(c - 'a' + 'A');
			}
		}
		wstring wide_argument = detail::Trim(Utf8ToWide(argument));
		EtpCommandContext context{session, m_Config, *m_pService, Utf8ToWide(command),
								  std::move(wide_argument)};
		return HandleCommand(context);
	}

	void CloseSession(std::unordered_map<SOCKET, std::unique_ptr<Session>>::iterator it)
	{
		Session& session = *it->second;
		session.m_PassiveListener.close();
		EtpLogAppend(m_Config, it->first, session.m_strClientIp, "Disconnected.");
		::closesocket(it->first);
		m_Sessions.erase(it);
	}

	void Stop()
	{
		if (!m_bRunning.exchange(false)) {
			m_Listener.close();
			return;
		}

		EtpLog(m_Config, "ETP server offline.");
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

EtpServer::EtpServer(EtpConfig config, QueryService& service)
	: m_pImpl(std::make_unique<Impl>(std::move(config), service))
{}

EtpServer::~EtpServer()
{
	Stop();
}

bool EtpServer::Start(wstring* pErr)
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
		if (!m_pImpl->StartAcceptWindow()) {
			if (pErr) {
				*pErr = L"listen window create failed";
			}
			m_pImpl->m_bRunning.store(false);
			m_pImpl->m_Listener.close();
			return false;
		}
		EtpLog(m_pImpl->m_Config, "ETP server online.");
		return true;
	}
	if (m_pImpl->m_Config.port != 0 && m_pImpl->m_Config.allow_port_fallback) {
		wstring wstrFallbackError;
		if (m_pImpl->Bind(0, &wstrFallbackError)) {
			m_pImpl->m_bRunning.store(true);
			if (!m_pImpl->StartAcceptWindow()) {
			if (pErr) {
				*pErr = L"listen window create failed";
			}
			m_pImpl->m_bRunning.store(false);
			m_pImpl->m_Listener.close();
			return false;
		}
			EtpLog(m_pImpl->m_Config, "ETP server online.");
			return true;
		}
		if (pErr) {
			*pErr = wstrFirstError + L"; fallback failed: " + wstrFallbackError;
		}
		return false;
	}

	EtpLog(m_pImpl->m_Config,
		   "ETP server started, but with errors: " + WideToUtf8(wstrFirstError) + " ");
	if (pErr) {
		*pErr = wstrFirstError;
	}
	return false;
}

void EtpServer::Stop()
{
	m_pImpl->Stop();
}

bool EtpServer::IsRunning() const
{
	return m_pImpl->m_bRunning.load();
}

uint16_t EtpServer::GetPort() const
{
	return m_pImpl->m_ulBoundPort;
}

}
