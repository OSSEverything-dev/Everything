#include "ev/net.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwchar>
#include <mutex>

namespace ev::net {
namespace detail {
namespace {}

bool EnsureWinsock(wstring* pErr)
{
	static std::once_flag once;
	static int startup_result = 0;
	std::call_once(once, [] {
		WSADATA data{};
		startup_result = ::WSAStartup(MAKEWORD(2, 2), &data);
	});
	if (startup_result == 0) {
		return true;
	}
	if (pErr) {
		wchar_t wszAryBuffer[128]{};
		std::swprintf(wszAryBuffer, 128, L"WSAStartup failed: %d", startup_result);
		*pErr = wszAryBuffer;
	}
	return false;
}

static bool WaitSocket(SOCKET hSocket, bool bWritable, int nTimeoutMs)
{
	for (;;) {
		fd_set fdSet;
		FD_ZERO(&fdSet);
		FD_SET(hSocket, &fdSet);
		timeval tv{};
		tv.tv_sec = nTimeoutMs / 1000;
		tv.tv_usec = (nTimeoutMs % 1000) * 1000;
		const int nRc =
			::select(0, bWritable ? nullptr : &fdSet, bWritable ? &fdSet : nullptr, nullptr, &tv);
		if (nRc > 0) {
			return true;
		}
		if (nRc == 0) {
			return false;
		}
		const int nErr = ::WSAGetLastError();
		if (nErr == WSAEINTR) {
			continue;
		}
		if (nErr == WSAEWOULDBLOCK) {
			continue;
		}
		return false;
	}
}

bool SendAll(SOCKET hSocket, const void* data, size_t nSize)
{
	const char* bytes = static_cast<const char*>(data);
	size_t nSent = 0;
	while (nSent < nSize) {
		const int chunk = static_cast<int>(std::min<size_t>(nSize - nSent, 1u << 20));
		const int n = ::send(hSocket, bytes + nSent, chunk, 0);
		if (n == SOCKET_ERROR) {
			if (::WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(hSocket, true, 30000)) {
				continue;
			}
			return false;
		}
		if (n == 0) {
			return false;
		}
		nSent += static_cast<size_t>(n);
	}
	return true;
}

bool RecvExact(SOCKET hSocket, void* data, size_t nSize)
{
	char* pBytes = static_cast<char*>(data);
	size_t nReceived = 0;
	while (nReceived < nSize) {
		const int n = ::recv(hSocket, pBytes + nReceived, static_cast<int>(nSize - nReceived), 0);
		if (n == SOCKET_ERROR) {
			if (::WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(hSocket, false, 30000)) {
				continue;
			}
			return false;
		}
		if (n == 0) {
			return false;
		}
		nReceived += static_cast<size_t>(n);
	}
	return true;
}

bool RecvLine(SOCKET hSocket, std::string& refLine, size_t nMaxLength)
{
	refLine.clear();
	while (refLine.size() <= nMaxLength) {
		char c = 0;
		const int n = ::recv(hSocket, &c, 1, 0);
		if (n == SOCKET_ERROR) {
			if (::WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(hSocket, false, 30000)) {
				continue;
			}
			return false;
		}
		if (n == 0) {
			return false;
		}
		if (c == '\n') {
			if (!refLine.empty() && refLine.back() == '\r') {
				refLine.pop_back();
			}
			return true;
		}
		refLine.push_back(c);
	}
	return false;
}

int RecvSome(SOCKET hSocket, void* data, int nSize)
{
	for (;;) {
		const int n = ::recv(hSocket, static_cast<char*>(data), nSize, 0);
		if (n >= 0) {
			return n;
		}
		if (::WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(hSocket, false, 30000)) {
			continue;
		}
		return SOCKET_ERROR;
	}
}

int RecvPeek(SOCKET hSocket, void* data, int nSize)
{
	for (;;) {
		const int n = ::recv(hSocket, static_cast<char*>(data), nSize, MSG_PEEK);
		if (n >= 0) {
			return n;
		}
		if (::WSAGetLastError() == WSAEWOULDBLOCK && WaitSocket(hSocket, false, 30000)) {
			continue;
		}
		return SOCKET_ERROR;
	}
}

bool SetTimeout(SOCKET hSocket, int nMilliseconds)
{
	DWORD dwTimeout = static_cast<DWORD>(nMilliseconds < 0 ? 0 : nMilliseconds);
	return ::setsockopt(hSocket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&dwTimeout),
						sizeof(dwTimeout)) == 0
		&& ::setsockopt(hSocket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&dwTimeout),
						sizeof(dwTimeout)) == 0;
}

