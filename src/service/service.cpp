#include "ev/service.h"

#include "ev/ipc.h"

#include "ev/util.h"

#include <shellapi.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include <thread>
#include <utility>

namespace ev::service {
namespace {

constexpr DWORD kServiceStateTimeoutMs = 60000;
constexpr DWORD kDeleteRetryDelayMs = 1000;

struct ScHandleGuard {

	explicit ScHandleGuard(SC_HANDLE* h) : handle(h) {}

	~ScHandleGuard()
	{
		if (handle && *handle) {
			::CloseServiceHandle(*handle);
			*handle = nullptr;
		}
	}
	ScHandleGuard(const ScHandleGuard&) = delete;
	ScHandleGuard& operator=(const ScHandleGuard&) = delete;

	SC_HANDLE* handle;
};

// Opens the service control manager for a single operation and always closes
// it; fn gets the open handle and its return value becomes the result.
template <typename Fn>
bool WithScm(DWORD dwAccess, DWORD* dwPError, Fn&& fn)
{
	if (dwPError) {
		*dwPError = 0;
	}
	SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, dwAccess);
	if (!scm) {
		if (dwPError) {
			*dwPError = ::GetLastError();
		}
		return false;
	}
	ScHandleGuard guard(&scm);
	return fn(scm);
}

struct Globals {
	std::mutex m_Mutex;
	SERVICE_STATUS_HANDLE m_StatusHandle = nullptr;
	SERVICE_STATUS m_Status{};
	HANDLE m_hStopEvent = nullptr;
	HANDLE m_hStatusEvent = nullptr;
	HANDLE m_hWorkerThread = nullptr;

	std::vector<std::vector<BYTE>> m_vecDeviceEvents;
	ServiceConfig m_Config;
	ServiceRuntime m_Runtime;
	ServiceWorker m_Worker;
};

Globals& G()
{
	static Globals globals;
	return globals;
}

void ReportStatus(DWORD dwState, DWORD dwExitCode, DWORD dwWaitHint2)
{
	Globals& g = G();
	{
		std::lock_guard<std::mutex> lock(g.m_Mutex);

		g.m_Status.dwServiceType = 0x30;
		g.m_Status.dwCurrentState = dwState;
		g.m_Status.dwWin32ExitCode = dwExitCode;
		g.m_Status.dwWaitHint = dwWaitHint2 ? dwWaitHint2 : 3000;
		g.m_Status.dwCheckPoint = 1;
		g.m_Status.dwControlsAccepted =
			(dwState == SERVICE_RUNNING) ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN) : 0;
		g.m_Status.dwServiceSpecificExitCode = 0;
		g.m_Runtime.started = true;
		g.m_Runtime.dwCurrentState = dwState;
		g.m_Runtime.dwControlsAccepted = g.m_Status.dwControlsAccepted;
		g.m_Runtime.dwCheckpoint = g.m_Status.dwCheckPoint;
		g.m_Runtime.dwWin32ExitCode = dwExitCode;
	}
	if (g.m_StatusHandle) {
		::SetServiceStatus(g.m_StatusHandle, &g.m_Status);
	}
}

int DefaultWorker(const ServiceConfig& config, HANDLE stop_event)
{
	MonitorServer server;
	server.SetAllowUntrustedConnections(config.allow_untrusted_connections);
	server.SetSecurityDescriptor(config.security_descriptor);

	const std::wstring pipe =
		config.pipe_name.empty() ? std::wstring(kServicePipeName) : config.pipe_name;
	if (!server.Start(pipe, CreateDefaultMonitorHandler())) {
		return ERROR_SERVICE_NOT_ACTIVE;
	}

	if (G().m_hStatusEvent) {
		::SetEvent(G().m_hStatusEvent);
	}

	::WaitForSingleObject(stop_event, INFINITE);
	server.Stop();
	return 0;
}

}

std::wstring BuildServiceName(const ServiceConfig& config)
{
	std::wstring wstrName = config.name.empty() ? std::wstring(kDefaultServiceName) : config.name;

	if (!config.instance_name.empty()) {
		wstrName += L" (";
		wstrName += config.instance_name;
		wstrName += L")";
	}
	return wstrName;
}

