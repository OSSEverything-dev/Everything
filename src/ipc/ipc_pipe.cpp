#include "ev/ipc.h"

#include "ev/util.h"

#include <sddl.h>

#include <cstring>
#include <new>

namespace ev::ipc {

namespace {

	constexpr DWORD kPipeMagic = 0x45564950;
	constexpr DWORD kPipeVersion = 1;
	constexpr DWORD kMaxFrameBytes = 64u * 1024u * 1024u;

	enum class PipeMessage : DWORD {
		kQuery = 1,
		kQueryResult = 2,
		kCommand = 3,
		kPing = 4,
		kError = 5,
		kBye = 6,
	};

	struct PipeFrameHeader {
		DWORD dwMagic;
		DWORD dwVersion;
		DWORD dwType;
		DWORD dwPayloadSize;
	};

	struct PipeServerOptions {
		wstring pipe_name;
		DWORD dwMaxInstances = 8;
		DWORD dwBufferSize = 64 * 1024;
		bool single_client_per_thread = true;
		wstring security_descriptor;
	};

	class PipeServer {
		public:
		PipeServer();
		~PipeServer();
		PipeServer(const PipeServer&) = delete;
		PipeServer& operator=(const PipeServer&) = delete;
		bool Start(const PipeServerOptions& options, IQueryHandler* handler);
		void Stop();
		bool Running() const;

		private:
		struct Impl;
		Impl* m_pImpl;
	};

	class PipeClient {
		public:
		PipeClient();
		~PipeClient();
		PipeClient(const PipeClient&) = delete;
		PipeClient& operator=(const PipeClient&) = delete;
		bool Connect(wstring_view pipe_name, DWORD dwTimeoutMs = 2000);
		void Disconnect();
		wstring LastError() const;
		bool SendQuery(const Query& query, ResultList* out, DWORD dwTimeoutMs = 5000);
		bool SendCommand(wstring_view command, wstring* reply, DWORD dwTimeoutMs = 5000);
		bool Ping(DWORD dwTimeoutMs = 1000);

		private:
		struct Impl;
		Impl* m_pImpl;
	};

}

namespace {

	bool ReadExact(HANDLE pipe, void* buffer, DWORD dwBytes)
	{
		uint8_t* p = static_cast<uint8_t*>(buffer);
		DWORD dwDone = 0;
		while (dwDone < dwBytes) {
			DWORD dwRead = 0;
			if (!::ReadFile(pipe, p + dwDone, dwBytes - dwDone, &dwRead, nullptr)) {
				if (::GetLastError() == ERROR_MORE_DATA && dwRead > 0) {
					dwDone += dwRead;
					continue;
				}
				return false;
			}
			if (dwRead == 0) {
				return false;
			}
			dwDone += dwRead;
		}
		return true;
	}

	bool WriteFrame(HANDLE pipe, PipeMessage type, const void* payload, DWORD dwSize)
	{
		if (dwSize > kMaxFrameBytes) {
			return false;
		}
		PipeFrameHeader header{};
		header.dwMagic = kPipeMagic;
		header.dwVersion = kPipeVersion;
		header.dwType = static_cast<DWORD>(type);
		header.dwPayloadSize = dwSize;
		const char* we_p = reinterpret_cast<const char*>(&header);
		DWORD dwWeRem = sizeof(header);
		bool bWeOk = true;
		while (dwWeRem > 0) {
			DWORD dwWeWritten = 0;
			if (!::WriteFile(pipe, we_p, dwWeRem, &dwWeWritten, nullptr) || dwWeWritten == 0) {
				bWeOk = false;
				break;
			}
			we_p += dwWeWritten;
			dwWeRem -= dwWeWritten;
		}
		if (!bWeOk) {
			return false;
		}

		if (dwSize && payload) {
			const char* we_p = reinterpret_cast<const char*>(payload);
			DWORD dwWeRem = dwSize;
			bool bWeOk = true;
			while (dwWeRem > 0) {
				DWORD dwWeWritten = 0;
				if (!::WriteFile(pipe, we_p, dwWeRem, &dwWeWritten, nullptr) || dwWeWritten == 0) {
					bWeOk = false;
					break;
				}
				we_p += dwWeWritten;
				dwWeRem -= dwWeWritten;
			}
			if (!bWeOk) {
				return false;
			}
			return true;
		}
		return true;
	}

}

wstring BuildPipeName(wstring_view wstrInstanceName, bool bService)
{

	const wstring custom = CustomPipeName();
	if (!custom.empty()) {
		return custom;
	}
	wstring name;
	if (bService) {
		name = L"\\\\.\\PIPE\\Everything Service";
	} else {
		name = kIpcPipeName;
	}
	if (!wstrInstanceName.empty()) {
		name += L" (";
		name.append(wstrInstanceName);
		name += L")";
	}
	return name;
}

struct PipeServer::Impl {

