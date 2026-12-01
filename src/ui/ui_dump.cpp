#include <windows.h>
#include <commctrl.h>

#include <cstdio>
#include <string>
#include <vector>

#include "ev/ui.h"

namespace ev::ui {
namespace {

std::vector<std::wstring> g_vecstrActionLog;

std::string WideToUtf8(const std::wstring& wstrIn)
{
	if (wstrIn.empty()) {
		return std::string();
	}
	const int nCount = ::WideCharToMultiByte(
		CP_UTF8, 0, wstrIn.c_str(), static_cast<int>(wstrIn.size()), nullptr, 0, nullptr, nullptr);
	if (nCount <= 0) {
		return std::string();
	}
	std::string strOut(static_cast<size_t>(nCount), '\0');
	::WideCharToMultiByte(CP_UTF8, 0, wstrIn.c_str(), static_cast<int>(wstrIn.size()),
						  strOut.data(), nCount, nullptr, nullptr);
	return strOut;
}

std::string JsonEscape(const std::wstring& wstrIn)
{
	std::string strUtf8 = WideToUtf8(wstrIn);
	std::string strOut;
	strOut.reserve(strUtf8.size() + 8);
	for (unsigned char ch : strUtf8) {
		switch (ch) {
		case '"':
			strOut += "\\\"";
			break;
		case '\\':
			strOut += "\\\\";
			break;
		case '\n':
			strOut += "\\n";
			break;
		case '\r':
			strOut += "\\r";
			break;
		case '\t':
			strOut += "\\t";
			break;
		default:
			if (ch < 0x20) {
				char cAryBuf[8] = {};
				::wsprintfA(cAryBuf, "\\u%04x", ch);
				strOut += cAryBuf;
			} else {
				strOut += static_cast<char>(ch);
			}
		}
	}
	return "\"" + strOut + "\"";
}

std::wstring GetClassNameStr(HWND hWnd)
{
	wchar_t wszAryBuf[128] = {};
	::GetClassNameW(hWnd, wszAryBuf, static_cast<int>(std::size(wszAryBuf)));
	return wszAryBuf;
}

std::wstring GetWindowTextStr(HWND hWnd)
{
	const int nLen = ::GetWindowTextLengthW(hWnd);
	if (nLen <= 0) {
		return std::wstring();
	}
	std::wstring wstrBuf(static_cast<size_t>(nLen) + 1, L'\0');
	const int nGot = ::GetWindowTextW(hWnd, wstrBuf.data(), nLen + 1);
	wstrBuf.resize(nGot > 0 ? static_cast<size_t>(nGot) : 0);
	return wstrBuf;
}

std::string GetRectJson(HWND hWnd)
{
	RECT tagRect{};
	::GetWindowRect(hWnd, &tagRect);
	char cAryBuf[96] = {};
	::wsprintfA(cAryBuf, "[%d,%d,%d,%d]", static_cast<int>(tagRect.left),
				static_cast<int>(tagRect.top), static_cast<int>(tagRect.right - tagRect.left),
				static_cast<int>(tagRect.bottom - tagRect.top));
	return cAryBuf;
}

std::string GetListViewJson(HWND hWnd)
{
	HWND hHeader = reinterpret_cast<HWND>(::SendMessageW(hWnd, LVM_GETHEADER, 0, 0));
	const int nCols =
		hHeader ? static_cast<int>(::SendMessageW(hHeader, HDM_GETITEMCOUNT, 0, 0)) : 0;
	const int nRows = static_cast<int>(::SendMessageW(hWnd, LVM_GETITEMCOUNT, 0, 0));
	std::string strOut = ",\"columns\":[";
	for (int nColIdx = 0; nColIdx < nCols; ++nColIdx) {
		wchar_t wszAryBuf[256] = {};
		LVCOLUMNW tagCol{};
		tagCol.mask = LVCF_TEXT;
		tagCol.pszText = wszAryBuf;
		tagCol.cchTextMax = static_cast<int>(std::size(wszAryBuf));
		::SendMessageW(hWnd, LVM_GETCOLUMNW, static_cast<WPARAM>(nColIdx),
					   reinterpret_cast<LPARAM>(&tagCol));
		if (nColIdx) {
			strOut += ",";
		}
		strOut += JsonEscape(wszAryBuf);
	}
	strOut += "],\"columnWidths\":[";
	for (int nColIdx = 0; nColIdx < nCols; ++nColIdx) {
		if (nColIdx) {
			strOut += ",";
		}
		strOut += std::to_string(static_cast<int>(
			::SendMessageW(hWnd, LVM_GETCOLUMNWIDTH, static_cast<WPARAM>(nColIdx), 0)));
	}
	strOut += "]";

	{
		RECT tagItemRect{};
		tagItemRect.left = LVIR_BOUNDS;
		::SendMessageW(hWnd, LVM_GETITEMRECT, 0, reinterpret_cast<LPARAM>(&tagItemRect));
		strOut += ",\"rowHeight\":" +
				  std::to_string(static_cast<int>(tagItemRect.bottom - tagItemRect.top));
		strOut += ",\"font\":" + std::to_string(static_cast<long long>(static_cast<LONG_PTR>(
									 ::SendMessageW(hWnd, WM_GETFONT, 0, 0))));
	}
	strOut += ",\"rows\":" + std::to_string(nRows) + ",\"items\":[";
	const int nLimit = nRows > 20 ? 20 : nRows;
	for (int nRowIdx = 0; nRowIdx < nLimit; ++nRowIdx) {
		strOut += (nRowIdx ? ",[" : "[");
		for (int nColIdx = 0; nColIdx < nCols; ++nColIdx) {
			wchar_t wszAryBuf[512] = {};
			LVITEMW tagItem{};
			tagItem.iSubItem = nColIdx;
			tagItem.pszText = wszAryBuf;
			tagItem.cchTextMax = static_cast<int>(std::size(wszAryBuf));
			::SendMessageW(hWnd, LVM_GETITEMTEXTW, static_cast<WPARAM>(nRowIdx),
						   reinterpret_cast<LPARAM>(&tagItem));
			if (nColIdx) {
				strOut += ",";
			}
			strOut += JsonEscape(wszAryBuf);
		}
		strOut += "]";
	}
	strOut += "]";
	return strOut;
}

std::string GetComboJson(HWND hWnd)
{
	const int nCount = static_cast<int>(::SendMessageW(hWnd, CB_GETCOUNT, 0, 0));
	const int nCurrent = static_cast<int>(::SendMessageW(hWnd, CB_GETCURSEL, 0, 0));
	std::string strOut = ",\"selected\":" + std::to_string(nCurrent) + ",\"options\":[";
	for (int i = 0; i < nCount; ++i) {
		const int nLen =
			static_cast<int>(::SendMessageW(hWnd, CB_GETLBTEXTLEN, static_cast<WPARAM>(i), 0));
		std::wstring wstrBuf(static_cast<size_t>(nLen > 0 ? nLen : 0) + 1, L'\0');
		::SendMessageW(hWnd, CB_GETLBTEXT, static_cast<WPARAM>(i),
					   reinterpret_cast<LPARAM>(wstrBuf.data()));
		if (nLen > 0) {
			wstrBuf.resize(static_cast<size_t>(nLen));
		} else {
			wstrBuf.clear();
		}
		if (i) {
			strOut += ",";
		}
		strOut += JsonEscape(wstrBuf);
	}
	strOut += "]";
	return strOut;
}

std::string GetStatusBarJson(HWND hWnd)
{
	const int nParts = static_cast<int>(::SendMessageW(hWnd, SB_GETPARTS, 0, 0));
	std::string strOut = ",\"parts\":[";
	for (int i = 0; i < nParts; ++i) {
		wchar_t wszAryBuf[512] = {};
		::SendMessageW(hWnd, SB_GETTEXTW, static_cast<WPARAM>(i),
					   reinterpret_cast<LPARAM>(wszAryBuf));
		if (i) {
			strOut += ",";
		}
		strOut += JsonEscape(wszAryBuf);
	}
	strOut += "]";
	return strOut;
}

std::string GetTabJson(HWND hWnd)
{
	const int nCount = static_cast<int>(::SendMessageW(hWnd, TCM_GETITEMCOUNT, 0, 0));
	std::string strOut = ",\"tabs\":[";
	for (int i = 0; i < nCount; ++i) {
		wchar_t wszAryBuf[256] = {};
		TCITEMW tagItem{};
		tagItem.mask = TCIF_TEXT;
		tagItem.pszText = wszAryBuf;
		tagItem.cchTextMax = static_cast<int>(std::size(wszAryBuf));
		::SendMessageW(hWnd, TCM_GETITEMW, static_cast<WPARAM>(i),
					   reinterpret_cast<LPARAM>(&tagItem));
		if (i) {
			strOut += ",";
		}
		strOut += JsonEscape(wszAryBuf);
	}
	strOut += "]";
	return strOut;
}

void WalkTree(HWND hTree, HTREEITEM hItem, int nDepth, std::string* pOut, int* pCount)
{
	if (!hItem || nDepth > 12 || *pCount > 200) {
		return;
	}
	wchar_t wszAryBuf[256] = {};
	TVITEMW tagTi{};
	tagTi.mask = TVIF_TEXT;
	tagTi.hItem = hItem;
	tagTi.pszText = wszAryBuf;
	tagTi.cchTextMax = static_cast<int>(std::size(wszAryBuf));
	::SendMessageW(hTree, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&tagTi));
	(*pCount)++;
	if (*pOut != "[") {
		*pOut += ",";
	}
	*pOut += JsonEscape(wszAryBuf);
	for (HTREEITEM hChild = reinterpret_cast<HTREEITEM>(
			 ::SendMessageW(hTree, TVM_GETNEXTITEM, TVGN_CHILD, reinterpret_cast<LPARAM>(hItem)));
		 hChild; hChild = reinterpret_cast<HTREEITEM>(::SendMessageW(
					 hTree, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(hChild))))
	{
		WalkTree(hTree, hChild, nDepth + 1, pOut, pCount);
	}
}

std::string GetTreeJson(HWND hWnd)
{
	std::string strOut = "[";
	int nItems = 0;
	for (HTREEITEM hRoot =
			 reinterpret_cast<HTREEITEM>(::SendMessageW(hWnd, TVM_GETNEXTITEM, TVGN_ROOT, 0));
		 hRoot; hRoot = reinterpret_cast<HTREEITEM>(::SendMessageW(
					hWnd, TVM_GETNEXTITEM, TVGN_NEXT, reinterpret_cast<LPARAM>(hRoot))))
	{
		WalkTree(hWnd, hRoot, 0, &strOut, &nItems);
	}
	strOut += "]";
	return ",\"nodes\":" + strOut;
}

std::string GetControlJson(HWND hWnd);

std::string GetChildrenJson(HWND hParent)
{
	std::vector<HWND> vecKids;
	struct Ctx {
		HWND m_hParent;
		std::vector<HWND>* m_pKids;
	};
	Ctx tagCtx{hParent, &vecKids};
	::EnumChildWindows(
		hParent,
		[](HWND hChild, LPARAM lParam) -> BOOL {
			auto* pCtx = reinterpret_cast<Ctx*>(lParam);
			if (::GetParent(hChild) == pCtx->m_hParent) {
				pCtx->m_pKids->push_back(hChild);
			}
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&tagCtx));
	std::string strOut = "[";
	for (size_t i = 0; i < vecKids.size(); ++i) {
		if (i) {
			strOut += ",";
		}
		strOut += GetControlJson(vecKids[i]);
	}
	strOut += "]";
	return strOut;
}

std::string GetControlJson(HWND hWnd)
{
	const std::wstring wstrCls = GetClassNameStr(hWnd);
	std::string strOut = "{";
	{
		char cAryHwnd[32] = {};
		::wsprintfA(cAryHwnd, "0x%p", reinterpret_cast<void*>(hWnd));
		strOut += "\"hwnd\":\"";
		strOut += cAryHwnd;
		strOut += "\",";
	}
	strOut += "\"id\":" + std::to_string(::GetDlgCtrlID(hWnd));
	strOut += ",\"class\":" + JsonEscape(wstrCls);
	strOut += ",\"text\":" + JsonEscape(GetWindowTextStr(hWnd));
	strOut += ",\"rect\":" + GetRectJson(hWnd);
	{
		char cAryStyle[40] = {};
		::wsprintfA(cAryStyle, "\"0x%08X\"",
					static_cast<unsigned>(::GetWindowLongPtrW(hWnd, GWL_STYLE)));
		strOut += ",\"style\":";
		strOut += cAryStyle;
		::wsprintfA(cAryStyle, "\"0x%08X\"",
					static_cast<unsigned>(::GetWindowLongPtrW(hWnd, GWL_EXSTYLE)));
		strOut += ",\"exstyle\":";
		strOut += cAryStyle;
	}
	{
		HFONT hFont = reinterpret_cast<HFONT>(::SendMessageW(hWnd, WM_GETFONT, 0, 0));
		if (!hFont) {
			hFont = reinterpret_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
		}
		LOGFONTW tagLogFont{};
		::GetObjectW(hFont, sizeof(tagLogFont), &tagLogFont);
		strOut += ",\"font\":{\"face\":";
		strOut += JsonEscape(tagLogFont.lfFaceName);
		strOut += ",\"height\":" + std::to_string(static_cast<int>(tagLogFont.lfHeight));
		strOut += ",\"weight\":" + std::to_string(static_cast<int>(tagLogFont.lfWeight));
		strOut += ",\"charset\":" + std::to_string(static_cast<int>(tagLogFont.lfCharSet));
		strOut += "}";
	}
	strOut += ",\"visible\":";
	strOut += ::IsWindowVisible(hWnd) ? "true" : "false";
	strOut += ",\"enabled\":";
	strOut += ::IsWindowEnabled(hWnd) ? "true" : "false";
	if (wstrCls == L"Button") {
		const LRESULT lState = ::SendMessageW(hWnd, BM_GETCHECK, 0, 0);
		if (::GetDlgCtrlID(hWnd) == 1059) {
			wchar_t wszAryState[160] = {};
			::wsprintfW(wszAryState, L"serialize id=1059 hwnd=0x%p st=%d",
						reinterpret_cast<void*>(hWnd), static_cast<int>(lState));
			g_vecstrActionLog.push_back(wszAryState);
		}
		strOut += ",\"checked\":";
		strOut += lState == BST_CHECKED ? "true" : (lState == BST_INDETERMINATE ? "null" : "false");
	}
	if (wstrCls == L"SysListView32") {
		strOut += GetListViewJson(hWnd);
	}
	if (wstrCls == L"ComboBox") {
		strOut += GetComboJson(hWnd);
	}
	if (wstrCls == L"msctls_statusbar32") {
		strOut += GetStatusBarJson(hWnd);
	}
	if (wstrCls == L"SysTabControl32") {
		strOut += GetTabJson(hWnd);
	}
	if (wstrCls == L"SysTreeView32") {
		strOut += GetTreeJson(hWnd);
	}
	strOut += ",\"children\":" + GetChildrenJson(hWnd);
	strOut += "}";
	return strOut;
}

std::string GetMenuJson(HMENU hMenu, int nDepth)
{
	if (!hMenu || nDepth > 6) {
		return "[]";
	}
	const int nItems = ::GetMenuItemCount(hMenu);
	std::string strOut = "[";
	for (int i = 0; i < nItems; ++i) {
		wchar_t wszAryBuf[256] = {};
		::GetMenuStringW(hMenu, static_cast<UINT>(i), wszAryBuf,
						 static_cast<int>(std::size(wszAryBuf)), MF_BYPOSITION);
		if (i) {
			strOut += ",";
		}
		strOut += "{";
		strOut += "\"id\":" + std::to_string(::GetMenuItemID(hMenu, i));
		strOut += ",\"text\":" + JsonEscape(wszAryBuf);
		strOut += ",\"submenu\":" + GetMenuJson(::GetSubMenu(hMenu, i), nDepth + 1);
		strOut += "}";
	}
	strOut += "]";
	return strOut;
}

std::string GetWindowJson(HWND hWnd)
{
	std::string strOut = "{";
	strOut += "\"class\":" + JsonEscape(GetClassNameStr(hWnd));
	strOut += ",\"title\":" + JsonEscape(GetWindowTextStr(hWnd));
	strOut += ",\"id\":" + std::to_string(::GetDlgCtrlID(hWnd));
	strOut += ",\"rect\":" + GetRectJson(hWnd);
	{
		char cAryStyle[40] = {};
		::wsprintfA(cAryStyle, "\"0x%08X\"",
					static_cast<unsigned>(::GetWindowLongPtrW(hWnd, GWL_STYLE)));
		strOut += ",\"style\":";
		strOut += cAryStyle;
		::wsprintfA(cAryStyle, "\"0x%08X\"",
					static_cast<unsigned>(::GetWindowLongPtrW(hWnd, GWL_EXSTYLE)));
		strOut += ",\"exstyle\":";
		strOut += cAryStyle;
		HFONT hFont = reinterpret_cast<HFONT>(::SendMessageW(hWnd, WM_GETFONT, 0, 0));
		if (!hFont) {
			hFont = reinterpret_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
		}
		LOGFONTW tagLogFont{};
		::GetObjectW(hFont, sizeof(tagLogFont), &tagLogFont);
		strOut += ",\"font\":{\"face\":";
		strOut += JsonEscape(tagLogFont.lfFaceName);
		strOut += ",\"height\":" + std::to_string(static_cast<int>(tagLogFont.lfHeight));
		strOut += ",\"weight\":" + std::to_string(static_cast<int>(tagLogFont.lfWeight));
		strOut += "}";
	}
	strOut += ",\"visible\":";
	strOut += ::IsWindowVisible(hWnd) ? "true" : "false";
	strOut += ",\"menu\":" + GetMenuJson(::GetMenu(hWnd), 0);
	strOut += ",\"children\":" + GetChildrenJson(hWnd);
	strOut += "}";
	return strOut;
}

HWND FindControlById(HWND hRoot, int nId)
{
	struct Ctx {
		int m_nId;
		HWND m_hFound;
	};
	Ctx tagCtx{nId, nullptr};
	EnumChildWindows(
		hRoot,
		[](HWND hWnd, LPARAM lParam) -> BOOL {
			auto* pCtx = reinterpret_cast<Ctx*>(lParam);
			if (::GetDlgCtrlID(hWnd) == pCtx->m_nId) {
				pCtx->m_hFound = hWnd;
				return FALSE;
			}
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&tagCtx));
	return tagCtx.m_hFound;
}

HWND FindControlAnywhere(int nId)
{
	HWND hFound = nullptr;
	EnumWindows(
		[](HWND hTop, LPARAM lParam) -> BOOL {
			DWORD dwPid = 0;
			::GetWindowThreadProcessId(hTop, &dwPid);
			if (dwPid != ::GetCurrentProcessId()) {
				return TRUE;
			}
			auto* pOut = reinterpret_cast<HWND*>(lParam);
			HWND hHit = FindControlById(hTop, 0);
			(void)hHit;
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&hFound));
	return hFound;
}

bool ApplyUiActions(const std::vector<std::wstring>& vecActions, bool bAsync = false)
{
	bool bOk = true;
	for (const std::wstring& wstrAction : vecActions) {
		const size_t nColon = wstrAction.find(L':');
		if (nColon == std::wstring::npos) {
			bOk = false;
			continue;
		}
		const std::wstring wstrVerb = wstrAction.substr(0, nColon);
		std::wstring wstrRest = wstrAction.substr(nColon + 1);
		std::wstring wstrValue;
		const size_t nEqPos = wstrRest.find(L'=');
		if (nEqPos != std::wstring::npos) {
			wstrValue = wstrRest.substr(nEqPos + 1);
			wstrRest = wstrRest.substr(0, nEqPos);
		}
		const int nId = ::_wtoi(wstrRest.c_str());

		HWND hTarget = nullptr;
		EnumWindows(
			[](HWND hTop, LPARAM lParam) -> BOOL {
				DWORD dwPid = 0;
				::GetWindowThreadProcessId(hTop, &dwPid);
				if (dwPid != ::GetCurrentProcessId()) {
					return TRUE;
				}
				struct Lp {
					HWND m_hTop;
					int m_nId;
					HWND* m_pOut;
				};
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&hTarget));

		std::vector<HWND> vecTops;
		struct Ctx2 {
			std::vector<HWND>* m_pTops;
		};
		Ctx2 tagCtx2{&vecTops};
		EnumWindows(
			[](HWND hTop, LPARAM lParam) -> BOOL {
				DWORD dwPid = 0;
				::GetWindowThreadProcessId(hTop, &dwPid);
				if (dwPid != ::GetCurrentProcessId()) {
					return TRUE;
				}
				reinterpret_cast<Ctx2*>(lParam)->m_pTops->push_back(hTop);
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&tagCtx2));
		for (HWND hTop : vecTops) {
			hTarget = FindControlById(hTop, nId);
			if (hTarget) {
				break;
			}
		}
		{
			wchar_t wszAryDiag[256] = {};
			::wsprintfW(wszAryDiag, L"%ls id=%d target=0x%p", wstrVerb.c_str(), nId, hTarget);
			g_vecstrActionLog.push_back(wszAryDiag);
		}
		if (!hTarget) {
			bOk = false;
			continue;
		}

		auto Send = [bAsync](HWND hWnd, UINT wszAryMsg, WPARAM wParam, LPARAM lParam) {
			if (bAsync) {
				::PostMessageW(hWnd, wszAryMsg, wParam, lParam);
			} else {
				::SendMessageW(hWnd, wszAryMsg, wParam, lParam);
			}
		};
		if (wstrVerb == L"click") {
			Send(hTarget, BM_CLICK, 0, 0);
		} else if (wstrVerb == L"check") {
			const int nValue = wstrValue.empty() ? 1 : ::_wtoi(wstrValue.c_str());
			::SendMessageW(hTarget, BM_SETCHECK,
						   static_cast<WPARAM>(nValue ? BST_CHECKED : BST_UNCHECKED), 0);
			wchar_t wszAryChk[160] = {};
			::wsprintfW(wszAryChk, L"check id=%d want=%d now=%d", nId, nValue,
						(int)::SendMessageW(hTarget, BM_GETCHECK, 0, 0));
			g_vecstrActionLog.push_back(wszAryChk);
		} else if (wstrVerb == L"set") {
			static std::vector<std::wstring> vecstrKeepAlive;
			vecstrKeepAlive.push_back(wstrValue);
			Send(hTarget, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(vecstrKeepAlive.back().c_str()));
		} else if (wstrVerb == L"select") {
			const int nValue = ::_wtoi(wstrValue.c_str());
			wchar_t wszAryCls[64] = {};
			::GetClassNameW(hTarget, wszAryCls, static_cast<int>(std::size(wszAryCls)));
			if (::lstrcmpW(wszAryCls, L"ComboBox") == 0) {
				Send(hTarget, CB_SETCURSEL, static_cast<WPARAM>(nValue), 0);
			} else if (::lstrcmpW(wszAryCls, L"SysListView32") == 0) {
				LVITEMW tagItem{};
				tagItem.mask = LVIF_STATE;
				tagItem.state = LVIS_SELECTED | LVIS_FOCUSED;
				tagItem.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
				Send(hTarget, LVM_SETITEMSTATE, static_cast<WPARAM>(nValue),
					 reinterpret_cast<LPARAM>(&tagItem));
			}
		} else {
			bOk = false;
		}
	}
	return bOk;
}
}