bool ConnectWithTimeout(SOCKET hSocket, const sockaddr_in& address, int nMilliseconds)
{
	u_long nonblocking = 1;
	if (::ioctlsocket(hSocket, FIONBIO, &nonblocking) != 0) {
		return false;
	}
	int nRc = ::connect(hSocket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
	bool bConnected = false;
	if (nRc == 0) {
		bConnected = true;
	} else if (::WSAGetLastError() == WSAEWOULDBLOCK) {
		fd_set writefds;
		FD_ZERO(&writefds);
		FD_SET(hSocket, &writefds);
		timeval tv{};
		tv.tv_sec = nMilliseconds / 1000;
		tv.tv_usec = (nMilliseconds % 1000) * 1000;
		nRc = ::select(0, nullptr, &writefds, nullptr, &tv);
		if (nRc > 0) {
			int nError = 0;
			int nLength = sizeof(nError);
			if (::getsockopt(hSocket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&nError),
							 &nLength) == 0
				&& nError == 0)
			{
				bConnected = true;
			}
		}
	}
	nonblocking = 0;
	::ioctlsocket(hSocket, FIONBIO, &nonblocking);
	return bConnected;
}

std::string Base64Encode(std::string_view data)
{
	static const char kAlphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string strOut;
	strOut.reserve(((data.size() + 2) / 3) * 4);
	size_t i = 0;
	while (i + 2 < data.size()) {
		const unsigned value = (static_cast<unsigned char>(data[i]) << 16) |
							   (static_cast<unsigned char>(data[i + 1]) << 8) |
							   static_cast<unsigned char>(data[i + 2]);
		strOut.push_back(kAlphabet[(value >> 18) & 0x3f]);
		strOut.push_back(kAlphabet[(value >> 12) & 0x3f]);
		strOut.push_back(kAlphabet[(value >> 6) & 0x3f]);
		strOut.push_back(kAlphabet[value & 0x3f]);
		i += 3;
	}
	if (i + 1 == data.size()) {
		const unsigned value = static_cast<unsigned char>(data[i]) << 16;
		strOut.push_back(kAlphabet[(value >> 18) & 0x3f]);
		strOut.push_back(kAlphabet[(value >> 12) & 0x3f]);
		strOut += "==";
	} else if (i + 2 == data.size()) {
		const unsigned value = (static_cast<unsigned char>(data[i]) << 16) |
							   (static_cast<unsigned char>(data[i + 1]) << 8);
		strOut.push_back(kAlphabet[(value >> 18) & 0x3f]);
		strOut.push_back(kAlphabet[(value >> 12) & 0x3f]);
		strOut.push_back(kAlphabet[(value >> 6) & 0x3f]);
		strOut.push_back('=');
	}
	return strOut;
}

bool Base64Decode(std::string_view text, std::string& refOut)
{
	std::string strClean;
	strClean.reserve(text.size());
	for (char c : text) {
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			continue;
		}
		strClean.push_back(c);
	}
	refOut.clear();
	if (strClean.empty()) {
		return true;
	}
	if (strClean.size() % 4 != 0) {
		return false;
	}
	for (size_t i = 0; i < strClean.size(); i += 4) {
		int nValues[4]{};
		for (int k = 0; k < 4; ++k) {
			const char c = strClean[i + static_cast<size_t>(k)];
			if (c == '=') {
				nValues[k] = -2;
				continue;
			}
			int nValue = -1;
			if (c >= 'A' && c <= 'Z') {
				nValue = c - 'A';
			} else if (c >= 'a' && c <= 'z') {
				nValue = c - 'a' + 26;
			} else if (c >= '0' && c <= '9') {
				nValue = c - '0' + 52;
			} else if (c == '+') {
				nValue = 62;
			} else if (c == '/') {
				nValue = 63;
			} else {
				return false;
			}
			nValues[k] = nValue;
		}
		if (nValues[0] < 0 || nValues[1] < 0) {
			return false;
		}
		const unsigned triple = (static_cast<unsigned>(nValues[0]) << 18) |
								(static_cast<unsigned>(nValues[1]) << 12) |
								(static_cast<unsigned>(nValues[2] < 0 ? 0 : nValues[2]) << 6) |
								static_cast<unsigned>(nValues[3] < 0 ? 0 : nValues[3]);
		refOut.push_back(static_cast<char>((triple >> 16) & 0xff));
		if (nValues[2] >= 0) {
			refOut.push_back(static_cast<char>((triple >> 8) & 0xff));
		}
		if (nValues[3] >= 0) {
			refOut.push_back(static_cast<char>(triple & 0xff));
		}
		if (nValues[2] < 0 || nValues[3] < 0) {
			if (i + 4 != strClean.size()) {
				return false;
			}
			break;
		}
	}
	return true;
}

bool PercentDecode(std::string_view text, std::string& refOut)
{
	refOut.clear();
	refOut.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '+') {
			refOut.push_back(' ');
			continue;
		}
		if (c != '%') {
			refOut.push_back(c);
			continue;
		}
		if (i + 2 >= text.size()) {
			return false;
		}
		const int hi =
			((text[i + 1] >= '0' && text[i + 1] <= '9')
				 ? text[i + 1] - '0'
				 : ((text[i + 1] >= 'a' && text[i + 1] <= 'f')
						? text[i + 1] - 'a' + 10
						: ((text[i + 1] >= 'A' && text[i + 1] <= 'F') ? text[i + 1] - 'A' + 10
																	  : -1)));
		const int lo =
			((text[i + 2] >= '0' && text[i + 2] <= '9')
				 ? text[i + 2] - '0'
				 : ((text[i + 2] >= 'a' && text[i + 2] <= 'f')
						? text[i + 2] - 'a' + 10
						: ((text[i + 2] >= 'A' && text[i + 2] <= 'F') ? text[i + 2] - 'A' + 10
																	  : -1)));
		if (hi < 0 || lo < 0) {
			return false;
		}
		refOut.push_back(static_cast<char>((hi << 4) | lo));
		i += 2;
	}
	return true;
}

