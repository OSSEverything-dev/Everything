#include "regex_engine.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <limits>
#include <utility>

namespace ev::search {

namespace {
constexpr int32_t kInf = std::numeric_limits<int32_t>::max();

wchar_t Fold(wchar_t c)
{
	if (c < 0x80) {
		if (c >= L'A' && c <= L'Z') {
			return static_cast<wchar_t>(c - L'A' + L'a');
		}
		return c;
	}
	return static_cast<wchar_t>(::towlower(static_cast<wint_t>(c)));
}
bool IsWordChar(wchar_t c)
{
	if (c < 0x80) {
		return (c >= L'a'
			&& c <= L'z')
			|| (c >= L'A'
			&& c <= L'Z')
			|| (c >= L'0'
			&& c <= L'9')
			|| c == L'_';
	}
	return ::iswalnum(static_cast<wint_t>(c)) != 0;
}
bool IsHex(wchar_t c)
{
	return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
}
int HexVal(wchar_t c)
{
	if (c >= L'0' && c <= L'9') {
		return static_cast<int>(c - L'0');
	}
	return static_cast<int>((c | 32) - L'a' + 10);
}
}

struct RegexEngine::Node {
	enum class K {
		Empty,
		Char,
		Any,
		Class,
		Seq,
		Alt,
		Repeat,
		Group,
		Backref,
		Begin,
		End,
		WordB,
		LookAhead,
		LookBehind,
		Atomic,
		Fail,
		Accept
	};
	K kind = K::Empty;
	wchar_t ch = 0;
	bool ci = false;
	bool neg = false;
	bool dotall = false;
	bool multiline = false;
	std::vector<std::pair<wchar_t, wchar_t>> ranges;
	std::vector<NodePtr> kids;
	int32_t nMin = 1;
	int32_t nMax = 1;
	bool bGreedy = true;
	int32_t nGroup = 0;
};

bool RegexEngine::ToFold() const
{
	return m_nScopeCi != 0;
}

const wchar_t* RegexEngine::PcreErrorText(int nCode)
{

	switch (nCode) {
	case 0:
		return L"no error";
	case 1:
		return L"\\ at end of pattern";
	case 2:
		return L"\\c at end of pattern";
	case 3:
		return L"unrecognized character follows \\";
	case 4:
		return L"numbers out of order in {} quantifier";
	case 5:
		return L"number too big in {} quantifier";
	case 6:
		return L"missing terminating ] for character class";
	case 8:
		return L"range out of order in character class";
	case 9:
		return L"nothing to repeat";
	case 12:
		return L"unrecognized character after (? or (?-";
	case 14:
		return L"missing )";
	case 15:
		return L"reference to non-existent subpattern";
	case 18:
		return L"missing ) after comment";
	default:
		return L"Error text not found (please report)";
	}
}

RegexEngine::NodePtr RegexEngine::Parse(std::wstring_view wstrViewPattern, std::wstring* pError)
{
	m_wstrSrc = wstrViewPattern;
	m_nPos = 0;
	m_pErr = pError;
	m_bParseOk = true;
	m_nCapture = 1;
	m_nGroupCount = 0;
	m_nScopeCi = m_bCaseSensitive ? 0 : 1;
	m_nScopeMl = 0;
	m_nScopeDotAll = 0;
	m_nScopeExt = 0;

	auto fail = [&](const wchar_t* msg) -> NodePtr {
		m_bParseOk = false;
		if (m_pErr && m_pErr->empty()) {
			*m_pErr = msg;
		}
		return nullptr;
	};

	std::function<NodePtr()> parse_alt;
	std::function<NodePtr()> parse_concat;
	std::function<NodePtr()> parse_repeat;
	std::function<NodePtr()> parse_atom;
	std::function<NodePtr()> parse_class;

	auto skip_extended = [&]() {
		if (m_nScopeExt == 0) {
			return;
		}
		while (m_nPos < m_wstrSrc.size()
			&& (m_wstrSrc[m_nPos] == L' '
			|| m_wstrSrc[m_nPos] == L'\t'
			|| m_wstrSrc[m_nPos] == L'\r'
			|| m_wstrSrc[m_nPos] == L'\n'))
		{
			++m_nPos;
		}
	};

	auto mk_char = [&](wchar_t ch, bool ci) {
		auto n = std::make_shared<Node>();
		n->kind = Node::K::Char;
		n->ch = ch;
		n->ci = ci;
		return n;
	};
	auto mk_class = [&](bool bNegated) {
		auto n = std::make_shared<Node>();
		n->kind = Node::K::Class;
		n->neg = bNegated;
		n->ci = ToFold();
		return n;
	};
	auto fold_ranges = [&](std::vector<std::pair<wchar_t, wchar_t>>* ranges) {
		for (auto& r : *ranges) {
			wchar_t chLo = Fold(r.first);
			wchar_t chHi = Fold(r.second);
			if (chLo > chHi) {
				std::swap(chLo, chHi);
			}
			r.first = chLo;
			r.second = chHi;
		}
	};

	parse_class = [&]() -> NodePtr {
		const bool ci = ToFold();
		auto pNode = mk_class(false);
		pNode->ci = ci;
		if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'^') {
			pNode->neg = true;
			++m_nPos;
		}
		std::vector<std::pair<wchar_t, wchar_t>> ranges;
		bool nFirst = true;
		bool bClosed = false;
		while (m_nPos < m_wstrSrc.size()) {
			wchar_t c = m_wstrSrc[m_nPos];
			if (c == L']' && !nFirst) {
				++m_nPos;
				bClosed = true;
				break;
			}
			nFirst = false;
			if (c == L'\\') {
				++m_nPos;
				if (m_nPos >= m_wstrSrc.size()) {
					return fail(PcreErrorText(1));
				}
				const wchar_t chEsc = m_wstrSrc[m_nPos++];
				auto add = [&](wchar_t chLo, wchar_t chHi) { ranges.emplace_back(chLo, chHi); };
				switch (chEsc) {
				case L'd':
					add(L'0', L'9');
					break;
				case L'D':
					add(0, L'0' - 1);
					add(L'0' + 10, 0xFFFF);
					break;
				case L'w':
					add(L'0', L'9');
					add(L'A', L'Z');
					add(L'a', L'z');
					add(L'_', L'_');
					break;
				case L'W':
					add(0, L'0' - 1);
					add(L'0' + 10, L'A' - 1);
					add(L'Z' + 1, L'_' - 1);
					add(L'_' + 1, L'a' - 1);
					add(L'z' + 1, 0xFFFF);
					break;
				case L's':
					add(L' ', L' ');
					add(L'\t', L'\r');
					break;
				case L'S':
					add(0, L'\t' - 1);
					add(L'\r' + 1, 0xFFFF);
					break;
				case L'n':
					add(L'\n', L'\n');
					break;
				case L'r':
					add(L'\r', L'\r');
					break;
				case L't':
					add(L'\t', L'\t');
					break;
				case L'f':
					add(L'\f', L'\f');
					break;
				case L'v':
					add(L'\v', L'\v');
					break;
				case L'0':
					add(0, 0);
					break;
				case L'b':
					add(L'\b', L'\b');
					break;
				case L'x': {
					unsigned long ulAcc = 0;
					if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'{') {
						++m_nPos;
						while (m_nPos < m_wstrSrc.size() && IsHex(m_wstrSrc[m_nPos])) {
							ulAcc = ulAcc * 16 + HexVal(m_wstrSrc[m_nPos++]);
						}
						if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L'}') {
							return fail(L"regex: bad x{} escape");
						}
						++m_nPos;
					} else {
						if (m_nPos + 2 > m_wstrSrc.size()
							|| !IsHex(m_wstrSrc[m_nPos])
							|| !IsHex(m_wstrSrc[m_nPos + 1]))
						{
							return fail(L"regex: bad xHH escape");
						}
						ulAcc = HexVal(m_wstrSrc[m_nPos]) * 16 + HexVal(m_wstrSrc[m_nPos + 1]);
						m_nPos += 2;
					}
					add(static_cast<wchar_t>(ulAcc), static_cast<wchar_t>(ulAcc));
					break;
				}
				case L'u': {
					if (m_nPos + 4 > m_wstrSrc.size()) {
						return fail(L"regex: bad uHHHH escape");
					}
					unsigned long ulAcc = 0;
					for (int i = 0; i < 4; ++i) {
						if (!IsHex(m_wstrSrc[m_nPos])) {
							return fail(L"regex: bad uHHHH escape");
						}
						ulAcc = ulAcc * 16 + HexVal(m_wstrSrc[m_nPos++]);
					}
					add(static_cast<wchar_t>(ulAcc), static_cast<wchar_t>(ulAcc));
					break;
				}
				default:
					add(chEsc, chEsc);
					break;
				}
				continue;
			}
			wchar_t chLo = c;
			++m_nPos;
			if (m_nPos + 1 < m_wstrSrc.size()
				&& m_wstrSrc[m_nPos] == L'-'
				&& m_wstrSrc[m_nPos + 1] != L']')
			{
				++m_nPos;
				wchar_t chHi = m_wstrSrc[m_nPos];
				if (chHi == L'\\') {
					++m_nPos;
					if (m_nPos < m_wstrSrc.size()) {
						chHi = m_wstrSrc[m_nPos++];
					}
				} else {
					++m_nPos;
				}
				if (chLo > chHi) {
					return fail(PcreErrorText(8));
				}
				ranges.emplace_back(chLo, chHi);
			} else {
				ranges.emplace_back(chLo, chLo);
			}
		}
		if (!bClosed) {
			return fail(PcreErrorText(6));
		}
		if (ci) {
			fold_ranges(&ranges);
		}
		pNode->ranges = std::move(ranges);
		return pNode;
	};

	auto parse_group = [&](int nGroup) -> NodePtr {
		const int32_t nSvCi = m_nScopeCi, nSvMl = m_nScopeMl, nSvDs = m_nScopeDotAll,
					  nSvEx = m_nScopeExt;
		auto pNode = std::make_shared<Node>();
		pNode->kind = Node::K::Group;
		pNode->nGroup = nGroup;
		auto body = parse_alt();
		m_nScopeCi = nSvCi;
		m_nScopeMl = nSvMl;
		m_nScopeDotAll = nSvDs;
		m_nScopeExt = nSvEx;
		if (!body) {
			return nullptr;
		}
		if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L')') {
			return fail(PcreErrorText(14));
		}
		++m_nPos;
		pNode->kids.push_back(body);
		return pNode;
	};

	parse_atom = [&]() -> NodePtr {
		if (m_nPos >= m_wstrSrc.size()) {
			return fail(PcreErrorText(1));
		}
		const wchar_t c = m_wstrSrc[m_nPos];

		if (c == L'*' || c == L'+' || c == L'?') {
			return fail(PcreErrorText(9));
		}
		if (c == L'(') {
			++m_nPos;

			if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'*') {
				++m_nPos;
				const size_t nVerbStart = m_nPos;
				while (m_nPos < m_wstrSrc.size()
					&& m_wstrSrc[m_nPos] != L')'
					&& m_wstrSrc[m_nPos] != L':')
				{
					++m_nPos;
				}
				const std::wstring wstrVerb(m_wstrSrc.substr(nVerbStart, m_nPos - nVerbStart));
				while (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] != L')') {
					++m_nPos;
				}
				if (m_nPos >= m_wstrSrc.size()) {
					return fail(PcreErrorText(14));
				}
				++m_nPos;
				auto pNode = std::make_shared<Node>();
				if (::_wcsicmp(wstrVerb.c_str(), L"FAIL") == 0
					|| ::_wcsicmp(wstrVerb.c_str(), L"F") == 0)
				{
					pNode->kind = Node::K::Fail;
				} else if (::_wcsicmp(wstrVerb.c_str(), L"ACCEPT") == 0) {
					pNode->kind = Node::K::Accept;
				} else if (::_wcsicmp(wstrVerb.c_str(), L"MARK") == 0
					|| ::_wcsicmp(wstrVerb.c_str(), L"PRUNE") == 0
					|| ::_wcsicmp(wstrVerb.c_str(), L"SKIP") == 0
					|| ::_wcsicmp(wstrVerb.c_str(), L"THEN") == 0
					|| ::_wcsicmp(wstrVerb.c_str(), L"COMMIT") == 0)
				{
					pNode->kind = Node::K::Empty;
				} else {
					return fail(L"(*VERB) not recognized or malformed");
				}
				return pNode;
			}
			if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'?') {
				++m_nPos;
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'#') {
					while (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] != L')') {
						++m_nPos;
					}
					if (m_nPos >= m_wstrSrc.size()) {
						return fail(PcreErrorText(18));
					}
					++m_nPos;
					auto chEsc = std::make_shared<Node>();
					chEsc->kind = Node::K::Empty;
					return chEsc;
				}
				const int32_t nSvCi = m_nScopeCi, nSvMl = m_nScopeMl, nSvDs = m_nScopeDotAll,
							  nSvEx = m_nScopeExt;
				auto restore = [&]() {
					m_nScopeCi = nSvCi;
					m_nScopeMl = nSvMl;
					m_nScopeDotAll = nSvDs;
					m_nScopeExt = nSvEx;
				};
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L':') {
					++m_nPos;
					return parse_group(-1);
				}
				if (m_nPos < m_wstrSrc.size()
					&& (m_wstrSrc[m_nPos] == L'='
					|| m_wstrSrc[m_nPos] == L'!'))
				{
					const bool neg = m_wstrSrc[m_nPos] == L'!';
					++m_nPos;
					auto body = parse_alt();
					restore();
					if (!body) {
						return nullptr;
					}
					if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L')') {
						return fail(PcreErrorText(14));
					}
					++m_nPos;
					auto pNode = std::make_shared<Node>();
					pNode->kind = Node::K::LookAhead;
					pNode->neg = neg;
					pNode->kids.push_back(body);
					return pNode;
				}
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'<') {
					++m_nPos;
					if (m_nPos < m_wstrSrc.size()
						&& (m_wstrSrc[m_nPos] == L'='
						|| m_wstrSrc[m_nPos] == L'!'))
					{

						return fail(L"regex: lookbehind not supported (returns no match)");
					}
					while (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] != L'>') {
						++m_nPos;
					}
					if (m_nPos >= m_wstrSrc.size()) {
						return fail(PcreErrorText(15));
					}
					++m_nPos;
					return parse_group(m_nCapture++);
				}
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'P') {
					++m_nPos;
					if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L'<') {
						return fail(PcreErrorText(12));
					}
					while (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] != L'>') {
						++m_nPos;
					}
					if (m_nPos >= m_wstrSrc.size()) {
						return fail(PcreErrorText(15));
					}
					++m_nPos;
					return parse_group(m_nCapture++);
				}
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'>') {
					++m_nPos;
					auto body = parse_alt();
					restore();
					if (!body) {
						return nullptr;
					}
					if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L')') {
						return fail(PcreErrorText(14));
					}
					++m_nPos;
					auto pNode = std::make_shared<Node>();
					pNode->kind = Node::K::Atomic;
					pNode->kids.push_back(body);
					return pNode;
				}

				bool negate = false;
				int set_ci = 0, set_ml = 0, set_ds = 0, set_ex = 0;
				while (m_nPos < m_wstrSrc.size()) {
					const wchar_t chF = m_wstrSrc[m_nPos];
					if (chF == L'-') {
						negate = true;
						++m_nPos;
						continue;
					}
					if (chF == L'i' || chF == L'm' || chF == L's' || chF == L'x') {
						++m_nPos;
						int* target = (chF == L'i')	  ? &set_ci
									  : (chF == L'm') ? &set_ml
									  : (chF == L's') ? &set_ds
													  : &set_ex;
						*target = negate ? -1 : 1;
						continue;
					}
					break;
				}
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L':') {
					++m_nPos;
					if (set_ci) {
						m_nScopeCi = set_ci > 0 ? 1 : 0;
					}
					if (set_ml) {
						m_nScopeMl = set_ml > 0 ? 1 : 0;
					}
					if (set_ds) {
						m_nScopeDotAll = set_ds > 0 ? 1 : 0;
					}
					if (set_ex) {
						m_nScopeExt = set_ex > 0 ? 1 : 0;
					}
					return parse_group(-1);
				}
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L')') {
					++m_nPos;
					if (set_ci) {
						m_nScopeCi = set_ci > 0 ? 1 : 0;
					}
					if (set_ml) {
						m_nScopeMl = set_ml > 0 ? 1 : 0;
					}
					if (set_ds) {
						m_nScopeDotAll = set_ds > 0 ? 1 : 0;
					}
					if (set_ex) {
						m_nScopeExt = set_ex > 0 ? 1 : 0;
					}
					auto chEsc = std::make_shared<Node>();
					chEsc->kind = Node::K::Empty;
					return chEsc;
				}
				return fail(PcreErrorText(12));
			}
			return parse_group(m_nCapture++);
		}
		if (c == L'[') {
			++m_nPos;
			return parse_class();
		}
		if (c == L'.') {
			++m_nPos;
			auto n = std::make_shared<Node>();
			n->kind = Node::K::Any;
			n->dotall = m_nScopeDotAll != 0;
			return n;
		}
		if (c == L'^') {
			++m_nPos;
			auto n = std::make_shared<Node>();
			n->kind = Node::K::Begin;
			n->multiline = m_nScopeMl != 0;
			return n;
		}
		if (c == L'$') {
			++m_nPos;
			auto n = std::make_shared<Node>();
			n->kind = Node::K::End;
			n->multiline = m_nScopeMl != 0;
			return n;
		}
		if (c == L'\\') {
			++m_nPos;
			if (m_nPos >= m_wstrSrc.size()) {
				return fail(PcreErrorText(1));
			}
			const wchar_t chEsc = m_wstrSrc[m_nPos++];
			auto refClass = [&](bool bNegated) {
				auto n = mk_class(bNegated);
				return n;
			};
			switch (chEsc) {
			case L'd': {
				auto n = refClass(false);
				n->ranges = {{L'0', L'9'}};
				if (n->ci) {
					fold_ranges(&n->ranges);
				}
				return n;
			}
			case L'D': {
				auto n = refClass(true);
				n->ranges = {{L'0', L'9'}};
				if (n->ci) {
					fold_ranges(&n->ranges);
				}
				return n;
			}
			case L'w': {
				auto n = refClass(false);
				n->ranges = {{L'0', L'9'}, {L'A', L'Z'}, {L'a', L'z'}, {L'_', L'_'}};
				if (n->ci) {
					fold_ranges(&n->ranges);
				}
				return n;
			}
			case L'W': {
				auto n = refClass(true);
				n->ranges = {{L'0', L'9'}, {L'A', L'Z'}, {L'a', L'z'}, {L'_', L'_'}};
				if (n->ci) {
					fold_ranges(&n->ranges);
				}
				return n;
			}
			case L's': {
				auto n = refClass(false);
				n->ranges = {{L' ', L' '}, {L'\t', L'\r'}};
				return n;
			}
			case L'S': {
				auto n = refClass(true);
				n->ranges = {{L' ', L' '}, {L'\t', L'\r'}};
				return n;
			}
			case L'b': {
				auto n = std::make_shared<Node>();
				n->kind = Node::K::WordB;
				n->neg = false;
				return n;
			}
			case L'B': {
				auto n = std::make_shared<Node>();
				n->kind = Node::K::WordB;
				n->neg = true;
				return n;
			}
			case L'A': {
				auto n = std::make_shared<Node>();
				n->kind = Node::K::Begin;
				n->multiline = false;
				return n;
			}
			case L'z':
			case L'Z': {
				auto n = std::make_shared<Node>();
				n->kind = Node::K::End;
				n->multiline = false;
				return n;
			}
			case L'n':
				return mk_char(L'\n', false);
			case L'r':
				return mk_char(L'\r', false);
			case L't':
				return mk_char(L'\t', false);
			case L'f':
				return mk_char(L'\f', false);
			case L'v':
				return mk_char(L'\v', false);
			case L'0':
				return mk_char(0, false);
			case L'x': {
				unsigned long ulAcc = 0;
				if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'{') {
					++m_nPos;
					while (m_nPos < m_wstrSrc.size() && IsHex(m_wstrSrc[m_nPos])) {
						ulAcc = ulAcc * 16 + HexVal(m_wstrSrc[m_nPos++]);
					}
					if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L'}') {
						return fail(L"regex: bad x{} escape");
					}
					++m_nPos;
				} else {
					if (m_nPos + 2 > m_wstrSrc.size()
						|| !IsHex(m_wstrSrc[m_nPos])
						|| !IsHex(m_wstrSrc[m_nPos + 1]))
					{
						return fail(L"regex: bad xHH escape");
					}
					ulAcc = HexVal(m_wstrSrc[m_nPos]) * 16 + HexVal(m_wstrSrc[m_nPos + 1]);
					m_nPos += 2;
				}
				return mk_char(static_cast<wchar_t>(ulAcc), ToFold());
			}
			case L'u': {
				if (m_nPos + 4 > m_wstrSrc.size()) {
					return fail(L"regex: bad uHHHH escape");
				}
				unsigned long ulAcc = 0;
				for (int i = 0; i < 4; ++i) {
					if (!IsHex(m_wstrSrc[m_nPos])) {
						return fail(L"regex: bad uHHHH escape");
					}
					ulAcc = ulAcc * 16 + HexVal(m_wstrSrc[m_nPos++]);
				}
				return mk_char(static_cast<wchar_t>(ulAcc), ToFold());
			}
			case L'c': {
				if (m_nPos >= m_wstrSrc.size()) {
					return fail(L"regex: bad c escape");
				}
				return mk_char(static_cast<wchar_t>(m_wstrSrc[m_nPos++] & 0x1f), false);
			}
			case L'p':
			case L'P':
				return fail(L"regex: Unicode property escape not supported");
			default:
				if (chEsc >= L'1' && chEsc <= L'9') {
					auto n = std::make_shared<Node>();
					n->kind = Node::K::Backref;
					n->nGroup = static_cast<int32_t>(chEsc - L'0');
					m_bHasBackref = true;
					return n;
				}
				return mk_char(chEsc, ToFold());
			}
		}
		++m_nPos;
		return mk_char(c, ToFold());
	};

	parse_repeat = [&]() -> NodePtr {
		auto atom = parse_atom();
		if (!atom) {
			return nullptr;
		}
		while (m_nPos < m_wstrSrc.size()) {
			const wchar_t c = m_wstrSrc[m_nPos];
			int32_t nMin = 1, nMax = 1;
			bool bQuant = true;
			if (c == L'*') {
				nMin = 0;
				nMax = kInf;
				++m_nPos;
			} else if (c == L'+') {
				nMin = 1;
				nMax = kInf;
				++m_nPos;
			} else if (c == L'?') {
				nMin = 0;
				nMax = 1;
				++m_nPos;
			} else if (c == L'{') {
				const size_t nSavePos = m_nPos;
				++m_nPos;
				long long a = -1, b = -1;
				size_t nDigits = 0;
				while (m_nPos < m_wstrSrc.size()
					&& m_wstrSrc[m_nPos] >= L'0'
					&& m_wstrSrc[m_nPos] <= L'9')
				{
					a = (a < 0 ? 0 : a) * 10 + (m_wstrSrc[m_nPos] - L'0');
					++m_nPos;
					++nDigits;
				}
				if (nDigits == 0) {
					m_nPos = nSavePos;
					bQuant = false;
				} else if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'}') {
					++m_nPos;
					nMin = nMax = static_cast<int32_t>(a);
				} else if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L',') {
					++m_nPos;
					size_t nD2 = 0;
					while (m_nPos < m_wstrSrc.size()
						&& m_wstrSrc[m_nPos] >= L'0'
						&& m_wstrSrc[m_nPos] <= L'9')
					{
						b = (b < 0 ? 0 : b) * 10 + (m_wstrSrc[m_nPos] - L'0');
						++m_nPos;
						++nD2;
					}
					if (m_nPos >= m_wstrSrc.size() || m_wstrSrc[m_nPos] != L'}') {
						m_nPos = nSavePos;
						bQuant = false;
					} else {
						++m_nPos;
						nMin = static_cast<int32_t>(a);
						nMax = nD2 ? static_cast<int32_t>(b) : kInf;
					}
				} else {
					m_nPos = nSavePos;
					bQuant = false;
				}
				if (bQuant) {

					if (a > 65535 || b > 65535) {
						return fail(PcreErrorText(5));
					}
					if (b >= 0 && b < a) {
						return fail(PcreErrorText(4));
					}
				}
			} else {
				bQuant = false;
			}
			if (!bQuant) {
				break;
			}
			bool bLazy = false;
			bool bPossessive = false;
			if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'?') {
				bLazy = true;
				++m_nPos;
			} else if (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'+') {
				bPossessive = true;
				++m_nPos;
			}
			auto rep = std::make_shared<Node>();
			rep->kind = Node::K::Repeat;
			rep->nMin = nMin;
			rep->nMax = nMax;
			rep->bGreedy = !bLazy;
			rep->kids.push_back(atom);
			if (bPossessive) {
				auto atomic = std::make_shared<Node>();
				atomic->kind = Node::K::Atomic;
				atomic->kids.push_back(rep);
				m_bHasAtomic = true;
				atom = atomic;
			} else {
				atom = rep;
			}
		}
		return atom;
	};

	parse_concat = [&]() -> NodePtr {
		std::vector<NodePtr> kids;
		while (m_nPos < m_wstrSrc.size()) {
			skip_extended();
			if (m_nPos >= m_wstrSrc.size()) {
				break;
			}
			const wchar_t c = m_wstrSrc[m_nPos];
			if (c == L')' || c == L'|') {
				break;
			}
			auto pNode = parse_repeat();
			if (!pNode) {
				return nullptr;
			}
			kids.push_back(pNode);
		}
		if (kids.empty()) {
			auto chEsc = std::make_shared<Node>();
			chEsc->kind = Node::K::Empty;
			return chEsc;
		}
		if (kids.size() == 1) {
			return kids[0];
		}
		auto seq = std::make_shared<Node>();
		seq->kind = Node::K::Seq;
		seq->kids = std::move(kids);
		return seq;
	};

	parse_alt = [&]() -> NodePtr {
		std::vector<NodePtr> alts;
		auto nFirst = parse_concat();
		if (!nFirst) {
			return nullptr;
		}
		alts.push_back(nFirst);
		while (m_nPos < m_wstrSrc.size() && m_wstrSrc[m_nPos] == L'|') {
			++m_nPos;
			auto next = parse_concat();
			if (!next) {
				return nullptr;
			}
			alts.push_back(next);
		}
		if (alts.size() == 1) {
			return alts[0];
		}
		auto pNode = std::make_shared<Node>();
		pNode->kind = Node::K::Alt;
		pNode->kids = std::move(alts);
		return pNode;
	};

	auto root = parse_alt();
	if (!root) {
		return nullptr;
	}
	if (m_nPos != m_wstrSrc.size()) {
		return fail(PcreErrorText(3));
	}
	m_nGroupCount = m_nCapture - 1;
	return root;
}

