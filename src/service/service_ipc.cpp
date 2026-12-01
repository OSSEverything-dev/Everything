#include "ev/service.h"

#include "ev/util.h"

#include <sddl.h>
#include <winioctl.h>

#include <atomic>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace ev::service {
namespace {

bool MakeSecurityAttributes(const std::wstring& refCustomSddl, SECURITY_ATTRIBUTES* sa,
							PSECURITY_DESCRIPTOR* sd)
{
	if (!sa || !sd) {
		return false;
	}
	*sd = nullptr;

	{
		const std::wstring sddl =
			refCustomSddl.empty() ? std::wstring(L"D:(A;OICI;GRGW;;;AU)") : refCustomSddl;
		EV_LOG_DEBUG(L"convert security descriptor %s", sddl.c_str());
		PSECURITY_DESCRIPTOR conv_sd = nullptr;
		if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
																   &conv_sd, nullptr))
		{
			EV_LOG_DEBUG(L"convert security descriptor OK");
			*sd = conv_sd;
		} else {
			EV_LOG_WARN(L"convert security descriptor FAIL %u", ::GetLastError());
		}
	}
	if (*sd) {
		sa->nLength = sizeof(*sa);
		sa->lpSecurityDescriptor = *sd;
		sa->bInheritHandle = FALSE;
		return true;
	}

	bool bIsWin7Plus = true;
	{
		OSVERSIONINFOEXW vi{};
		vi.dwOSVersionInfoSize = sizeof(vi);
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
		if (::GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&vi))) {
			bIsWin7Plus =
				vi.dwMajorVersion > 6 || (vi.dwMajorVersion == 6 && vi.dwMinorVersion >= 1);
		}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
	}
	if (refCustomSddl.empty() && !bIsWin7Plus) {

		PSECURITY_DESCRIPTOR nul_sd = ::LocalAlloc(LPTR, SECURITY_DESCRIPTOR_MIN_LENGTH);
		bool bNulOk = false;
		if (nul_sd
			&& ::InitializeSecurityDescriptor(nul_sd, SECURITY_DESCRIPTOR_REVISION)
			&& ::SetSecurityDescriptorDacl(nul_sd, TRUE, nullptr, FALSE))
		{
			*sd = nul_sd;
			bNulOk = true;
		} else if (nul_sd) {
			::LocalFree(nul_sd);
		}
		if (bNulOk) {
			sa->nLength = sizeof(*sa);
			sa->lpSecurityDescriptor = *sd;
			sa->bInheritHandle = FALSE;
			return true;
		}
	}
	return false;
}

}

const unsigned char kMonitorCommandSlotTable[0x53] = {
	0,	1,	2,	3,	35, 35, 35, 35, 35, 35, 35, 35, 35, 35, 35, 35, 4,	5,	6,	7,	8,
	9,	10, 35, 35, 35, 35, 35, 35, 35, 35, 35, 11, 12, 13, 14, 15, 16, 17, 35, 35, 35,
	35, 35, 35, 35, 35, 35, 18, 19, 20, 21, 22, 23, 24, 35, 35, 35, 35, 35, 35, 35, 35,
	35, 25, 26, 27, 28, 29, 30, 31, 35, 35, 35, 35, 35, 35, 35, 35, 35, 32, 33, 34};

std::vector<unsigned char> EncodeMonitorFrame(DWORD dwHeader, const void* data, size_t size)
{
	const DWORD dwTotal = static_cast<DWORD>(size) + kMonitorFrameHeaderBytes;
	std::vector<unsigned char> frame(dwTotal);
	frame[0] = static_cast<unsigned char>(dwTotal & 0xFF);
	frame[1] = static_cast<unsigned char>((dwTotal >> 8) & 0xFF);
	frame[2] = static_cast<unsigned char>((dwTotal >> 16) & 0xFF);
	frame[3] = static_cast<unsigned char>((dwTotal >> 24) & 0xFF);
	frame[4] = static_cast<unsigned char>(dwHeader & 0xFF);
	frame[5] = static_cast<unsigned char>((dwHeader >> 8) & 0xFF);
	frame[6] = static_cast<unsigned char>((dwHeader >> 16) & 0xFF);
	frame[7] = static_cast<unsigned char>((dwHeader >> 24) & 0xFF);
	if (size != 0) {
		std::memcpy(frame.data() + kMonitorFrameHeaderBytes, data, size);
	}
	return frame;
}

namespace {

bool ReadExactBytes(HANDLE pipe, void* buffer, DWORD dwSize)
{
	auto* p = static_cast<unsigned char*>(buffer);
	DWORD dwOffset = 0;
	while (dwOffset < dwSize) {
		OVERLAPPED ov{};
		ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!ov.hEvent) {
			return false;
		}
		DWORD dwRead = 0;
		BOOL bOk = ::ReadFile(pipe, p + dwOffset, dwSize - dwOffset, &dwRead, &ov);
		if (!bOk) {
			const DWORD dwErr = ::GetLastError();
			if (dwErr == ERROR_IO_PENDING) {
				bOk = ::GetOverlappedResult(pipe, &ov, &dwRead, TRUE);
			} else {
				bOk = FALSE;
			}
		}
		::CloseHandle(ov.hEvent);
		if (!bOk || dwRead == 0) {
			return false;
		}
		dwOffset += dwRead;
	}
	return true;
}

bool WriteAllBytes(HANDLE pipe, const void* data, size_t size)
{
	const auto* p = static_cast<const unsigned char*>(data);
	size_t offset = 0;
	while (offset < size) {
		OVERLAPPED ov{};
		ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!ov.hEvent) {
			return false;
		}
		const DWORD dwChunk = static_cast<DWORD>(std::min<size_t>(size - offset, 1u << 16));
		DWORD dwWritten = 0;
		BOOL bOk = ::WriteFile(pipe, p + offset, dwChunk, &dwWritten, &ov);
		if (!bOk) {
			const DWORD dwErr = ::GetLastError();
			if (dwErr == ERROR_IO_PENDING) {
				bOk = ::GetOverlappedResult(pipe, &ov, &dwWritten, TRUE);
			} else {
				bOk = FALSE;
			}
		}
		::CloseHandle(ov.hEvent);
		if (!bOk || dwWritten == 0) {
			return false;
		}
		offset += dwWritten;
	}
	return true;
}

}