bool UrlDecodeToWide(std::string_view text, wstring& refOut)
{
	std::string strBytes;
	if (!PercentDecode(text, strBytes)) {
		return false;
	}
	refOut = Utf8ToWide(strBytes);
	if (refOut.empty() && !strBytes.empty()) {
		const int needed = ::MultiByteToWideChar(CP_ACP, 0, strBytes.data(),
												 static_cast<int>(strBytes.size()), nullptr, 0);
		if (needed > 0) {
			refOut.assign(static_cast<size_t>(needed), L'\0');
			::MultiByteToWideChar(CP_ACP, 0, strBytes.data(), static_cast<int>(strBytes.size()),
								  refOut.data(), needed);
		}
	}
	return true;
}

std::string PercentEncode(string_view strUtf8)
{
	std::string strOut;
	strOut.reserve(strUtf8.size());
	for (unsigned char c : strUtf8) {
		if ((c >= 'A'
			&& c <= 'Z')
			|| (c >= 'a'
			&& c <= 'z')
			|| (c >= '0'
			&& c <= '9')
			|| c == '-'
			|| c == '_'
			|| c == '.'
			|| c == '~')
		{
			strOut.push_back(static_cast<char>(c));
		} else {
			strOut.push_back('%');
			strOut.push_back(static_cast<char>(
				((c >> 4) & 0xf) < 10 ? '0' + ((c >> 4) & 0xf) : 'A' + (((c >> 4) & 0xf) - 10)));
			strOut.push_back(
				static_cast<char>((c & 0xf) < 10 ? '0' + (c & 0xf) : 'A' + ((c & 0xf) - 10)));
		}
	}
	return strOut;
}

wstring Trim(wstring_view wstrText)
{
	size_t nBegin = 0;
	size_t nEnd = wstrText.size();
	while (nBegin < nEnd
		&& (wstrText[nBegin] == L' '
		|| wstrText[nBegin] == L'\t'
		|| wstrText[nBegin] == L'\r'
		|| wstrText[nBegin] == L'\n'))
	{
		++nBegin;
	}
	while (nEnd > nBegin
		&& (wstrText[nEnd - 1] == L' '
		|| wstrText[nEnd - 1] == L'\t'
		|| wstrText[nEnd - 1] == L'\r'
		|| wstrText[nEnd - 1] == L'\n'))
	{
		--nEnd;
	}
	return wstring(wstrText.substr(nBegin, nEnd - nBegin));
}

wstring ToLowerAscii(wstring_view wstrText)
{
	wstring out(wstrText);
	for (wchar_t& c : out) {
		if (c >= L'A' && c <= L'Z') {
			c = static_cast<wchar_t>(c - L'A' + L'a');
		}
	}
	return out;
}

std::string ToLowerAscii(std::string_view text)
{
	std::string out(text);
	for (char& c : out) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return out;
}

vector<wstring> SplitArgs(wstring_view wstrText, size_t nMaxArgs)
{
	vector<wstring> out;
	size_t i = 0;
	while (i < wstrText.size()) {
		while (i < wstrText.size()
			&& (wstrText[i] == L' '
			|| wstrText[i] == L'\t'
			|| wstrText[i] == L'\r'
			|| wstrText[i] == L'\n'))
		{
			++i;
		}
		if (i >= wstrText.size()) {
			break;
		}
		if (out.size() + 1 == nMaxArgs) {
			out.push_back(Trim(wstrText.substr(i)));
			break;
		}
		wstring wstrArg;
		if (wstrText[i] == L'"') {
			++i;
			while (i < wstrText.size() && wstrText[i] != L'"') {
				if (wstrText[i] == L'\\'
					&& i + 1 < wstrText.size()
					&& (wstrText[i + 1] == L'"'
					|| wstrText[i + 1] == L'\\'))
				{
					wstrArg.push_back(wstrText[i + 1]);
					i += 2;
				} else {
					wstrArg.push_back(wstrText[i++]);
				}
			}
			if (i < wstrText.size()) {
				++i;
			}
		} else {
			while (i < wstrText.size()
				&& !(wstrText[i] == L' '
				|| wstrText[i] == L'\t'
				|| wstrText[i] == L'\r'
				|| wstrText[i] == L'\n'))
			{
				wstrArg.push_back(wstrText[i++]);
			}
		}
		out.push_back(std::move(wstrArg));
	}
	return out;
}

wstring NormalizeVirtualPath(wstring_view wstrPath)
{
	wstring wstrText = Trim(wstrPath);
	for (wchar_t& c : wstrText) {
		if (c == L'/') {
			c = L'\\';
		}
	}
	wstring wstrOut;
	wstrOut.reserve(wstrText.size());
	bool bLastSlash = false;
	for (wchar_t c : wstrText) {
		if (c == L'\\') {
			if (wstrOut.empty() || bLastSlash) {
				continue;
			}
			bLastSlash = true;
			wstrOut.push_back(c);
		} else {
			bLastSlash = false;
			wstrOut.push_back(c);
		}
	}
	while (!wstrOut.empty() && wstrOut.front() == L'\\') {
		wstrOut.erase(wstrOut.begin());
	}
	while (!wstrOut.empty() && wstrOut.back() == L'\\') {
		wstrOut.pop_back();
	}
	return wstrOut;
}