std::wstring BuildServiceBinaryPath(const ServiceConfig& config)
{

	wchar_t wszAryBuf[4096] = {};
	std::wstring wstrCommandLine;
	std::swprintf(wszAryBuf, std::size(wszAryBuf), L"\"%s\" -svc", config.exe_path.c_str());
	wstrCommandLine = wszAryBuf;
	if (!config.pipe_name.empty()) {
		std::swprintf(wszAryBuf, std::size(wszAryBuf), L" -svc-pipe-name \"%s\"",
					  config.pipe_name.c_str());
		wstrCommandLine += wszAryBuf;
	}
	if (!config.security_descriptor.empty()) {
		std::swprintf(wszAryBuf, std::size(wszAryBuf), L" -svc-security-descriptor \"%s\"",
					  config.security_descriptor.c_str());
		wstrCommandLine += wszAryBuf;
	}
	if (!config.instance_name.empty()) {
		std::swprintf(wszAryBuf, std::size(wszAryBuf), L" -instance \"%s\"",
					  config.instance_name.c_str());
		wstrCommandLine += wszAryBuf;
	}
	return wstrCommandLine;
}

HANDLE OpenServiceProcess(SC_HANDLE service)
{
	SERVICE_STATUS_PROCESS status{};
	DWORD dwNeeded = 0;
	if (!::QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status),
								sizeof(status), &dwNeeded))
	{
		return nullptr;
	}
	if (status.dwProcessId == 0) {
		return nullptr;
	}
	HANDLE hProcess = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, status.dwProcessId);
	if (!hProcess) {
		hProcess = ::OpenProcess(SYNCHRONIZE, FALSE, status.dwProcessId);
	}
	return hProcess;
}

void StopServiceProcessAndWait(SC_HANDLE service)
{
	SERVICE_STATUS ignored{};
	::ControlService(service, SERVICE_CONTROL_STOP, &ignored);
	UniqueHandle process(OpenServiceProcess(service));
	if (!process) {
		return;
	}
	if (::WaitForSingleObject(process.get(), kServiceStateTimeoutMs) != WAIT_OBJECT_0) {
		::TerminateProcess(process.get(), 0);
	}
}

bool Service::Install(const std::wstring& refExePath, DWORD* dwPError)
{
	ServiceConfig config;
	config.exe_path = refExePath;
	return Install(config, dwPError);
}