int64_t RegexEngine::LengthBound(const NodePtr& pNode, bool bMaxBound) const
{
	switch (pNode->kind) {
	case Node::K::Char:
	case Node::K::Any:
	case Node::K::Class:
		return 1;
	case Node::K::Seq: {
		int64_t llTotal = 0;
		for (const auto& llKid : pNode->kids) {
			llTotal += LengthBound(llKid, bMaxBound);
		}
		return llTotal;
	}
	case Node::K::Alt: {
		int64_t best = bMaxBound ? 0 : std::numeric_limits<int64_t>::max();
		for (const auto& llKid : pNode->kids) {
			const int64_t llV = LengthBound(llKid, bMaxBound);
			best = bMaxBound ? std::max(best, llV) : std::min(best, llV);
		}
		return best;
	}
	case Node::K::Repeat: {
		const int64_t llKid = LengthBound(pNode->kids[0], bMaxBound);
		if (bMaxBound) {
			if (pNode->nMax == kInf) {
				return std::min<int64_t>(llKid * 64, 1 << 20);
			}
			return llKid * pNode->nMax;
		}
		return llKid * pNode->nMin;
	}
	case Node::K::Group:
		return LengthBound(pNode->kids[0], bMaxBound);
	case Node::K::Backref:
		return bMaxBound ? 256 : 0;
	default:
		return 0;
	}
}

