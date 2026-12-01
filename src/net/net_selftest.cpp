#include "ev/net.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ev::net {
namespace {

std::function<void(const wstring&)> g_SelfTestSink;

wstring Utf8ToWideLocal(const std::string& refText)
{
	return Utf8ToWide(refText);
}

struct TestContext {
	int m_nPassed = 0;
	int m_nFailed = 0;

	void Check(bool condition, const char* label)
	{
		if (condition) {
			++m_nPassed;
			std::printf("PASS  %s\n", label);
			return;
		}
		++m_nFailed;
		std::printf("FAIL  %s\n", label);
		if (g_SelfTestSink) {
			g_SelfTestSink(L"[net] case failed: " + Utf8ToWideLocal(label));
		}
	}
};

struct RawHttp {
	int m_nStatus = 0;
	std::string m_strRaw;
	std::string m_strHeaderBlock;
	std::string m_strBody;
	std::vector<std::pair<std::string, std::string>> m_strHeaders;

	const std::string* Header(const char* name) const
	{
		const std::string key = detail::ToLowerAscii(std::string(name));
		for (const auto& item : m_strHeaders) {
			if (detail::ToLowerAscii(item.first) == key) {
				return &item.second;
			}
		}
		return nullptr;
	}
	int HeaderIndex(const char* name) const
	{
		const std::string key = detail::ToLowerAscii(std::string(name));
		for (size_t i = 0; i < m_strHeaders.size(); ++i) {
			if (detail::ToLowerAscii(m_strHeaders[i].first) == key) {
				return static_cast<int>(i);
			}
		}
		return -1;
	}
};

bool HttpRequest(uint16_t nPort, const std::string& refMethod, const std::string& refTarget,
				 const std::string& refAuthorization, RawHttp& out, wstring& refErr)
{
	Socket socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (!socket.IsValid()) {
		refErr = L"socket failed";
		return false;
	}
	detail::SetTimeout(socket.get(), 5000);
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = ::htons(nPort);
	address.sin_addr.s_addr = ::inet_addr("127.0.0.1");
	if (!detail::ConnectWithTimeout(socket.get(), address, 5000)) {
		refErr = L"connect failed";
		return false;
	}
	std::string strRequest;
	strRequest += refMethod;
	strRequest += " ";
	strRequest += refTarget;
	strRequest += " HTTP/1.0\r\nHost: 127.0.0.1\r\nUser-Agent: ev-selftest\r\n";
	if (!refAuthorization.empty()) {
		strRequest += "Authorization: ";
		strRequest += refAuthorization;
		strRequest += "\r\n";
	}
	strRequest += "\r\n";
	if (!detail::SendAll(socket.get(), strRequest.data(), strRequest.size())) {
		refErr = L"send failed";
		return false;
	}
	out = RawHttp{};
	char cAryChunk[4096];
	while (true) {
		const int n = ::recv(socket.get(), cAryChunk, sizeof(cAryChunk), 0);
		if (n == SOCKET_ERROR) {
			refErr = L"recv failed";
			return false;
		}
		if (n == 0) {
			break;
		}
		out.m_strRaw.append(cAryChunk, static_cast<size_t>(n));
		if (out.m_strRaw.size() > (1u << 20)) {
			break;
		}
	}
	socket.close();

	const size_t header_end = out.m_strRaw.find("\r\n\r\n");
	if (header_end == std::string::npos) {
		refErr = L"no header terminator";
		return false;
	}
	out.m_strHeaderBlock = out.m_strRaw.substr(0, header_end);
	out.m_strBody = out.m_strRaw.substr(header_end + 4);
	size_t nLineStart = 0;
	while (nLineStart <= out.m_strHeaderBlock.size()) {
		const size_t line_end = out.m_strHeaderBlock.find("\r\n", nLineStart);
		const std::string line = out.m_strHeaderBlock.substr(
			nLineStart, line_end == std::string::npos ? std::string::npos : line_end - nLineStart);
		if (nLineStart == 0) {
			int code = 0;
			if (std::sscanf(line.c_str(), "HTTP/%*d.%*d %d", &code) != 1) {
				refErr = L"bad status line";
				return false;
			}
			out.m_nStatus = code;
		} else {
			const size_t colon = line.find(':');
			if (colon != std::string::npos) {
				std::string strValue = line.substr(colon + 1);
				while (!strValue.empty() && strValue.front() == ' ') {
					strValue.erase(strValue.begin());
				}
				out.m_strHeaders.emplace_back(line.substr(0, colon), strValue);
			}
		}
		if (line_end == std::string::npos) {
			break;
		}
		nLineStart = line_end + 2;
	}
	return true;
}

std::string AuthHeader(const wstring& refUser, const wstring& refPassword)
{
	return "Basic " + detail::Base64Encode(WideToUtf8(refUser) + ":" + WideToUtf8(refPassword));
}

struct EtpReply {
	int m_nCode = 0;
	vector<std::string> m_strLines;
};

bool ReadEtpReply(Socket& socket, EtpReply& reply, wstring& refErr)
{
	std::string line;
	if (!detail::RecvLine(socket.get(), line, 4096)) {
		refErr = L"ETP read line failed";
		return false;
	}
	if (line.size() < 3) {
		refErr = L"ETP short reply";
		return false;
	}
	int code = 0;
	for (int i = 0; i < 3; ++i) {
		if (line[static_cast<size_t>(i)] < '0' || line[static_cast<size_t>(i)] > '9') {
			refErr = L"ETP bad reply code";
			return false;
		}
		code = code * 10 + (line[static_cast<size_t>(i)] - '0');
	}
	reply = EtpReply{};
	reply.m_nCode = code;
	reply.m_strLines.push_back(line);
	if (line.size() > 3 && line[3] == '-') {
		std::string strTerminator = line.substr(0, 3) + " ";
		while (true) {
			if (!detail::RecvLine(socket.get(), line, 4096)) {
				refErr = L"ETP read multiline failed";
				return false;
			}
			reply.m_strLines.push_back(line);
			if (line.rfind(strTerminator, 0) == 0) {
				break;
			}
		}
	}
	return true;
}

struct EtpClient {
	Socket m_Control;