	struct Connection {
		Impl* self;
		HANDLE pipe;
	};

	PipeServerOptions m_Options;
	IQueryHandler* m_pHandler = nullptr;
	HANDLE m_hPipe = INVALID_HANDLE_VALUE;
	HANDLE m_hAcceptThread = nullptr;
	mutable ev::core::CriticalSection m_Lock;
	bool m_bRunning = false;
	uint64_t m_ullServed = 0;

	static DWORD WINAPI AcceptProc(LPVOID param);
	static DWORD WINAPI ConnectionProc(LPVOID param);
	void AcceptLoop();
	void ServeConnection(HANDLE connection);
	HANDLE CreateInstance();
};

HANDLE PipeServer::Impl::CreateInstance()
{
	if (m_Options.pipe_name.empty()) {
		return INVALID_HANDLE_VALUE;
	}

	SECURITY_ATTRIBUTES sa{};
	SECURITY_ATTRIBUTES* sa_ptr = nullptr;
	PSECURITY_DESCRIPTOR sd = nullptr;
	if (!m_Options.security_descriptor.empty()) {
		if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
				m_Options.security_descriptor.c_str(), SDDL_REVISION_1, &sd, nullptr))
		{
			sa.nLength = sizeof(sa);
			sa.lpSecurityDescriptor = sd;
			sa.bInheritHandle = FALSE;
			sa_ptr = &sa;
		} else {
			EV_LOG_WARN(L"convert security descriptor FAIL %u", ::GetLastError());
		}
	}
	HANDLE pipe = ::CreateNamedPipeW(m_Options.pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
									 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
										 PIPE_REJECT_REMOTE_CLIENTS,
									 m_Options.dwMaxInstances ? m_Options.dwMaxInstances : 8,
									 m_Options.dwBufferSize, m_Options.dwBufferSize, 0, sa_ptr);
	if (sd) {
		::LocalFree(sd);
	}
	return pipe;
}

DWORD WINAPI PipeServer::Impl::AcceptProc(LPVOID lpParam)
{
	static_cast<Impl*>(lpParam)->AcceptLoop();
	return 0;
}

void PipeServer::Impl::AcceptLoop()
{
	for (;;) {
		{
			ev::core::CriticalSection::Guard g(m_Lock);
			if (!m_bRunning) {
				break;
			}
		}
		HANDLE hConnection = INVALID_HANDLE_VALUE;
		{
			ev::core::CriticalSection::Guard g(m_Lock);
			hConnection = m_hPipe;
			m_hPipe = INVALID_HANDLE_VALUE;
		}
		if (hConnection == INVALID_HANDLE_VALUE) {
			break;
		}

		const BOOL connected = ::ConnectNamedPipe(hConnection, nullptr);
		const DWORD dwErr = connected ? ERROR_SUCCESS : ::GetLastError();
		if (!connected && dwErr != ERROR_PIPE_CONNECTED) {
			EV_LOG_WARN(L"connect named pipe failed %u", dwErr);
			::CloseHandle(hConnection);

			ev::core::CriticalSection::Guard g(m_Lock);
			if (!m_bRunning) {
				break;
			}
			m_hPipe = CreateInstance();
			if (m_hPipe == INVALID_HANDLE_VALUE) {
				break;
			}
			continue;
		}

		{
			ev::core::CriticalSection::Guard g(m_Lock);
			++m_ullServed;
			if (!m_bRunning) {
				::DisconnectNamedPipe(hConnection);
				::CloseHandle(hConnection);
				break;
			}

			m_hPipe = CreateInstance();
		}

		Connection* ctx = new (std::nothrow) Connection{this, hConnection};
		HANDLE hThread =
			ctx ? ::CreateThread(nullptr, 0, &Impl::ConnectionProc, ctx, 0, nullptr) : nullptr;
		if (hThread) {
			::CloseHandle(hThread);
		} else {
			delete ctx;
			::DisconnectNamedPipe(hConnection);
			::CloseHandle(hConnection);
		}
		if (m_hPipe == INVALID_HANDLE_VALUE) {
			break;
		}
	}
}