bool Service::Install(const ServiceConfig& config, DWORD* dwPError)
{
	if (dwPError) {
		*dwPError = 0;
	}
	if (config.exe_path.empty()) {
		if (dwPError) {
			*dwPError = ERROR_INVALID_PARAMETER;
		}
		return false;
	}

	Uninstall(config.name, nullptr);

	return WithScm(SC_MANAGER_CREATE_SERVICE, dwPError, [&](SC_HANDLE scm) {
		const std::wstring service_name = BuildServiceName(config);
		const std::wstring command_line = BuildServiceBinaryPath(config);

		SC_HANDLE service = ::CreateServiceW(
			scm, service_name.c_str(), service_name.c_str(), SERVICE_CHANGE_CONFIG,
			SERVICE_WIN32_OWN_PROCESS,
			config.auto_start ? SERVICE_AUTO_START : SERVICE_DEMAND_START, SERVICE_ERROR_IGNORE,
			command_line.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
		if (!service) {
			const DWORD dwCode = ::GetLastError();
			if (dwCode == ERROR_SERVICE_EXISTS) {

				service = ::OpenServiceW(scm, service_name.c_str(), SERVICE_CHANGE_CONFIG);
				if (!service) {
					if (dwPError) {
						*dwPError = ::GetLastError();
					}
					return false;
				}
			} else if (dwCode == ERROR_SERVICE_MARKED_FOR_DELETE) {

				::Sleep(kDeleteRetryDelayMs);
				service = ::CreateServiceW(
					scm, service_name.c_str(), service_name.c_str(), SERVICE_CHANGE_CONFIG,
					SERVICE_WIN32_OWN_PROCESS,
					config.auto_start ? SERVICE_AUTO_START : SERVICE_DEMAND_START,
					SERVICE_ERROR_IGNORE, command_line.c_str(), nullptr, nullptr, nullptr, nullptr,
					nullptr);
				if (!service) {
					if (dwPError) {
						*dwPError = ::GetLastError();
					}
					return false;
				}
			} else {
				if (dwPError) {
					*dwPError = dwCode;
				}
				return false;
			}
		}
		ScHandleGuard service_guard(&service);

		if (config.start_after_install) {
			DWORD dwStartError = 0;
			if (!Start(service_name, &dwStartError)) {

				if (dwPError) {
					*dwPError = dwStartError;
				}
				return false;
			}
		}
		return true;
	});
}

bool Service::Uninstall(DWORD* dwPError)
{
	return Uninstall(kDefaultServiceName, dwPError);
}

bool Service::Uninstall(const std::wstring& refName, DWORD* dwPError)
{
	return WithScm(SC_MANAGER_CONNECT, dwPError, [&](SC_HANDLE scm) {
		const std::wstring service_name =
			refName.empty() ? std::wstring(kDefaultServiceName) : refName;

		SC_HANDLE service =
			::OpenServiceW(scm, service_name.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS);
		if (!service) {
			const DWORD dwCode = ::GetLastError();
			if (dwCode != ERROR_SERVICE_DOES_NOT_EXIST) {
				if (dwPError) {
					*dwPError = dwCode;
				}
				return false;
			}

			return true;
		}
		ScHandleGuard service_guard(&service);

		StopServiceProcessAndWait(service);

		SC_HANDLE del = ::OpenServiceW(scm, service_name.c_str(), DELETE);
		if (!del) {
			const DWORD dwCode = ::GetLastError();
			if (dwCode != ERROR_SERVICE_DOES_NOT_EXIST && dwCode != ERROR_SERVICE_MARKED_FOR_DELETE) {
				if (dwPError) {
					*dwPError = dwCode;
				}
				return false;
			}
			return true;
		}
		ScHandleGuard del_guard(&del);
		if (!::DeleteService(del)) {
			const DWORD dwCode = ::GetLastError();
			if (dwCode != ERROR_SERVICE_DOES_NOT_EXIST && dwCode != ERROR_SERVICE_MARKED_FOR_DELETE) {
				if (dwPError) {
					*dwPError = dwCode;
				}
				return false;
			}
		}
		return true;
	});
}

bool Service::Start(DWORD* dwPError)
{
	return Start(kDefaultServiceName, dwPError);
}

bool Service::Start(const std::wstring& refName, DWORD* dwPError)
{
	return WithScm(SC_MANAGER_CONNECT, dwPError, [&](SC_HANDLE scm) {
		const std::wstring service_name =
			refName.empty() ? std::wstring(kDefaultServiceName) : refName;
		SC_HANDLE service =
			::OpenServiceW(scm, service_name.c_str(), SERVICE_START | SERVICE_QUERY_STATUS);
		if (!service) {
			if (dwPError) {
				*dwPError = ::GetLastError();
			}
			return false;
		}
		ScHandleGuard service_guard(&service);

		if (!::StartServiceW(service, 0, nullptr)) {
			const DWORD dwCode = ::GetLastError();
			EV_LOG_WARN(L"start service %08x ", dwCode);

			if (dwCode != ERROR_SERVICE_ALREADY_RUNNING && dwPError) {
				*dwPError = dwCode;
			}
		}

		return WaitForState(service_name, SERVICE_RUNNING, kServiceStateTimeoutMs, dwPError);
	});
}

bool Service::Stop(DWORD* dwPError)
{
	return Stop(kDefaultServiceName, dwPError);
}

bool Service::Stop(const std::wstring& refName, DWORD* dwPError)
{
	return WithScm(SC_MANAGER_CONNECT, dwPError, [&](SC_HANDLE scm) {
		const std::wstring service_name =
			refName.empty() ? std::wstring(kDefaultServiceName) : refName;
		SC_HANDLE service =
			::OpenServiceW(scm, service_name.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS);
		if (!service) {
			if (dwPError) {
				*dwPError = ::GetLastError();
			}
			return false;
		}
		ScHandleGuard service_guard(&service);

		StopServiceProcessAndWait(service);
		return true;
	});
}

bool Service::IsInstalled(const std::wstring& refName)
{

	SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
	if (!scm) {
		return false;
	}

	const std::wstring service_name = refName.empty() ? std::wstring(kDefaultServiceName) : refName;
	SC_HANDLE status_service = ::OpenServiceW(scm, service_name.c_str(), SERVICE_QUERY_STATUS);
	if (!status_service) {
		::CloseServiceHandle(scm);
		return false;
	}
	SERVICE_STATUS_PROCESS status{};
	DWORD dwNeeded = 0;
	const BOOL status_ok =
		::QueryServiceStatusEx(status_service, SC_STATUS_PROCESS_INFO,
							   reinterpret_cast<LPBYTE>(&status), sizeof(status), &dwNeeded);
	::CloseServiceHandle(status_service);
	if (!status_ok) {
		::CloseServiceHandle(scm);
		return false;
	}

	SC_HANDLE config_service = ::OpenServiceW(scm, service_name.c_str(), SERVICE_QUERY_CONFIG);
	if (!config_service) {
		::CloseServiceHandle(scm);
		return false;
	}
	DWORD dwConfigNeeded = 0;
	::QueryServiceConfigW(config_service, nullptr, 0, &dwConfigNeeded);
	bool bMatch = false;
	if (dwConfigNeeded != 0) {
		std::vector<BYTE> buffer(dwConfigNeeded);
		auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
		if (::QueryServiceConfigW(config_service, config, dwConfigNeeded, &dwConfigNeeded)) {
			ServiceConfig expected;
			wchar_t wszAryExePath[MAX_PATH * 2] = {};
			const DWORD dwLen = ::GetModuleFileNameW(nullptr, wszAryExePath,
												   static_cast<DWORD>(std::size(wszAryExePath)));
			if (dwLen > 0 && dwLen < std::size(wszAryExePath)) {
				expected.exe_path = wszAryExePath;
			}
			const std::wstring want = BuildServiceBinaryPath(expected);
			const wchar_t* actual = config->lpBinaryPathName ? config->lpBinaryPathName : L"";
			bMatch = (want == actual);
		}
	}
	::CloseServiceHandle(config_service);
	::CloseServiceHandle(scm);
	return bMatch;
}

bool Service::WaitForState(const std::wstring& refName, DWORD dwDesiredState, DWORD dwTimeoutMs,
						   DWORD* dwPError)
{
	if (dwPError) {
		*dwPError = 0;
	}
	SC_HANDLE scm = nullptr;

	bool bOscmOk = false;
	{
		SC_HANDLE oscm_h = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
		if (oscm_h) {
			scm = oscm_h;
			bOscmOk = true;
		} else if (dwPError) {
			*dwPError = ::GetLastError();
		}
	}
	if (!bOscmOk) {
		return false;
	}
	ScHandleGuard scm_guard(&scm);

	const std::wstring service_name = refName.empty() ? std::wstring(kDefaultServiceName) : refName;

	EV_LOG_INFO(L"wait for service state %u... ", dwDesiredState);
	SC_HANDLE service = ::OpenServiceW(scm, service_name.c_str(), SERVICE_QUERY_STATUS);
	if (!service) {
		if (dwPError) {
			*dwPError = ::GetLastError();
		}
		return false;
	}
	ScHandleGuard service_guard(&service);

	const DWORD dwStart = ::GetTickCount();
	for (;;) {
		const DWORD dwElapsed = ::GetTickCount() - dwStart;
		if (dwElapsed >= dwTimeoutMs) {
			break;
		}
		SERVICE_STATUS_PROCESS status{};
		DWORD dwNeeded = 0;
		if (!::QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
									reinterpret_cast<LPBYTE>(&status), sizeof(status), &dwNeeded))
		{
			if (dwPError) {
				*dwPError = ::GetLastError();
			}
			return false;
		}
		if (status.dwCurrentState == dwDesiredState) {
			return true;
		}
		::Sleep(10);
	}
	EV_LOG_INFO(L"wait for service state %u timeout ", dwDesiredState);
	if (dwPError) {
		*dwPError = ERROR_TIMEOUT;
	}
	return false;
}