bool DumpMenuJson(HMENU hMenu, const std::wstring& refPath)
{
	if (!hMenu || refPath.empty()) {
		return false;
	}
	std::string strJson = "{\"items\":" + GetMenuJson(hMenu, 0) + "}";
	HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
								 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	DWORD dwWritten = 0;
	::WriteFile(hFile, strJson.data(), static_cast<DWORD>(strJson.size()), &dwWritten, nullptr);
	::CloseHandle(hFile);
	return true;
}

bool DumpUiTree(const std::wstring& refPath, bool bOpenOptions,
				const std::vector<std::wstring>& vecActions)
{
	if (refPath.empty()) {
		return false;
	}

	std::vector<std::wstring> vecEffectiveActions = vecActions;
	{
		const std::wstring wstrActionsFile = refPath + L".actions.txt";
		HANDLE hActionsFile =
			::CreateFileW(wstrActionsFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
						  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hActionsFile != INVALID_HANDLE_VALUE) {
			char cAryBuf[8192] = {};
			DWORD dwRead = 0;
			if (::ReadFile(hActionsFile, cAryBuf, sizeof(cAryBuf) - 1, &dwRead, nullptr)
				&& dwRead > 0)
			{
				std::wstring wstrWide;
				const int nCount = ::MultiByteToWideChar(CP_UTF8, 0, cAryBuf,
														 static_cast<int>(dwRead), nullptr, 0);
				if (nCount > 0) {
					wstrWide.resize((size_t)nCount);
					::MultiByteToWideChar(CP_UTF8, 0, cAryBuf, static_cast<int>(dwRead),
										  wstrWide.data(), nCount);
					size_t nPos = 0;
					while (nPos < wstrWide.size()) {
						size_t nNewline = wstrWide.find(L'\n', nPos);
						if (nNewline == std::wstring::npos) {
							nNewline = wstrWide.size();
						}
						if (nNewline > nPos) {
							vecEffectiveActions.push_back(wstrWide.substr(nPos, nNewline - nPos));
						}
						nPos = nNewline + 1;
					}
				}
			}
			::CloseHandle(hActionsFile);
		}
	}

	if (bOpenOptions) {
		HWND hMainWindow = nullptr;
		::EnumWindows(
			[](HWND hWnd, LPARAM lParam) -> BOOL {
				DWORD dwPid = 0;
				::GetWindowThreadProcessId(hWnd, &dwPid);
				if (dwPid != ::GetCurrentProcessId()) {
					return TRUE;
				}
				wchar_t wszAryCls[64] = {};
				::GetClassNameW(hWnd, wszAryCls, static_cast<int>(std::size(wszAryCls)));
				if (::lstrcmpW(wszAryCls, L"EVERYTHING") == 0) {
					*reinterpret_cast<HWND*>(lParam) = hWnd;
					return FALSE;
				}
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&hMainWindow));
		if (hMainWindow) {
			struct DumpArgs {
				std::wstring m_wstrPath;
				std::vector<std::wstring> m_vecActions;
				HANDLE m_hDone;
			};
			HANDLE hDoneEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
			auto* pDumpArgs = new DumpArgs{refPath, vecActions, hDoneEvent};
			::CreateThread(
				nullptr, 0,
				[](LPVOID lpParam) -> DWORD {
					auto* pArgs = static_cast<DumpArgs*>(lpParam);
					::Sleep(2500);
					DumpUiTree(pArgs->m_wstrPath, false, {});
					::EnumWindows(
						[](HWND hWnd, LPARAM) -> BOOL {
							DWORD dwPid = 0;
							::GetWindowThreadProcessId(hWnd, &dwPid);
							if (dwPid != ::GetCurrentProcessId()) {
								return TRUE;
							}
							wchar_t wszAryCls[64] = {};
							::GetClassNameW(hWnd, wszAryCls,
											static_cast<int>(std::size(wszAryCls)));
							if (::lstrcmpW(wszAryCls, L"#32770") == 0) {
								::PostMessageW(hWnd, WM_CLOSE, 0, 0);
								return FALSE;
							}
							return TRUE;
						},
						0);
					::SetEvent(pArgs->m_hDone);
					delete pArgs;
					return 0;
				},
				pDumpArgs, 0, nullptr);
			::SendMessageW(hMainWindow, WM_COMMAND, IDM_TOOLS_OPTIONS, 0);

			if (hDoneEvent) {
				::WaitForSingleObject(hDoneEvent, 15000);
				::CloseHandle(hDoneEvent);
			}
			::Sleep(200);
			return true;
		}
	}

	::Sleep(150);
	ApplyUiActions(vecEffectiveActions);

	for (const auto& wstrAct : vecEffectiveActions) {
		const size_t nColon = wstrAct.find(L':');
		if (nColon == std::wstring::npos || wstrAct.substr(0, nColon) != L"check") {
			continue;
		}
		std::wstring wstrRest = wstrAct.substr(nColon + 1);
		const size_t nEqPos = wstrRest.find(L'=');
		if (nEqPos != std::wstring::npos) {
			wstrRest = wstrRest.substr(0, nEqPos);
		}
		const int nCheckId = ::_wtoi(wstrRest.c_str());
		HWND hFound = nullptr;
		std::vector<HWND> vecPresOps;
		::EnumWindows(
			[](HWND hTop, LPARAM lParam) -> BOOL {
				DWORD dwPid = 0;
				::GetWindowThreadProcessId(hTop, &dwPid);
				if (dwPid == ::GetCurrentProcessId()) {
					reinterpret_cast<std::vector<HWND>*>(lParam)->push_back(hTop);
				}
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&vecPresOps));
		for (HWND hTop : vecPresOps) {
			hFound = FindControlById(hTop, nCheckId);
			if (hFound) {
				break;
			}
		}
		wchar_t wszAryMsg[160] = {};
		::wsprintfW(wszAryMsg, L"preserial id=%d state=%d", nCheckId,
					hFound ? static_cast<int>(::SendMessageW(hFound, BM_GETCHECK, 0, 0)) : -1);
		g_vecstrActionLog.push_back(wszAryMsg);
	}

	std::vector<HWND> vecTops;
	struct Ctx {
		std::vector<HWND>* m_pTops;
	};
	Ctx tagCtx{&vecTops};
	::EnumWindows(
		[](HWND hWnd, LPARAM lParam) -> BOOL {
			DWORD dwPid = 0;
			::GetWindowThreadProcessId(hWnd, &dwPid);
			if (dwPid != ::GetCurrentProcessId()) {
				return TRUE;
			}
			reinterpret_cast<Ctx*>(lParam)->m_pTops->push_back(hWnd);
			return TRUE;
		},
		reinterpret_cast<LPARAM>(&tagCtx));

	std::string strJson = "{\"process\":";
	strJson += std::to_string(::GetCurrentProcessId());
	strJson += ",\"windows\":[";
	int nControlCount = 0;
	for (size_t i = 0; i < vecTops.size(); ++i) {
		if (i) {
			strJson += ",";
		}
		strJson += GetWindowJson(vecTops[i]);
		nControlCount += 1;
	}

	strJson += "],\"actionInputs\":[";
	for (size_t nActIdx = 0; nActIdx < vecEffectiveActions.size(); ++nActIdx) {
		if (nActIdx) {
			strJson += ",";
		}
		strJson += JsonEscape(vecEffectiveActions[nActIdx]);
	}
	strJson += "]";
	strJson += ",\"actionLog\":[";
	for (size_t i = 0; i < g_vecstrActionLog.size(); ++i) {
		if (i) {
			strJson += ",";
		}
		strJson += JsonEscape(g_vecstrActionLog[i]);
	}
	strJson += "]}";

	HANDLE hFile = ::CreateFileW(refPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
								 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	DWORD dwWritten = 0;
	::WriteFile(hFile, strJson.data(), static_cast<DWORD>(strJson.size()), &dwWritten, nullptr);
	::CloseHandle(hFile);
	return true;
}

}
