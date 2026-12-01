#pragma once
#ifndef SERVICE_H699A8E442DF3A587E1780348CC32F793
#define SERVICE_H699A8E442DF3A587E1780348CC32F793

#include "ev/common.h"

#include <functional>
#include <map>

namespace ev::service {

constexpr wchar_t kDefaultServiceName[] = L"Everything";
constexpr wchar_t kDefaultDisplayName[] = L"Everything";
constexpr wchar_t kServiceDescription[] =
	L"Everything index service: hosts the NTFS/USN index as LocalSystem and serves queries to UI processes.";

constexpr wchar_t kServicePipeSuffix[] = L"";

struct ServiceConfig;

std::wstring BuildServiceName(const ServiceConfig& config);

std::wstring BuildServiceBinaryPath(const ServiceConfig& config);

struct ServiceConfig {
	std::wstring name = kDefaultServiceName;
	std::wstring display_name = kDefaultDisplayName;
	std::wstring description = kServiceDescription;

	std::wstring exe_path;
	std::wstring pipe_name = kIpcPipeName;
	bool auto_start = true;

	bool start_after_install = true;

	bool allow_untrusted_connections = false;

	std::wstring security_descriptor;

	std::wstring instance_name;
};

enum class ServiceStatus : int {
	Ok = 0,
	NotInstalled,
	AlreadyInstalled,
	AccessDenied,
	Timeout,
	ScmFailure,
	Failure,
};

class Service {
	public:
	static bool Install(const std::wstring& exe_path, DWORD* dwError = nullptr);
	static bool Install(const ServiceConfig& config, DWORD* dwError = nullptr);
	static bool Uninstall(DWORD* dwError = nullptr);
	static bool Uninstall(const std::wstring& name, DWORD* dwError = nullptr);
	static bool Start(DWORD* dwError = nullptr);
	static bool Start(const std::wstring& name, DWORD* dwError = nullptr);
	static bool Stop(DWORD* dwError = nullptr);
	static bool Stop(const std::wstring& name, DWORD* dwError = nullptr);

	static bool IsInstalled(const std::wstring& name = kDefaultServiceName);

	static bool WaitForState(const std::wstring& name, DWORD dwDesiredState, DWORD dwTimeoutMs,
							 DWORD* dwError = nullptr);
};

using ServiceWorker = std::function<int(const ServiceConfig& config, HANDLE stop_event)>;

ServiceWorker GetServiceWorker();

bool DispatchService(const ServiceConfig& config);

int RunForeground(const ServiceConfig& config);

void WINAPI ServiceMainEntry(DWORD dwArgc, LPWSTR* argv);
DWORD WINAPI ServiceCtrlHandlerEx(DWORD dwControl, DWORD dwEventType, void* event_data, void* context);

struct ServiceRuntime {
	bool started = false;
	DWORD dwCurrentState = SERVICE_STOPPED;
	DWORD dwControlsAccepted = 0;
	DWORD dwCheckpoint = 0;
	DWORD dwWin32ExitCode = NO_ERROR;
};

bool IsElevated();

bool RelaunchAsAdmin(const std::wstring& arguments, DWORD* dwError = nullptr);

constexpr wchar_t kServicePipeName[] = L"\\\\.\\PIPE\\Everything Service";
constexpr DWORD kMonitorFrameHeaderBytes = 8;
constexpr DWORD kMonitorMinFrameBytes = 8;
constexpr DWORD kMonitorMaxFrameBytes = 0x800000;
constexpr DWORD kMonitorMaxCommand = 0x52;

constexpr DWORD kMaxMonitorClients = 64;

enum class MonitorCommand : DWORD {
	Hello = 0x00,
	OpenVolume = 0x01,
	CloseVolume = 0x02,
	SetMonitorFlag = 0x03,

	NtfsVolumeData = 0x10,
	NtfsVolumeDataEx = 0x11,
	NtfsReadUsnJournal = 0x12,
	NtfsStartMonitor = 0x13,
	NtfsMonitorDataEx = 0x14,
	NtfsStopMonitor = 0x15,
	NtfsMonitorState = 0x16,

	NtfsMftQuery0 = 0x20,
	NtfsMftQuery1 = 0x21,
	NtfsMftQuery2 = 0x22,
	NtfsMftQuery3 = 0x23,
	NtfsMftQuery4 = 0x24,
	NtfsMftQuery5 = 0x25,
	NtfsMftQuery6 = 0x26,
	VolumeState0 = 0x40,
	VolumeState1 = 0x41,
	VolumeState2 = 0x42,
	VolumeState3 = 0x43,
	VolumeState4 = 0x44,
	VolumeState5 = 0x45,
	VolumeState6 = 0x46,