bool DecodeMonitorRequestFrame(const unsigned char* frame, size_t size, MonitorRequest* out)
{
	if (frame == nullptr || out == nullptr || size < kMonitorMinFrameBytes) {
		return false;
	}
	DWORD dwTotal = 0;
	std::memcpy(&dwTotal, frame, 4);
	if (dwTotal != size) {
		return false;
	}
	if (dwTotal < kMonitorMinFrameBytes || dwTotal > kMonitorMaxFrameBytes) {
		return false;
	}
	std::memcpy(&out->dwCommand, frame + 4, 4);
	out->data.assign(frame + kMonitorFrameHeaderBytes, frame + dwTotal);
	return true;
}

bool ReadMonitorFrame(HANDLE pipe, std::vector<unsigned char>* frame)
{
	if (frame == nullptr) {
		return false;
	}
	frame->clear();
	DWORD dwTotal = 0;
	if (!ReadExactBytes(pipe, &dwTotal, 4)) {
		return false;
	}

	if (dwTotal < kMonitorMinFrameBytes || dwTotal > kMonitorMaxFrameBytes) {
		return false;
	}
	frame->resize(dwTotal);
	std::memcpy(frame->data(), &dwTotal, 4);
	if (dwTotal > 4 && !ReadExactBytes(pipe, frame->data() + 4, dwTotal - 4)) {
		return false;
	}
	return true;
}

bool WriteMonitorFrame(HANDLE pipe, DWORD dwHeader, const void* data, size_t size)
{
	const std::vector<unsigned char> frame = EncodeMonitorFrame(dwHeader, data, size);
	return WriteAllBytes(pipe, frame.data(), frame.size());
}

struct MonitorServer::Impl {
	HANDLE m_hStopEvent = nullptr;
	std::thread m_Thread;
	std::atomic<bool> m_bRunning{false};
	std::atomic<bool> m_bAccepting{false};
	std::atomic<uint64_t> m_ullRequests{0};
	std::atomic<unsigned> m_nClientCount{0};
	std::atomic<uint64_t> m_ullPushes{0};
	std::wstring m_wstrPipeName;
	std::wstring m_wstrSecurityDescriptor;
	Handler m_Handler;
	bool m_bAllowUntrusted = false;

	std::mutex m_ClientsMutex;
	std::set<HANDLE> m_vecClients;
	std::vector<std::thread> m_ClientThreads;

	void ServeConnection(HANDLE pipe);
	void Run();
};

void MonitorServer::Impl::ServeConnection(HANDLE hPipe)
{
	{
		std::lock_guard<std::mutex> lock(m_ClientsMutex);
		m_vecClients.insert(hPipe);
	}
	std::vector<unsigned char> frame;
	while (m_bRunning.load()) {
		if (!ReadMonitorFrame(hPipe, &frame)) {
			break;
		}
		MonitorRequest request;
		if (!DecodeMonitorRequestFrame(frame.data(), frame.size(), &request)) {
			break;
		}

		if (request.dwCommand > kMonitorMaxCommand
			|| kMonitorCommandSlotTable[request.dwCommand] == 35)
		{
			break;
		}
		m_ullRequests.fetch_add(1);
		MonitorReply reply;
		bool ok = false;
		if (m_Handler) {
			ok = m_Handler(request, &reply);
		}
		if (!ok) {
			break;
		}
		if (!WriteMonitorFrame(hPipe, reply.dwStatus,
							   reply.data.empty() ? nullptr : reply.data.data(), reply.data.size()))
		{
			break;
		}
	}
	::FlushFileBuffers(hPipe);
	::DisconnectNamedPipe(hPipe);
	::CloseHandle(hPipe);
	{
		std::lock_guard<std::mutex> lock(m_ClientsMutex);
		m_vecClients.erase(hPipe);
	}
	m_nClientCount.fetch_sub(1);
}

void MonitorServer::Impl::Run()
{
	while (m_bRunning.load()) {
		SECURITY_ATTRIBUTES sa{};
		PSECURITY_DESCRIPTOR sd = nullptr;
		const bool has_sa = MakeSecurityAttributes(m_wstrSecurityDescriptor, &sa, &sd);
		HANDLE pipe = ::CreateNamedPipeW(
			m_wstrPipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
			PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0, has_sa ? &sa : nullptr);
		if (sd) {
			::LocalFree(sd);
		}
		if (pipe == INVALID_HANDLE_VALUE) {
			EV_LOG_ERROR(L"failed to createnamedpipe %d", ::GetLastError());
			break;
		}
		if (!m_bRunning.load()) {
			::CloseHandle(pipe);
			break;
		}
		m_bAccepting.store(true);
		const BOOL connected = ::ConnectNamedPipe(pipe, nullptr);
		m_bAccepting.store(false);
		const DWORD dwConnectError = connected ? ERROR_SUCCESS : ::GetLastError();
		if (!m_bRunning.load()) {
			::CloseHandle(pipe);
			break;
		}
		if (dwConnectError != ERROR_PIPE_CONNECTED && dwConnectError != ERROR_SUCCESS) {
			EV_LOG_WARN(L"connect named pipe failed %d", dwConnectError);
			::CloseHandle(pipe);
			continue;
		}

		const unsigned nPrev = m_nClientCount.fetch_add(1);
		if (nPrev >= kMaxMonitorClients) {
			m_nClientCount.fetch_sub(1);
			EV_LOG_WARN(L"too many monitor clients %u (max %u)", nPrev,
						static_cast<unsigned>(kMaxMonitorClients));
			::DisconnectNamedPipe(pipe);
			::CloseHandle(pipe);
			continue;
		}
		{
			std::lock_guard<std::mutex> lock(m_ClientsMutex);
			m_ClientThreads.emplace_back([this, pipe]() { ServeConnection(pipe); });
		}
	}
}

