#include "ev/ui_debug.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "gdiplus.lib")

#include "ui_debug_commands.inc"

namespace ev::ui::debug {
namespace {

constexpr UINT kUiDebugMsg = WM_APP + 0x2D0;
constexpr uint16_t kDefaultPort = 17891;

HWND g_main = nullptr;
std::thread g_thread;
std::atomic<bool> g_running{false};
SOCKET g_listen = INVALID_SOCKET;
uint16_t g_port = 0;
std::wstring g_token;
std::wstring g_audit_path;
std::atomic<unsigned long long> g_seq{0};
std::atomic<unsigned long long> g_errors{0};
std::string g_lastError;
std::mutex g_mu;

std::string U8(const wchar_t* p, int n = -1)
{
	if (!p) {
		return std::string();
	}
	const int len = n < 0 ? static_cast<int>(std::wcslen(p)) : n;
	if (len <= 0) {
		return std::string();
	}
	int need = ::WideCharToMultiByte(CP_UTF8, 0, p, len, nullptr, 0, nullptr, nullptr);
	if (need <= 0) {
		return std::string();
	}
	std::string out(static_cast<size_t>(need), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, p, len, out.data(), need, nullptr, nullptr);
	return out;
}
std::wstring W(const std::string& s)
{
	if (s.empty()) {
		return std::wstring();
	}
	int need = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring out(static_cast<size_t>(need > 0 ? need : 0), L'\0');
	if (need > 0) {
		::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), need);
	}
	return out;
}
std::string Jesc(const std::string& s)
{
	std::string o;
	o.reserve(s.size() + 8);
	for (unsigned char c : s) {
		switch (c) {
		case '"':
			o += "\\\"";
			break;
		case '\\':
			o += "\\\\";
			break;
		case '\n':
			o += "\\n";
			break;
		case '\r':
			o += "\\r";
			break;
		case '\t':
			o += "\\t";
			break;
		default:
			if (c < 0x20) {
				char b[8];
				std::snprintf(b, sizeof(b), "\\u%04x", c);
				o += b;
			} else {
				o += static_cast<char>(c);
			}
		}
	}
	return o;
}
std::string Js(const std::string& s)
{
	return "\"" + Jesc(s) + "\"";
}
std::string Jw(const wchar_t* s)
{
	return Js(U8(s));
}
std::string Fmt(const char* fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return std::string(buf);
}

struct Ctx {
	std::string method;
	std::string path;
	std::map<std::string, std::string> q;
	std::string accept;
	bool raw = false;
	std::string contentType;
	std::string rawBody;
	std::atomic<bool> uiDone{false};
	std::string uiOut;
	bool ok = true;
	int status = 200;
	std::string err;
	std::string out;
	std::string hint;
	unsigned long long id = 0;
	std::string Param(const char* k, const char* def = "") const
	{
		auto it = q.find(k);
		return it == q.end() ? std::string(def) : it->second;
	}
	int ParamInt(const char* k, int def = 0) const
	{
		auto v = Param(k);
		return v.empty() ? def : std::atoi(v.c_str());
	}
};
void Fail(Ctx& c, int st, const char* code, const std::string& msg, const std::string& hint)
{
	c.ok = false;
	c.status = st;
	c.err = code;
	c.out = msg;

	c.hint =
		hint.empty()
			? std::string("GET /routes lists all endpoints. Common parameter examples: addr=win/main, "
						  "win/main/ctrl/id/10020, cmd=40012. When a parameter is wrong, follow the hint on each endpoint.")
			: hint;
}
void Ok(Ctx& c, const std::string& json)
{
	c.ok = true;
	c.status = 200;
	c.out = json;
}

LRESULT CALLBACK SubclassProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR)
{
	if (msg == kUiDebugMsg) {
		auto* fn = reinterpret_cast<std::function<void()>*>(l);
		if (fn) {
			try {
				(*fn)();
			} catch (...) {
			}
		}
		return 0;
	}
	return ::DefSubclassProc(h, msg, w, l);
}
bool RunUi(const std::function<void()>& fn, DWORD dwTimeoutMs = 60000)
{
	if (!g_main || !::IsWindow(g_main)) {
		return false;
	}
	std::function<void()> local = fn;
	DWORD_PTR r = 0;
	::SendMessageTimeoutW(g_main, kUiDebugMsg, 0, reinterpret_cast<LPARAM>(&local),
						  SMTO_ABORTIFHUNG | SMTO_BLOCK, dwTimeoutMs, &r);
	return true;
}

std::string RectJson(RECT r)
{
	return Fmt("{\"l\":%ld,\"t\":%ld,\"r\":%ld,\"b\":%ld,\"w\":%ld,\"h\":%ld}", r.left, r.top,
			   r.right, r.bottom, r.right - r.left, r.bottom - r.top);
}

std::vector<HWND> TopWindows()
{
	std::vector<HWND> out;
	const DWORD dwPid = ::GetCurrentProcessId();
	::EnumWindows(
		[](HWND h, LPARAM l) -> BOOL {
			DWORD dwP = 0;
			::GetWindowThreadProcessId(h, &dwP);
			if (dwP == ::GetCurrentProcessId()) {
				reinterpret_cast<std::vector<HWND>*>(l)->push_back(h);
			}
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&out));
	(void)dwPid;
	return out;
}
bool NoiseClass(const std::wstring& c)
{
	return c == L"tooltips_class32"
		|| c == L"IME"
		|| c == L"MSCTFIME UI"
		|| c == L"ComboLBox"
		|| c == L"EVERYTHING_TASKBAR_NOTIFICATION"
		|| c == L"WorkerW";
}
std::wstring ClassOf(HWND h)
{
	wchar_t b[256] = {};
	::GetClassNameW(h, b, 256);
	return b;
}
std::wstring TitleOf(HWND h)
{
	wchar_t b[512] = {};
	::GetWindowTextW(h, b, 512);
	return b;
}