bool HasParentTraversal(wstring_view wstrPath)
{
	size_t nStart = 0;
	while (nStart <= wstrPath.size()) {
		size_t nEnd = nStart;
		while (nEnd < wstrPath.size() && wstrPath[nEnd] != L'\\' && wstrPath[nEnd] != L'/') {
			++nEnd;
		}
		if (nEnd - nStart == 2 && wstrPath[nStart] == L'.' && wstrPath[nStart + 1] == L'.') {
			return true;
		}
		if (nEnd >= wstrPath.size()) {
			break;
		}
		nStart = nEnd + 1;
	}
	return false;
}

wstring ParentVirtualPath(wstring_view wstrPath)
{
	const wstring normalized = NormalizeVirtualPath(wstrPath);
	const size_t slash = normalized.find_last_of(L'\\');
	if (slash == wstring::npos) {
		return {};
	}
	if (slash == 2 && normalized.size() >= 2 && normalized[1] == L':') {

		return {};
	}
	if (slash == 0) {
		return {};
	}
	return normalized.substr(0, slash);
}

wstring JoinVirtualPath(wstring_view wstrBase, wstring_view wstrChild)
{
	wstring c = Trim(wstrChild);
	if (!c.empty() && (c.front() == L'\\' || c.front() == L'/')) {
		return NormalizeVirtualPath(c);
	}
	const wstring b = NormalizeVirtualPath(wstrBase);
	if (b.empty()) {
		return NormalizeVirtualPath(c);
	}
	if (c.empty()) {
		return b;
	}
	return NormalizeVirtualPath(b + L"\\" + c);
}

}

IndexQueryService::IndexQueryService(const search::FileIndex& index, wstring local_root)
	: m_pIndex(&index), m_wstrLocalRoot(std::move(local_root))
{}

bool IndexQueryService::Search(wstring_view wstrQueryText, const SearchRequest& request,
							   SearchResponse& response, wstring* pErr)
{
	response.total = 0;
	response.results.clear();
	search::SearchResponse result;
	if (!m_pIndex->Search(wstrQueryText, request.config, request.sort, request.offset,
						  request.count, result, pErr))
	{
		return false;
	}
	response.total = result.total;
	response.results = std::move(result.results);
	return true;
}

const search::FileEntry* IndexQueryService::FindByPath(wstring_view path) const
{
	const wstring normalized = detail::NormalizeVirtualPath(path);
	if (normalized.empty()) {
		return nullptr;
	}
	return m_pIndex->FindByFullPath(normalized);
}

bool IndexQueryService::ResolveLocalPath(const search::FileEntry& entry, wstring& local_path,
										 wstring* err) const
{
	wstring full = search::FullPath(entry);
	if (full.size() < 2 || full[1] != L':' || detail::HasParentTraversal(full)) {
		if (err) {
			*err = L"path is not an absolute local path";
		}
		return false;
	}
	if (m_wstrLocalRoot.empty()) {
		local_path = full;
		return true;
	}
	wstring root = detail::Trim(m_wstrLocalRoot);
	if (!root.empty() && root.back() == L'\\') {
		root.pop_back();
	}
	const wstring canonical_root = detail::NormalizeVirtualPath(root);
	const wstring canonical_full = detail::NormalizeVirtualPath(full);
	wchar_t root_buffer[32768]{};
	wchar_t full_buffer[32768]{};
	const DWORD dwRootLength =
		::GetFullPathNameW(canonical_root.c_str(), 32768, root_buffer, nullptr);
	const DWORD dwFullLength =
		::GetFullPathNameW(canonical_full.c_str(), 32768, full_buffer, nullptr);
	if (dwRootLength == 0 || dwRootLength >= 32768 || dwFullLength == 0 || dwFullLength >= 32768) {
		if (err) {
			*err = L"cannot canonicalize path";
		}
		return false;
	}
	wstring root_text(root_buffer, dwRootLength);
	wstring full_text(full_buffer, dwFullLength);
	while (!root_text.empty() && root_text.back() == L'\\') {
		root_text.pop_back();
	}
	const wstring root_lower = search::FoldCase(root_text);
	const wstring full_lower = search::FoldCase(full_text);
	if (full_lower.size() < root_lower.size()
		|| full_lower.compare(0, root_lower.size(), root_lower) != 0)
	{
		if (err) {
			*err = L"path is outside the configured root";
		}
		return false;
	}
	if (full_lower.size() > root_lower.size()
		&& full_lower[root_lower.size()] != L'\\'
		&& root_lower.size() != 2)
	{
		if (err) {
			*err = L"path is outside the configured root";
		}
		return false;
	}
	local_path = full_text;
	return true;
}

