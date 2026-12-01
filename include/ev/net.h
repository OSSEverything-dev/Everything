#pragma once
#ifndef NET_H1FF48249D70D6BD72C56F6348BC829CA
#define NET_H1FF48249D70D6BD72C56F6348BC829CA

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <winsock2.h>

#include "ev/common.h"
#include "ev/search.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace ev::index {
class Index;
}

namespace ev::net {

class Socket {
	public:
	Socket() noexcept = default;

	explicit Socket(SOCKET s) noexcept : m_Socket(s) {}

	~Socket() { close(); }

	Socket(const Socket&) = delete;
	Socket& operator=(const Socket&) = delete;

	Socket(Socket&& other) noexcept : m_Socket(other.release()) {}
	Socket& operator=(Socket&& other) noexcept
	{
		if (this != &other) {
			close();
			m_Socket = other.release();
		}
		return *this;
	}

	SOCKET get() const noexcept { return m_Socket; }

	bool IsValid() const noexcept { return m_Socket != INVALID_SOCKET; }

	SOCKET release() noexcept
	{
		const SOCKET s = m_Socket;
		m_Socket = INVALID_SOCKET;
		return s;
	}

	void close() noexcept
	{
		if (m_Socket != INVALID_SOCKET) {
			::closesocket(m_Socket);
			m_Socket = INVALID_SOCKET;
		}
	}

	bool ShutdownBoth() noexcept { return IsValid() && ::shutdown(m_Socket, SD_BOTH) == 0; }

	private:
	SOCKET m_Socket = INVALID_SOCKET;
};

struct HttpConfig {
	wstring bind_address = L"127.0.0.1";
	uint16_t port = 80;
	wstring username;
	wstring password;
	wstring server_name = L"Everything HTTP Server";
	size_t max_request_bytes = 8192;
	int io_timeout_ms = 30000;
	bool allow_port_fallback = false;

	wstring bindings;
	wstring home;
	wstring default_page;
	int items_per_page = 32;
	bool show_drive_labels = false;
	wstring strings;
	wstring header;

	wstring realm = L"Everything";
	bool keep_alive = true;

	bool logging_enabled = false;
	wstring log_file_name;
	uint32_t log_max_size = 4194304;
	uint32_t log_delta_size = 524288;
};

struct EtpConfig {
	wstring bind_address = L"127.0.0.1";
	uint16_t port = 21;
	wstring username;
	wstring password;
	wstring welcome_message = L"Welcome to Everything ETP/FTP";
	bool allow_download = true;
	bool etp_mode = true;
	wstring local_root;
	int io_timeout_ms = 60000;
	int data_timeout_ms = 15000;
	bool allow_port_fallback = true;

	bool logging_enabled = false;
	wstring log_file_name;

	uint32_t log_max_size = 4194304;
	uint32_t log_delta_size = 524288;
};

struct SearchRequest {
	search::Config config;
	search::SortSpec sort;
	size_t offset = 0;
	size_t count = 32;

	bool path_column = false;
	bool size_column = false;
	bool date_modified_column = false;
};

struct SearchResponse {
	uint64_t total = 0;
	vector<const search::FileEntry*> results;
};

class QueryService {
	public:
	virtual ~QueryService() = default;

	virtual bool Search(wstring_view query_text, const SearchRequest& request,
						SearchResponse& response, wstring* err) = 0;

	virtual const search::FileEntry* FindByPath(wstring_view path) const = 0;

	virtual bool ResolveLocalPath(const search::FileEntry& entry, wstring& local_path,
								  wstring* err) const = 0;

	virtual const search::FileIndex& GetIndex() const = 0;
};

class IndexQueryService final : public QueryService {
	public:
	explicit IndexQueryService(const search::FileIndex& index, wstring local_root = {});

	bool Search(wstring_view query_text, const SearchRequest& request, SearchResponse& response,
				wstring* err) override;
	const search::FileEntry* FindByPath(wstring_view path) const override;
	bool ResolveLocalPath(const search::FileEntry& entry, wstring& local_path,
						  wstring* err) const override;

	const search::FileIndex& GetIndex() const override { return *m_pIndex; }

	private:
	const search::FileIndex* m_pIndex;
	wstring m_wstrLocalRoot;
};

class HttpServer {
	public:
	HttpServer(HttpConfig config, QueryService& service);
	~HttpServer();

	HttpServer(const HttpServer&) = delete;
	HttpServer& operator=(const HttpServer&) = delete;

	bool Start(wstring* err);
	void Stop();
	bool IsRunning() const;
	uint16_t GetPort() const;

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
};

class EtpServer {
	public:
	EtpServer(EtpConfig config, QueryService& service);
	~EtpServer();