void RegexEngine::CompileSeq(const std::vector<NodePtr>& seq)
{
	for (const auto& pNode : seq) {
		CompileNode(pNode);
	}
}

size_t RegexEngine::CompileSub(const std::vector<NodePtr>& seq)
{
	const size_t nStart = m_vecProg.size();
	CompileSeq(seq);
	Inst instrMatch;
	instrMatch.op = Op::Match;
	m_vecProg.push_back(instrMatch);
	return nStart;
}

void RegexEngine::CompileNode(const NodePtr& pNode)
{
	switch (pNode->kind) {
	case Node::K::Empty:
		return;
	case Node::K::Fail: {
		Inst refIn;
		refIn.op = Op::Fail;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Accept: {
		Inst refIn;
		refIn.op = Op::Accept;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Char: {
		Inst refIn;
		refIn.op = Op::Char;
		refIn.ch = pNode->ch;
		refIn.flags = pNode->ci;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Any: {
		Inst refIn;
		refIn.op = Op::Any;
		refIn.flags = pNode->dotall;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Class: {
		CharClass refClass;
		refClass.ranges = pNode->ranges;
		refClass.bNegated = pNode->neg;
		refClass.case_insensitive = pNode->ci;
		m_vecClasses.push_back(std::move(refClass));
		Inst refIn;
		refIn.op = Op::Class;
		refIn.class_index = static_cast<int32_t>(m_vecClasses.size() - 1);
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Seq:
		CompileSeq(pNode->kids);
		return;
	case Node::K::Alt: {
		std::vector<int32_t> jumps;
		for (size_t i = 0; i < pNode->kids.size(); ++i) {
			if (i + 1 < pNode->kids.size()) {
				Inst instrSp;
				instrSp.op = Op::Split;
				const int32_t nSplitIndex = static_cast<int32_t>(m_vecProg.size());
				m_vecProg.push_back(instrSp);
				m_vecProg[static_cast<size_t>(nSplitIndex)].x =
					static_cast<int32_t>(m_vecProg.size());
				CompileNode(pNode->kids[i]);
				Inst instrJp;
				instrJp.op = Op::Jump;
				jumps.push_back(static_cast<int32_t>(m_vecProg.size()));
				m_vecProg.push_back(instrJp);
				m_vecProg[static_cast<size_t>(nSplitIndex)].y =
					static_cast<int32_t>(m_vecProg.size());
			} else {
				CompileNode(pNode->kids[i]);
			}
		}
		for (int32_t j : jumps) {
			m_vecProg[static_cast<size_t>(j)].x = static_cast<int32_t>(m_vecProg.size());
		}
		return;
	}
	case Node::K::Group: {
		if (pNode->nGroup >= 1) {
			Inst instrSave;
			instrSave.op = Op::Save;
			instrSave.nGroup = pNode->nGroup * 2;
			m_vecProg.push_back(instrSave);
			CompileSeq({pNode->kids[0]});
			Inst instrSave2;
			instrSave2.op = Op::Save;
			instrSave2.nGroup = pNode->nGroup * 2 + 1;
			m_vecProg.push_back(instrSave2);
		} else {
			CompileSeq({pNode->kids[0]});
		}
		return;
	}
	case Node::K::Backref: {
		Inst refIn;
		refIn.op = Op::Backref;
		refIn.nGroup = pNode->nGroup;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::Begin: {
		Inst refIn;
		refIn.op = Op::AssertBegin;
		refIn.flags = pNode->multiline;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::End: {
		Inst refIn;
		refIn.op = Op::AssertEnd;
		refIn.flags = pNode->multiline;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::WordB: {
		Inst refIn;
		refIn.op = Op::WordB;
		refIn.flags = pNode->neg;
		m_vecProg.push_back(refIn);
		return;
	}
	case Node::K::LookAhead: {
		const int32_t nJumpPos = static_cast<int32_t>(m_vecProg.size());
		{
			Inst j;
			j.op = Op::Jump;
			m_vecProg.push_back(j);
		}
		const size_t nStart = CompileSub(pNode->kids);
		Inst refIn;
		refIn.op = Op::LookAhead;
		refIn.y = static_cast<int32_t>(nStart);
		refIn.flags = pNode->neg;
		m_vecProg.push_back(refIn);
		m_vecProg[static_cast<size_t>(nJumpPos)].x = static_cast<int32_t>(m_vecProg.size() - 1);
		return;
	}
	case Node::K::LookBehind: {
		m_bHasLookbehind = true;
		return;
	}
	case Node::K::Atomic: {
		m_bHasAtomic = true;
		const int32_t nJumpPos = static_cast<int32_t>(m_vecProg.size());
		{
			Inst j;
			j.op = Op::Jump;
			m_vecProg.push_back(j);
		}
		const size_t nStart = CompileSub(pNode->kids);
		Inst refIn;
		refIn.op = Op::Atomic;
		refIn.y = static_cast<int32_t>(nStart);
		m_vecProg.push_back(refIn);
		m_vecProg[static_cast<size_t>(nJumpPos)].x = static_cast<int32_t>(m_vecProg.size() - 1);
		return;
	}
	case Node::K::Repeat: {
		const NodePtr& body = pNode->kids[0];
		if (pNode->nMax == kInf) {
			for (int32_t i = 0; i < pNode->nMin; ++i) {
				CompileNode(body);
			}
			const int32_t nLoop = static_cast<int32_t>(m_vecProg.size());
			Inst instrSp;
			instrSp.op = Op::Split;
			m_vecProg.push_back(instrSp);
			const int32_t nBodyStart = static_cast<int32_t>(m_vecProg.size());
			CompileNode(body);
			Inst instrJp;
			instrJp.op = Op::Jump;
			instrJp.x = nLoop;
			m_vecProg.push_back(instrJp);
			const int32_t nAfter = static_cast<int32_t>(m_vecProg.size());
			m_vecProg[static_cast<size_t>(nLoop)].x = pNode->bGreedy ? nBodyStart : nAfter;
			m_vecProg[static_cast<size_t>(nLoop)].y = pNode->bGreedy ? nAfter : nBodyStart;
		} else {
			for (int32_t i = 0; i < pNode->nMin && i < pNode->nMax; ++i) {
				CompileNode(body);
			}
			if (pNode->nMax <= pNode->nMin) {
				return;
			}
			const int32_t nExtra = pNode->nMax - pNode->nMin;
			for (int32_t i = 0; i < nExtra; ++i) {
				Inst instrSp;
				instrSp.op = Op::Split;
				const int32_t nSplitIndex = static_cast<int32_t>(m_vecProg.size());
				m_vecProg.push_back(instrSp);
				const int32_t nBodyStart = static_cast<int32_t>(m_vecProg.size());
				CompileNode(body);
				const int32_t nAfter = static_cast<int32_t>(m_vecProg.size());
				m_vecProg[static_cast<size_t>(nSplitIndex)].x =
					pNode->bGreedy ? nBodyStart : nAfter;
				m_vecProg[static_cast<size_t>(nSplitIndex)].y =
					pNode->bGreedy ? nAfter : nBodyStart;
			}
		}
		return;
	}
	}
}

bool RegexEngine::RunProgram(const std::vector<Inst>& refProg, size_t nPc, size_t nSp,
							 MatchCtx& refCtx) const
{
	for (;;) {
		if (++refCtx.nSteps > refCtx.nMaxSteps) {
			return false;
		}
		if (nPc >= refProg.size()) {
			return false;
		}
		const Inst& refIn = refProg[nPc];
		switch (refIn.op) {
		case Op::Char: {
			if (nSp >= refCtx.wstrViewText.size()) {
				return false;
			}
			const wchar_t chTc = refCtx.wstrViewText[nSp];
			const bool bEq = refIn.flags ? (Fold(chTc) == Fold(refIn.ch)) : (chTc == refIn.ch);
			if (!bEq) {
				return false;
			}
			++nPc;
			++nSp;
			continue;
		}
		case Op::Any: {
			if (nSp >= refCtx.wstrViewText.size()) {
				return false;
			}
			if (!refIn.flags && refCtx.wstrViewText[nSp] == L'\n') {
				return false;
			}
			++nPc;
			++nSp;
			continue;
		}
		case Op::Class: {
			if (nSp >= refCtx.wstrViewText.size()) {
				return false;
			}
			const CharClass& refClass = m_vecClasses[static_cast<size_t>(refIn.class_index)];
			wchar_t chTc = refCtx.wstrViewText[nSp];
			if (refClass.case_insensitive) {
				chTc = Fold(chTc);
			}
			bool bHit = false;
			for (const auto& r : refClass.ranges) {
				if (chTc >= r.first && chTc <= r.second) {
					bHit = true;
					break;
				}
			}
			if (refClass.bNegated) {
				bHit = !bHit;
			}
			if (!bHit) {
				return false;
			}
			++nPc;
			++nSp;
			continue;
		}
		case Op::Split: {
			if (RunProgram(refProg, static_cast<size_t>(refIn.x), nSp, refCtx)) {
				return true;
			}
			nPc = static_cast<size_t>(refIn.y);
			continue;
		}
		case Op::Jump:
			nPc = static_cast<size_t>(refIn.x);
			continue;
		case Op::Save: {
			const size_t nSlot = static_cast<size_t>(refIn.nGroup);
			const int64_t llOld = nSlot < refCtx.caps.size() ? refCtx.caps[nSlot] : -1;
			if (nSlot < refCtx.caps.size()) {
				refCtx.caps[nSlot] = static_cast<int64_t>(nSp);
			}
			if (RunProgram(refProg, nPc + 1, nSp, refCtx)) {
				return true;
			}
			if (nSlot < refCtx.caps.size()) {
				refCtx.caps[nSlot] = llOld;
			}
			return false;
		}
		case Op::AssertBegin: {
			bool bOk = nSp == 0;
			if (!bOk && refIn.flags && nSp > 0 && refCtx.wstrViewText[nSp - 1] == L'\n') {
				bOk = true;
			}
			if (!bOk) {
				return false;
			}
			++nPc;
			continue;
		}
		case Op::AssertEnd: {
			bool bOk = nSp == refCtx.wstrViewText.size();
			if (!bOk
				&& !refIn.flags
				&& nSp + 1 == refCtx.wstrViewText.size()
				&& refCtx.wstrViewText[nSp] == L'\n')
			{
				bOk = true;
			}
			if (!bOk
				&& refIn.flags
				&& nSp < refCtx.wstrViewText.size()
				&& refCtx.wstrViewText[nSp] == L'\n')
			{
				bOk = true;
			}
			if (!bOk) {
				return false;
			}
			++nPc;
			continue;
		}
		case Op::WordB: {
			const bool before = nSp > 0 && IsWordChar(refCtx.wstrViewText[nSp - 1]);
			const bool nAfter =
				nSp < refCtx.wstrViewText.size() && IsWordChar(refCtx.wstrViewText[nSp]);
			const bool boundary = before != nAfter;

			const bool bOk = refIn.flags ? !boundary : boundary;
			if (!bOk) {
				return false;
			}
			++nPc;
			continue;
		}
		case Op::LookAhead: {
			int64_t ignored = -1;
			const bool bHit = RunSub(static_cast<size_t>(refIn.y), nSp, -1, refCtx, &ignored);
			if (refIn.flags ? bHit : !bHit) {
				return false;
			}
			++nPc;
			continue;
		}
		case Op::LookBehind: {
			bool bHit = false;
			const size_t min_len = static_cast<size_t>(std::max(0, refIn.min_len));
			const size_t max_len = static_cast<size_t>(std::max(0, refIn.max_len));
			for (size_t nStart = nSp + 1; nStart-- > 0;) {
				const size_t len = nSp - nStart;
				if (len < min_len) {
					continue;
				}
				if (len > max_len) {
					break;
				}
				int64_t ignored = -1;
				if (RunSub(static_cast<size_t>(refIn.y), nStart, static_cast<int64_t>(nSp), refCtx,
						   &ignored))
				{
					bHit = true;
					break;
				}
			}
			if (refIn.flags ? bHit : !bHit) {
				return false;
			}
			++nPc;
			continue;
		}
		case Op::Atomic: {
			int64_t end = -1;
			if (!RunSub(static_cast<size_t>(refIn.y), nSp, -1, refCtx, &end) || end < 0) {
				return false;
			}
			nSp = static_cast<size_t>(end);
			++nPc;
			continue;
		}
		case Op::Backref: {
			const size_t g = static_cast<size_t>(refIn.nGroup);
			if (g == 0 || 2 * g + 1 >= refCtx.caps.size()) {
				return false;
			}
			const int64_t b = refCtx.caps[2 * g];
			const int64_t chEsc = refCtx.caps[2 * g + 1];
			if (b < 0 || chEsc < b) {
				return false;
			}
			const size_t len = static_cast<size_t>(chEsc - b);
			if (nSp + len > refCtx.wstrViewText.size()) {
				return false;
			}
			for (size_t i = 0; i < len; ++i) {
				const wchar_t a = refCtx.wstrViewText[nSp + i];
				const wchar_t chOther = refCtx.wstrViewText[static_cast<size_t>(b) + i];
				const bool bEq = refIn.flags ? (Fold(a) == Fold(chOther)) : (a == chOther);
				if (!bEq) {
					return false;
				}
			}
			nSp += len;
			++nPc;
			continue;
		}
		case Op::Fail:

			return false;
		case Op::Accept:

			refCtx.llAtomicEnd = static_cast<int64_t>(nSp);
			return true;
		case Op::Match:
			if (refCtx.llRequireEnd >= 0 && static_cast<int64_t>(nSp) != refCtx.llRequireEnd) {
				return false;
			}
			refCtx.llAtomicEnd = static_cast<int64_t>(nSp);
			return true;
		}
	}
}

bool RegexEngine::RunSub(size_t nProgStart, size_t nSp, int64_t llRequireEnd, MatchCtx& refCtx,
						 int64_t* pllOutEnd) const
{
	const int64_t old_require = refCtx.llRequireEnd;
	const int64_t old_atomic = refCtx.llAtomicEnd;
	refCtx.llRequireEnd = llRequireEnd;
	refCtx.llAtomicEnd = -1;
	const bool bOk = RunProgram(m_vecProg, nProgStart, nSp, refCtx);
	if (bOk && pllOutEnd) {
		*pllOutEnd = refCtx.llAtomicEnd;
	}
	refCtx.llRequireEnd = old_require;
	refCtx.llAtomicEnd = old_atomic;
	return bOk;
}

namespace {

bool StartsWithNoCaseAt(std::wstring_view text, size_t pos, std::wstring_view prefix)
{
	if (pos + prefix.size() > text.size()) {
		return false;
	}
	for (size_t i = 0; i < prefix.size(); ++i) {
		wchar_t a = text[pos + i];
		wchar_t b = prefix[i];
		if (a >= L'A' && a <= L'Z') {
			a = static_cast<wchar_t>(a - L'A' + L'a');
		}
		if (b >= L'A' && b <= L'Z') {
			b = static_cast<wchar_t>(b - L'A' + L'a');
		}
		if (a != b) {
			return false;
		}
	}
	return true;
}

bool StripPcreStartOptions(std::wstring_view pattern, std::wstring* out_stripped, int* out_newline,
						   std::wstring* out_error)
{
	size_t pos = 0;
	struct Option {
		const wchar_t* m_pName;
		int m_nKind;
	};
	static constexpr Option kOptions[] = {
		{L"UTF8)", 1},
		{L"UTF)", 1},
		{L"UCP)", 2},
		{L"CR)", 3},
		{L"LF)", 4},
		{L"CRLF)", 5},
		{L"ANY)", 6},
		{L"ANYCRLF)", 7},
		{L"BSR_ANYCRLF)", 8},
		{L"BSR_UNICODE)", 9},
		{L"NO_AUTO_POSSESS)", 10},
		{L"NO_START_OPT)", 11},
		{L"NO_AUTO_CAPTURE)", 12},
		{L"LIMIT_MATCH=", 13},
		{L"LIMIT_RECURSION=", 14},
	};
	while (pattern.size() >= pos + 2 && pattern[pos] == L'(' && pattern[pos + 1] == L'*') {
		const size_t body = pos + 2;
		bool matched = false;
		for (const Option& option : kOptions) {
			const std::wstring_view name(option.m_pName);
			if (!StartsWithNoCaseAt(pattern, body, name)) {
				continue;
			}
			size_t next = body + name.size();
			if (option.m_nKind >= 13) {
				size_t digits = 0;
				while (next < pattern.size() && pattern[next] >= L'0' && pattern[next] <= L'9') {
					++next;
					++digits;
				}
				if (digits == 0 || next >= pattern.size() || pattern[next] != L')') {
					continue;
				}
				++next;
			}
			if (out_newline) {
				switch (option.m_nKind) {
				case 3:
					*out_newline = 1;
					break;
				case 4:
					*out_newline = 2;
					break;
				case 5:
					*out_newline = 3;
					break;
				case 6:
					*out_newline = 4;
					break;
				case 7:
					*out_newline = 5;
					break;
				case 8:
					*out_newline = 6;
					break;
				case 9:
					*out_newline = 7;
					break;
				default:
					break;
				}
			}
			pos = next;
			matched = true;
			break;
		}

		if (!matched) {
			break;
		}
	}
	if (out_stripped) {
		*out_stripped = std::wstring(pattern.substr(pos));
	}
	return true;
}

constexpr wchar_t kPcrePosixWordStart[] = L"[:<:]]";
constexpr wchar_t kPcrePosixWordEnd[] = L"[:>:]]";

bool MatchPosixWordBoundary(std::wstring_view pattern, size_t pos, const wchar_t* lpcwszFragment,
							size_t* pLength)
{
	std::wstring boundary;
	boundary.reserve(7);
	boundary.push_back(L'[');
	boundary += lpcwszFragment;
	if (pattern.compare(pos, boundary.size(), boundary) != 0) {
		return false;
	}
	if (pLength) {
		*pLength = boundary.size();
	}
	return true;
}

std::wstring TranslatePcreWordBoundaries(std::wstring_view pattern)
{
	std::wstring out;
	out.reserve(pattern.size());
	for (size_t i = 0; i < pattern.size();) {
		size_t nBoundaryLength = 0;
		if (MatchPosixWordBoundary(pattern, i, kPcrePosixWordStart, &nBoundaryLength)) {
			out += L"\\b(?=\\w)";
			i += nBoundaryLength;
			continue;
		}
		if (MatchPosixWordBoundary(pattern, i, kPcrePosixWordEnd, &nBoundaryLength)) {
			out += L"\\b(?=\\W|$)";
			i += nBoundaryLength;
			continue;
		}
		out.push_back(pattern[i]);
		++i;
	}
	return out;
}

}

std::shared_ptr<const RegexEngine> RegexEngine::Compile(std::wstring_view wstrViewPattern,
														bool bCaseSensitive, std::wstring* pError)
{
	if (pError) {
		pError->clear();
	}

	std::wstring stripped;
	int newline_mode = 0;
	std::wstring pre_error;
	if (!StripPcreStartOptions(wstrViewPattern, &stripped, &newline_mode, &pre_error)) {
		if (pError) {
			*pError = pre_error;
		}
		return nullptr;
	}

	if (stripped.find(L"(*MARK") != std::wstring::npos
		&& stripped.find(L"(*MARK:") == std::wstring::npos)
	{
		if (pError) {
			*pError = L"(*MARK) must have an argument";
		}
		return nullptr;
	}
	const std::wstring translated = TranslatePcreWordBoundaries(stripped);
	auto eng = std::shared_ptr<RegexEngine>(new RegexEngine());
	eng->m_bCaseSensitive = bCaseSensitive;
	eng->m_nNewlineMode = newline_mode;
	auto root = eng->Parse(translated, pError);
	if (!root || !eng->m_bParseOk) {
		if (pError
			&& (translated.find(L"(?R") != std::wstring::npos
			|| translated.find(L"(?[") != std::wstring::npos))
		{
			*pError = L"(?R or (?[+-]digits must be followed by )";
		}
		return nullptr;
	}
	eng->CompileNode(root);
	Inst instrMatch;
	instrMatch.op = Op::Match;
	eng->m_vecProg.push_back(instrMatch);
	eng->m_bValid = true;
	return eng;
}

bool RegexEngine::SearchFrom(std::wstring_view wstrViewText, size_t nStart, size_t* pnMatchBegin,
							 size_t* pnMatchEnd) const
{
	if (!m_bValid) {
		return false;
	}
	const bool anchored_begin = !m_vecProg.empty() && m_vecProg[0].op == Op::AssertBegin;
	const size_t begin = anchored_begin ? 0 : nStart;
	for (size_t nSp = begin; nSp <= wstrViewText.size(); ++nSp) {
		MatchCtx refCtx;
		refCtx.wstrViewText = wstrViewText;
		refCtx.caps.assign(static_cast<size_t>(2 * (m_nGroupCount + 2)), -1);
		refCtx.nSteps = 0;
		if (RunProgram(m_vecProg, 0, nSp, refCtx)) {
			if (pnMatchBegin) {
				*pnMatchBegin = nSp;
			}
			if (pnMatchEnd) {
				*pnMatchEnd =
					refCtx.llAtomicEnd >= 0 ? static_cast<size_t>(refCtx.llAtomicEnd) : nSp;
			}
			return true;
		}
		if (anchored_begin) {
			break;
		}
	}
	return false;
}

bool RegexEngine::Search(std::wstring_view wstrViewText) const
{
	return SearchFrom(wstrViewText, 0, nullptr, nullptr);
}

bool RegexEngine::MatchWhole(std::wstring_view wstrViewText) const
{
	if (!m_bValid) {
		return false;
	}
	MatchCtx refCtx;
	refCtx.wstrViewText = wstrViewText;
	refCtx.caps.assign(static_cast<size_t>(2 * (m_nGroupCount + 2)), -1);
	refCtx.llRequireEnd = static_cast<int64_t>(wstrViewText.size());
	refCtx.nSteps = 0;
	return RunProgram(m_vecProg, 0, 0, refCtx);
}

bool RegexEngine::Find(std::wstring_view wstrViewText, size_t nStart, size_t* pnMatchBegin,
					   size_t* pnMatchEnd) const
{
	return SearchFrom(wstrViewText, nStart, pnMatchBegin, pnMatchEnd);
}

}