MonitorServer::MonitorServer() : m_pImpl(std::make_unique<Impl>()) {}
MonitorServer::~MonitorServer()
{
	Stop();
}

bool MonitorServer::Start(const std::wstring& pipe_name, Handler handler)
{
	if (!m_pImpl || m_pImpl->m_bRunning.load()) {
		return false;
	}
	m_pImpl->m_wstrPipeName = pipe_name.empty() ? std::wstring(kServicePipeName) : pipe_name;
	m_pImpl->m_Handler = std::move(handler);
	m_pImpl->m_bAllowUntrusted = m_bAllowUntrusted;
	m_pImpl->m_wstrSecurityDescriptor = m_wstrSecurityDescriptor;
	m_pImpl->m_hStopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!m_pImpl->m_hStopEvent) {
		return false;
	}
	m_pImpl->m_bRunning.store(true);
	m_pImpl->m_Thread = std::thread([this]() { m_pImpl->Run(); });
	return true;
}

void MonitorServer::Stop()
{
	if (!m_pImpl) {
		return;
	}
	if (!m_pImpl->m_bRunning.exchange(false)) {
		return;
	}
	for (int i = 0; i < 300 && m_pImpl->m_bAccepting.load(); ++i) {
		HANDLE hProbe = ::CreateFileW(m_pImpl->m_wstrPipeName.c_str(), GENERIC_READ | GENERIC_WRITE,
									  0, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hProbe != INVALID_HANDLE_VALUE) {
			::CloseHandle(hProbe);
			break;
		}
		::Sleep(10);
	}
	if (m_pImpl->m_hStopEvent) {
		::SetEvent(m_pImpl->m_hStopEvent);
	}
	if (m_pImpl->m_Thread.joinable()) {
		m_pImpl->m_Thread.join();
	}
	{
		std::lock_guard<std::mutex> client_lock(m_pImpl->m_ClientsMutex);
		for (HANDLE ch : m_pImpl->m_vecClients) {
			::DisconnectNamedPipe(ch);
		}
	}
	for (std::thread& ct : m_pImpl->m_ClientThreads) {
		if (ct.joinable()) {
			ct.join();
		}
	}
	m_pImpl->m_ClientThreads.clear();
	if (m_pImpl->m_hStopEvent) {
		::CloseHandle(m_pImpl->m_hStopEvent);
		m_pImpl->m_hStopEvent = nullptr;
	}
}

bool MonitorServer::IsRunning() const
{
	return m_pImpl && m_pImpl->m_bRunning.load();
}

size_t MonitorServer::Push(DWORD dwHeader, const void* data, size_t size)
{
	if (!m_pImpl || !m_pImpl->m_bRunning.load()) {
		return 0;
	}
	const std::vector<unsigned char> frame = EncodeMonitorFrame(dwHeader, data, size);
	std::vector<HANDLE> targets;
	{
		std::lock_guard<std::mutex> lock(m_pImpl->m_ClientsMutex);
		targets.assign(m_pImpl->m_vecClients.begin(), m_pImpl->m_vecClients.end());
	}
	size_t sent = 0;

	auto shared_frame = std::make_shared<std::vector<unsigned char>>(frame);
	for (HANDLE ch : targets) {
		std::thread([ch, shared_frame]() {
			WriteAllBytes(ch, shared_frame->data(), shared_frame->size());
		}).detach();
		++sent;
		m_pImpl->m_ullPushes.fetch_add(1);
	}
	return sent;
}

MonitorClient::MonitorClient() = default;
MonitorClient::~MonitorClient()
{
	Close();
}

bool MonitorClient::Connect(const std::wstring& pipe_name)
{
	Close();
	for (int i = 0; i < 100; ++i) {
		m_hPipe = ::CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
								OPEN_EXISTING, 0, nullptr);
		if (m_hPipe != INVALID_HANDLE_VALUE) {
			DWORD dwMode = PIPE_READMODE_BYTE;
			::SetNamedPipeHandleState(m_hPipe, &dwMode, nullptr, nullptr);
			return true;
		}
		::Sleep(10);
	}
	return false;
}

void MonitorClient::Close()
{
	if (m_hPipe != INVALID_HANDLE_VALUE) {
		::CloseHandle(m_hPipe);
		m_hPipe = INVALID_HANDLE_VALUE;
	}
}

bool MonitorClient::IsConnected() const
{
	return m_hPipe != INVALID_HANDLE_VALUE;
}

bool MonitorClient::Call(const MonitorRequest& request, MonitorReply* reply, DWORD dwTimeoutMs,
						 std::string* err)
{
	if (m_hPipe == INVALID_HANDLE_VALUE || reply == nullptr) {
		return false;
	}
	if (dwTimeoutMs != 0) {

		if (::WaitForSingleObject(m_hPipe, dwTimeoutMs) != WAIT_OBJECT_0) {
			return false;
		}
	}
	const std::vector<unsigned char> frame = EncodeMonitorFrame(
		request.dwCommand, request.data.empty() ? nullptr : request.data.data(), request.data.size());
	if (!WriteAllBytes(m_hPipe, frame.data(), frame.size())) {
		return false;
	}
	std::vector<unsigned char> reply_frame;
	if (!ReadMonitorFrame(m_hPipe, &reply_frame)) {
		if (err) {
			*err = "read reply frame failed";
		}
		return false;
	}
	if (reply_frame.size() < kMonitorFrameHeaderBytes) {
		return false;
	}
	std::memcpy(&reply->dwStatus, reply_frame.data() + 4, 4);
	reply->data.assign(reply_frame.begin() + kMonitorFrameHeaderBytes, reply_frame.end());
	return true;
}