void WINAPI ServiceMainEntry(DWORD dwArgc, LPWSTR* pArgv)
{
	Globals& g = G();
	if (dwArgc > 0 && pArgv && pArgv[0]) {
		g.m_Config.name = pArgv[0];
	}
	if (g.m_Config.name.empty()) {
		g.m_Config.name = kDefaultServiceName;
	}

	EV_LOG_INFO(L"_service_server_main ");
	g.m_hStopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	g.m_hStatusEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!g.m_hStopEvent || !g.m_hStatusEvent) {
		if (g.m_hStopEvent) {
			::CloseHandle(g.m_hStopEvent);
		}
		if (g.m_hStatusEvent) {
			::CloseHandle(g.m_hStatusEvent);
		}
		g.m_hStopEvent = nullptr;
		g.m_hStatusEvent = nullptr;
		return;
	}

	const std::wstring service_name = BuildServiceName(g.m_Config);

	g.m_StatusHandle =
		::RegisterServiceCtrlHandlerExW(service_name.c_str(), &ServiceCtrlHandlerEx, nullptr);
	EV_LOG_INFO(L"RegisterServiceCtrlHandlerEx %S %p ", service_name.c_str(),
				static_cast<void*>(g.m_StatusHandle));
	if (!g.m_StatusHandle) {
		::CloseHandle(g.m_hStopEvent);
		::CloseHandle(g.m_hStatusEvent);
		g.m_hStopEvent = nullptr;
		g.m_hStatusEvent = nullptr;
		return;
	}

	Globals& gsw = G();
	const ServiceWorker worker = gsw.m_Worker ? gsw.m_Worker : DefaultWorker;
	const ServiceConfig& config = g.m_Config;
	g.m_hWorkerThread = ::CreateThread(
		nullptr, 0,
		[](LPVOID param) -> DWORD {
			auto* context = static_cast<std::pair<const ServiceConfig*, HANDLE>*>(param);
			std::unique_ptr<std::pair<const ServiceConfig*, HANDLE>> holder(context);
			int nCode = 0;
			try {
				{
					Globals& gsw = G();
					nCode = (gsw.m_Worker ? gsw.m_Worker : DefaultWorker)(*holder->first,
																		  holder->second);
				}
			} catch (...) {
				nCode = ERROR_SERVICE_SPECIFIC_ERROR;
			}
			return static_cast<DWORD>(nCode);
		},
		new std::pair<const ServiceConfig*, HANDLE>(&config, g.m_hStopEvent), 0, nullptr);
	(void)worker;
	if (!g.m_hWorkerThread) {
		::CloseHandle(g.m_hStopEvent);
		g.m_hStopEvent = nullptr;
		if (g.m_hStatusEvent) {
			::CloseHandle(g.m_hStatusEvent);
			g.m_hStatusEvent = nullptr;
		}
		ReportStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 0);
		return;
	}

	{
		HANDLE aWait[2] = {g.m_hStatusEvent, g.m_hWorkerThread};
		const DWORD dwWait = ::WaitForMultipleObjects(2, aWait, FALSE, 10000);
		if (dwWait != WAIT_OBJECT_0) {
			::CloseHandle(g.m_hWorkerThread);
			g.m_hWorkerThread = nullptr;
			if (g.m_hStopEvent) {
				::CloseHandle(g.m_hStopEvent);
				g.m_hStopEvent = nullptr;
			}
			if (g.m_hStatusEvent) {
				::CloseHandle(g.m_hStatusEvent);
				g.m_hStatusEvent = nullptr;
			}
			ReportStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR, 0);
			return;
		}
	}
	ReportStatus(SERVICE_RUNNING, NO_ERROR, 0);

	::WaitForSingleObject(g.m_hStopEvent, INFINITE);

	::WaitForSingleObject(g.m_hWorkerThread, 10000);
	::CloseHandle(g.m_hWorkerThread);
	g.m_hWorkerThread = nullptr;
	::CloseHandle(g.m_hStopEvent);
	g.m_hStopEvent = nullptr;
	if (g.m_hStatusEvent) {
		::CloseHandle(g.m_hStatusEvent);
		g.m_hStatusEvent = nullptr;
	}
	ReportStatus(SERVICE_STOPPED, NO_ERROR, 0);
}