DWORD WINAPI PipeServer::Impl::ConnectionProc(LPVOID lpParam)
{
	Connection* ctx = static_cast<Connection*>(lpParam);
	if (!ctx) {
		return 0;
	}
	Impl* self = ctx->self;
	HANDLE hConnection = ctx->pipe;
	delete ctx;
	self->ServeConnection(hConnection);
	return 0;
}

void PipeServer::Impl::ServeConnection(HANDLE hConnection)
{
	for (;;) {
		PipeFrameHeader header{};

		if (!(ReadExact(hConnection, &header, sizeof(header))
			&& header.dwMagic == kPipeMagic
			&& header.dwVersion == kPipeVersion
			&& header.dwPayloadSize <= kMaxFrameBytes))
		{
			break;
		}

		vector<uint8_t> payload(header.dwPayloadSize);
		if (header.dwPayloadSize && !ReadExact(hConnection, payload.data(), header.dwPayloadSize)) {
			break;
		}

		{
			ev::core::CriticalSection::Guard g(m_Lock);
			if (!m_bRunning) {
				break;
			}
		}

		switch (static_cast<PipeMessage>(header.dwType)) {
		case PipeMessage::kQuery: {
			Query query;
			if (!DecodeQuery(payload.data(), header.dwPayloadSize, kCopyDataQueryW, &query)) {
				WriteFrame(hConnection, PipeMessage::kError, "bad query", 9);
				break;
			}
			ResultList list;
			bool bOk = false;
			if (m_pHandler) {
				bOk = m_pHandler->OnQuery(query, &list);
			}
			if (!bOk) {
				WriteFrame(hConnection, PipeMessage::kError, "query failed", 12);
				break;
			}
			vector<uint8_t> reply;
			if (!EncodeListW(list,
							 query.dwRequestFlags ? query.dwRequestFlags
												 : (kRequestFileName | kRequestPath),
							 &reply, query.use_query2, query.wide))
			{
				WriteFrame(hConnection, PipeMessage::kError, "encode failed", 13);
				break;
			}
			WriteFrame(hConnection, PipeMessage::kQueryResult, reply.data(),
					   static_cast<DWORD>(reply.size()));
			break;
		}
		case PipeMessage::kCommand: {

			wstring wstrCommand;
			if (!payload.empty()) {
				wstrCommand = Utf8ToWide(
					string_view(reinterpret_cast<const char*>(payload.data()), payload.size()));
			}
			const bool bOk = m_pHandler ? m_pHandler->OnCommand(wstrCommand) : false;
			if (bOk) {
				WriteFrame(hConnection, PipeMessage::kQueryResult, payload.data(),
						   static_cast<DWORD>(payload.size()));
			} else {
				static const char kFail[] = "command failed";
				WriteFrame(hConnection, PipeMessage::kError, kFail, sizeof(kFail) - 1);
			}
			break;
		}
		case PipeMessage::kPing:
			WriteFrame(hConnection, PipeMessage::kPing, nullptr, 0);
			break;
		case PipeMessage::kBye:
			::DisconnectNamedPipe(hConnection);
			::CloseHandle(hConnection);
			return;
		default:
			WriteFrame(hConnection, PipeMessage::kError, "unknown message", 15);
			break;
		}
	}
	::DisconnectNamedPipe(hConnection);
	::CloseHandle(hConnection);
}