bool MonitorReadQueue::Append(const void* header, size_t header_bytes, const wchar_t* name,
							  size_t name_chars)
{
	if (header == nullptr || (header_bytes != 0 && header == nullptr)) {
		return false;
	}
	if (header_bytes > kMonitorAsyncNodeDataBytes) {
		return false;
	}
	if (name_chars > 255) {
		name_chars = 255;
	}
	const size_t name_bytes = name_chars * sizeof(wchar_t);
	const size_t need = header_bytes + name_bytes;
	if (need > kMonitorAsyncNodeDataBytes) {
		return false;
	}
	if (m_vecNodes.empty() || m_vecNodes.back().size() + need > kMonitorAsyncNodeDataBytes) {
		m_vecNodes.emplace_back();
	}
	auto& node = m_vecNodes.back();
	const auto* p = static_cast<const unsigned char*>(header);
	node.insert(node.end(), p, p + header_bytes);
	if (name_bytes != 0) {
		const auto* q = reinterpret_cast<const unsigned char*>(name);
		node.insert(node.end(), q, q + name_bytes);
	}
	return true;
}

bool MonitorReadQueue::Pop(std::vector<unsigned char>* out)
{
	if (out == nullptr || m_vecNodes.empty()) {
		return false;
	}
	*out = std::move(m_vecNodes.front());
	m_vecNodes.erase(m_vecNodes.begin());
	return true;
}

void MonitorReadQueue::Clear()
{
	m_vecNodes.clear();
}

size_t MonitorReadQueue::PendingBytes() const
{
	return m_vecNodes.empty() ? 0 : m_vecNodes.front().size();
}

namespace {

struct MonitorEntry {
	std::wstring m_wstrPath;
	HANDLE m_hVolume = INVALID_HANDLE_VALUE;
	bool m_bStarted = false;
	DWORD m_dwTimeoutMs = 0;
	DWORD m_dwLastTick = 0;
	std::vector<unsigned char> m_vecUsnState;
	uint64_t m_ullEnumCursor = 0;
	bool m_bEnumDone = false;
};

struct MonitorHandlerState {
	std::mutex m_Mutex;
	HANDLE m_hVolume = INVALID_HANDLE_VALUE;
	bool m_bNtfsStarted = false;
	bool m_bRefsStarted = false;
	std::vector<MonitorEntry> m_vecNtfsMonitors;
	std::vector<MonitorEntry> m_vecRefsMonitors;