struct Target {
	HWND hwnd = nullptr;
	std::string error;
};
Target Resolve(const std::string& addr)
{
	Target t;
	if (addr.empty() || addr == "win/main") {
		t.hwnd = g_main;
		if (!g_main) {
			t.error = "main window unavailable";
		}
		return t;
	}
	if (addr.rfind("win/", 0) == 0 && addr.find("/ctrl/") == std::string::npos) {
		const std::wstring spec = W(addr.substr(4));
		for (HWND h : TopWindows()) {
			if (NoiseClass(ClassOf(h))) {
				continue;
			}
			if (ClassOf(h) == spec || TitleOf(h).find(spec) != std::wstring::npos) {
				t.hwnd = h;
				return t;
			}
		}
		t.error = "window not found: " + addr;
		return t;
	}

	if (addr.rfind("ctrl/", 0) != 0) {
		const size_t idp = addr.rfind("/id/");
		const size_t txp = addr.rfind("/text/");
		const size_t pos = (idp != std::string::npos) ? idp : txp;
		if (pos != std::string::npos) {
			std::string anc = addr.substr(0, pos);
			if (anc.size() > 5 && anc.compare(anc.size() - 5, std::string::npos, "/ctrl") == 0) {
				anc.resize(anc.size() - 5);
			}
			Target bt = Resolve(anc);
			if (!bt.hwnd) {
				t.error = bt.error;
				return t;
			}
			if (idp != std::string::npos) {
				t.hwnd = ::GetDlgItem(bt.hwnd, std::atoi(addr.c_str() + pos + 4));
			} else {
				const std::wstring want = W(addr.substr(pos + 6));
				struct Q3 {
					const std::wstring* w;
					HWND h;
				};
				Q3 q{&want, nullptr};
				::EnumChildWindows(
					bt.hwnd,
					[](HWND k, LPARAM l) -> BOOL {
						auto* q = reinterpret_cast<Q3*>(l);
						wchar_t tx[512] = {};
						::GetWindowTextW(k, tx, 512);
						if (std::wstring(tx).find(*q->w) != std::wstring::npos) {
							q->h = k;
							return FALSE;
						}
						return TRUE;
					},
					reinterpret_cast<LPARAM>(&q));
				t.hwnd = q.h;
			}
			if (!t.hwnd) {
				t.error = "control not found: " + addr;
			}
			return t;
		}
	}
	if (addr.rfind("ctrl/", 0) == 0) {
		const std::string rest = addr.substr(5);
		const size_t idp = rest.rfind("/id/");
		const size_t txp = rest.rfind("/text/");
		HWND top = g_main;
		int id = 0;
		std::string text_key;
		if (idp == std::string::npos && txp == std::string::npos) {
			id = std::atoi(rest.c_str());
		} else {
			const size_t pos = (idp != std::string::npos) ? idp : txp;
			Target bt = Resolve(rest.substr(0, pos));
			if (!bt.hwnd) {
				t.error = bt.error;
				return t;
			}
			top = bt.hwnd;
			if (idp != std::string::npos) {
				id = std::atoi(rest.c_str() + idp + 4);
			} else {
				text_key = rest.substr(pos + 6);
			}
		}
		if (text_key.empty()) {
			t.hwnd = ::GetDlgItem(top, id);
		} else {
			const std::wstring want = W(text_key);
			struct Q2 {
				const std::wstring* w;
				HWND h;
			};
			Q2 q{&want, nullptr};
			::EnumChildWindows(
				top,
				[](HWND k, LPARAM l) -> BOOL {
					auto* q = reinterpret_cast<Q2*>(l);
					wchar_t tx[512] = {};
					::GetWindowTextW(k, tx, 512);
					if (std::wstring(tx).find(*q->w) != std::wstring::npos) {
						q->h = k;
						return FALSE;
					}
					return TRUE;
				},
				reinterpret_cast<LPARAM>(&q));
			t.hwnd = q.h;
		}
		if (!t.hwnd) {
			t.error = "control not found: " + addr;
		}
		return t;
	}
	if (addr.rfind("dlg/", 0) == 0) {
		const std::wstring spec = W(addr.substr(4));
		for (HWND h : TopWindows()) {
			if (ClassOf(h) == L"#32770"
				&& (spec.empty()
				|| TitleOf(h).find(spec) != std::wstring::npos))
			{
				t.hwnd = h;
				return t;
			}
		}
		t.error = "dialog not found: " + addr;
		return t;
	}
	t.error = "unsupported address: " + addr;
	return t;
}

std::string StateJson(HWND h, const std::string& addr)
{
	RECT wr{};
	::GetWindowRect(h, &wr);
	RECT cr{};
	::GetClientRect(h, &cr);
	const std::wstring cls = ClassOf(h);
	std::string o = "{";
	o += "\"addr\":" + Js(addr);
	o += ",\"hwnd\":\"" +
		 Fmt("0x%llx", static_cast<unsigned long long>(reinterpret_cast<unsigned long long>(h))) +
		 "\"";
	o += ",\"class\":" + Jw(cls.c_str());
	o += ",\"id\":" + std::to_string(::GetDlgCtrlID(h));
	o += ",\"text\":" + Jw(TitleOf(h).c_str());
	o += ",\"rect\":" + RectJson(wr);
	o += ",\"client\":" + RectJson(cr);
	o += ",\"coord\":\"screen\"";
	o += ",\"visible\":" + std::string(::IsWindowVisible(h) ? "true" : "false");
	o += ",\"enabled\":" + std::string(::IsWindowEnabled(h) ? "true" : "false");
	o += ",\"focused\":" + std::string(::GetFocus() == h ? "true" : "false");
	if (cls == L"SysListView32") {
		o += ",\"item_count\":" +
			 std::to_string(static_cast<int>(::SendMessageW(h, LVM_GETITEMCOUNT, 0, 0)));
	}
	if (cls == L"SysHeader32") {
		o += ",\"item_count\":" +
			 std::to_string(static_cast<int>(::SendMessageW(h, HDM_GETITEMCOUNT, 0, 0)));
	}
	if (cls == L"SysTabControl32") {
		o += ",\"item_count\":" +
			 std::to_string(static_cast<int>(::SendMessageW(h, TCM_GETITEMCOUNT, 0, 0)));
	}
	if (cls == L"ComboBox") {
		o += ",\"item_count\":" +
			 std::to_string(static_cast<int>(::SendMessageW(h, CB_GETCOUNT, 0, 0)));
	}
	if (cls == L"Button") {
		o += ",\"checked\":" +
			 std::to_string(static_cast<int>(::SendMessageW(h, BM_GETCHECK, 0, 0)));
	}
	o += "}";
	return o;
}