	bool Connect(uint16_t port, wstring& err)
	{
		m_Control = Socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (!m_Control.IsValid()) {
			err = L"socket failed";
			return false;
		}
		detail::SetTimeout(m_Control.get(), 5000);
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_port = ::htons(port);
		address.sin_addr.s_addr = ::inet_addr("127.0.0.1");
		if (!detail::ConnectWithTimeout(m_Control.get(), address, 5000)) {
			err = L"connect failed";
			return false;
		}
		return true;
	}

	bool SendLine(const std::string& line, wstring& err)
	{
		std::string data = line + "\r\n";
		if (!detail::SendAll(m_Control.get(), data.data(), data.size())) {
			err = L"send failed";
			return false;
		}
		return true;
	}

	bool Command(const std::string& line, EtpReply& reply, wstring& err)
	{
		return SendLine(line, err) && ReadEtpReply(m_Control, reply, err);
	}

	bool Passive(uint16_t& port, wstring& err)
	{
		EtpReply reply;
		if (!Command("PASV", reply, err)) {
			return false;
		}
		if (reply.m_nCode != 227) {
			err = L"PASV failed";
			return false;
		}
		const std::string& line = reply.m_strLines.back();
		const size_t left = line.find('(');
		const size_t right = line.find(')', left == std::string::npos ? 0 : left);
		if (left == std::string::npos || right == std::string::npos) {
			err = L"bad PASV response";
			return false;
		}
		const vector<wstring> parts =
			Split(Utf8ToWide(line.substr(left + 1, right - left - 1)), L',');
		if (parts.size() != 6) {
			err = L"bad PASV tuple";
			return false;
		}
		int values[6]{};
		for (int i = 0; i < 6; ++i) {
			const wstring trimmed = detail::Trim(parts[static_cast<size_t>(i)]);
			if (trimmed.empty()) {
				return false;
			}
			values[i] = std::wcstol(trimmed.c_str(), nullptr, 10);
		}
		port = static_cast<uint16_t>((values[4] << 8) | values[5]);
		return true;
	}

	bool ExtendedPassive(uint16_t& port, wstring& err)
	{
		EtpReply reply;
		if (!Command("EPSV", reply, err)) {
			return false;
		}
		if (reply.m_nCode != 229) {
			err = L"EPSV failed";
			return false;
		}
		const std::string& line = reply.m_strLines.back();
		const size_t left = line.find("(|||");
		if (left == std::string::npos) {
			err = L"bad EPSV response";
			return false;
		}
		const size_t right = line.find("|)", left + 4);
		if (right == std::string::npos) {
			err = L"bad EPSV response";
			return false;
		}
		port = static_cast<uint16_t>(
			std::strtoul(line.substr(left + 4, right - left - 4).c_str(), nullptr, 10));
		return port != 0;
	}

	bool OpenData(uint16_t port, Socket& data, wstring& err)
	{
		data = Socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (!data.IsValid()) {
			err = L"data socket failed";
			return false;
		}
		detail::SetTimeout(data.get(), 5000);
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_port = ::htons(port);
		address.sin_addr.s_addr = ::inet_addr("127.0.0.1");
		if (!detail::ConnectWithTimeout(data.get(), address, 5000)) {
			err = L"data connect failed";
			return false;
		}
		return true;
	}

