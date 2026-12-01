#pragma once
#ifndef REGEX_ENGINE_H9CC209ADECAD68512592C0B2B1B15AC8
#define REGEX_ENGINE_H9CC209ADECAD68512592C0B2B1B15AC8

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ev::search {

class RegexEngine {
	public:
	static const wchar_t* PcreErrorText(int nCode);

	static std::shared_ptr<const RegexEngine> Compile(std::wstring_view wstrViewPattern,
													  bool bCaseSensitive, std::wstring* pError);

	bool Search(std::wstring_view wstrViewText) const;

	bool MatchWhole(std::wstring_view wstrViewText) const;

	bool Find(std::wstring_view wstrViewText, size_t nStart, size_t* pnMatchBegin,
			  size_t* pnMatchEnd) const;

	bool IsValid() const { return m_bValid; }

	bool HasLookbehind() const { return m_bHasLookbehind; }
	bool HasBackref() const { return m_bHasBackref; }
	bool HasAtomic() const { return m_bHasAtomic; }

	private:
	RegexEngine() = default;

	struct Node;
	using NodePtr = std::shared_ptr<Node>;

	enum class Op : uint8_t {
		Char,
		Any,
		Class,
		Split,
		Jump,
		Save,
		AssertBegin,
		AssertEnd,
		WordB,
		LookAhead,
		LookBehind,
		Atomic,
		Backref,
		Fail,
		Accept,
		Match
	};
	struct Inst {
		Op op = Op::Match;
		wchar_t ch = 0;
		bool flags = false;
		int32_t x = 0;
		int32_t y = 0;
		int32_t min_len = 0;
		int32_t max_len = 0;
		int32_t nGroup = 0;
		int32_t class_index = 0;
	};
	struct CharClass {
		std::vector<std::pair<wchar_t, wchar_t>> ranges;
		bool bNegated = false;
		bool case_insensitive = false;
	};
	struct MatchCtx {
		std::wstring_view wstrViewText;
		std::vector<int64_t> caps;
		int64_t llRequireEnd = -1;
		int64_t llAtomicEnd = -1;
		size_t nSteps = 0;
		size_t nMaxSteps = 4000000;
	};

	bool RunProgram(const std::vector<Inst>& refProg, size_t nPc, size_t nSp,
					MatchCtx& refCtx) const;
	bool RunSub(size_t nProgStart, size_t nSp, int64_t llRequireEnd, MatchCtx& refCtx,
				int64_t* pllOutEnd) const;
	bool SearchFrom(std::wstring_view wstrViewText, size_t nStart, size_t* pnMatchBegin,
					size_t* pnMatchEnd) const;
	int64_t LengthBound(const NodePtr& pNode, bool bMaxBound) const;

	NodePtr Parse(std::wstring_view wstrViewPattern, std::wstring* pError);
	void CompileSeq(const std::vector<NodePtr>& seq);
	void CompileNode(const NodePtr& pNode);
	size_t CompileSub(const std::vector<NodePtr>& seq);
	void Patch(int32_t index, int32_t value);

	std::vector<Inst> m_vecProg;
	std::vector<CharClass> m_vecClasses;
	bool m_bCaseSensitive = false;
	bool m_bMultiline = false;
	bool m_bDotAll = false;
	bool m_bExtended = false;
	size_t m_nGroupCount = 0;
	bool m_bValid = false;

	int m_nNewlineMode = 0;
	bool m_bHasLookbehind = false;
	bool m_bHasBackref = false;
	bool m_bHasAtomic = false;

	std::wstring_view m_wstrSrc;
	size_t m_nPos = 0;
	std::wstring* m_pErr = nullptr;
	bool m_bParseOk = true;
	int m_nScopeCi = 0;
	int m_nScopeMl = 0;
	int m_nScopeDotAll = 0;
	int m_nScopeExt = 0;
	int m_nCapture = 0;
	bool ToFold() const;

	friend struct RegexParserAccess;
};

}

#endif REGEX_ENGINE_H9CC209ADECAD68512592C0B2B1B15AC8