bool RequireTarget(Ctx& c, Target& t)
{
	const std::string addr = c.Param("addr");
	if (addr.empty()) {
		Fail(c, 400, "E_BAD_REQUEST", "missing parameter addr",
			 "Example: addr=win/main, addr=win/main/ctrl/id/10020, addr=dlg/About Everything; "
			 "GET /ui/inventory lists every addressable object");
		return false;
	}
	t = Resolve(addr);
	if (!t.hwnd) {
		Fail(c, 404, "E_NOT_FOUND", t.error,
			 "Check that addr is in the /ui/inventory list; for nested controls use <window address>/ctrl/id/<control ID>, "
			 "for example win/main/ctrl/id/10020 (result list), win/main/ctrl/id/10007 (search box)");
		return false;
	}
	return true;
}

using Handler = void (*)(Ctx&);
struct Route {
	const char* method;
	const char* path;
	const char* kind;
	Handler fn;
	const char* desc;
};

void H_Health(Ctx& c)
{
	Ok(c, std::string("{\"status\":") + (g_running.load() ? "\"healthy\"" : "\"unhealthy\"") +
			  ",\"port\":" + std::to_string(g_port) +
			  ",\"errors\":" + std::to_string(g_errors.load()) + "}");
}
void H_Routes(Ctx& c);
void H_State(Ctx& c)
{
	std::lock_guard<std::mutex> l(g_mu);
	Ok(c, Fmt("{\"running\":%s,\"port\":%d,\"requests\":%llu,\"errors\":%llu,\"last_error\":%s}",
			  g_running.load() ? "true" : "false", static_cast<int>(g_port),
			  static_cast<unsigned long long>(g_seq.load()),
			  static_cast<unsigned long long>(g_errors.load()), Js(g_lastError).c_str()));
}
void H_Permissions(Ctx& c)
{
	Ok(c, std::string("{\"token_required\":") + (g_token.empty() ? "false" : "true") +
			  ",\"levels\":[\"read\",\"write\",\"execute\"],\"execute_enabled\":false}");
}
void H_WindowList(Ctx& c)
{
	std::string arr = "[";
	bool first = true;
	for (HWND h : TopWindows()) {
		if (NoiseClass(ClassOf(h))) {
			continue;
		}
		if (!first) {
			arr += ",";
		}
		first = false;
		arr += StateJson(h, "win/" + U8(ClassOf(h).c_str()));
	}
	arr += "]";
	Ok(c, "{\"windows\":" + arr + "}");
}
void H_UiInventory(Ctx& c)
{
	std::string arr = "[";
	bool first = true;
	for (HWND h : TopWindows()) {
		if (NoiseClass(ClassOf(h))) {
			continue;
		}
		const std::string top = (h == g_main) ? "win/main" : "win/" + U8(ClassOf(h).c_str());
		if (!first) {
			arr += ",";
		}
		first = false;
		arr += StateJson(h, top);
		std::vector<HWND> kids;
		::EnumChildWindows(
			h,
			[](HWND k, LPARAM l) -> BOOL {
				reinterpret_cast<std::vector<HWND>*>(l)->push_back(k);
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&kids));
		for (HWND k : kids) {
			const int id = ::GetDlgCtrlID(k);
			if (id == 0) {
				continue;
			}
			arr += ",";
			arr += StateJson(k, top + "/ctrl/id/" + std::to_string(id));
		}
	}
	arr += "]";
	Ok(c, "{\"objects\":" + arr + "}");
}
void H_UiState(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	std::string out;
	RunUi([&]() { out = StateJson(t.hwnd, c.Param("addr")); });
	Ok(c, out);
}
void H_UiValue(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	std::wstring v;
	RunUi([&]() {
		wchar_t b[4096] = {};
		::SendMessageW(t.hwnd, WM_GETTEXT, 4096, reinterpret_cast<LPARAM>(b));
		v = b;
	});
	Ok(c, "{\"found\":true,\"value\":" + Js(U8(v.c_str())) + "}");
}
void H_UiItems(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	const int offset = c.ParamInt("offset", 0);
	int limit = c.ParamInt("limit", 100);
	if (offset < 0 || limit < 0) {
		Fail(
			c, 400, "E_BAD_REQUEST", "offset/limit must be non-negative integers",
			"Example: GET /ui/items?addr=win/main/ctrl/id/10020&offset=0&limit=100 (limit 1000, pagination supported)");
		return;
	}
	if (limit > 1000) {
		limit = 1000;
	}
	std::string arr;
	RunUi([&]() {
		const std::wstring cls = ClassOf(t.hwnd);
		std::string out = "[";
		bool first = true;
		auto add = [&](int i, const wchar_t* txt) {
			if (!first) {
				out += ",";
			}
			first = false;
			out += Fmt("{\"index\":%d,\"text\":%s}", i, Jw(txt).c_str());
		};
		if (cls == L"SysListView32") {
			const int n = static_cast<int>(::SendMessageW(t.hwnd, LVM_GETITEMCOUNT, 0, 0));
			for (int i = offset; i < n && i < offset + limit; ++i) {
				wchar_t b[1024] = {};
				LVITEMW it{};
				it.iSubItem = 0;
				it.pszText = b;
				it.cchTextMax = 1024;
				::SendMessageW(t.hwnd, LVM_GETITEMTEXTW, static_cast<WPARAM>(i),
							   reinterpret_cast<LPARAM>(&it));
				add(i, b);
			}
		} else if (cls == L"ComboBox" || cls == L"ListBox") {
			const UINT cntMsg = cls == L"ComboBox" ? CB_GETCOUNT : LB_GETCOUNT;
			const UINT getMsg = cls == L"ComboBox" ? CB_GETLBTEXT : LB_GETTEXT;
			const int n = static_cast<int>(::SendMessageW(t.hwnd, cntMsg, 0, 0));
			for (int i = offset; i < n && i < offset + limit; ++i) {
				wchar_t b[1024] = {};
				::SendMessageW(t.hwnd, getMsg, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(b));
				add(i, b);
			}
		} else if (cls == L"SysTabControl32") {
			const int n = static_cast<int>(::SendMessageW(t.hwnd, TCM_GETITEMCOUNT, 0, 0));
			for (int i = offset; i < n && i < offset + limit; ++i) {
				wchar_t b[512] = {};
				TCITEMW it{};
				it.mask = TCIF_TEXT;
				it.pszText = b;
				it.cchTextMax = 512;
				::SendMessageW(t.hwnd, TCM_GETITEMW, static_cast<WPARAM>(i),
							   reinterpret_cast<LPARAM>(&it));
				add(i, b);
			}
		}
		out += "]";
		arr = out;
	});
	Ok(c, "{\"items\":" + arr + "}");
}