DWORD WINAPI ServiceCtrlHandlerEx(DWORD dwControl, DWORD dwEventType, void* event_data,
								  void* context)
{
	(void)context;
	Globals& g = G();

	EV_LOG_INFO(L"control %u ", dwControl);

	if (dwControl == SERVICE_CONTROL_STOP) {
		ReportStatus(SERVICE_STOP_PENDING, NO_ERROR, 3000);
		if (g.m_hStopEvent) {
			::SetEvent(g.m_hStopEvent);
		}
		if (g.m_hStatusEvent) {
			::SetEvent(g.m_hStatusEvent);
		}
		return NO_ERROR;
	}

	if (dwControl == SERVICE_CONTROL_DEVICEEVENT) {
		EV_LOG_INFO(L"SERVICE_CONTROL_DEVICEEVENT %d %p ", static_cast<int>(dwEventType),
					event_data);
		{
			std::lock_guard<std::mutex> lock(g.m_Mutex);
			std::vector<BYTE> node(12);

			std::memcpy(node.data() + 4, &dwEventType, sizeof(dwEventType));
			DWORD dwHeader = 0;
			if (event_data) {
				std::memcpy(&dwHeader, event_data, sizeof(dwHeader));
			}
			std::memcpy(node.data() + 8, &dwHeader, sizeof(dwHeader));
			g.m_vecDeviceEvents.push_back(std::move(node));
		}
		ReportStatus(SERVICE_RUNNING, NO_ERROR, 0);
		return NO_ERROR;
	}

	ReportStatus(SERVICE_RUNNING, NO_ERROR, 0);
	return ERROR_CALL_NOT_IMPLEMENTED;
}