	RefsVolumeData = 0x30,
	RefsVolumeDataEx = 0x31,
	RefsReadUsnJournal = 0x32,
	RefsStartMonitor = 0x33,
	RefsMonitorDataEx = 0x34,
	RefsStopMonitor = 0x35,
	RefsMonitorState = 0x36,

	Ping = 0x50,
	ServerTime = 0x51,
	MonitorStats = 0x52,
};

extern const unsigned char kMonitorCommandSlotTable[0x53];

struct MonitorRequest {
	DWORD dwCommand = 0xFFFFFFFF;
	std::vector<unsigned char> data;
};

struct MonitorReply {
	DWORD dwStatus = 0;
	std::vector<unsigned char> data;
};

std::vector<unsigned char> EncodeMonitorFrame(DWORD dwHeader, const void* data, size_t size);

bool DecodeMonitorRequestFrame(const unsigned char* frame, size_t size, MonitorRequest* out);

bool ReadMonitorFrame(HANDLE pipe, std::vector<unsigned char>* frame);

bool WriteMonitorFrame(HANDLE pipe, DWORD dwHeader, const void* data, size_t size);

class MonitorServer {
	public:
	using Handler = std::function<bool(const MonitorRequest& request, MonitorReply* reply)>;

	MonitorServer();
	~MonitorServer();
	MonitorServer(const MonitorServer&) = delete;
	MonitorServer& operator=(const MonitorServer&) = delete;

	bool Start(const std::wstring& pipe_name, Handler handler);
	void Stop();
	bool IsRunning() const;

	size_t Push(DWORD dwHeader, const void* data, size_t size);

	void SetSecurityDescriptor(const std::wstring& sddl) { m_wstrSecurityDescriptor = sddl; }
	void SetAllowUntrustedConnections(bool allow) { m_bAllowUntrusted = allow; }

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
	bool m_bAllowUntrusted = false;
	std::wstring m_wstrSecurityDescriptor;
};

class MonitorClient {
	public:
	MonitorClient();
	~MonitorClient();
	MonitorClient(const MonitorClient&) = delete;
	MonitorClient& operator=(const MonitorClient&) = delete;

	bool Connect(const std::wstring& pipe_name);
	void Close();
	bool IsConnected() const;

	bool Call(const MonitorRequest& request, MonitorReply* reply, DWORD dwTimeoutMs = 0,
			  std::string* err = nullptr);