PipeServer::PipeServer() : m_pImpl(new Impl()) {}

PipeServer::~PipeServer()
{
	Stop();
	delete m_pImpl;
}

bool PipeServer::Start(const PipeServerOptions& options, IQueryHandler* handler)
{
	if (!handler || options.pipe_name.empty()) {
		return false;
	}
	ev::core::CriticalSection::Guard g(m_pImpl->m_Lock);
	if (m_pImpl->m_bRunning) {
		return true;
	}
	m_pImpl->m_Options = options;
	m_pImpl->m_pHandler = handler;
	m_pImpl->m_hPipe = m_pImpl->CreateInstance();
	if (m_pImpl->m_hPipe == INVALID_HANDLE_VALUE) {

		EV_LOG_ERROR(L"failed to createnamedpipe %u (%s)", ::GetLastError(),
					 options.pipe_name.c_str());
		return false;
	}
	m_pImpl->m_bRunning = true;
	m_pImpl->m_hAcceptThread = ::CreateThread(nullptr, 0, &Impl::AcceptProc, m_pImpl, 0, nullptr);
	if (!m_pImpl->m_hAcceptThread) {
		m_pImpl->m_bRunning = false;
		::CloseHandle(m_pImpl->m_hPipe);
		m_pImpl->m_hPipe = INVALID_HANDLE_VALUE;
		return false;
	}
	return true;
}

void PipeServer::Stop()
{
	HANDLE hThread = nullptr;
	{
		ev::core::CriticalSection::Guard g(m_pImpl->m_Lock);
		if (!m_pImpl->m_bRunning && m_pImpl->m_hPipe == INVALID_HANDLE_VALUE) {
			return;
		}
		m_pImpl->m_bRunning = false;
		hThread = m_pImpl->m_hAcceptThread;
		m_pImpl->m_hAcceptThread = nullptr;
		if (m_pImpl->m_hPipe != INVALID_HANDLE_VALUE) {

			if (!m_pImpl->m_Options.pipe_name.empty()) {
				HANDLE hUnblock = ::CreateFileW(m_pImpl->m_Options.pipe_name.c_str(),
												GENERIC_READ | GENERIC_WRITE, 0, nullptr,
												OPEN_EXISTING, 0, nullptr);
				if (hUnblock != INVALID_HANDLE_VALUE) {
					::CloseHandle(hUnblock);
				}
			}
			::CloseHandle(m_pImpl->m_hPipe);
			m_pImpl->m_hPipe = INVALID_HANDLE_VALUE;
		}
	}
	if (hThread) {
		::WaitForSingleObject(hThread, 50);
		::CloseHandle(hThread);
	}
}

struct PipeClient::Impl {
	HANDLE m_hPipe = INVALID_HANDLE_VALUE;
	wstring m_wstrName;
	wstring m_wstrLastError;
};

PipeClient::PipeClient() : m_pImpl(new Impl()) {}

PipeClient::~PipeClient()
{
	Disconnect();
	delete m_pImpl;
}