wstring EtpQueryItem::FullPath() const
{
	if (path.empty()) {
		return name;
	}
	if (path.size() == 2 && path[1] == L':') {
		return path + L"\\" + name;
	}
	return path + L"\\" + name;
}

struct EtpClient::Impl {
	Socket m_Socket;
	wstring m_wstrLastError;
	std::string m_strReadBuffer;
	bool m_bLoggedOn = false;
	wstring m_wstrServer;
	int m_nLinkType = 0;
	std::vector<wstring> m_vecPatterns;
	std::vector<wstring> m_vecSubstitutions;

	bool ReadLine(std::string& line, wstring* err)
	{
		line.clear();
		for (;;) {
			const size_t pos = m_strReadBuffer.find("\r\n");
			if (pos != std::string::npos) {
				line.assign(m_strReadBuffer, 0, pos);
				m_strReadBuffer.erase(0, pos + 2);
				return true;
			}
			char cAryBuf[1024];
			const int nReceived = ::recv(m_Socket.get(), cAryBuf, sizeof(cAryBuf), 0);
			if (nReceived <= 0) {
				if (err) {
					*err = L"recv failed";
				}
				return false;
			}
			m_strReadBuffer.append(cAryBuf, static_cast<size_t>(nReceived));
		}
	}

	bool SendText(const std::string& utf8)
	{
		return detail::SendAll(m_Socket.get(), utf8.data(), utf8.size());
	}
};

EtpClient::EtpClient() : m_pImpl(std::make_unique<Impl>()) {}
EtpClient::~EtpClient() = default;
bool EtpClient::IsConnected() const
{
	return m_pImpl->m_Socket.IsValid();
}

bool EtpClient::Connect(wstring_view host, uint16_t port, wstring* err, DWORD dwTimeoutMs)
{
	Disconnect();
	wstring wstrError;
	if (!detail::EnsureWinsock(&wstrError)) {
		if (err) {
			*err = wstrError;
		}
		return false;
	}
	Socket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (!socket.IsValid()) {
		if (err) {
			*err = L"socket failed";
		}
		return false;
	}
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = ::htons(port);
	const std::string host_ascii = WideToUtf8(wstring(host));
	address.sin_addr.s_addr = ::inet_addr(host_ascii.c_str());
	if (address.sin_addr.s_addr == INADDR_NONE) {
		hostent* pHe = ::gethostbyname(host_ascii.c_str());
		if (!pHe || !pHe->h_addr_list[0]) {
			if (err) {
				*err = L"resolve failed";
			}
			return false;
		}
		std::memcpy(&address.sin_addr, pHe->h_addr_list[0], 4);
	}
	if (!detail::SetTimeout(socket.get(), static_cast<int>(dwTimeoutMs ? dwTimeoutMs : 5000))
		|| !detail::ConnectWithTimeout(socket.get(), address,
									static_cast<int>(dwTimeoutMs ? dwTimeoutMs : 5000)))
	{
		if (err) {
			*err = L"connect failed";
		}
		return false;
	}
	m_pImpl->m_Socket = std::move(socket);

	std::string greeting;
	if (!m_pImpl->ReadLine(greeting, &m_pImpl->m_wstrLastError) || greeting.rfind("220", 0) != 0) {
		if (err) {
			*err = L"bad greeting: " + Utf8ToWide(greeting);
		}
		Disconnect();
		return false;
	}
	return true;
}

void EtpClient::Disconnect()
{
	if (m_pImpl->m_Socket.IsValid()) {
		m_pImpl->m_Socket.ShutdownBoth();
	}
	m_pImpl->m_Socket.close();
	m_pImpl->m_strReadBuffer.clear();
	m_pImpl->m_bLoggedOn = false;
}

bool EtpClient::Login(wstring_view user, wstring_view password, wstring* err)
{
	if (!m_pImpl->m_Socket.IsValid()) {
		if (err) {
			*err = L"not connected";
		}
		return false;
	}
	auto expect = [&](const char* prefix) -> bool {
		std::string line;
		if (!m_pImpl->ReadLine(line, &m_pImpl->m_wstrLastError)) {
			return false;
		}
		m_pImpl->m_wstrLastError = Utf8ToWide(line);
		return line.rfind(prefix, 0) == 0;
	};
	const std::string user_utf8 = WideToUtf8(wstring(user.empty() ? L"anonymous" : user));
	if (!m_pImpl->SendText("USER " + user_utf8 + "\r\n") || !expect("230")) {

		if (!m_pImpl->SendText("PASS " + WideToUtf8(wstring(password)) + "\r\n")
			|| !expect("230"))
		{
			if (err) {
				*err = m_pImpl->m_wstrLastError;
			}
			return false;
		}
	}

	if (!m_pImpl->SendText("OPTS UTF8 ON\r\n") || !expect("200")) {
		if (err) {
			*err = m_pImpl->m_wstrLastError;
		}
		return false;
	}
	m_pImpl->m_bLoggedOn = true;
	return true;
}