	MonitorReadQueue m_NtfsQueue;
	MonitorReadQueue m_RefsQueue;
	uint64_t m_ullNtfsEnumCursor = 0;
	uint64_t m_ullRefsEnumCursor = 0;
	uint64_t m_ullReadRequests = 0;
};

uint64_t LoadU64(const void* p)
{
	uint64_t v = 0;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

template <typename T> void AppendValue(std::vector<unsigned char>* out, const T& value)
{
	const auto* p = reinterpret_cast<const unsigned char*>(&value);
	out->insert(out->end(), p, p + sizeof(T));
}

bool OpenVolumePath(const std::wstring& wstrPath, HANDLE* out, DWORD* dwError)
{
	const HANDLE h = ::CreateFileW(wstrPath.c_str(), GENERIC_READ,
								   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		*dwError = ::GetLastError();
		return false;
	}
	*out = h;
	return true;
}

bool ReadNtfsVolumeInfo(HANDLE volume, MonitorNtfsVolumeInfo* out)
{
	LARGE_INTEGER zero{};
	::SetFilePointerEx(volume, zero, nullptr, FILE_BEGIN);
	unsigned char sector[512] = {};
	DWORD dwRead = 0;
	if (!::ReadFile(volume, sector, static_cast<DWORD>(sizeof(sector)), &dwRead, nullptr)
		|| dwRead < 511)
	{
		return false;
	}
	if (std::memcmp(sector + 3, "NTFS    ", 8) != 0) {
		return false;
	}
	uint16_t bytes_per_sector = 0;
	std::memcpy(&bytes_per_sector, sector + 0x0B, 2);
	const uint8_t sectors_per_cluster = sector[0x0D];
	const int8_t clusters_per_record = static_cast<int8_t>(sector[0x40]);
	uint64_t mft_lcn = 0;
	std::memcpy(&mft_lcn, sector + 0x30, 8);
	uint64_t serial = 0;
	std::memcpy(&serial, sector + 0x48, 8);
	out->sector_size = bytes_per_sector;
	out->sectors_per_cluster = sectors_per_cluster;
	out->bytes_per_cluster =
		static_cast<uint32_t>(bytes_per_sector) * static_cast<uint32_t>(sectors_per_cluster);
	out->bytes_per_file_record =
		clusters_per_record > 0
			? static_cast<uint32_t>(clusters_per_record) * out->bytes_per_cluster
			: (1u << static_cast<unsigned>(-static_cast<int>(clusters_per_record)));
	out->mft_lcn = mft_lcn;
	out->serial_number = serial;
	return true;
}

bool QueryJournalData(HANDLE volume, std::vector<unsigned char>* out, DWORD* dwError)
{
	USN_JOURNAL_DATA_V0 data{};
	DWORD dwReturned = 0;
	if (!::DeviceIoControl(volume, kFsctlQueryUsnJournal, nullptr, 0, &data, sizeof(data),
						   &dwReturned, nullptr))
	{
		*dwError = ::GetLastError();
		return false;
	}
	const size_t bytes = std::min<size_t>(dwReturned, sizeof(data));
	out->assign(reinterpret_cast<const unsigned char*>(&data),
				reinterpret_cast<const unsigned char*>(&data) + bytes);
	return true;
}

bool ReadUsnJournal(HANDLE volume, const void* input, DWORD dwInputSize,
					std::vector<unsigned char>* out, DWORD* dwError)
{
	std::vector<unsigned char> buffer(0xFFF8);
	DWORD dwReturned = 0;
	if (!::DeviceIoControl(volume, kFsctlReadUsnJournal, const_cast<void*>(input), dwInputSize,
						   buffer.data(), static_cast<DWORD>(buffer.size()), &dwReturned, nullptr))
	{
		*dwError = ::GetLastError();
		return false;
	}
	const size_t bytes = std::min<size_t>(dwReturned, buffer.size());
	out->assign(buffer.begin(), buffer.begin() + static_cast<long>(bytes));
	return true;
}

bool QueryFileInfo(HANDLE volume, uint64_t frn, MonitorFileInfo* out, DWORD* dwError)
{
	FILE_ID_DESCRIPTOR desc{};
	desc.dwSize = sizeof(desc);
	desc.Type = FileIdType;
	desc.FileId.QuadPart = static_cast<LONGLONG>(frn);

	const HANDLE hFile =
		::OpenFileById(volume, &desc, FILE_READ_ATTRIBUTES,
					   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, 0);
	if (hFile == INVALID_HANDLE_VALUE) {
		*dwError = ::GetLastError();
		return false;
	}
	BY_HANDLE_FILE_INFORMATION info{};
	const BOOL ok = ::GetFileInformationByHandle(hFile, &info);
	if (!ok) {
		*dwError = ::GetLastError();
	}
	::CloseHandle(hFile);
	if (!ok) {
		return false;
	}
	out->size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
	out->write_time = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
					  info.ftLastWriteTime.dwLowDateTime;
	out->create_time = (static_cast<uint64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
					   info.ftCreationTime.dwLowDateTime;
	out->access_time = (static_cast<uint64_t>(info.ftLastAccessTime.dwHighDateTime) << 32) |
					   info.ftLastAccessTime.dwLowDateTime;
	out->attributes = info.dwFileAttributes;
	out->reserved = 0;
	return true;
}

size_t ExtractWidePath(const std::vector<unsigned char>& data, std::wstring* out)
{
	const size_t chars = data.size() / sizeof(wchar_t);
	size_t length = 0;
	while (length < chars) {
		wchar_t ch = 0;
		std::memcpy(&ch, data.data() + length * sizeof(wchar_t), sizeof(ch));
		if (ch == L'\0') {
			break;
		}
		++length;
	}
	out->assign(reinterpret_cast<const wchar_t*>(data.data()), length);
	return length;
}

bool CreateUsnJournal(HANDLE volume)
{
	CREATE_USN_JOURNAL_DATA create{};
	create.MaximumSize = 0x1000000;
	create.AllocationDelta = 0x400000;
	for (int i = 0; i < 20; ++i) {
		DWORD dwReturned = 0;
		if (::DeviceIoControl(volume, kFsctlCreateUsnJournal, &create, sizeof(create), nullptr, 0,
							  &dwReturned, nullptr))
		{
			return true;
		}
		if (::GetLastError() != kErrorJournalDeleteInProgress) {
			return false;
		}
		::Sleep(50);
	}
	return false;
}

bool WaitUsnJournalDeletion(HANDLE volume)
{
	for (int i = 0; i < 200; ++i) {
		DELETE_USN_JOURNAL_DATA del{};
		del.DeleteFlags = USN_DELETE_FLAG_NOTIFY;
		DWORD dwReturned = 0;
		if (::DeviceIoControl(volume, kFsctlDeleteUsnJournal, &del, sizeof(del), nullptr, 0,
							  &dwReturned, nullptr))
		{
			return true;
		}
		if (::GetLastError() != kErrorJournalDeleteInProgress) {
			return false;
		}
		::Sleep(50);
	}
	return false;
}

bool QueryJournalWithRetry(HANDLE volume, std::vector<unsigned char>* out, DWORD dwRetries,
						   DWORD* dwError)
{
	DWORD dwAttempts = 0;
	for (;;) {
		DWORD dwErr = 0;
		if (QueryJournalData(volume, out, &dwErr)) {
			return true;
		}
		if (dwErr == kErrorJournalNotActive) {
			CreateUsnJournal(volume);
		} else if (dwErr == kErrorJournalDeleteInProgress) {
			WaitUsnJournalDeletion(volume);
		} else {
			*dwError = dwErr;
			return false;
		}
		++dwAttempts;
		if (dwRetries != 0 && dwAttempts >= dwRetries) {
			*dwError = dwErr;
			return false;
		}
		if (dwRetries == 0 && dwAttempts >= kQueryJournalMaxUnboundedRetries) {
			*dwError = dwErr;
			return false;
		}
	}
}

size_t EnumerateMftBatch(HANDLE volume, MonitorReadQueue* queue, uint64_t* cursor, bool refs,
						 DWORD* dwError)
{
	MFT_ENUM_DATA_V0 input{};
	input.StartFileReferenceNumber = *cursor;
	input.LowUsn = 0;
	input.HighUsn = 0x7FFFFFFFFFFFFFFFLL;
	std::vector<unsigned char> buffer(kMonitorAsyncNodeDataBytes);
	DWORD dwReturned = 0;
	if (!::DeviceIoControl(volume, kFsctlEnumUsnData, &input, sizeof(input), buffer.data(),
						   static_cast<DWORD>(buffer.size()), &dwReturned, nullptr))
	{
		*dwError = ::GetLastError();
		return 0;
	}
	if (dwReturned < 8) {
		return 0;
	}
	std::memcpy(cursor, buffer.data(), 8);
	size_t offset = 8;
	size_t count = 0;
	while (offset + sizeof(USN_RECORD_V2) <= dwReturned) {
		const auto* rec = reinterpret_cast<const USN_RECORD_V2*>(buffer.data() + offset);
		if (rec->RecordLength < sizeof(USN_RECORD_V2) || offset + rec->RecordLength > dwReturned) {
			break;
		}
		if (static_cast<DWORD>(rec->FileNameOffset) + rec->FileNameLength > rec->RecordLength) {
			break;
		}
		const auto* name =
			reinterpret_cast<const wchar_t*>(buffer.data() + offset + rec->FileNameOffset);
		size_t chars = rec->FileNameLength / sizeof(wchar_t);
		if (chars > 255) {
			chars = 255;
		}
		if (refs) {
			MonitorRefsChangeHeader header{};
			header.record_length = rec->RecordLength;
			header.major_version = rec->MajorVersion;
			header.minor_version = rec->MinorVersion;
			std::memcpy(header.file_id, &rec->FileReferenceNumber, 8);
			std::memcpy(header.parent_file_id, &rec->ParentFileReferenceNumber, 8);
			header.usn = rec->Usn;
			header.timestamp = static_cast<uint64_t>(rec->TimeStamp.QuadPart);
			header.reason = rec->Reason;
			header.file_attributes = rec->FileAttributes;
			header.security_id = rec->SecurityId;
			header.name_chars = static_cast<uint8_t>(chars);
			queue->Append(&header, sizeof(header), name, chars);
		} else {
			MonitorNtfsChangeHeader header{};
			header.record_length = rec->RecordLength;
			header.major_version = rec->MajorVersion;
			header.minor_version = rec->MinorVersion;
			header.file_reference = rec->FileReferenceNumber;
			header.parent_file_reference = rec->ParentFileReferenceNumber;
			header.usn = rec->Usn;
			header.timestamp = static_cast<uint64_t>(rec->TimeStamp.QuadPart);
			header.reason = rec->Reason;
			header.file_attributes = rec->FileAttributes;
			header.security_id = rec->SecurityId;
			header.name_chars = static_cast<uint8_t>(chars);
			queue->Append(&header, sizeof(header), name, chars);
		}
		offset += rec->RecordLength;
		++count;
		if (count >= 4096) {
			break;
		}
	}
	return count;
}

bool QueryFileInfoByFileId128(HANDLE volume, const MonitorFileId128& id, MonitorFileInfo* out,
							  DWORD* dwError)
{

	struct FileIdDescriptor128 {
		DWORD dwSize;
		DWORD dwType;
		unsigned char id[16];
	};
	FileIdDescriptor128 desc{};
	desc.dwSize = sizeof(desc);
	desc.dwType = 2;
	std::memcpy(desc.id, id.bytes, sizeof(desc.id));
	const HANDLE hFile =
		::OpenFileById(volume, reinterpret_cast<FILE_ID_DESCRIPTOR*>(&desc), FILE_READ_ATTRIBUTES,
					   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, 0);
	if (hFile == INVALID_HANDLE_VALUE) {
		*dwError = ::GetLastError();
		return false;
	}
	BY_HANDLE_FILE_INFORMATION info{};
	const BOOL ok = ::GetFileInformationByHandle(hFile, &info);
	if (!ok) {
		*dwError = ::GetLastError();
	}
	::CloseHandle(hFile);
	if (!ok) {
		return false;
	}
	out->size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
	out->write_time = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
					  info.ftLastWriteTime.dwLowDateTime;
	out->create_time = (static_cast<uint64_t>(info.ftCreationTime.dwHighDateTime) << 32) |
					   info.ftCreationTime.dwLowDateTime;
	out->access_time = (static_cast<uint64_t>(info.ftLastAccessTime.dwHighDateTime) << 32) |
					   info.ftLastAccessTime.dwLowDateTime;
	out->attributes = info.dwFileAttributes;
	out->reserved = 0;
	return true;
}

}

std::function<bool(const MonitorRequest&, MonitorReply*)> CreateDefaultMonitorHandler()
{
	auto state = std::make_shared<MonitorHandlerState>();
	return [state](const MonitorRequest& request, MonitorReply* reply) -> bool {
		if (reply == nullptr) {
			return false;
		}
		reply->dwStatus = 0;
		reply->data.clear();
		const size_t total = kMonitorFrameHeaderBytes + request.data.size();
		std::lock_guard<std::mutex> lock(state->m_Mutex);
		auto& data = request.data;
		switch (request.dwCommand) {
		case 0x00: {
			AppendValue<uint32_t>(&reply->data, 8);
			return true;
		}
		case 0x01: {
			std::wstring wstrPath;
			ExtractWidePath(data, &wstrPath);
			if (wstrPath.empty()) {
				reply->dwStatus = ERROR_INVALID_PARAMETER;
				return true;
			}
			if (state->m_hVolume != INVALID_HANDLE_VALUE) {
				::CloseHandle(state->m_hVolume);
			}
			DWORD dwError = 0;
			state->m_hVolume = INVALID_HANDLE_VALUE;
			reply->dwStatus =
				OpenVolumePath(wstrPath, &state->m_hVolume, &dwError) ? ERROR_SUCCESS : dwError;
			return true;
		}
		case 0x02:
			if (state->m_hVolume != INVALID_HANDLE_VALUE) {
				::CloseHandle(state->m_hVolume);
				state->m_hVolume = INVALID_HANDLE_VALUE;
			}
			state->m_bNtfsStarted = false;
			state->m_bRefsStarted = false;
			return true;
		case 0x03:
			return true;
		case 0x10:
		case 0x30: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			DWORD dwError = 0;
			if (!QueryJournalData(state->m_hVolume, &reply->data, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			return true;
		}
		case 0x11:
		case 0x31: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			const DWORD dwRetries =
				(request.dwCommand == 0x31) ? kQueryJournalRetriesRefs : kQueryJournalRetriesNtfs;
			DWORD dwError = 0;
			if (!QueryJournalWithRetry(state->m_hVolume, &reply->data, dwRetries, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			return true;
		}
		case 0x12: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total < 0x30) {
				return false;
			}
			DWORD dwError = 0;
			if (!ReadUsnJournal(state->m_hVolume, data.data(),
								static_cast<DWORD>(std::min<size_t>(data.size(), 0x28)),
								&reply->data, &dwError))
			{
				reply->dwStatus = dwError;
				return true;
			}
			++state->m_ullReadRequests;
			return true;
		}
		case 0x32: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total < 0x38) {
				return false;
			}
			DWORD dwError = 0;
			if (!ReadUsnJournal(state->m_hVolume, data.data(),
								static_cast<DWORD>(std::min<size_t>(data.size(), 0x30)),
								&reply->data, &dwError))
			{
				reply->dwStatus = dwError;
				return true;
			}
			++state->m_ullReadRequests;
			return true;
		}
		case 0x13: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE || state->m_bNtfsStarted) {
				return false;
			}
			MonitorNtfsVolumeInfo info{};
			DWORD dwError = 0;
			if (!ReadNtfsVolumeInfo(state->m_hVolume, &info)) {
				reply->dwStatus = ::GetLastError();
				return true;
			}
			(void)dwError;
			AppendValue(&reply->data, info);
			state->m_bNtfsStarted = true;
			return true;
		}
		case 0x14: {
			if (!state->m_bNtfsStarted || state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total != 0xc) {
				return false;
			}
			if (state->m_NtfsQueue.PendingNodes() != 0) {
				return false;
			}
			DWORD dwTimeoutMs = 0;
			if (data.size() >= 4) {
				std::memcpy(&dwTimeoutMs, data.data(), 4);
			}
			(void)dwTimeoutMs;
			DWORD dwError = 0;
			const size_t records = EnumerateMftBatch(state->m_hVolume, &state->m_NtfsQueue,
													 &state->m_ullNtfsEnumCursor, false, &dwError);
			if (records == 0 && dwError != 0) {
				reply->dwStatus = dwError;
			}
			return true;
		}
		case 0x15: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return true;
			}
			std::vector<unsigned char> payload;
			if (state->m_NtfsQueue.Pop(&payload)) {
				reply->data.swap(payload);
			}
			return true;
		}
		case 0x16: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total != 0x10) {
				return false;
			}
			MonitorFileInfo info{};
			DWORD dwError = 0;
			if (!QueryFileInfo(state->m_hVolume, LoadU64(data.data()), &info, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			AppendValue(&reply->data, info);
			return true;
		}
		case 0x20:
		case 0x40: {
			const bool refs = (request.dwCommand == 0x40);
			std::wstring wstrPath;
			const size_t chars = ExtractWidePath(data, &wstrPath);
			const size_t extra = refs ? 0x38 : 0x30;

			if (wstrPath.empty() || total < chars + 1 + extra) {
				return false;
			}
			MonitorEntry entry;
			entry.m_wstrPath = wstrPath;
			entry.m_vecUsnState.assign(refs ? 0x30 : 0x28, 0);
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			list.push_back(std::move(entry));
			AppendValue<uint32_t>(&reply->data, static_cast<uint32_t>(list.size() - 1));
			return true;
		}
		case 0x21:
		case 0x41: {
			const bool refs = (request.dwCommand == 0x41);
			if (total < (refs ? 0x40u : 0x38u)) {
				return false;
			}
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			if (data.size() < sizeof(uint32_t)) {
				return false;
			}
			uint32_t index = 0;
			std::memcpy(&index, data.data(), sizeof(index));
			if (index >= list.size()) {
				return false;
			}
			const size_t state_size = refs ? 0x30 : 0x28;
			if (data.size() >= 8 + state_size) {
				std::memcpy(list[index].m_vecUsnState.data(), data.data() + 8, state_size);
			}
			return true;
		}
		case 0x22:
		case 0x42: {
			const bool refs = (request.dwCommand == 0x42);
			if (total < (refs ? 0x40u : 0x38u)) {
				return false;
			}
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			if (data.size() < 8u + (refs ? 0x30u : 0x28u)) {
				return false;
			}
			uint32_t index = 0;
			std::memcpy(&index, data.data(), sizeof(index));
			if (index >= list.size()) {
				return false;
			}
			MonitorEntry& entry = list[index];
			if (entry.m_hVolume == INVALID_HANDLE_VALUE) {
				DWORD dwError = 0;
				if (!OpenVolumePath(entry.m_wstrPath, &entry.m_hVolume, &dwError)) {
					reply->dwStatus = dwError;
					return true;
				}
			}
			DWORD dwErrorCode = 0;
			if (!ReadUsnJournal(entry.m_hVolume, data.data() + 8, refs ? 0x30 : 0x28, &reply->data,
								&dwErrorCode))
			{
				reply->dwStatus = dwErrorCode;
				return true;
			}
			return true;
		}
		case 0x23: {
			if (total != 0x18) {
				return false;
			}
			if (data.size() < sizeof(MonitorFileInfoByFrnRequest)) {
				return false;
			}
			MonitorFileInfoByFrnRequest req{};
			std::memcpy(&req, data.data(), sizeof(req));
			if (req.index >= state->m_vecNtfsMonitors.size()) {
				return false;
			}
			MonitorEntry& entry = state->m_vecNtfsMonitors[req.index];
			if (entry.m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			MonitorFileInfo info{};
			DWORD dwError = 0;
			if (!QueryFileInfo(entry.m_hVolume, req.frn, &info, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			AppendValue(&reply->data, info);
			return true;
		}
		case 0x24:
		case 0x44: {
			const bool refs = (request.dwCommand == 0x44);
			if (total != 0xc || data.size() < 4) {
				return false;
			}
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			uint32_t index = 0;
			std::memcpy(&index, data.data(), sizeof(index));
			if (index >= list.size()) {
				return false;
			}
			if (list[index].m_hVolume != INVALID_HANDLE_VALUE) {
				::CloseHandle(list[index].m_hVolume);
				list[index].m_hVolume = INVALID_HANDLE_VALUE;
			}
			list[index].m_bStarted = false;
			return true;
		}
		case 0x25:
		case 0x45: {
			const bool refs = (request.dwCommand == 0x45);
			if (total != 0xc || data.size() < 4) {
				return false;
			}
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			uint32_t index = 0;
			std::memcpy(&index, data.data(), sizeof(index));
			if (index >= list.size()) {
				return false;
			}
			list[index].m_dwTimeoutMs = 0;
			return true;
		}
		case 0x26:
		case 0x46: {
			const bool refs = (request.dwCommand == 0x46);
			if (total != 0xc || data.size() < 4) {
				return false;
			}
			auto& list = refs ? state->m_vecRefsMonitors : state->m_vecNtfsMonitors;
			uint32_t index = 0;
			std::memcpy(&index, data.data(), sizeof(index));
			if (index >= list.size()) {
				return false;
			}
			return true;
		}
		case 0x33: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE || state->m_bRefsStarted) {
				return false;
			}
			DISK_GEOMETRY geometry{};
			DWORD dwReturned = 0;
			MonitorRefsVolumeInfo info{};
			if (::DeviceIoControl(state->m_hVolume, kFsctlGetDriveGeometry, nullptr, 0, &geometry,
								  sizeof(geometry), &dwReturned, nullptr))
			{
				info.sector_size = geometry.BytesPerSector;
			} else {
				info.sector_size = 0x200;
			}
			AppendValue(&reply->data, info);
			state->m_bRefsStarted = true;
			return true;
		}
		case 0x34: {
			if (!state->m_bRefsStarted || state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total != 0xc) {
				return false;
			}
			if (state->m_RefsQueue.PendingNodes() != 0) {
				return false;
			}
			DWORD dwTimeoutMs = 0;
			if (data.size() >= 4) {
				std::memcpy(&dwTimeoutMs, data.data(), 4);
			}
			(void)dwTimeoutMs;
			DWORD dwError = 0;
			const size_t records = EnumerateMftBatch(state->m_hVolume, &state->m_RefsQueue,
													 &state->m_ullRefsEnumCursor, true, &dwError);
			if (records == 0 && dwError != 0) {
				reply->dwStatus = dwError;
			}
			return true;
		}
		case 0x35: {
			if (!state->m_bRefsStarted) {
				return false;
			}
			std::vector<unsigned char> payload;
			if (state->m_RefsQueue.Pop(&payload)) {
				reply->data.swap(payload);
			}
			return true;
		}
		case 0x36: {
			if (state->m_hVolume == INVALID_HANDLE_VALUE) {
				return false;
			}
			if (total != 0x18 || data.size() < sizeof(MonitorFileId128)) {
				return false;
			}
			MonitorFileId128 id{};
			std::memcpy(&id, data.data(), sizeof(id));
			MonitorFileInfo info{};
			DWORD dwError = 0;
			if (!QueryFileInfoByFileId128(state->m_hVolume, id, &info, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			AppendValue(&reply->data, info);
			return true;
		}
		case 0x43: {
			if (total != 0x1c || data.size() < sizeof(MonitorFileInfoByFrnRefsRequest)) {
				return false;
			}
			MonitorFileInfoByFrnRefsRequest req{};
			std::memcpy(&req, data.data(), sizeof(req));
			if (req.index >= state->m_vecRefsMonitors.size()) {
				return false;
			}
			MonitorEntry& entry = state->m_vecRefsMonitors[req.index];
			if (entry.m_hVolume == INVALID_HANDLE_VALUE) {
				DWORD dwOpenError = 0;
				if (!OpenVolumePath(entry.m_wstrPath, &entry.m_hVolume, &dwOpenError)) {
					reply->dwStatus = dwOpenError;
					return true;
				}
			}

			MonitorFileId128 id{};
			std::memcpy(&id, data.data() + 4, sizeof(id));
			MonitorFileInfo info{};
			DWORD dwError = 0;
			if (!QueryFileInfoByFileId128(entry.m_hVolume, id, &info, &dwError)) {
				reply->dwStatus = dwError;
				return true;
			}
			AppendValue(&reply->data, info);
			return true;
		}
		case 0x50:
			for (auto& entry : state->m_vecNtfsMonitors) {
				entry.m_bStarted = true;
			}
			for (auto& entry : state->m_vecRefsMonitors) {
				entry.m_bStarted = true;
			}
			state->m_bNtfsStarted = state->m_bNtfsStarted || !state->m_vecNtfsMonitors.empty();
			state->m_bRefsStarted = state->m_bRefsStarted || !state->m_vecRefsMonitors.empty();
			return true;
		case 0x51:
			for (auto& entry : state->m_vecNtfsMonitors) {
				if (entry.m_hVolume != INVALID_HANDLE_VALUE) {
					::CloseHandle(entry.m_hVolume);
				}
			}
			for (auto& entry : state->m_vecRefsMonitors) {
				if (entry.m_hVolume != INVALID_HANDLE_VALUE) {
					::CloseHandle(entry.m_hVolume);
				}
			}
			state->m_vecNtfsMonitors.clear();
			state->m_vecRefsMonitors.clear();
			state->m_bNtfsStarted = false;
			state->m_bRefsStarted = false;
			return true;
		case 0x52: {
			const DWORD dwNow = ::GetTickCount();
			for (auto& entry : state->m_vecNtfsMonitors) {
				if (entry.m_dwTimeoutMs > kMonitorTimeoutCapMs) {
					entry.m_dwTimeoutMs = kMonitorTimeoutCapMs;
					entry.m_dwLastTick = dwNow;
				}
			}
			for (auto& entry : state->m_vecRefsMonitors) {
				if (entry.m_dwTimeoutMs > kMonitorTimeoutCapMs) {
					entry.m_dwTimeoutMs = kMonitorTimeoutCapMs;
					entry.m_dwLastTick = dwNow;
				}
			}
			return true;
		}
		default:

			reply->dwStatus = ERROR_NOT_SUPPORTED;
			return true;
		}
	};
}

}