bool PipeClient::Connect(wstring_view wstrPipeName, DWORD dwTimeoutMs)
{
	Disconnect();
	if (wstrPipeName.empty()) {
		m_pImpl->m_wstrLastError = L"empty pipe name";
		return false;
	}
	m_pImpl->m_wstrName.assign(wstrPipeName);
	const DWORD dwDeadline = ::GetTickCount() + dwTimeoutMs;
	for (;;) {
		HANDLE h = ::CreateFileW(m_pImpl->m_wstrName.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
								 nullptr, OPEN_EXISTING, 0, nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			m_pImpl->m_hPipe = h;
			return true;
		}
		const DWORD dwLastError = ::GetLastError();
		if (dwLastError != ERROR_PIPE_BUSY) {

			LPWSTR pErrBuf = nullptr;
			wstring wstrErrText;
			const DWORD dwErr =
				::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
									 FORMAT_MESSAGE_IGNORE_INSERTS,
								 nullptr, dwLastError, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
								 reinterpret_cast<LPWSTR>(&pErrBuf), 0, nullptr);
			if (dwErr && pErrBuf) {
				wstrErrText.assign(pErrBuf, dwErr);
				while (!wstrErrText.empty()
					&& (wstrErrText.back() == L'\r'
					|| wstrErrText.back() == L'\n'
					|| wstrErrText.back() == L' '))
				{
					wstrErrText.pop_back();
				}
			}
			if (pErrBuf) {
				::LocalFree(pErrBuf);
			}
			if (wstrErrText.empty()) {
				wstrErrText = ev::core::Format(L"error %llu", static_cast<unsigned long long>(dwLastError));
			}
			m_pImpl->m_wstrLastError =
				ev::core::Format(L"Open pipe failed %u: %s", dwLastError, wstrErrText.c_str());
			return false;
		}
		DWORD dwWait = 50;
		if (dwTimeoutMs != INFINITE) {
			const DWORD dwNow = ::GetTickCount();
			if (dwNow >= dwDeadline) {
				m_pImpl->m_wstrLastError = L"Open pipe timed out";
				return false;
			}
			dwWait = std::min<DWORD>(dwWait, dwDeadline - dwNow);
		}
		::WaitNamedPipeW(m_pImpl->m_wstrName.c_str(), dwWait);
	}
}

void PipeClient::Disconnect()
{
	if (m_pImpl->m_hPipe != INVALID_HANDLE_VALUE) {
		WriteFrame(m_pImpl->m_hPipe, PipeMessage::kBye, nullptr, 0);
		::CloseHandle(m_pImpl->m_hPipe);
		m_pImpl->m_hPipe = INVALID_HANDLE_VALUE;
	}
}

wstring PipeClient::LastError() const
{
	return m_pImpl->m_wstrLastError;
}

bool PipeClient::SendQuery(const Query& query, ResultList* out, DWORD dwTimeoutMs)
{
	(void)dwTimeoutMs;
	if (!(m_pImpl->m_hPipe != INVALID_HANDLE_VALUE) || !out) {
		return false;
	}
	vector<uint8_t> payload;
	if (!EncodeQueryW(query, &payload)) {
		return false;
	}
	if (!WriteFrame(m_pImpl->m_hPipe, PipeMessage::kQuery, payload.data(),
					static_cast<DWORD>(payload.size())))
	{
		return false;
	}

	PipeFrameHeader header{};

	if (!(ReadExact(m_pImpl->m_hPipe, &header, sizeof(header))
		&& header.dwMagic == kPipeMagic
		&& header.dwVersion == kPipeVersion
		&& header.dwPayloadSize <= kMaxFrameBytes))
	{
		return false;
	}

	vector<uint8_t> reply(header.dwPayloadSize);
	if (header.dwPayloadSize && !ReadExact(m_pImpl->m_hPipe, reply.data(), header.dwPayloadSize)) {
		return false;
	}
	if (static_cast<PipeMessage>(header.dwType) != PipeMessage::kQueryResult) {
		m_pImpl->m_wstrLastError =
			Utf8ToWide(string_view(reinterpret_cast<const char*>(reply.data()), reply.size()));
		return false;
	}
	return DecodeListW(reply.data(), header.dwPayloadSize, out, query.use_query2, query.wide,
					   query.dwRequestFlags);
}