bool EtpClient::Query(const EtpQueryOptions& options, EtpQueryResult* out, wstring* err)
{
	if (!out) {
		if (err) {
			*err = L"bad output";
		}
		return false;
	}
	*out = EtpQueryResult();
	if (!m_pImpl->m_bLoggedOn) {
		if (err) {
			*err = L"not logged on";
		}
		return false;
	}

	std::string config;
	auto add_int = [&](const char* cmd, int nValue) {
		config += cmd + std::to_string(nValue) + "\r\n";
	};
	if (options.size_column) {
		add_int("EVERYTHING SIZE_COLUMN ", 1);
	}
	if (options.attributes_column) {
		add_int("EVERYTHING ATTRIBUTES_COLUMN ", 1);
	}
	if (options.date_modified_column) {
		add_int("EVERYTHING DATE_MODIFIED_COLUMN ", 1);
	}
	if (options.date_created_column) {
		add_int("EVERYTHING DATE_CREATED_COLUMN ", 1);
	}
	if (options.path_column) {
		add_int("EVERYTHING PATH_COLUMN ", 1);
	}
	if (options.file_list_filename_column) {
		add_int("EVERYTHING FILE_LIST_FILENAME_COLUMN ", 1);
	}
	if (options.date_recently_changed_column) {
		add_int("EVERYTHING DATE_RECENTLY_CHANGED_COLUMN ", 1);
	}
	add_int("EVERYTHING OFFSET ", options.offset);
	add_int("EVERYTHING COUNT ", options.count);
	add_int("EVERYTHING CASE ", options.match_case ? 1 : 0);
	add_int("EVERYTHING WHOLE_WORD ", options.whole_word ? 1 : 0);
	add_int("EVERYTHING PATH ", options.match_path ? 1 : 0);
	add_int("EVERYTHING DIACRITICS ", options.match_diacritics ? 1 : 0);
	add_int("EVERYTHING REGEX ", options.regex ? 1 : 0);
	add_int("EVERYTHING HIDE_EMPTY_SEARCH_RESULTS ", options.hide_empty_search_results ? 1 : 0);
	config += "EVERYTHING SEARCH " + WideToUtf8(options.search) + "\r\n";
	config += "EVERYTHING FILTER_SEARCH " + WideToUtf8(options.filter_search) + "\r\n";
	if (options.match_case) {
		add_int("EVERYTHING FILTER_CASE ", 1);
	}
	if (options.match_diacritics) {
		add_int("EVERYTHING FILTER_DIACRITICS ", 1);
	}
	if (options.match_path) {
		add_int("EVERYTHING FILTER_PATH ", 1);
	}
	if (options.regex) {
		add_int("EVERYTHING FILTER_REGEX ", 1);
	}
	if (options.whole_word) {
		add_int("EVERYTHING FILTER_WHOLE_WORD ", 1);
	}

	static const wchar_t* kSortNames[] = {L"name_ascending",
										  L"name_descending",
										  L"path_ascending",
										  L"path_descending",
										  L"size_ascending",
										  L"size_descending",
										  L"extension_ascending",
										  L"extension_descending",
										  L"",
										  L"",
										  L"date_created_ascending",
										  L"date_created_descending",
										  L"date_modified_ascending",
										  L"date_modified_descending",
										  L"attributes_ascending",
										  L"attributes_descending",
										  L"file_list_filename_ascending",
										  L"file_list_filename_descending",
										  L"",
										  L"",
										  L"date_recently_changed_ascending",
										  L"date_recently_changed_descending"};
	const int sort_code =
		(options.sort_code >= 0 && options.sort_code < 22) ? options.sort_code : 0;
	const wstring sort_name = kSortNames[sort_code][0] ? kSortNames[sort_code] : L"name_ascending";
	config += "EVERYTHING SORT " + WideToUtf8(sort_name) + "\r\n";
	config += "EVERYTHING QUERY\r\n";
	if (!m_pImpl->SendText(config)) {
		if (err) {
			*err = L"send failed";
		}
		return false;
	}

	EtpQueryItem item;
	bool bInItem = false;
	bool bOk = false;
	for (;;) {
		std::string line;
		if (!m_pImpl->ReadLine(line, &m_pImpl->m_wstrLastError)) {
			if (err) {
				*err = m_pImpl->m_wstrLastError;
			}
			return false;
		}
		const wstring wstrLine = Utf8ToWide(line);
		const wstring trimmed = detail::Trim(wstrLine);
		if (line.rfind("200-Query results", 0) == 0) {
			bOk = true;
			continue;
		}
		if (!bOk) {
			if (line.rfind("5", 0) == 0 || line.rfind("4", 0) == 0) {
				if (err) {
					*err = wstrLine;
				}
				return false;
			}
			continue;
		}
		if (line.rfind("200 End.", 0) == 0) {
			break;
		}
		const size_t space = trimmed.find(L' ');
		const wstring key = space == wstring::npos ? trimmed : trimmed.substr(0, space);
		const wstring value = space == wstring::npos ? wstring() : trimmed.substr(space + 1);
		const wstring lower = detail::ToLowerAscii(key);
		if (lower == L"result_count") {
			out->result_count = static_cast<uint32_t>(
				detail::Trim(value).empty() ? 0 : _wtoi(detail::Trim(value).c_str()));
		} else if (lower == L"path") {
			item.path = value;
		} else if (lower == L"attributes") {
			item.attributes = static_cast<uint32_t>(_wtoi(detail::Trim(value).c_str()));
		} else if (lower == L"size") {
			item.size = _wcstoui64(detail::Trim(value).c_str(), nullptr, 10);
		} else if (lower == L"date_modified") {
			item.date_modified = _wcstoui64(detail::Trim(value).c_str(), nullptr, 10);
		} else if (lower == L"date_created") {
			item.date_created = _wcstoui64(detail::Trim(value).c_str(), nullptr, 10);
		} else if (lower == L"file_list_filename") {
			item.file_list_filename = value;
		} else if (lower == L"date_recently_changed") {
			item.date_recently_changed = _wcstoui64(detail::Trim(value).c_str(), nullptr, 10);
		} else if (lower == L"file" || lower == L"folder") {
			item.name = value;
			item.is_folder = lower == L"folder";
			out->items.push_back(item);
			item = EtpQueryItem();
		}
	}
	return true;
}