	private:
	HANDLE m_hPipe = INVALID_HANDLE_VALUE;
};

std::function<bool(const MonitorRequest&, MonitorReply*)> CreateDefaultMonitorHandler();

constexpr DWORD kFsctlQueryUsnJournal = 0x000900F4;
constexpr DWORD kFsctlReadUsnJournal = 0x000900BB;
constexpr DWORD kFsctlGetNtfsVolumeData = 0x00090064;
constexpr DWORD kFsctlGetNtfsFileRecord = 0x00090068;
constexpr DWORD kFsctlGetDriveGeometry = 0x00070000;
constexpr DWORD kMonitorTimeoutCapMs = 0xBB8;

#pragma pack(push, 1)

struct MonitorUsnJournalData {
	uint64_t journal_id;
	uint64_t first_usn;
	uint64_t next_usn;
	uint64_t lowest_valid_usn;
	uint64_t max_usn;
	uint64_t maximum_size;
	uint64_t allocation_delta;
};

struct MonitorReadUsnRequestV0 {
	uint64_t start_usn;
	uint32_t reason_mask;
	uint32_t return_only_on_close;
	uint64_t timeout;
	uint64_t bytes_to_wait_for;
	uint64_t journal_id;
};

struct MonitorReadUsnRequestV1 {
	MonitorReadUsnRequestV0 v0;
	uint16_t min_major_version;
	uint16_t max_major_version;
	uint32_t reserved;
};

struct MonitorNtfsVolumeInfo {
	uint32_t sector_size;
	uint32_t bytes_per_file_record;
	uint32_t sectors_per_cluster;
	uint32_t bytes_per_cluster;
	uint64_t mft_lcn;
	uint64_t serial_number;
};

struct MonitorRefsVolumeInfo {
	uint32_t sector_size;
	uint32_t reserved;
};

struct MonitorFileInfo {
	uint64_t size;
	uint64_t write_time;
	uint64_t create_time;
	uint64_t access_time;
	uint32_t attributes;
	uint32_t reserved;
};

struct MonitorResumeNtfsRequest {
	uint32_t index;
	uint32_t reserved;
	MonitorReadUsnRequestV0 state;
};

struct MonitorResumeRefsRequest {
	uint32_t index;
	uint32_t reserved;
	MonitorReadUsnRequestV1 state;
};

struct MonitorReadUsnIndexedV0Request {
	uint32_t index;
	uint32_t reserved;
	MonitorReadUsnRequestV0 state;
};
struct MonitorReadUsnIndexedV1Request {
	uint32_t index;
	uint32_t reserved;
	MonitorReadUsnRequestV1 state;
};

struct MonitorFileInfoByFrnRequest {
	uint32_t index;
	uint32_t reserved;
	uint64_t frn;
};

struct MonitorFileInfoByFrnRefsRequest {
	uint32_t index;
	uint32_t frn[4];
};

struct MonitorAddMonitorResult {
	uint32_t index;
};

struct MonitorRefsMonitorState {
	uint32_t sector_size;
	uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(MonitorUsnJournalData) == 56, "USN_JOURNAL_DATA_V0 = 56B");
static_assert(sizeof(MonitorReadUsnRequestV0) == 40, "READ_USN_JOURNAL_DATA_V0 = 40B");
static_assert(sizeof(MonitorReadUsnRequestV1) == 48, "READ_USN_JOURNAL_DATA_V1 = 48B");
static_assert(sizeof(MonitorNtfsVolumeInfo) == 32, "0x13 response = 32B");
static_assert(sizeof(MonitorRefsVolumeInfo) == 8, "0x33 response = 8B");
static_assert(sizeof(MonitorFileInfo) == 40, "file info response = 40B");
static_assert(sizeof(MonitorResumeNtfsRequest) == 48, "0x21 payload = 48B");
static_assert(sizeof(MonitorResumeRefsRequest) == 56, "0x41 payload = 56B");
static_assert(sizeof(MonitorReadUsnIndexedV0Request) == 48, "0x22 payload = 48B");
static_assert(sizeof(MonitorReadUsnIndexedV1Request) == 56, "0x42 payload = 56B");
static_assert(sizeof(MonitorFileInfoByFrnRequest) == 16, "0x23 payload = 16B");
static_assert(sizeof(MonitorFileInfoByFrnRefsRequest) == 20, "0x43 payload = 20B");
static_assert(sizeof(MonitorAddMonitorResult) == 4, "0x20 response = 4B");

constexpr DWORD kFsctlEnumUsnData = 0x000900B3;
constexpr DWORD kFsctlCreateUsnJournal = 0x000900E7;
constexpr DWORD kFsctlDeleteUsnJournal = 0x000900F8;
constexpr DWORD kMonitorAsyncNodeBytes = 0x10000;
constexpr DWORD kMonitorAsyncNodeDataBytes = 0xFFF8;
constexpr DWORD kMonitorNtfsChangeHeaderBytes = 0x34;
constexpr DWORD kMonitorRefsChangeHeaderBytes = 0x44;
constexpr DWORD kQueryJournalRetriesNtfs = 10;
constexpr DWORD kQueryJournalRetriesRefs = 0;
constexpr DWORD kQueryJournalMaxUnboundedRetries = 100;

constexpr DWORD kErrorJournalDeleteInProgress = 1178;
constexpr DWORD kErrorJournalNotActive = 1179;

#pragma pack(push, 1)

struct MonitorFileId128 {
	unsigned char bytes[16];
};

struct MonitorNtfsChangeHeader {
	uint32_t record_length;
	uint16_t major_version;
	uint16_t minor_version;
	uint64_t file_reference;
	uint64_t parent_file_reference;
	int64_t usn;
	uint64_t timestamp;
	uint32_t reason;
	uint32_t file_attributes;
	uint32_t security_id;
	uint8_t name_chars;
};

struct MonitorRefsChangeHeader {
	uint32_t record_length;
	uint16_t major_version;
	uint16_t minor_version;
	unsigned char file_id[16];
	unsigned char parent_file_id[16];
	int64_t usn;
	uint64_t timestamp;
	uint32_t reason;
	uint32_t file_attributes;
	uint32_t security_id;
	uint8_t name_chars;
};
#pragma pack(pop)

static_assert(sizeof(MonitorFileId128) == 16, "FILE_ID_128 = 16B");
static_assert(sizeof(MonitorNtfsChangeHeader) == 0x35, "NTFS change record fixed header = 0x35");
static_assert(sizeof(MonitorRefsChangeHeader) == 0x45, "ReFS change record fixed header = 0x45");

class MonitorReadQueue {
	public:
	bool Append(const void* header, size_t header_bytes, const wchar_t* name, size_t name_chars);

	bool Pop(std::vector<unsigned char>* out);
	void Clear();
	size_t PendingBytes() const;
	size_t PendingNodes() const { return m_vecNodes.size(); }

	private:
	std::vector<std::vector<unsigned char>> m_vecNodes;
};

}

#endif SERVICE_H699A8E442DF3A587E1780348CC32F793