	bool DataCommand(const std::string& command, std::string& data, wstring& err,
					 EtpReply* first = nullptr)
	{
		uint16_t data_port = 0;
		if (!Passive(data_port, err)) {
			return false;
		}
		Socket socket;
		if (!OpenData(data_port, socket, err)) {
			return false;
		}
		EtpReply reply;
		if (!Command(command, reply, err)) {
			return false;
		}
		if (first) {
			*first = reply;
		}
		if (reply.m_nCode != 150) {
			err = L"data command did not return 150";
			return false;
		}
		data.clear();
		char buffer[8192];
		while (true) {
			const int n = ::recv(socket.get(), buffer, sizeof(buffer), 0);
			if (n == 0) {
				break;
			}
			if (n == SOCKET_ERROR) {
				err = L"data recv failed";
				return false;
			}
			data.append(buffer, static_cast<size_t>(n));
		}
		socket.close();
		if (!ReadEtpReply(m_Control, reply, err)) {
			return false;
		}
		if (reply.m_nCode != 226) {
			err = L"data command did not return 226";
			return false;
		}
		return true;
	}
};

std::string ToVirtualPath(const wstring& refFullPath)
{
	std::string strOut;
	for (wchar_t c : refFullPath) {
		strOut.push_back(c == L'\\' ? '/' : static_cast<char>(c));
	}
	if (strOut.empty() || strOut.front() != '/') {
		strOut.insert(strOut.begin(), '/');
	}
	return strOut;
}

bool WriteTempFile(wstring& refPath, const std::string& refContent)
{
	wchar_t wszAryTempPath[MAX_PATH]{};
	if (::GetTempPathW(MAX_PATH, wszAryTempPath) == 0) {
		return false;
	}
	wchar_t wszAryTempFile[MAX_PATH]{};
	if (::GetTempFileNameW(wszAryTempPath, L"evn", 0, wszAryTempFile) == 0) {
		return false;
	}
	HANDLE hHandle = ::CreateFileW(wszAryTempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								   FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hHandle == INVALID_HANDLE_VALUE) {
		return false;
	}
	DWORD dwWritten = 0;
	const bool ok = ::WriteFile(hHandle, refContent.data(), static_cast<DWORD>(refContent.size()),
								&dwWritten, nullptr) != FALSE
		&& dwWritten == refContent.size();
	::CloseHandle(hHandle);
	if (!ok) {
		::DeleteFileW(wszAryTempFile);
		return false;
	}
	refPath = wszAryTempFile;
	return true;
}

bool RunCurl(const wstring& refArguments, std::string& refOutput)
{
	wchar_t wszAryCurlPath[MAX_PATH]{};
	if (::SearchPathW(nullptr, L"curl.exe", nullptr, MAX_PATH, wszAryCurlPath, nullptr) == 0) {
		return false;
	}
	wchar_t wszAryTempPath[MAX_PATH]{};
	if (::GetTempPathW(MAX_PATH, wszAryTempPath) == 0) {
		return false;
	}
	wchar_t wszAryTempFile[MAX_PATH]{};
	if (::GetTempFileNameW(wszAryTempPath, L"evc", 0, wszAryTempFile) == 0) {
		return false;
	}
	SECURITY_ATTRIBUTES attributes{};
	attributes.nLength = sizeof(attributes);
	attributes.bInheritHandle = TRUE;
	HANDLE hRedirect = ::CreateFileW(wszAryTempFile, GENERIC_WRITE, FILE_SHARE_READ, &attributes,
									 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hRedirect == INVALID_HANDLE_VALUE) {
		return false;
	}
	std::wstring wstrCommandLine = L"\"" + wstring(wszAryCurlPath) + L"\" " + refArguments;
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdOutput = hRedirect;
	startup.hStdError = hRedirect;
	startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
	PROCESS_INFORMATION process{};
	const BOOL created =
		::CreateProcessW(wszAryCurlPath, wstrCommandLine.data(), nullptr, nullptr, TRUE,
						 CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
	::CloseHandle(hRedirect);
	if (!created) {
		::DeleteFileW(wszAryTempFile);
		return false;
	}
	const DWORD dwWaited = ::WaitForSingleObject(process.hProcess, 15000);
	if (dwWaited == WAIT_TIMEOUT) {
		::TerminateProcess(process.hProcess, 1);
	}
	::CloseHandle(process.hThread);
	::CloseHandle(process.hProcess);
	HANDLE hFile = ::CreateFileW(wszAryTempFile, GENERIC_READ, FILE_SHARE_READ, nullptr,
								 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		::DeleteFileW(wszAryTempFile);
		return false;
	}
	LARGE_INTEGER size{};
	::GetFileSizeEx(hFile, &size);
	refOutput.resize(static_cast<size_t>(size.QuadPart));
	DWORD dwRead = 0;
	if (!refOutput.empty()) {
		::ReadFile(hFile, refOutput.data(), static_cast<DWORD>(refOutput.size()), &dwRead, nullptr);
		refOutput.resize(dwRead);
	}
	::CloseHandle(hFile);
	::DeleteFileW(wszAryTempFile);
	return true;
}

bool TestHttpApi(TestContext& ctx, HttpServer& server, const wstring& refUser,
				 const wstring& refPassword)
{
	const std::string auth = AuthHeader(refUser, refPassword);
	wstring wstrErr;
	RawHttp response;

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/", "", response, wstrErr)
		&& response.m_nStatus == 401
		&& response.m_strRaw.rfind("HTTP/1.0 401 Unauthorized", 0) == 0
		&& response.Header("www-authenticate") != nullptr
		&& *response.Header("www-authenticate") == "Basic realm=\"Everything\"",
			  "HTTP 401 uses HTTP/1.0 and expected realm (Basic realm=\"Everything\")");

	const bool form_ok = HttpRequest(server.GetPort(), "GET", "/", auth, response, wstrErr)
		&& response.m_nStatus == 200;
	ctx.Check(form_ok, "HTTP index page 200 with credentials");
	if (form_ok) {
		ctx.Check(response.m_strRaw.rfind("HTTP/1.0 200 OK\r\n", 0) == 0,
				  "HTTP status line is HTTP/1.0 200 OK");
		ctx.Check(
			response.HeaderIndex("server") == 0
			&& response.HeaderIndex("content-type") == 1
			&& response.HeaderIndex("date") == 2
			&& response.HeaderIndex("cache-control") == 3
			&& response.HeaderIndex("pragma") == 4
			&& response.HeaderIndex("expires") == 5
			&& response.HeaderIndex("connection") == 6,
			"HTTP dynamic header order Server/Content-Type/Date/Cache-Control/Pragma/Expires/Connection");
		ctx.Check(response.Header("content-length") == nullptr,
				  "HTTP dynamic page has no Content-Length");
		ctx.Check(response.Header("cache-control") != nullptr
			&& *response.Header("cache-control") == "no-cache, no-store, must-revalidate",
				  "HTTP Cache-Control no-cache");
		ctx.Check(response.Header("pragma") != nullptr && *response.Header("pragma") == "no-cache",
				  "HTTP Pragma: no-cache");

		ctx.Check(response.Header("expires") != nullptr && *response.Header("expires") == "0",
				  "HTTP Expires: 0 (fixed value)");
		ctx.Check(response.Header("connection") != nullptr
			&& *response.Header("connection") == "Close",
				  "HTTP Connection: Close");
		ctx.Check(response.m_strBody.find("<link rel=\"stylesheet\" href=\"/main.css\"") !=
					  std::string::npos,
				  "HTTP index page links /main.css");
		ctx.Check(
			response.m_strBody.find("<a href=\"/\"><img class=\"logo\" src=\"/Everything.gif\"") !=
				std::string::npos,
			"HTTP index page logo Everything.gif");
		ctx.Check(response.m_strBody.find("<p class=\"indexof\">Index of /</p>") !=
					  std::string::npos,
				  "HTTP index page has Index of /");

		ctx.Check(response.m_strBody.find("<tr class=\"trdata1\">") != std::string::npos
			&& (response.m_strBody.find("src=\"/folder.gif\"") != std::string::npos
			|| response.m_strBody.find("src=\"/file.gif\"") != std::string::npos)
			&& response.m_strBody.find("</nobr></span></td><td class=\"sizedata\">") !=
						  std::string::npos
			&& response.m_strBody.find("</table>\r\n</center>\r\n</body>") !=
						  std::string::npos,
				  "HTTP index page row fragments + TE_END/BODY_END");
	}

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?json=1", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.Header("content-type") != nullptr
		&& *response.Header("content-type") == "application/json"
		&& response.m_strBody.rfind("{\r\n\t\"results\":[\r\n", 0) == 0
		&& response.m_strBody.find("\"totalResults\"") == std::string::npos,
			  "HTTP index JSON without totalResults");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?json=1", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.size() >= 7
		&& response.m_strBody.compare(response.m_strBody.size() - 7, 7, "\t]\r\n}\r\n") ==
					  0
		&& response.m_strBody.find("\"type\":\"") != std::string::npos
		&& response.m_strBody.find("\"name\":\"") != std::string::npos
		&& response.m_strBody.find("\"size\":\"") != std::string::npos
		&& response.m_strBody.find("\"date_modified\":\"") != std::string::npos,
			  "HTTP index JSON item fields + tail");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/main.css", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.Header("content-type") != nullptr
		&& *response.Header("content-type") == "text/css"
		&& response.Header("content-length") != nullptr
		&& *response.Header("content-length") == "1597"
		&& response.m_strBody.size() == 1597
		&& response.m_strBody.rfind("* {\r\n", 0) == 0,
			  "HTTP /main.css serves RCDATA 103 (1597 bytes, text/css)");
	ctx.Check(HttpRequest(server.GetPort(), "GET", "/Everything.gif", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.size() == 708,
			  "HTTP /Everything.gif serves 708-byte GIF");
	ctx.Check(HttpRequest(server.GetPort(), "GET", "/favicon.ico", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.size() == 1150
		&& response.Header("content-type") != nullptr
		&& *response.Header("content-type") == "image/x-icon",
			  "HTTP /favicon.ico serves 1150-byte ICO");
	ctx.Check(HttpRequest(server.GetPort(), "GET", "/up.gif", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.size() == 819,
			  "HTTP /up.gif serves 819-byte GIF");
	ctx.Check(HttpRequest(server.GetPort(), "GET", "/down.gif", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.size() == 822,
			  "HTTP /down.gif serves 822-byte GIF");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=test&json=1", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody ==
					  "{\r\n\t\"totalResults\":0,\r\n\t\"results\":[\r\n\t]\r\n}\r\n"
		&& response.Header("content-type") != nullptr
		&& *response.Header("content-type") == "application/json",
			  "HTTP JSON empty body byte-identical");

	ctx.Check(
		HttpRequest(server.GetPort(), "GET", "/?search=file_000&json=1", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.rfind("{\r\n\t\"totalResults\":1,", 0) == 0
		&& response.m_strBody.find("\"results\":[\r\n\t\t{") != std::string::npos
		&& response.m_strBody.find("\"type\":\"file\"") != std::string::npos
		&& response.m_strBody.find("\"name\":\"file_000.txt\"") != std::string::npos,
		"HTTP JSON non-empty structure");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=file_000", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("<title>file_000 - Everything</title>") !=
					  std::string::npos
		&& response.m_strBody.find("1 result") != std::string::npos
		&& response.m_strBody.find("<tr class=\"trdata1\">") != std::string::npos,
			  "HTTP result page title/numresults/row");

	ctx.Check(
		HttpRequest(server.GetPort(), "GET", "/?search=file_000&sort=size&ascending=0", auth, response,
					wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("<input type=\"hidden\" name=\"sort\" value=\"size\" />") !=
				std::string::npos
		&& response.m_strBody.find("<img class=\"updown\" src=\"/down.gif\"") != std::string::npos,
		"HTTP sort hidden inputs and down.gif");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=ext:txt&json=1&count=5&offset=0", auth,
						  response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.rfind("{\r\n\t\"totalResults\":12,", 0) == 0,
			  "HTTP JSON ext:txt totalResults=12");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=ext:txt&count=5&offset=0", auth, response,
						  wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("1 to 5 of 12 results") != std::string::npos
		&& response.m_strBody.find("<span class=\"nav\"><b>1</b></span>") !=
					  std::string::npos
		&& response.m_strBody.find("<span class=\"nav\"><a class=num href=\"/?search=") !=
					  std::string::npos
		&& response.m_strBody.find("\">Next ></a></span>") != std::string::npos,
			  "HTTP nav page numbers + Next > markup");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=ext:txt", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("<p class=\"numresults\">12 results</p></td></tr>\r\n") !=
					  std::string::npos
		&& response.m_strBody.find("</table>\r\n</center>\r\n") != std::string::npos
		&& response.m_strBody.size() >= 7
		&& response.m_strBody.compare(response.m_strBody.size() - 7, 7, "</body>") == 0,
			  "HTTP result page TE_END + BODY_END shape");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=ext:txt&count=5&offset=5", auth, response,
						  wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("6 to 10 of 12 results") != std::string::npos
		&& response.m_strBody.find("<span class=\"nav\"><b>2</b></span>") !=
					  std::string::npos
		&& response.m_strBody.find("\">< Previous</a></span>") != std::string::npos
		&& response.m_strBody.find("\">Next ></a></span>") != std::string::npos,
			  "HTTP result page 2 range + prev/next markup");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("href=\"/?sort=name&amp;ascending=0\"") !=
					  std::string::npos
		&& response.m_strBody.find("<td class=\"nameheader\"><a href=\"/?sort=name") !=
					  std::string::npos
		&& response.m_strBody.find("href=\"//?sort=") == std::string::npos
		&& response.m_strBody.find("<img class=\"updown\" src=\"/up.gif\" alt=\"\">") !=
					  std::string::npos,
			  "HTTP index sort header URL + up.gif (no double slash)");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=ext:txt&sort=size&ascending=1", auth,
						  response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("href=\"/?search=ext:txt&amp;sort=size&amp;ascending=") !=
					  std::string::npos
		&& response.m_strBody.find("<img class=\"updown\" src=\"/up.gif\" alt=\"\">") !=
					  std::string::npos,
			  "HTTP result sort header with search URL + up.gif");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/?search=x&count=abc", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("<p class=\"numresults\">") != std::string::npos,
			  "HTTP invalid count ignored (200)");

	ctx.Check(HttpRequest(server.GetPort(), "GET", "/nope", auth, response, wstrErr)
		&& response.m_nStatus == 404
		&& response.m_strRaw.rfind("HTTP/1.0 404 Not Found\r\n", 0) == 0
		&& response.m_strBody ==
					  "<html><meta http-equiv=\"Content-Type\" content=\"text/html; "
					  "charset=utf-8\"><meta name=\"viewport\" content=\"width=512\"><head>"
					  "<title>404 Not Found</title></head><body>404 Not Found</body></html>",
			  "HTTP unknown path 404 error page");

	ctx.Check(
		HttpRequest(server.GetPort(), "HEAD", "/?search=file_000&json=1", auth, response, wstrErr)
		&& response.m_nStatus == 400
		&& response.m_strRaw.rfind("HTTP/1.0 400 Bad Request\r\n", 0) == 0,
		"HTTP HEAD rejected with 400 (expected bytes)");

	ctx.Check(
		HttpRequest(server.GetPort(), "GET", "/?search=&path=1&case=1", auth, response, wstrErr)
		&& response.m_nStatus == 200
		&& response.m_strBody.find("<title>Everything</title>") != std::string::npos
		&& response.m_strBody.find("<p class=\"numresults\">") != std::string::npos,
		"HTTP empty search parameter uses numresults page");
	return true;
}