bool EtpClient::Connect(const EtpConnectionOptions& options, wstring* err)
{
	if (!Connect(options.host, options.port, err, options.dwTimeoutMs)) {
		return false;
	}
	m_pImpl->m_wstrServer = options.host;
	m_pImpl->m_nLinkType = options.link_type;
	m_pImpl->m_vecPatterns = options.rewrite_patterns;
	m_pImpl->m_vecSubstitutions = options.rewrite_substitutions;
	if (!Login(options.username, options.password, err)) {
		Disconnect();
		return false;
	}
	return true;
}

void EtpClient::SetRewriteRules(const std::vector<wstring>& refPatterns,
								const std::vector<wstring>& refSubstitutions)
{
	m_pImpl->m_vecPatterns = refPatterns;
	m_pImpl->m_vecSubstitutions = refSubstitutions;
}

void EtpClient::SetLinkType(int link_type)
{
	m_pImpl->m_nLinkType = link_type;
}
int EtpClient::LinkType() const
{
	return m_pImpl->m_nLinkType;
}

wstring EtpClient::RewritePath(wstring_view path) const
{
	for (size_t i = 0; i < m_pImpl->m_vecPatterns.size(); ++i) {
		const wstring& pattern = m_pImpl->m_vecPatterns[i];
		if (pattern.empty()) {
			continue;
		}
		bool bMatch = path.size() >= pattern.size();
		for (size_t k = 0; bMatch && k < pattern.size(); ++k) {
			wchar_t a = path[k];
			wchar_t b = pattern[k];
			if (a < 0x80 && b < 0x80) {
				if (a >= L'A' && a <= L'Z') {
					a = static_cast<wchar_t>(a - L'A' + L'a');
				}
				if (b >= L'A' && b <= L'Z') {
					b = static_cast<wchar_t>(b - L'A' + L'a');
				}
			}
			if (a != b) {
				bMatch = false;
			}
		}
		if (bMatch) {
			const wstring& substitution =
				i < m_pImpl->m_vecSubstitutions.size() ? m_pImpl->m_vecSubstitutions[i] : wstring();
			return substitution + wstring(path.substr(pattern.size()));
		}
	}
	return wstring();
}

wstring EtpClient::MakeLink(wstring_view remote_path) const
{
	const wstring wstrRewritten = RewritePath(remote_path);
	if (!wstrRewritten.empty()) {
		return wstrRewritten;
	}
	if (m_pImpl->m_nLinkType == 0 || m_pImpl->m_wstrServer.empty()) {
		return wstring(remote_path);
	}
	const wstring wstrPath(remote_path);
	if (wstrPath.size() < 2 || wstrPath[1] != L':') {
		return wstrPath;
	}
	const wchar_t wchDrive = wstrPath[0];
	const wstring wstrRest = wstrPath.substr(2);
	switch (m_pImpl->m_nLinkType) {
	case 1:
		return L"\\\\" + m_pImpl->m_wstrServer + L"\\" + wstring(1, wchDrive) + wstrRest;
	case 2:
		return L"\\\\" + m_pImpl->m_wstrServer + L"\\" + wstring(1, wchDrive) + L"$" + wstrRest;
	case 3: {
		wstring wstrFtp = wstrRest;
		for (wchar_t& c : wstrFtp) {
			if (c == L'\\') {
				c = L'/';
			}
		}
		return L"ftp://" + m_pImpl->m_wstrServer + L"/" + wstring(1, wchDrive) + L":" + wstrFtp;
	}
	default:
		return wstrPath;
	}
}

bool EtpClient::Interrupt()
{
	if (!m_pImpl->m_Socket.IsValid()) {
		return false;
	}
	const char cEscape = 0x1b;
	return detail::SendAll(m_pImpl->m_Socket.get(), &cEscape, 1);
}

namespace detail {

namespace {
constexpr UINT kAsyncSocketMessage2 = WM_APP + 0x100;
}

struct AsyncAcceptWindow::Impl {
	SOCKET m_Listen = INVALID_SOCKET;
	HWND m_hwnd = nullptr;
	std::thread m_Thread;
	std::wstring m_wstrClass;
	std::function<void()> m_onAccept;
	std::function<void(int, int)> m_onEvent;
	std::function<void(SOCKET, int, int)> m_onClientEvent;
	std::atomic<bool> m_bRunning{false};