bool DispatchService(const ServiceConfig& config)
{
	Globals& g = G();
	g.m_Config = config;
	const std::wstring service_name = BuildServiceName(g.m_Config);
	SERVICE_TABLE_ENTRYW table[] = {
		{const_cast<LPWSTR>(service_name.c_str()), &ServiceMainEntry},
		{nullptr, nullptr},
	};

	EV_LOG_INFO(L"StartServiceCtrlDispatcher %S ", service_name.c_str());
	if (!::StartServiceCtrlDispatcherW(table)) {
		const DWORD dwErr = ::GetLastError();

		if (dwErr == ERROR_CALL_NOT_IMPLEMENTED || dwErr == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
			LPWSTR pArgv[1] = {const_cast<LPWSTR>(service_name.c_str())};
			ServiceMainEntry(1, pArgv);
			return true;
		}
		return false;
	}
	return true;
}

int RunForeground(const ServiceConfig& config)
{

	Globals& g = G();
	g.m_Config = config;
	const std::wstring service_name = BuildServiceName(g.m_Config);
	LPWSTR pArgv[1] = {const_cast<LPWSTR>(service_name.c_str())};
	ServiceMainEntry(1, pArgv);
	return 0;
}

bool IsElevated()
{
	HANDLE hToken = nullptr;
	if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
		return false;
	}
	UniqueHandle guard(hToken);
	TOKEN_ELEVATION elevation{};
	DWORD dwReturned = 0;
	if (!::GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation),
							   &dwReturned))
	{
		return false;
	}
	return elevation.TokenIsElevated != 0;
}

bool RelaunchAsAdmin(const std::wstring& refArguments, DWORD* dwPError)
{
	if (dwPError) {
		*dwPError = 0;
	}
	wchar_t wszAryExePath[MAX_PATH * 2] = {};
	const DWORD dwLength =
		::GetModuleFileNameW(nullptr, wszAryExePath, static_cast<DWORD>(std::size(wszAryExePath)));
	if (dwLength == 0 || dwLength >= std::size(wszAryExePath)) {
		if (dwPError) {
			*dwPError = ERROR_INSUFFICIENT_BUFFER;
		}
		return false;
	}

	SHELLEXECUTEINFOW sei{};
	sei.cbSize = sizeof(sei);
	sei.fMask = SEE_MASK_FLAG_NO_UI;
	sei.lpVerb = L"runas";
	sei.lpFile = wszAryExePath;
	sei.lpParameters = refArguments.empty() ? nullptr : refArguments.c_str();
	sei.nShow = SW_SHOWNORMAL;
	if (!::ShellExecuteExW(&sei)) {
		const DWORD dwCode = ::GetLastError();
		EV_LOG_ERROR(L"Failed to run as administrator %u", dwCode);
		if (dwPError) {
			*dwPError = dwCode;
		}
		return false;
	}
	if (sei.hProcess) {
		::CloseHandle(sei.hProcess);
	}
	return true;
}

}