void TestCurl(TestContext& ctx, HttpServer& server)
{
	wchar_t wszAryUrl[256]{};
	std::swprintf(wszAryUrl, 256,
				  L"-s -S --max-time 10 -i -u admin:secret "
				  L"\"http://127.0.0.1:%u/?search=ext:txt&json=1&count=2\"",
				  server.GetPort());
	std::string strOutput;
	const bool ok = RunCurl(wszAryUrl, strOutput);
	if (!ok) {
		std::printf("      curl unavailable, skipped\n");
		return;
	}
	ctx.Check(strOutput.find("HTTP/1.0 200 OK") != std::string::npos, "curl sees HTTP/1.0 200 OK");
	ctx.Check(strOutput.find("\"totalResults\":12") != std::string::npos,
			  "curl body has totalResults=12");
}

bool TestPortFallback(TestContext& ctx, QueryService& service)
{
	Socket blocker(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (!blocker.IsValid()) {
		return false;
	}
	BOOL bExclusive = TRUE;
	::setsockopt(blocker.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
				 reinterpret_cast<const char*>(&bExclusive), sizeof(bExclusive));
	sockaddr_in address{};
	address.sin_family = AF_INET;
	address.sin_port = 0;
	address.sin_addr.s_addr = ::inet_addr("127.0.0.1");
	if (::bind(blocker.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0
		|| ::listen(blocker.get(), 1) != 0)
	{
		return false;
	}
	int nLength = sizeof(address);
	::getsockname(blocker.get(), reinterpret_cast<sockaddr*>(&address), &nLength);
	const uint16_t blocked_port = ::ntohs(address.sin_port);

	HttpConfig config;
	config.port = blocked_port;
	config.allow_port_fallback = true;
	HttpServer fallback(config, service);
	wstring wstrErr;
	const bool started = fallback.Start(&wstrErr);

	ctx.Check(!started, "HTTP port conflict fails without ephemeral fallback");
	fallback.Stop();
	blocker.close();
	return true;
}

bool TestEtpApi(TestContext& ctx, EtpServer& server, const wstring& refTempFile,
				const std::string& refTempContent)
{
	EtpClient client;
	wstring wstrErr;
	if (!client.Connect(server.GetPort(), wstrErr)) {
		ctx.Check(false, "ETP connect");
		return false;
	}
	EtpReply reply;

	const auto etp_find_line = [](const std::string& refText, const char* pNeedle) -> std::string {
		const size_t pos = refText.find(pNeedle);
		if (pos == std::string::npos) {
			return std::string();
		}
		const size_t prev_nl = refText.rfind('\n', pos);
		const size_t begin = prev_nl == std::string::npos ? 0 : prev_nl + 1;
		size_t end = refText.find('\n', pos);
		if (end == std::string::npos) {
			end = refText.size();
		}
		if (end > begin && refText[end - 1] == '\r') {
			--end;
		}
		return refText.substr(begin, end - begin);
	};
	const auto etp_modify_digits = [](const std::string& refLine) -> bool {
		const size_t pos = refLine.find("modify=");
		if (pos == std::string::npos) {
			return false;
		}
		size_t i = pos + 7;
		size_t n = 0;
		while (i < refLine.size() && refLine[i] >= '0' && refLine[i] <= '9') {
			++i;
			++n;
		}
		return n == 14 && i < refLine.size() && refLine[i] == ';';
	};
	ctx.Check(ReadEtpReply(client.m_Control, reply, wstrErr)
		&& reply.m_nCode == 220
		&& reply.m_strLines.back().find("Everything") != std::string::npos,
			  "ETP greeting 220 Welcome to Everything");

	ctx.Check(client.Command("SYST", reply, wstrErr)
		&& reply.m_nCode == 530
		&& reply.m_strLines.back() == "530 Not logged on.",
			  "ETP SYST before login returns 530 Not logged on.");
	ctx.Check(client.Command("FEAT", reply, wstrErr) && reply.m_nCode == 530,
			  "ETP FEAT before login returns 530");

	ctx.Check(client.Command("NOOP", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 OK.",
			  "ETP NOOP before login 200 OK.");
	ctx.Check(client.Command("HELP", reply, wstrErr)
		&& reply.m_nCode == 500
		&& reply.m_strLines.back() == "500 Syntax error, command unrecognized.",
			  "ETP unknown command before login 500 (not 530)");

	ctx.Check(client.Command("USER admin", reply, wstrErr)
		&& reply.m_nCode == 331
		&& reply.m_strLines.back() == "331 Password required for admin",
			  "ETP USER 331 Password required for <user>");
	ctx.Check(client.Command("PASS wrong", reply, wstrErr)
		&& reply.m_nCode == 530
		&& reply.m_strLines.back() == "530 Login or password incorrect!",
			  "ETP wrong PASS 530 Login or password incorrect!");
	ctx.Check(client.Command("PASS secret", reply, wstrErr)
		&& reply.m_nCode == 230
		&& reply.m_strLines.back() == "230 Logged on.",
			  "ETP PASS 230 Logged on.");
	ctx.Check(client.Command("PASS secret", reply, wstrErr)
		&& reply.m_nCode == 503
		&& reply.m_strLines.back() == "503 Invalid sequence of commands.",
			  "ETP PASS after login 503 Invalid sequence");

	ctx.Check(client.Command("SYST", reply, wstrErr)
		&& reply.m_nCode == 215
		&& reply.m_strLines.back() == "215 UNIX emulated by Everything",
			  "ETP SYST 215 UNIX emulated by Everything");
	ctx.Check(client.Command("TYPE I", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 Type set to Image (I).",
			  "ETP TYPE I 200 Type set to Image (I).");
	ctx.Check(client.Command("TYPE A", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 Type set to ASCII (A).",
			  "ETP TYPE A 200 Type set to ASCII (A).");

	ctx.Check(client.Command("FEAT", reply, wstrErr)
		&& reply.m_nCode == 211
		&& reply.m_strLines.size() == 9
		&& reply.m_strLines[1] == " MDTM"
		&& reply.m_strLines[2] == " REST STREAM"
		&& reply.m_strLines[3] == " SIZE"
		&& reply.m_strLines[4] == " MLST type*;size*;modify*;"
		&& reply.m_strLines[5] == " MLSD"
		&& reply.m_strLines[6] == " UTF8"
		&& reply.m_strLines[7] == " EVERYTHING"
		&& reply.m_strLines[8] == "211 End",
			  "ETP FEAT block matches expected (MDTM/REST/SIZE/MLST/MLSD/UTF8/EVERYTHING)");
	ctx.Check(client.Command("OPTS UTF8 ON", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 UTF8 mode enabled.",
			  "ETP OPTS UTF8 ON 200 UTF8 mode enabled.");
	ctx.Check(client.Command("OPTS UTF8 OFF", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 UTF8 mode disabled.",
			  "ETP OPTS UTF8 OFF 200 UTF8 mode disabled.");
	ctx.Check(client.Command("NOOP", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back() == "200 OK.",
			  "ETP NOOP 200 OK.");
	ctx.Check(client.Command("PWD", reply, wstrErr)
		&& reply.m_nCode == 257
		&& reply.m_strLines.back() == "257 \"/\" is current directory.",
			  "ETP PWD root text");

	ctx.Check(client.Command("CWD /C:/Demo", reply, wstrErr)
		&& reply.m_nCode == 550
		&& reply.m_strLines.back() == "550 Directory not found.",
			  "ETP CWD non-existent folder 550 Directory not found.");
	ctx.Check(client.Command("CWD /C:/Demo/dir_00", reply, wstrErr)
		&& reply.m_nCode == 250
		&& reply.m_strLines.back() ==
					  "250 CWD successful. \"/C:/Demo/dir_00\" is current directory.",
			  "ETP CWD existing folder text");
	ctx.Check(client.Command("CDUP", reply, wstrErr)
		&& reply.m_nCode == 250
		&& reply.m_strLines.back() ==
					  "250 CDUP successful. \"/C:/Demo\" is current directory.",
			  "ETP CDUP text");

	ctx.Check(client.Command("CWD /", reply, wstrErr)
		&& reply.m_nCode == 250
		&& reply.m_strLines.back() == "250 CWD successful. \"/\" is current directory.",
			  "ETP CWD / resets to root");
	ctx.Check(client.Command("CWD ..", reply, wstrErr)
		&& reply.m_nCode == 250
		&& reply.m_strLines.back() == "250 CWD successful. \"/\" is current directory.",
			  "ETP CWD .. at root normalizes to root");

	ctx.Check(client.Command("CWD /C:/Demo/dir_00", reply, wstrErr) && reply.m_nCode == 250,
			  "ETP CWD dir_00 for relative test");
	ctx.Check(client.Command("CWD ../dir_01", reply, wstrErr)
		&& reply.m_nCode == 250
		&& reply.m_strLines.back() ==
					  "250 CWD successful. \"/C:/Demo/dir_01\" is current directory.",
			  "ETP CWD ../dir_01 relative normalization");
	ctx.Check(client.Command("CWD /", reply, wstrErr) && reply.m_nCode == 250,
			  "ETP CWD back to root");
	ctx.Check(client.Command("FOOBAR", reply, wstrErr)
		&& reply.m_nCode == 500
		&& reply.m_strLines.back() == "500 Syntax error, command unrecognized.",
			  "ETP unknown command text");

	ctx.Check(client.Command("SIZE /C:/Demo/dir_00/file_000.txt", reply, wstrErr)
		&& reply.m_nCode == 200
		&& reply.m_strLines.back().rfind("200 32768", 0) == 0,
			  "ETP SIZE 200 <size>");
	ctx.Check(client.Command("SIZE /C:/Demo/notexist.txt", reply, wstrErr)
		&& reply.m_nCode == 550
		&& reply.m_strLines.back() == "550 File not found.",
			  "ETP SIZE missing file 550 File not found.");
	ctx.Check(client.Command("MDTM /C:/Demo/notexist.txt", reply, wstrErr)
		&& reply.m_nCode == 550
		&& reply.m_strLines.back() == "550 File not found.",
			  "ETP MDTM missing file 550 File not found.");

	std::string strListing;
	ctx.Check(client.DataCommand("LIST /C:/Demo", strListing, wstrErr)
		&& strListing.find("dr--r--r-- 1 ftp ftp") != std::string::npos
		&& strListing.find("dir_00") != std::string::npos
		&& strListing.find("\r\n") != std::string::npos,
			  "ETP LIST line format");
	strListing.clear();
	ctx.Check(client.DataCommand("MLSD /C:/Demo", strListing, wstrErr)
		&& strListing.find("type=dir;") != std::string::npos
		&& strListing.find("dir_00") != std::string::npos,
			  "ETP MLSD type=dir");

	{
		std::string list_demo;
		const bool list_ok = client.DataCommand("LIST /C:/Demo/dir_00", list_demo, wstrErr);
		const std::string list_file_line =
			list_ok ? etp_find_line(list_demo, "file_000.txt") : std::string();

		std::string list_root;
		const bool list_root_ok = client.DataCommand("LIST /C:/Demo", list_root, wstrErr);
		const std::string list_dir_line =
			list_root_ok ? etp_find_line(list_root, "dir_00") : std::string();
		const char* kListPrefix = "-r--r--r-- 1 ftp ftp ";
		const std::string list_prefix(kListPrefix);
		bool list_size_ok = false;
		if (list_file_line.size() >= list_prefix.size() + 13
			&& list_file_line.rfind(kListPrefix, 0) == 0)
		{

			list_size_ok = list_file_line.compare(list_prefix.size(), 8, "        ") == 0
				&& list_file_line.compare(list_prefix.size() + 8, 5, "32768") == 0;
		}
		ctx.Check(list_ok && list_size_ok && list_dir_line.rfind("dr--r--r-- 1 ftp ftp ", 0) == 0,
				  "ETP LIST file line size width/format");
		std::string mlsd_demo;
		const bool mlsd_ok = client.DataCommand("MLSD /C:/Demo/dir_00", mlsd_demo, wstrErr);
		const std::string mlsd_file_line =
			mlsd_ok ? etp_find_line(mlsd_demo, "file_000.txt") : std::string();
		std::string mlsd_root;
		const bool mlsd_root_ok = client.DataCommand("MLSD /C:/Demo", mlsd_root, wstrErr);
		const std::string mlsd_dir_line =
			mlsd_root_ok ? etp_find_line(mlsd_root, "dir_00") : std::string();
		ctx.Check(mlsd_ok
			&& mlsd_file_line.rfind("type=file;", 0) == 0
			&& mlsd_file_line.find(";size=32768; ") != std::string::npos
			&& mlsd_file_line.size() >= 12
			&& mlsd_file_line.compare(mlsd_file_line.size() - 12, 12, "file_000.txt") == 0
			&& mlsd_dir_line.rfind("type=dir;", 0) == 0
			&& (mlsd_file_line.find("modify=") == std::string::npos
			|| etp_modify_digits(mlsd_file_line))
			&& (mlsd_dir_line.find("modify=") == std::string::npos
			|| etp_modify_digits(mlsd_dir_line)),
				  "ETP MLSD line byte shape (type/modify/size/name)");
	}

	{
		client.Command("MLST /C:/Demo/dir_00", reply, wstrErr);
		const std::string prefix = " type=dir;modify=";
		const std::string suffix = "; /C:/Demo/dir_00";
		const std::string plain = " type=dir; /C:/Demo/dir_00";
		const bool bLineOk =
			reply.m_nCode >= 250
			&& reply.m_strLines.size() == 3
			&& reply.m_strLines[0] == "250-Listing /C:/Demo/dir_00"
			&& (reply.m_strLines[1] == plain
			|| (reply.m_strLines[1].size() > prefix.size() + suffix.size()
			&& reply.m_strLines[1].compare(0, prefix.size(), prefix) == 0
			&& reply.m_strLines[1].compare(reply.m_strLines[1].size() - suffix.size(), suffix.size(),
										  suffix) == 0))
			&& reply.m_strLines[2] == "250 End.";
		ctx.Check(bLineOk, "ETP MLST 3-line listing (type/modify/path)");
	}

	{
		client.Command("MLST /C:/Demo/dir_00/file_000.txt", reply, wstrErr);
		const std::string tail = "; /C:/Demo/dir_00/file_000.txt";
		ctx.Check(reply.m_nCode >= 250
			&& reply.m_strLines.size() == 3
			&& reply.m_strLines[0] == "250-Listing /C:/Demo/dir_00/file_000.txt"
			&& reply.m_strLines[1].rfind(" type=file;", 0) == 0
			&& reply.m_strLines[1].find("size=32768;") != std::string::npos
			&& reply.m_strLines[1].size() >= tail.size()
			&& reply.m_strLines[1].compare(reply.m_strLines[1].size() - tail.size(),
												  tail.size(), tail) == 0
			&& reply.m_strLines[2] == "250 End.",
				  "ETP MLST file line shape (type/size/path)");
	}

	const std::string virtual_path = ToVirtualPath(refTempFile);
	std::string strPayload;
	ctx.Check(client.DataCommand("RETR " + virtual_path, strPayload, wstrErr)
		&& strPayload == refTempContent,
			  "ETP RETR returns file bytes");
	{
		EtpReply rest_reply;
		ctx.Check(client.Command("REST 10", rest_reply, wstrErr)
			&& rest_reply.m_nCode == 350
			&& rest_reply.m_strLines.back() == "350 Restarting at 10.",
				  "ETP REST 350 Restarting at <offset>.");
	}
	strPayload.clear();
	ctx.Check(client.DataCommand("RETR " + virtual_path, strPayload, wstrErr)
		&& strPayload == refTempContent,
			  "ETP RETR ignores REST offset like the sample (whole file sent)");
	ctx.Check(client.Command("RETR /C:/Demo/notexist.txt", reply, wstrErr)
		&& reply.m_nCode == 550
		&& reply.m_strLines.back() == "550 File not found.",
			  "ETP RETR missing file 550 File not found.");
	ctx.Check(client.Command("QUIT", reply, wstrErr)
		&& reply.m_nCode == 221
		&& reply.m_strLines.back() == "221 Goodbye.",
			  "ETP QUIT 221 Goodbye.");
	client.m_Control.close();
	return true;
}

}

void SetSelfTestSink(std::function<void(const wstring&)> sink)
{
	g_SelfTestSink = std::move(sink);
}

int SelfTest()
{
	std::printf("=== ev::net::SelfTest ===\n");
	TestContext ctx;

	search::FileIndex index;
	search::BuildDemoIndex(index);
	std::string strTempContent = "Everything net selftest payload\n";
	wstring wstrTempFile;
	ctx.Check(WriteTempFile(wstrTempFile, strTempContent), "create temporary RETR file");
	if (!wstrTempFile.empty()) {
		search::FileEntry entry;
		const size_t slash = wstrTempFile.find_last_of(L'\\');
		entry.path = slash == wstring::npos ? L"" : wstrTempFile.substr(0, slash);
		entry.name = slash == wstring::npos ? wstrTempFile : wstrTempFile.substr(slash + 1);
		entry.size = strTempContent.size();

		FILETIME now_ft{};
		::GetSystemTimeAsFileTime(&now_ft);
		ULARGE_INTEGER now_u{};
		now_u.LowPart = now_ft.dwLowDateTime;
		now_u.HighPart = now_ft.dwHighDateTime;
		entry.date_modified =
			static_cast<int64_t>((now_u.QuadPart / 10000ull - 11644473600000ull) / 1000ull);
		entry.date_created = entry.date_modified;
		entry.date_accessed = entry.date_modified;
		entry.attributes = FILE_ATTRIBUTE_ARCHIVE;
		index.Add(entry);
		index.Finalize();
	}
	IndexQueryService service(index);
	ctx.Check(index.size() == 101, "index has 100 demo entries + temp file");

	HttpConfig http_config;
	http_config.port = 0;
	http_config.bind_address = L"127.0.0.1";
	http_config.username = L"admin";
	http_config.password = L"secret";
	HttpServer http(http_config, service);
	wstring wstrError;
	const bool http_started = http.Start(&wstrError);
	ctx.Check(http_started, "HTTP server started");
	if (http_started) {
		std::printf("      HTTP listening on %s:%u\n", WideToUtf8(http_config.bind_address).c_str(),
					http.GetPort());
		TestHttpApi(ctx, http, L"admin", L"secret");
		TestCurl(ctx, http);
	} else {
		std::printf("      HTTP start error: %s\n", WideToUtf8(wstrError).c_str());
	}

	TestPortFallback(ctx, service);

	{
		HttpConfig pagination_config = http_config;
		pagination_config.port = 0;
		pagination_config.items_per_page = 5;
		HttpServer pagination(pagination_config, service);
		wstring wstrPaginationError;
		if (pagination.Start(&wstrPaginationError)) {
			const std::string auth = AuthHeader(L"admin", L"secret");
			wstring wstrPaginationReqError;
			RawHttp page_response;
			ctx.Check(HttpRequest(pagination.GetPort(), "GET", "/?search=ext:txt", auth, page_response,
								  wstrPaginationReqError)
				&& page_response.m_nStatus == 200
				&& page_response.m_strBody.find("1 to 5 of 12 results") !=
							  std::string::npos
				&& page_response.m_strBody.find("href=\"/?search=ext:txt&amp;offset=5\"") !=
							  std::string::npos
				&& page_response.m_strBody.find("href=\"/?search=ext:txt&amp;count=5\"") ==
							  std::string::npos,
					  "HTTP pagination omits count when equals configured default (5)");
			page_response = RawHttp();
			ctx.Check(HttpRequest(pagination.GetPort(), "GET", "/?search=ext:txt&count=7", auth,
								  page_response, wstrPaginationReqError)
				&& page_response.m_nStatus == 200
				&& page_response.m_strBody.find(
							  "href=\"/?search=ext:txt&amp;offset=7&amp;count=7\"") !=
							  std::string::npos,
					  "HTTP pagination includes count when differs from configured default");
			pagination.Stop();
		} else {
			ctx.Check(false, "HTTP pagination server started (items_per_page=5)");
		}
	}
	if (http_started) {
		http.Stop();
		ctx.Check(!http.IsRunning(), "HTTP server stopped and threads joined");
	}

	EtpConfig etp_config;
	etp_config.port = 0;
	etp_config.bind_address = L"127.0.0.1";
	etp_config.username = L"admin";
	etp_config.password = L"secret";
	EtpServer etp(etp_config, service);
	wstrError.clear();
	const bool etp_started = etp.Start(&wstrError);
	ctx.Check(etp_started, "ETP server started");
	if (etp_started) {
		std::printf("      ETP listening on %s:%u\n", WideToUtf8(etp_config.bind_address).c_str(),
					etp.GetPort());
		TestEtpApi(ctx, etp, wstrTempFile, strTempContent);
		etp.Stop();
		ctx.Check(!etp.IsRunning(), "ETP server stopped and threads joined");
	} else {
		std::printf("      ETP start error: %s\n", WideToUtf8(wstrError).c_str());
	}

	if (!wstrTempFile.empty()) {
		::DeleteFileW(wstrTempFile.c_str());
	}
	std::printf("\n=== ev::net::SelfTest: %d passed, %d failed ===\n", ctx.m_nPassed,
				ctx.m_nFailed);
	return ctx.m_nFailed;
}

}