	EtpServer(const EtpServer&) = delete;
	EtpServer& operator=(const EtpServer&) = delete;

	bool Start(wstring* err);
	void Stop();
	bool IsRunning() const;
	uint16_t GetPort() const;

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
};

struct EtpQueryOptions {
	wstring search;
	wstring filter_search;
	bool match_case = false;
	bool whole_word = false;
	bool match_path = false;
	bool regex = false;
	bool match_diacritics = false;
	bool hide_empty_search_results = false;
	int sort_code = 0;
	int offset = 0;
	int count = 32;
	bool path_column = true;
	bool size_column = false;
	bool attributes_column = false;
	bool date_modified_column = false;
	bool date_created_column = false;
	bool file_list_filename_column = false;
	bool date_recently_changed_column = false;
};

struct EtpConnectionOptions {
	wstring host;
	uint16_t port = 21;
	wstring username = L"anonymous";
	wstring password;

	int link_type = 0;

	vector<wstring> rewrite_patterns;
	vector<wstring> rewrite_substitutions;
	DWORD dwTimeoutMs = 5000;
};

struct EtpQueryItem {
	wstring name;
	wstring path;
	bool is_folder = false;
	uint64_t size = 0;
	uint32_t attributes = 0;
	uint64_t date_modified = 0;
	uint64_t date_created = 0;
	wstring file_list_filename;
	uint64_t date_recently_changed = 0;

	wstring FullPath() const;
};

struct EtpQueryResult {
	uint32_t result_count = 0;
	vector<EtpQueryItem> items;
};

class EtpClient {
	public:
	EtpClient();
	~EtpClient();
	EtpClient(const EtpClient&) = delete;
	EtpClient& operator=(const EtpClient&) = delete;

	bool Connect(wstring_view host, uint16_t port, wstring* err, DWORD dwTimeoutMs = 5000);
	void Disconnect();
	bool IsConnected() const;
	bool Login(wstring_view user, wstring_view password, wstring* err);

	bool Connect(const EtpConnectionOptions& options, wstring* err);

	void SetRewriteRules(const vector<wstring>& refPatterns,
						 const vector<wstring>& refSubstitutions);
	wstring RewritePath(wstring_view path) const;

	wstring MakeLink(wstring_view remote_path) const;
	void SetLinkType(int link_type);
	int LinkType() const;

	bool Interrupt();

	bool Query(const EtpQueryOptions& options, EtpQueryResult* out, wstring* err);

	private:
	struct Impl;
	std::unique_ptr<Impl> m_pImpl;
};

int EtpSortCodeFromName(wstring_view name);

int SelfTest();

void SetSelfTestSink(std::function<void(const wstring&)> sink);

namespace detail {

bool EnsureWinsock(wstring* err);
bool SendAll(SOCKET socket, const void* data, size_t size);
bool RecvExact(SOCKET socket, void* data, size_t size);
bool RecvLine(SOCKET socket, std::string& line, size_t max_length);

int RecvSome(SOCKET socket, void* data, int size);
int RecvPeek(SOCKET socket, void* data, int size);
bool SetTimeout(SOCKET socket, int milliseconds);
bool ConnectWithTimeout(SOCKET socket, const sockaddr_in& address, int milliseconds);

std::string Base64Encode(std::string_view data);
bool Base64Decode(std::string_view text, std::string& out);

bool PercentDecode(std::string_view text, std::string& out);
bool UrlDecodeToWide(std::string_view text, wstring& out);
std::string PercentEncode(string_view utf8);

wstring Trim(wstring_view text);
wstring ToLowerAscii(wstring_view text);
std::string ToLowerAscii(std::string_view text);
vector<wstring> SplitArgs(wstring_view text, size_t max_args);

wstring NormalizeVirtualPath(wstring_view path);
bool HasParentTraversal(wstring_view path);
wstring ParentVirtualPath(wstring_view path);
wstring JoinVirtualPath(wstring_view base, wstring_view child);

}

namespace detail {
class AsyncAcceptWindow {
	public:
	AsyncAcceptWindow() = default;
	~AsyncAcceptWindow();
	AsyncAcceptWindow(const AsyncAcceptWindow&) = delete;
	AsyncAcceptWindow& operator=(const AsyncAcceptWindow&) = delete;
	bool Start(SOCKET listen_socket, const wchar_t* lpcwszClassName,
			   std::function<void()> on_accept, std::function<void(int, int)> on_event = {},
			   std::function<void(SOCKET, int, int)> on_client_event = {});

	bool RegisterClient(SOCKET client);
	void Stop();
	bool IsRunning() const;

	private:
	struct Impl;
	Impl* m_pImpl = nullptr;
};
}

}

#endif NET_H1FF48249D70D6BD72C56F6348BC829CA