void H_UiSet(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	if (c.q.find("value") == c.q.end()) {
		Fail(c, 400, "E_BAD_REQUEST", "missing parameter value",
			 "Example: POST /ui/set?addr=win/main/ctrl/id/10007&value=test (write to the search box)");
		return;
	}
	const std::wstring val = W(c.Param("value"));
	std::wstring before, after;
	RunUi([&]() {
		wchar_t b[4096] = {};
		::SendMessageW(t.hwnd, WM_GETTEXT, 4096, reinterpret_cast<LPARAM>(b));
		before = b;
		::SendMessageW(t.hwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(val.c_str()));
		wchar_t a[4096] = {};
		::SendMessageW(t.hwnd, WM_GETTEXT, 4096, reinterpret_cast<LPARAM>(a));
		after = a;
	});
	Ok(c, "{\"before\":" + Js(U8(before.c_str())) + ",\"after\":" + Js(U8(after.c_str())) + "}");
}
void H_UiCheck(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	if (c.q.find("state") == c.q.end()) {
		Fail(
			c, 400, "E_BAD_REQUEST", "missing parameter state",
			"Example: POST /ui/check?addr=win/main/ctrl/id/1001&state=1 (0=unchecked/1=checked/2=indeterminate)");
		return;
	}
	const int want = c.ParamInt("state", 1);
	if (want < 0 || want > 2) {
		Fail(c, 400, "E_BAD_REQUEST", "state must be 0/1/2",
			 "0=unchecked, 1=checked, 2=indeterminate; example: POST /ui/check?addr=...&state=1");
		return;
	}
	int before = 0;
	RunUi([&]() {
		before = static_cast<int>(::SendMessageW(t.hwnd, BM_GETCHECK, 0, 0));
		::SendMessageW(t.hwnd, BM_SETCHECK, static_cast<WPARAM>(want), 0);
	});
	Ok(c, Fmt("{\"before\":%d,\"after\":%d}", before, want));
}
void H_UiClick(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	RunUi([&]() { ::SendMessageW(t.hwnd, BM_CLICK, 0, 0); });
	Ok(c, "{\"accepted\":true}");
}
void H_UiSelect(Ctx& c)
{
	Target t;
	if (!RequireTarget(c, t)) {
		return;
	}
	const int index = c.ParamInt("index", -1);
	const std::wstring text = W(c.Param("text"));
	if (index < 0 && text.empty()) {
		Fail(c, 400, "E_BAD_REQUEST", "missing parameter index or text",
			 "Example: POST /ui/select?addr=win/main/ctrl/id/10020&index=0 (first row of the result list)");
		return;
	}
	int before = -1, after = -1;
	RunUi([&]() {
		const std::wstring cls = ClassOf(t.hwnd);
		if (cls == L"ComboBox") {
			before = static_cast<int>(::SendMessageW(t.hwnd, CB_GETCURSEL, 0, 0));
			if (index >= 0) {
				::SendMessageW(t.hwnd, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
			} else if (!text.empty()) {
				::SendMessageW(t.hwnd, CB_SELECTSTRING, static_cast<WPARAM>(-1),
							   reinterpret_cast<LPARAM>(text.c_str()));
			}
			after = static_cast<int>(::SendMessageW(t.hwnd, CB_GETCURSEL, 0, 0));
		} else if (cls == L"SysListView32" && index >= 0) {
			LVITEMW it{};
			it.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
			it.state = it.stateMask;
			::SendMessageW(t.hwnd, LVM_SETITEMSTATE, static_cast<WPARAM>(index),
						   reinterpret_cast<LPARAM>(&it));
			after = index;
		}
	});
	Ok(c, Fmt("{\"before\":%d,\"after\":%d}", before, after));
}
void H_CommandList(Ctx& c)
{
	std::string arr = "[";
	for (unsigned i = 0; i < kDebugCommandCount; ++i) {
		if (i) {
			arr += ",";
		}
		arr += Fmt("{\"id\":%d,\"name\":%s,\"text\":%s}", kDebugCommands[i].id,
				   Jw(kDebugCommands[i].name).c_str(), Jw(kDebugCommands[i].menu_text).c_str());
	}
	arr += "]";
	Ok(c, "{\"count\":" + std::to_string(kDebugCommandCount) + ",\"commands\":" + arr + "}");
}
void H_CommandRun(Ctx& c)
{
	const int cmd = c.ParamInt("cmd", 0);
	if (cmd == 0) {
		Fail(c, 400, "E_BAD_REQUEST", "missing/invalid cmd", "POST /command/run?cmd=40074");
		return;
	}
	bool defined = false;
	for (unsigned i = 0; i < kDebugCommandCount; ++i) {
		if (kDebugCommands[i].id == cmd) {
			defined = true;
			break;
		}
	}
	if (!defined) {
		Fail(
			c, 404, "E_NOT_FOUND", Fmt("undefined command ID: %d", cmd),
			"cmd must be one of the 241 IDs from GET /command/list; examples: cmd=40012 (Export...), cmd=40035 (View > Filters)");
		return;
	}
	RunUi([&]() {
		if (g_main) {
			::PostMessageW(g_main, WM_COMMAND, static_cast<WPARAM>(cmd), 0);
		}
	});
	Ok(c, Fmt("{\"accepted\":true,\"dispatched\":true,\"cmd\":%d}", cmd));
}
void H_ListState(Ctx& c)
{
	std::string out;
	RunUi([&]() {
		HWND lv = g_main ? ::GetDlgItem(g_main, 10020) : nullptr;
		if (!lv) {
			return;
		}
		HWND hdr = reinterpret_cast<HWND>(::SendMessageW(lv, LVM_GETHEADER, 0, 0));
		wchar_t search[1024] = {};
		HWND se = g_main ? ::GetDlgItem(g_main, 10007) : nullptr;
		if (se) {
			::GetWindowTextW(se, search, 1024);
		}
		out = Fmt("{\"count\":%d,\"selected\":%d,\"columns\":%d,\"search\":%s}",
				  static_cast<int>(::SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0)),
				  static_cast<int>(
					  ::SendMessageW(lv, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED)),
				  hdr ? static_cast<int>(::SendMessageW(hdr, HDM_GETITEMCOUNT, 0, 0)) : 0,
				  Jw(search).c_str());
	});
	if (out.empty()) {
		Fail(c, 503, "E_BUSY", "result list is unavailable", "POST /app/state or wait until the index is ready");
		return;
	}
	Ok(c, out);
}
void H_ListRows(Ctx& c)
{
	const int offset = c.ParamInt("offset", 0);
	int limit = c.ParamInt("limit", 100);
	if (offset < 0 || limit < 0) {
		Fail(c, 400, "E_BAD_REQUEST", "offset/limit must be non-negative integers",
			 "Example: GET /list/rows?offset=0&limit=100 (limit up to 10000)");
		return;
	}
	if (limit > 10000) {
		limit = 10000;
	}
	std::string out;
	RunUi([&]() {
		HWND lv = g_main ? ::GetDlgItem(g_main, 10020) : nullptr;
		if (!lv) {
			return;
		}
		const int count = static_cast<int>(::SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0));
		std::string arr = "[";
		for (int i = offset; i < count && i < offset + limit; ++i) {
			wchar_t b[1024] = {};
			LVITEMW it{};
			it.iSubItem = 0;
			it.pszText = b;
			it.cchTextMax = 1024;
			::SendMessageW(lv, LVM_GETITEMTEXTW, static_cast<WPARAM>(i),
						   reinterpret_cast<LPARAM>(&it));
			if (i != offset) {
				arr += ",";
			}
			arr += Fmt("{\"index\":%d,\"cells\":[%s]}", i, Jw(b).c_str());
		}
		arr += "]";
		out = "{\"total\":" + std::to_string(count) + ",\"rows\":" + arr + "}";
	});
	if (out.empty()) {
		Fail(c, 503, "E_BUSY", "result list is unavailable", "POST /app/state");
		return;
	}
	Ok(c, out);
}
void H_CaptureWindow(Ctx& c)
{
	Target t = Resolve(c.Param("addr"));
	if (!t.hwnd) {
		Fail(c, 404, "E_NOT_FOUND", t.error, "GET /window/list");
		return;
	}
	const std::string path = c.Param("path");
	if (path.empty()) {
		Fail(c, 400, "E_BAD_REQUEST", "missing path",
			 "POST /capture/window?addr=win/main&path=C:/evout/dbg/shot.png");
		return;
	}

	{
		const std::wstring wp = W(path);
		const size_t sep = wp.find_last_of(L"\\/");
		if (sep != std::wstring::npos) {
			::CreateDirectoryW(wp.substr(0, sep).c_str(), nullptr);
		}
	}
	RECT r{};
	::GetWindowRect(t.hwnd, &r);
	const int w = r.right - r.left, h = r.bottom - r.top;
	if (w <= 0 || h <= 0) {
		Fail(c, 500, "E_INTERNAL", "invalid window size", "make sure the window is shown");
		return;
	}
	HDC screen = ::GetDC(nullptr);
	HDC mem = ::CreateCompatibleDC(screen);
	HBITMAP bmp = ::CreateCompatibleBitmap(screen, w, h);
	HGDIOBJ old = ::SelectObject(mem, bmp);
	BOOL grabbed = ::PrintWindow(t.hwnd, mem, 2);
	if (!grabbed) {
		grabbed = ::BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY);
	}
	::SelectObject(mem, old);
	::DeleteDC(mem);
	::ReleaseDC(nullptr, screen);
	bool saved = false;
	if (grabbed) {
		static ULONG_PTR s_gdip = 0;
		if (s_gdip == 0) {
			Gdiplus::GdiplusStartupInput gi{};
			Gdiplus::GdiplusStartup(&s_gdip, &gi, nullptr);
		}
		UINT num = 0, size = 0;
		Gdiplus::GetImageEncodersSize(&num, &size);
		CLSID clsid{};
		if (size) {
			auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(malloc(size));
			if (codecs) {
				Gdiplus::GetImageEncoders(num, size, codecs);
				for (UINT i = 0; i < num; ++i) {
					if (::wcscmp(codecs[i].MimeType, L"image/png") == 0) {
						clsid = codecs[i].Clsid;
						break;
					}
				}
				free(codecs);
			}
			Gdiplus::Bitmap bitmap(bmp, nullptr);
			saved = bitmap.Save(W(path).c_str(), &clsid, nullptr) == Gdiplus::Ok;
		}
	}
	::DeleteObject(bmp);
	if (!saved) {
		Fail(c, 500, "E_INTERNAL", "screenshot failed", "make sure the target window is visible and the path is writable");
		return;
	}
	Ok(c, Fmt("{\"path\":%s,\"width\":%d,\"height\":%d,\"method\":\"printwindow\"}",
			  Js(path).c_str(), w, h));
}
void H_AppState(Ctx& c)
{
	Ok(c, Fmt("{\"pid\":%lu,\"port\":%d,\"main\":\"0x%llx\"}",
			  static_cast<unsigned long>(::GetCurrentProcessId()), static_cast<int>(g_port),
			  static_cast<unsigned long long>(reinterpret_cast<unsigned long long>(g_main))));
}
const char* kDebugIndexHtml = R"HTML(<!doctype html>
<html lang="zh"><head><meta charset="utf-8">
<title>OpenSourceEverything build debug API</title>
<style>
body{font-family:"Segoe UI",Consolas,sans-serif;margin:24px;color:#222;background:#fff}
h2{margin:0 0 6px}p.sub{color:#666;margin:0 0 16px;font-size:13px}
table{border-collapse:collapse;width:100%;margin-top:8px}
th,td{border:1px solid #ddd;padding:6px 8px;text-align:left;font-size:13px;vertical-align:top}
th{background:#f3f3f3}tr:nth-child(even) td{background:#fafafa}
code{background:#f6f8fa;padding:1px 5px;border-radius:3px}
.m{font-weight:600;width:70px}.get{color:#0a7d32}.post{color:#b35c00}.exe{color:#a0006a}
#stat{padding:8px 10px;background:#eef6ff;border:1px solid #cfe3ff;border-radius:4px;font-size:13px}
#try{margin:18px 0}#try input{font-family:Consolas,monospace;padding:4px}
#try select,#try button{padding:4px 8px}pre{background:#0f172a;color:#d6e2ff;padding:10px;border-radius:4px;min-height:20px;overflow:auto;font-size:12px}
</style></head><body>
<h2>OpenSourceEverything build debug API</h2>
<p id="stat">Loading...</p>
<h3>Try calls online (same-origin fetch, no CORS needed)</h3>
<div id="try">
  <select id="method"><option>GET</option><option>POST</option></select>
  <input id="path" size="56" value="/health">
  <button onclick="go()">Send</button>
  <pre id="out">—</pre>
</div>
<h3>All endpoints <span style="font-weight:normal;font-size:13px;color:#666" id="cnt"></span></h3>
<table id="tbl"><thead><tr><th>Method</th><th>Path (parameters)</th><th>Type</th><th>Description</th></tr></thead><tbody></tbody></table>
<p class="sub">Data source: <code>GET /routes</code>; the page refreshes the status every 5 seconds. Listens on 127.0.0.1 only.</p>
<script>
async function j(u,o){const r=await fetch(u,o||{cache:'no-store'});const t=await r.text();try{return JSON.parse(t)}catch(e){return {raw:t}}}
async function load(){
  try{
    const d=await j('/routes');const rows=(d.data&&d.data.routes)||[];
    const tb=document.querySelector('#tbl tbody');
    tb.innerHTML='';
    for(const r of rows){
      const tr=document.createElement('tr');
      const cls=r.method==='POST'?(r.kind==='execute'?'exe':'post'):'get';
      tr.innerHTML='<td class="m '+cls+'">'+r.method+'</td><td><code>'+r.path+'</code></td><td>'+r.kind+'</td><td>'+r.desc+'</td>';
      tb.appendChild(tr);
    }
    document.getElementById('cnt').textContent='('+rows.length+' items)';
    const h=await j('/health'),s=await j('/state');
    document.getElementById('stat').textContent='Status: '+((h.data||{}).status||'?')+' · Port '+((h.data||{}).port||'?')+' · Requests '+((s.data||{}).requests||0)+' · Errors '+((h.data||{}).errors||0)+' · PID '+(await j('/app/state')).data.pid;
  }catch(e){document.getElementById('stat').textContent='Load failed: '+e;}
}
async function go(){
  const p=document.getElementById('path').value;const m=document.getElementById('method').value;
  const out=document.getElementById('out');out.textContent='…';
  try{const r=await fetch(p,{method:m,cache:'no-store'});out.textContent=await r.text();}
  catch(e){out.textContent='ERR '+e;}
}
load();setInterval(load,5000);
</script></body></html>)HTML";
void H_Index(Ctx& c);
void H_Routes(Ctx& c);

const Route kRoutes[] = {
	{"GET", "/", "read", H_Index, "Debug page (browser HTML) / JSON summary"},
	{"GET", "/debug", "read", H_Index, "Debug page alias"},
	{"GET", "/health", "read", H_Health, "Health status"},
	{"GET", "/routes", "read", H_Routes, "Route table (single source of truth)"},
	{"GET", "/state", "read", H_State, "Service status"},
	{"GET", "/status", "read", H_State, "Service status (/state alias)"},
	{"GET", "/permissions", "read", H_Permissions, "Permission levels"},
	{"GET", "/window/list", "read", H_WindowList, "Top-level window list"},
	{"GET", "/ui/inventory", "read", H_UiInventory, "Addressable object list"},
	{"GET", "/ui/state", "read", H_UiState, "Control state"},
	{"GET", "/ui/value", "read", H_UiValue, "Control value"},
	{"GET", "/ui/items", "read", H_UiItems, "Enumerated items (paginated)"},
	{"POST", "/ui/set", "write", H_UiSet, "Write value"},
	{"POST", "/ui/check", "write", H_UiCheck, "Check"},
	{"POST", "/ui/select", "write", H_UiSelect, "Select item"},
	{"POST", "/ui/click", "write", H_UiClick, "Click/invoke"},
	{"GET", "/command/list", "read", H_CommandList, "List of 241 commands"},
	{"POST", "/command/run", "write", H_CommandRun, "Post WM_COMMAND"},
	{"GET", "/list/state", "read", H_ListState, "Result list state"},
	{"GET", "/list/rows", "read", H_ListRows, "Read result rows by page"},
	{"POST", "/capture/window", "write", H_CaptureWindow, "Window screenshot (PNG)"},
	{"GET", "/app/state", "read", H_AppState, "Application state"},
};
const unsigned kRouteCount = sizeof(kRoutes) / sizeof(kRoutes[0]);

void H_Index(Ctx& c)
{
	if (c.accept.find("text/html") != std::string::npos) {
		c.raw = true;
		c.ok = true;
		c.status = 200;
		c.contentType = "text/html; charset=utf-8";
		c.rawBody = kDebugIndexHtml;
		return;
	}
	Ok(c,
	   "{\"service\":\"OpenSourceEverything debug API\",\"endpoint_count\":" +
		   std::to_string(kRouteCount) +
		   ",\"routes\":\"/routes\",\"ui\":\"open http://127.0.0.1:<port>/ in a browser to see the HTML debug page\"}");
}

void H_Routes(Ctx& c)
{
	std::string arr = "[";
	for (unsigned i = 0; i < kRouteCount; ++i) {
		if (i) {
			arr += ",";
		}
		arr += Fmt("{\"method\":%s,\"path\":%s,\"kind\":%s,\"desc\":%s}",
				   Js(kRoutes[i].method).c_str(), Js(kRoutes[i].path).c_str(),
				   Js(kRoutes[i].kind).c_str(), Js(kRoutes[i].desc).c_str());
	}
	arr += "]";
	Ok(c, "{\"count\":" + std::to_string(kRouteCount) + ",\"routes\":" + arr + "}");
}

std::string DebugUrlDecode(const std::string& s)
{
	std::string o;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '%' && i + 2 < s.size()) {
			auto hx = [](char ch) -> int {
				if (ch >= '0' && ch <= '9') {
					return ch - '0';
				}
				if (ch >= 'a' && ch <= 'f') {
					return ch - 'a' + 10;
				}
				if (ch >= 'A' && ch <= 'F') {
					return ch - 'A' + 10;
				}
				return -1;
			};
			const int hi = hx(s[i + 1]), lo = hx(s[i + 2]);
			if (hi >= 0 && lo >= 0) {
				o += static_cast<char>((hi << 4) | lo);
				i += 2;
				continue;
			}
		}
		o += s[i] == '+' ? ' ' : s[i];
	}
	return o;
}
void ParseQuery(const std::string& qs, std::map<std::string, std::string>& out)
{
	size_t pos = 0;
	while (pos < qs.size()) {
		size_t amp = qs.find('&', pos);
		const std::string pair =
			qs.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
		const size_t eq = pair.find('=');
		if (eq != std::string::npos) {
			out[DebugUrlDecode(pair.substr(0, eq))] = DebugUrlDecode(pair.substr(eq + 1));
		}
		pos = (amp == std::string::npos) ? qs.size() : amp + 1;
	}
}
void Audit(const Ctx& c)
{
	if (c.method != "POST") {
		return;
	}
	::CreateDirectoryW(L"C:\\evout", nullptr);
	g_audit_path = L"C:\\evout\\debug_audit.log";
	const std::string line = Fmt(
		"%llu\t%s\t%s\t%s\t%d\n", static_cast<unsigned long long>(::GetTickCount64()),
		c.method.c_str(), c.path.c_str(), c.q.empty() ? "" : c.q.begin()->first.c_str(), c.status);
	HANDLE h =
		::CreateFileW(g_audit_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
					  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h != INVALID_HANDLE_VALUE) {
		DWORD dwW = 0;
		::WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &dwW, nullptr);
		::CloseHandle(h);
	}
}
void SendAll(SOCKET s, const std::string& data)
{
	size_t sent = 0;
	int retries = 0;
	while (sent < data.size() && retries < 200) {
		const int chunk = static_cast<int>(std::min<size_t>(data.size() - sent, 8192));
		const int n = ::send(s, data.data() + sent, chunk, 0);
		if (n > 0) {
			sent += static_cast<size_t>(n);
			retries = 0;
			continue;
		}
		const int err = ::WSAGetLastError();
		if (err == WSAEWOULDBLOCK) {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			++retries;
			continue;
		}
		return;
	}
}
void HandleClient(SOCKET s)
{
	std::string raw;
	char buf[8192];
	int headerEnd = -1;
	while (raw.size() < 1048576) {
		const int n = ::recv(s, buf, sizeof(buf), 0);
		if (n <= 0) {
			return;
		}
		raw.append(buf, static_cast<size_t>(n));
		headerEnd = static_cast<int>(raw.find("\r\n\r\n"));
		if (headerEnd >= 0) {
			break;
		}
	}
	if (headerEnd < 0) {
		return;
	}
	const std::string head = raw.substr(0, static_cast<size_t>(headerEnd));
	size_t bodyLen = 0;
	const size_t clPos = head.find("Content-Length:");
	if (clPos != std::string::npos) {
		bodyLen = static_cast<size_t>(std::atoi(head.c_str() + clPos + 15));
	}
	while (raw.size() < static_cast<size_t>(headerEnd + 4) + bodyLen) {
		const int n = ::recv(s, buf, sizeof(buf), 0);
		if (n <= 0) {
			break;
		}
		raw.append(buf, static_cast<size_t>(n));
	}
	Ctx c;
	c.id = ++g_seq;
	const size_t sp1 = head.find(' ');
	const size_t sp2 = head.find(' ', sp1 + 1);
	if (sp1 == std::string::npos || sp2 == std::string::npos) {
		return;
	}
	c.method = head.substr(0, sp1);
	const std::string target = head.substr(sp1 + 1, sp2 - sp1 - 1);
	const size_t qp = target.find('?');
	c.path = qp == std::string::npos ? target : target.substr(0, qp);
	if (qp != std::string::npos) {
		ParseQuery(target.substr(qp + 1), c.q);
	}
	{
		const size_t ap = head.find("Accept:");
		if (ap != std::string::npos) {
			const size_t e = head.find("\r\n", ap);
			c.accept = head.substr(ap + 7, e == std::string::npos ? std::string::npos : e - ap - 7);
		}
	}
	bool done = false;
	if (!g_token.empty()) {
		std::string tok = c.Param("token");
		if (tok.empty()) {
			const size_t ap = head.find("Authorization:");
			if (ap != std::string::npos) {
				const size_t e = head.find("\r\n", ap);
				tok = head.substr(ap + 14, e - ap - 14);
				while (!tok.empty() && tok[0] == ' ') {
					tok.erase(tok.begin());
				}
			}
		}
		if (tok != U8(g_token.c_str())) {
			Fail(c, 403, "E_PERMISSION", "token missing or mismatched",
				 "add ?token=... to the request or use Authorization");
			done = true;
		}
	}
	if (!done) {
		bool pathExists = false;
		std::string allow;
		for (unsigned i = 0; i < kRouteCount; ++i) {
			if (c.path != kRoutes[i].path) {
				continue;
			}
			pathExists = true;
			if (!allow.empty()) {
				allow += ", ";
			}
			allow += kRoutes[i].method;
			if (c.method == kRoutes[i].method) {
				kRoutes[i].fn(c);
				done = true;
				break;
			}
		}
		if (!done) {
			if (pathExists) {
				Fail(c, 405, "E_METHOD", "method not allowed: " + c.method + " " + c.path,
					 "Allow: " + allow);
			} else {
				Fail(c, 404, "E_NOT_FOUND", "unknown route: " + c.path, "GET /routes to list all endpoints");
			}
		}
	}
	if (c.status >= 400) {
		g_errors.fetch_add(1);
	}
	{
		std::lock_guard<std::mutex> l(g_mu);
		if (c.status >= 400) {
			g_lastError = c.err + ": " + c.out;
		}
	}
	Audit(c);
	std::string body;
	std::string ctype = "application/json; charset=utf-8";
	if (c.raw) {
		body = c.rawBody;
		if (!c.contentType.empty()) {
			ctype = c.contentType;
		}
	} else {
		body = "{\"ok\":";
		body += c.ok ? "true" : "false";
		body += ",\"request_id\":\"r" + std::to_string(c.id) + "\"";
		if (c.ok) {
			body += ",\"data\":" + (c.out.empty() ? std::string("null") : c.out);
		} else {
			body +=
				",\"error\":" + Js(c.err) + ",\"message\":" + Js(c.out) + ",\"hint\":" + Js(c.hint);
		}
		body += "}";
	}
	std::string resp =
		"HTTP/1.1 " + std::to_string(c.status) + (c.status == 200 ? " OK" : " Error") + "\r\n";
	resp += "Content-Type: " + ctype + "\r\nConnection: close\r\n";
	resp += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
	SendAll(s, resp);
	::shutdown(s, SD_SEND);
}
void ServerLoop()
{
	while (g_running.load()) {
		sockaddr_in addr{};
		int len = sizeof(addr);
		SOCKET s = ::accept(g_listen, reinterpret_cast<sockaddr*>(&addr), &len);
		if (s == INVALID_SOCKET) {
			if (!g_running.load()) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			continue;
		}
		HandleClient(s);
		::closesocket(s);
	}
}

}

std::uint16_t Start(HWND main_hwnd, std::uint16_t port)
{
	if (g_running.load()) {
		return g_port;
	}
	if (port == 0) {
		port = kDefaultPort;
	}
	g_main = main_hwnd;
	wchar_t tok[512] = {};
	if (::GetEnvironmentVariableW(L"EV_DEBUG_TOKEN", tok, 512) > 0) {
		g_token = tok;
	}
	WSADATA wsa{};
	if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		return 0;
	}
	g_listen = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (g_listen == INVALID_SOCKET) {
		::WSACleanup();
		return 0;
	}
	int yes = 1;
	::setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes),
				 sizeof(yes));
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = ::htons(port);
	addr.sin_addr.s_addr = ::inet_addr("127.0.0.1");
	if (::bind(g_listen, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
		::closesocket(g_listen);
		g_listen = INVALID_SOCKET;
		::WSACleanup();
		return 0;
	}
	if (::listen(g_listen, 16) != 0) {
		::closesocket(g_listen);
		g_listen = INVALID_SOCKET;
		::WSACleanup();
		return 0;
	}
	::SetWindowSubclass(g_main, SubclassProc, 1, 0);
	g_port = port;
	g_running.store(true);
	g_thread = std::thread(ServerLoop);
	return g_port;
}

void Stop()
{
	if (!g_running.exchange(false)) {
		return;
	}
	if (g_listen != INVALID_SOCKET) {
		::closesocket(g_listen);
		g_listen = INVALID_SOCKET;
	}
	if (g_thread.joinable()) {
		g_thread.join();
	}
	if (g_main && ::IsWindow(g_main)) {
		::RemoveWindowSubclass(g_main, SubclassProc, 1);
	}
	::WSACleanup();
}

bool IsRunning()
{
	return g_running.load();
}

}