	static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
	{
		auto* self = reinterpret_cast<Impl*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (msg == WM_NCCREATE) {
			auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
			::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
								reinterpret_cast<LONG_PTR>(cs ? cs->lpCreateParams : nullptr));
			return TRUE;
		}
		if (msg == kAsyncSocketMessage2) {
			if (self) {
				const int event = WSAGETSELECTEVENT(lparam);
				const int error = WSAGETSELECTERROR(lparam);
				if (self->m_onEvent) {
					self->m_onEvent(event, error);
				}
				if (event == FD_ACCEPT && error == 0) {
					if (self->m_onAccept) {
						self->m_onAccept();
					}
				} else if (self->m_onClientEvent) {
					self->m_onClientEvent(static_cast<SOCKET>(wparam), event, error);
				}
			}
			return 0;
		}
		if (msg == WM_CLOSE) {
			::PostQuitMessage(0);
			return 0;
		}
		return ::DefWindowProcW(hwnd, msg, wparam, lparam);
	}
};

AsyncAcceptWindow::~AsyncAcceptWindow()
{
	Stop();
}

bool AsyncAcceptWindow::Start(SOCKET listen_socket, const wchar_t* lpcwszClassName,
							  std::function<void()> on_accept,
							  std::function<void(int, int)> on_event,
							  std::function<void(SOCKET, int, int)> on_client_event)
{
	Stop();
	if (listen_socket == INVALID_SOCKET || lpcwszClassName == nullptr) {
		return false;
	}
	m_pImpl = new Impl();
	m_pImpl->m_Listen = listen_socket;
	m_pImpl->m_wstrClass = lpcwszClassName;
	m_pImpl->m_onAccept = std::move(on_accept);
	m_pImpl->m_onEvent = std::move(on_event);
	m_pImpl->m_onClientEvent = std::move(on_client_event);

	Impl* pImpl = m_pImpl;
	HANDLE hReady = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!hReady) {
		Stop();
		return false;
	}
	pImpl->m_bRunning.store(true);
	pImpl->m_Thread = std::thread([pImpl, hReady]() {
		WNDCLASSEXW wc{};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = &Impl::WndProc;
		wc.hInstance = ::GetModuleHandleW(nullptr);
		wc.lpszClassName = pImpl->m_wstrClass.c_str();
		const BOOL bRegistered =
			::RegisterClassExW(&wc) || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
		if (bRegistered) {

			pImpl->m_hwnd = ::CreateWindowExW(0, pImpl->m_wstrClass.c_str(), L"", WS_POPUP, 0, 0, 0,
											  0, nullptr, nullptr, wc.hInstance, pImpl);
		}
		if (pImpl->m_hwnd == nullptr
			|| ::WSAAsyncSelect(pImpl->m_Listen, pImpl->m_hwnd, kAsyncSocketMessage2, FD_ACCEPT) ==
				SOCKET_ERROR)
		{
			if (pImpl->m_hwnd) {
				::DestroyWindow(pImpl->m_hwnd);
			}
			pImpl->m_hwnd = nullptr;
			pImpl->m_bRunning.store(false);
			::SetEvent(hReady);
			return;
		}
		::SetEvent(hReady);
		MSG msg{};
		while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
			::TranslateMessage(&msg);
			::DispatchMessageW(&msg);
		}
		::WSAAsyncSelect(pImpl->m_Listen, pImpl->m_hwnd, 0, 0);
		::DestroyWindow(pImpl->m_hwnd);
		pImpl->m_hwnd = nullptr;
	});
	::WaitForSingleObject(hReady, 5000);
	::CloseHandle(hReady);
	if (!pImpl->m_bRunning.load() || pImpl->m_hwnd == nullptr) {
		if (pImpl->m_Thread.joinable()) {
			pImpl->m_Thread.join();
		}
		Stop();
		return false;
	}
	return true;
}

bool AsyncAcceptWindow::RegisterClient(SOCKET client)
{
	if (!m_pImpl || m_pImpl->m_hwnd == nullptr) {
		return false;
	}
	return ::WSAAsyncSelect(client, m_pImpl->m_hwnd, kAsyncSocketMessage2,
							FD_READ | FD_WRITE | FD_CLOSE) != SOCKET_ERROR;
}

void AsyncAcceptWindow::Stop()
{
	if (!m_pImpl) {
		return;
	}
	m_pImpl->m_bRunning.store(false);
	if (m_pImpl->m_hwnd) {
		::PostMessageW(m_pImpl->m_hwnd, WM_CLOSE, 0, 0);
	}
	if (m_pImpl->m_Thread.joinable()) {
		m_pImpl->m_Thread.join();
	}
	if (m_pImpl->m_hwnd) {
		::DestroyWindow(m_pImpl->m_hwnd);
		m_pImpl->m_hwnd = nullptr;
	}
	delete m_pImpl;
	m_pImpl = nullptr;
}

bool AsyncAcceptWindow::IsRunning() const
{
	return m_pImpl && m_pImpl->m_bRunning.load();
}

}

}