bool PipeClient::SendCommand(wstring_view wstrCommand, wstring* pReply, DWORD dwTimeoutMs)
{
	(void)dwTimeoutMs;
	if (!(m_pImpl->m_hPipe != INVALID_HANDLE_VALUE)) {
		return false;
	}
	const string utf8 = WideToUtf8(wstrCommand);
	if (!WriteFrame(m_pImpl->m_hPipe, PipeMessage::kCommand, utf8.data(),
					static_cast<DWORD>(utf8.size())))
	{
		return false;
	}
	PipeFrameHeader header{};

	if (!(ReadExact(m_pImpl->m_hPipe, &header, sizeof(header))
		&& header.dwMagic == kPipeMagic
		&& header.dwVersion == kPipeVersion
		&& header.dwPayloadSize <= kMaxFrameBytes))
	{
		return false;
	}
	vector<uint8_t> payload(header.dwPayloadSize);
	if (header.dwPayloadSize && !ReadExact(m_pImpl->m_hPipe, payload.data(), header.dwPayloadSize)) {
		return false;
	}
	if (pReply) {
		*pReply =
			Utf8ToWide(string_view(reinterpret_cast<const char*>(payload.data()), payload.size()));
	}
	return static_cast<PipeMessage>(header.dwType) == PipeMessage::kQueryResult;
}

bool PipeClient::Ping(DWORD dwTimeoutMs)
{
	(void)dwTimeoutMs;
	if (!(m_pImpl->m_hPipe != INVALID_HANDLE_VALUE)) {
		return false;
	}
	if (!WriteFrame(m_pImpl->m_hPipe, PipeMessage::kPing, nullptr, 0)) {
		return false;
	}
	PipeFrameHeader header{};

	if (!(ReadExact(m_pImpl->m_hPipe, &header, sizeof(header))
		&& header.dwMagic == kPipeMagic
		&& header.dwVersion == kPipeVersion
		&& header.dwPayloadSize <= kMaxFrameBytes))
	{
		return false;
	}
	return static_cast<PipeMessage>(header.dwType) == PipeMessage::kPing && header.dwPayloadSize == 0;
}

namespace {

class EchoHandler : public IQueryHandler {

	public:
	bool OnQuery(const Query& query, ResultList* out) override
	{
		if (!out) {
			return false;
		}
		out->dwTotalItems = 2;
		out->dwTotalFolders = 1;
		ResultItem a;
		a.filename = L"alpha.txt";
		a.path = L"C:\\ipc_test";
		a.dwFlags = 0;
		ResultItem b;
		b.filename = L"beta";
		b.path = L"C:\\ipc_test";
		b.dwFlags = kItemFlagFolder;
		out->items.push_back(a);
		out->items.push_back(b);
		m_wstrLastSearch = query.search;
		++m_nCalls;
		return true;
	}

	bool OnCommand(wstring_view command) override { return command == L"ping"; }

	wstring m_wstrLastSearch;
	int m_nCalls = 0;
};

}

int SelfTestPipe()
{
	EchoHandler handler;
	PipeServerOptions options;

	options.pipe_name = ev::core::Format(L"\\\\.\\pipe\\ev_selftest_%u", ::GetCurrentProcessId());
	options.dwMaxInstances = 4;

	PipeServer server;
	if (!server.Start(options, &handler)) {
		return 1;
	}

	PipeClient client;
	if (!client.Connect(options.pipe_name, 3000)) {
		EV_LOG_ERROR(L"selftest: connect failed: %s", client.LastError().c_str());
		server.Stop();
		return 2;
	}

	if (!client.Ping(2000)) {
		server.Stop();
		return 3;
	}

	Query query;
	query.search = L"selftest";
	query.dwRequestFlags = kRequestFileName | kRequestPath;
	ResultList list;
	if (!client.SendQuery(query, &list)) {
		server.Stop();
		return 4;
	}
	if (list.items.size() != 2
		|| list.items[0].filename != L"alpha.txt"
		|| (list.items[1].dwFlags & kItemFlagFolder) == 0)
	{
		server.Stop();
		return 5;
	}
	if (handler.m_wstrLastSearch != L"selftest") {
		server.Stop();
		return 6;
	}

	wstring wstrReply;
	if (!client.SendCommand(L"ping", &wstrReply)) {
		server.Stop();
		return 7;
	}

	client.Disconnect();
	server.Stop();
	return 0;
}

}
