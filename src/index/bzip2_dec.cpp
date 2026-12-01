#include "ev/index.h"

#include <algorithm>
#include <cstring>
#include <queue>
#include <utility>
#include <vector>

namespace ev::index::db {
namespace {

constexpr uint64_t kBlockMagic = 0x314159265359ull;
constexpr uint64_t kEndMagic = 0x177245385090ull;
constexpr uint32_t kMaxGroups = 6;
constexpr uint32_t kMaxAlpha = 258;

struct Crc32Table {
	uint32_t m_ulV[256];
	Crc32Table()
	{
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i << 24;
			for (int k = 0; k < 8; ++k) {
				c = (c & 0x80000000u) ? ((c << 1) ^ 0x04C11DB7u) : (c << 1);
			}
			m_ulV[i] = c;
		}
	}
};

const Crc32Table& GetCrcTable()
{
	static const Crc32Table s_table;
	return s_table;
}

uint32_t CrcUpdate(uint32_t crc, const uint8_t* p, size_t n)
{
	const uint32_t* tab = GetCrcTable().m_ulV;
	for (size_t i = 0; i < n; ++i) {
		crc = (crc << 8) ^ tab[((crc >> 24) ^ p[i]) & 0xFFu];
	}
	return crc;
}

class BitReader {
	public:
	BitReader(const uint8_t* p, size_t n) : m_pData(p), m_nBits(n * 8) {}
	bool Read(uint32_t n, uint32_t* pOut)
	{
		uint32_t v = 0;
		for (uint32_t i = 0; i < n; ++i) {
			if (m_nPos >= m_nBits) {
				return false;
			}
			v = (v << 1) | ((m_pData[m_nPos >> 3] >> (7 - (m_nPos & 7))) & 1u);
			++m_nPos;
		}
		*pOut = v;
		return true;
	}
	bool ReadBit(uint32_t* pOut) { return Read(1, pOut); }

	private:
	const uint8_t* m_pData;
	size_t m_nBits;
	size_t m_nPos = 0;
};

struct HuffTable {
	int32_t m_nLimit[23]{};
	int32_t m_nBase[23]{};
	int32_t m_nPerm[kMaxAlpha]{};
	int32_t m_nMinLen = 0;
	int32_t m_nMaxLen = 0;
};

bool BuildHuff(const uint16_t* pLens, int32_t nAlpha, HuffTable* pTable)
{
	int32_t nMin = 32, nMax = 0;
	for (int32_t i = 0; i < nAlpha; ++i) {
		const int32_t nLen = pLens[i];
		if (nLen < 1 || nLen > 20) {
			return false;
		}
		if (nLen < nMin) {
			nMin = nLen;
		}
		if (nLen > nMax) {
			nMax = nLen;
		}
	}
	pTable->m_nMinLen = nMin;
	pTable->m_nMaxLen = nMax;
	int32_t pp = 0;
	for (int32_t nLen = nMin; nLen <= nMax; ++nLen) {
		for (int32_t i = 0; i < nAlpha; ++i) {
			if (pLens[i] == nLen) {
				pTable->m_nPerm[pp++] = i;
			}
		}
	}
	for (int32_t i = 0; i < 23; ++i) {
		pTable->m_nBase[i] = 0;
	}
	for (int32_t i = 0; i < nAlpha; ++i) {
		++pTable->m_nBase[pLens[i] + 1];
	}
	for (int32_t i = 1; i < 23; ++i) {
		pTable->m_nBase[i] += pTable->m_nBase[i - 1];
	}
	for (int32_t i = 0; i < 23; ++i) {
		pTable->m_nLimit[i] = 0;
	}
	int32_t vec = 0;
	for (int32_t nLen = nMin; nLen <= nMax; ++nLen) {
		vec += (pTable->m_nBase[nLen + 1] - pTable->m_nBase[nLen]);
		pTable->m_nLimit[nLen] = vec - 1;
		vec <<= 1;
	}
	for (int32_t nLen = nMin + 1; nLen <= nMax; ++nLen) {
		pTable->m_nBase[nLen] = ((pTable->m_nLimit[nLen - 1] + 1) << 1) - pTable->m_nBase[nLen];
	}
	return true;
}

int32_t DecodeSym(BitReader* pBr, const HuffTable& refTable)
{
	int32_t nLen = refTable.m_nMinLen;
	uint32_t nVec = 0;
	if (!pBr->Read(static_cast<uint32_t>(nLen), &nVec)) {
		return -1;
	}
	for (;;) {
		if (nLen > 20) {
			return -1;
		}
		if (static_cast<int32_t>(nVec) <= refTable.m_nLimit[nLen]) {
			break;
		}
		uint32_t nBit = 0;
		if (!pBr->ReadBit(&nBit)) {
			return -1;
		}
		nVec = (nVec << 1) | nBit;
		++nLen;
	}
	if (nLen > refTable.m_nMaxLen) {
		return -1;
	}
	const int32_t nIdx = static_cast<int32_t>(nVec) - refTable.m_nBase[nLen];
	if (nIdx < 0 || nIdx >= kMaxAlpha) {
		return -1;
	}
	return refTable.m_nPerm[nIdx];
}

bool DecodeRle1(const uint8_t* pIn, size_t nIn, std::vector<uint8_t>* pOut, size_t nMaxOut)
{
	if (nIn == 0) {
		return true;
	}
	size_t nReads = 1;
	uint8_t k0 = pIn[0];
	int64_t out_len = 0;
	uint8_t out_ch = 0;
	auto ReadB = [&](uint8_t* pV) {
		const size_t nIdx = nReads;
		++nReads;
		*pV = (nIdx < nIn) ? pIn[nIdx] : 0;
	};
	auto End = [&]() { return nReads == nIn + 1; };
	auto Flush = [&](int64_t n) -> bool {
		if (n < 0 || pOut->size() + static_cast<size_t>(n) > nMaxOut) {
			return false;
		}
		for (int64_t k = 0; k < n; ++k) {
			pOut->push_back(out_ch);
		}
		return true;
	};
	uint8_t k1 = 0;
	for (;;) {
		if (!Flush(out_len)) {
			return false;
		}
		out_len = 0;
		if (End()) {
			return true;
		}
		out_len = 1;
		out_ch = k0;
		ReadB(&k1);
		if (End()) {
			continue;
		}
		if (k1 != k0) {
			k0 = k1;
			continue;
		}
		out_len = 2;
		ReadB(&k1);
		if (End()) {
			continue;
		}
		if (k1 != k0) {
			k0 = k1;
			continue;
		}
		out_len = 3;
		ReadB(&k1);
		if (End()) {
			continue;
		}
		if (k1 != k0) {
			k0 = k1;
			continue;
		}
		ReadB(&k1);
		out_len = static_cast<int64_t>(k1) + 4;
		ReadB(&k0);
	}
}

bool InverseBwt(const uint8_t* pLast, size_t n, uint32_t nOrigPtr, std::vector<uint8_t>* pOut)
{
	if (n == 0 || nOrigPtr >= n) {
		return false;
	}

	std::vector<int32_t> lf(n);
	int32_t aCount[256] = {0};
	for (size_t i = 0; i < n; ++i) {
		++aCount[pLast[i]];
	}
	int32_t aStart[256] = {0};
	int32_t nSum = 0;
	for (int32_t c = 0; c < 256; ++c) {
		aStart[c] = nSum;
		nSum += aCount[c];
	}
	int32_t aSeen[256] = {0};
	for (size_t i = 0; i < n; ++i) {
		const uint8_t uc = pLast[i];
		lf[i] = aStart[uc] + aSeen[uc];
		++aSeen[uc];
	}
	const size_t nBase = pOut->size();
	pOut->resize(nBase + n);
	size_t pos = nOrigPtr;
	for (size_t k = n; k-- > 0;) {
		(*pOut)[nBase + k] = pLast[pos];
		pos = static_cast<size_t>(lf[pos]);
	}
	return true;
}

bool DecodeBlock(BitReader* pBr, uint32_t nLevel, uint32_t nBlockCrc, std::vector<uint8_t>* pOut,
				 size_t nMaxOut, string* pErr)
{
	const uint32_t nMaxBlock = nLevel * 100000u;
	uint32_t nRandomized = 0, nOrigPtr = 0;
	if (!pBr->ReadBit(&nRandomized) || !pBr->Read(24, &nOrigPtr)) {
		if (pErr) {
			*pErr = "bzip2: truncated block header";
		}
		return false;
	}
	if (nRandomized != 0) {
		if (pErr) {
			*pErr = "bzip2: randomised blocks are not supported";
		}
		return false;
	}

	bool aUsed[256] = {false};
	uint32_t nInUse16 = 0;
	if (!pBr->Read(16, &nInUse16)) {
		if (pErr) {
			*pErr = "bzip2: truncated symbol bitmap";
		}
		return false;
	}
	for (uint32_t g = 0; g < 16; ++g) {
		if (((nInUse16 >> (15 - g)) & 1u) == 0) {
			continue;
		}
		uint32_t nMap = 0;
		if (!pBr->Read(16, &nMap)) {
			return false;
		}
		for (uint32_t b = 0; b < 16; ++b) {
			if ((nMap >> (15 - b)) & 1u) {
				aUsed[g * 16 + b] = true;
			}
		}
	}
	uint8_t aMtf[256];
	uint32_t nUsed = 0;
	for (uint32_t b = 0; b < 256; ++b) {
		if (aUsed[b]) {
			aMtf[nUsed++] = static_cast<uint8_t>(b);
		}
	}
	if (nUsed == 0 || nUsed > 256) {
		return false;
	}
	const uint32_t nAlpha = nUsed + 2;
	const int32_t nEob = static_cast<int32_t>(nAlpha) - 1;

	uint32_t nGroups = 0, nSelectors = 0;
	if (!pBr->Read(3, &nGroups) || nGroups < 2 || nGroups > kMaxGroups) {
		return false;
	}
	if (!pBr->Read(15, &nSelectors) || nSelectors < 1) {
		return false;
	}
	std::vector<uint8_t> aSelector(nSelectors);
	{
		uint8_t aGroupOrder[kMaxGroups] = {0, 1, 2, 3, 4, 5};
		for (uint32_t i = 0; i < nSelectors; ++i) {
			uint32_t nUnary = 0, nBit = 0;
			for (;;) {
				if (!pBr->ReadBit(&nBit)) {
					if (pErr) {
						*pErr = "bzip2: truncated selector";
					}
					return false;
				}
				if (nBit == 0) {
					break;
				}
				++nUnary;
				if (nUnary >= nGroups) {
					return false;
				}
			}
			const uint8_t nGroup = aGroupOrder[nUnary];
			aSelector[i] = nGroup;
			for (uint32_t k = nUnary; k > 0; --k) {
				aGroupOrder[k] = aGroupOrder[k - 1];
			}
			aGroupOrder[0] = nGroup;
		}
	}

	uint16_t aLens[kMaxGroups][kMaxAlpha] = {{0}};
	for (uint32_t g = 0; g < nGroups; ++g) {
		uint32_t nCur = 0;
		if (!pBr->Read(5, &nCur)) {
			return false;
		}
		for (uint32_t s = 0; s < nAlpha; ++s) {
			for (;;) {
				if (nCur < 1 || nCur > 20) {
					return false;
				}
				uint32_t nBit = 0;
				if (!pBr->ReadBit(&nBit)) {
					return false;
				}
				if (nBit == 0) {
					break;
				}
				uint32_t nSign = 0;
				if (!pBr->ReadBit(&nSign)) {
					return false;
				}

				if (nSign == 0) {
					++nCur;
				} else {
					--nCur;
				}
			}
			aLens[g][s] = static_cast<uint16_t>(nCur);
		}
	}
	HuffTable aTables[kMaxGroups];
	for (uint32_t g = 0; g < nGroups; ++g) {
		if (!BuildHuff(aLens[g], static_cast<int32_t>(nAlpha), &aTables[g])) {
			return false;
		}
	}

	uint32_t nSymIndex = 0;
	uint32_t nGroupIdx = 0;
	auto NextSym = [&]() -> int32_t {
		if (nSymIndex >= nSelectors * 50u) {
			return -1;
		}
		if ((nSymIndex % 50u) == 0) {
			nGroupIdx = aSelector[nSymIndex / 50u];
		}
		++nSymIndex;
		return DecodeSym(pBr, aTables[nGroupIdx]);
	};

	std::vector<uint8_t> tt;
	tt.reserve(nMaxBlock);
	int32_t nSym = NextSym();
	while (nSym >= 0 && nSym != nEob) {
		if (nSym <= 1) {
			int64_t es = -1;
			int64_t N = 1;
			do {
				if (nSym == 0) {
					es += N;
				} else {
					es += 2 * N;
				}
				N <<= 1;
				if (N > (1ll << 32)) {
					return false;
				}
				nSym = NextSym();
				if (nSym < 0) {
					return false;
				}
			} while (nSym <= 1);
			es += 1;
			if (es < 0 || tt.size() + static_cast<size_t>(es) > nMaxBlock) {
				return false;
			}
			const uint8_t uc = aMtf[0];
			for (int64_t k = 0; k < es; ++k) {
				tt.push_back(uc);
			}
		} else {
			const uint32_t nIdx = static_cast<uint32_t>(nSym - 1);
			if (nIdx >= nUsed) {
				if (pErr) {
					*pErr = "bzip2: MTF index out of range";
				}
				return false;
			}
			const uint8_t tmp = aMtf[nIdx];
			for (uint32_t k = nIdx; k > 0; --k) {
				aMtf[k] = aMtf[k - 1];
			}
			aMtf[0] = tmp;
			tt.push_back(tmp);
			if (tt.size() > nMaxBlock) {
				if (pErr) {
					*pErr = "bzip2: block data exceeds the limit";
				}
				return false;
			}
			nSym = NextSym();
		}
	}
	if (nSym < 0) {
		if (pErr) {
			*pErr = "bzip2: truncated MTF/Huffman data stream";
		}
		return false;
	}
	if (tt.empty()) {
		if (pErr) {
			*pErr = "bzip2: empty block";
		}
		return false;
	}

	std::vector<uint8_t> rle1;
	if (!InverseBwt(tt.data(), tt.size(), nOrigPtr, &rle1)) {
		if (pErr) {
			*pErr = "bzip2: inverse BWT failed";
		}
		return false;
	}

	const size_t nBlockStart = pOut->size();
	if (nBlockStart + nMaxBlock > nMaxOut) {
		if (pErr) {
			*pErr = "bzip2: decompressed output exceeds the limit";
		}
		return false;
	}
	if (!DecodeRle1(rle1.data(), rle1.size(), pOut, nMaxOut)) {
		if (pErr) {
			*pErr = "bzip2: RLE1 decode failed";
		}
		return false;
	}

	const size_t nBlockLen = pOut->size() - nBlockStart;
	(void)nBlockLen;
	uint32_t nCrc = 0xFFFFFFFFu;
	nCrc = CrcUpdate(nCrc, pOut->data() + nBlockStart, nBlockLen);
	if ((~nCrc) != nBlockCrc) {
		if (pErr) {
			*pErr = "bzip2: block CRC check failed";
		}
		return false;
	}
	return true;
}

}

bool Bz2Decompress(const uint8_t* pIn, size_t nIn, std::vector<uint8_t>* pOut, size_t nMaxOut,
				   string* pErr)
{
	if (!pIn || !pOut) {
		return false;
	}
	pOut->clear();
	if (nIn < 4 || std::memcmp(pIn, "BZh", 3) != 0) {
		if (pErr) {
			*pErr = "bzip2: missing 'BZh' header";
		}
		return false;
	}
	const uint32_t nLevel = static_cast<uint32_t>(pIn[3] - '0');
	if (nLevel < 1 || nLevel > 9) {
		if (pErr) {
			*pErr = "bzip2: invalid level byte";
		}
		return false;
	}
	if (nMaxOut == 0) {
		nMaxOut = 1536ull * 1024ull * 1024ull;
	}

	BitReader br(pIn + 4, nIn - 4);
	uint32_t nCombinedCrc = 0;
	for (;;) {
		uint32_t nHi = 0, nLo = 0, nBlockCrc = 0;
		if (!br.Read(24, &nHi) || !br.Read(24, &nLo)) {
			if (pErr) {
				*pErr = "bzip2: truncated stream (block header)";
			}
			return false;
		}
		const uint64_t nMagic = (static_cast<uint64_t>(nHi) << 24) | nLo;
		if (nMagic == kEndMagic) {
			uint32_t nStreamCrc = 0;
			if (!br.Read(32, &nStreamCrc)) {
				if (pErr) {
					*pErr = "bzip2: truncated stream (end CRC)";
				}
				return false;
			}
			if (nStreamCrc != nCombinedCrc) {
				if (pErr) {
					*pErr = "bzip2: combined CRC check failed";
				}
				return false;
			}
			return true;
		}
		if (nMagic != kBlockMagic) {
			if (pErr) {
				*pErr = "bzip2: invalid block magic";
			}
			return false;
		}
		if (!br.Read(32, &nBlockCrc)) {
			if (pErr) {
				*pErr = "bzip2: truncated block CRC";
			}
			return false;
		}
		nCombinedCrc = ((nCombinedCrc << 1) | (nCombinedCrc >> 31)) ^ nBlockCrc;
		if (!DecodeBlock(&br, nLevel, nBlockCrc, pOut, nMaxOut, pErr)) {
			return false;
		}
	}
}

namespace {

class BitWriter {
	public:
	explicit BitWriter(std::vector<uint8_t>* pOut) : m_pOut(pOut) {}
	void Write(uint32_t nBits, uint32_t nValue)
	{
		for (uint32_t i = nBits; i-- > 0;) {
			m_nCur = (m_nCur << 1) | ((nValue >> i) & 1u);
			if (++m_nBitCount == 8) {
				m_pOut->push_back(static_cast<uint8_t>(m_nCur));
				m_nCur = 0;
				m_nBitCount = 0;
			}
		}
	}
	void WriteBit(uint32_t nBit) { Write(1, nBit); }
	void Flush()
	{
		if (m_nBitCount != 0) {
			m_nCur <<= (8 - m_nBitCount);
			m_pOut->push_back(static_cast<uint8_t>(m_nCur));
			m_nCur = 0;
			m_nBitCount = 0;
		}
	}

	private:
	std::vector<uint8_t>* m_pOut;
	uint32_t m_nCur = 0;
	uint32_t m_nBitCount = 0;
};

void AppendRle1Piece(uint8_t ucCh, uint32_t nPiece, std::vector<uint8_t>* pOut)
{
	if (nPiece >= 4) {
		pOut->push_back(ucCh);
		pOut->push_back(ucCh);
		pOut->push_back(ucCh);
		pOut->push_back(ucCh);
		pOut->push_back(static_cast<uint8_t>(nPiece - 4));
	} else {
		for (uint32_t i = 0; i < nPiece; ++i) {
			pOut->push_back(ucCh);
		}
	}
}

uint32_t Rle1PieceBytes(uint32_t nPiece)
{
	return nPiece >= 4 ? 5u : nPiece;
}

std::vector<int32_t> BuildCyclicSuffixArray(const std::vector<uint8_t>& s)
{
	const int32_t n = static_cast<int32_t>(s.size());
	std::vector<int32_t> p(n), c(n), pn(n), cn(n);
	std::vector<int32_t> cnt(std::max<int32_t>(n, 256) + 1, 0);
	const int32_t kAlphabet = 256;
	for (int32_t i = 0; i < n; ++i) {
		++cnt[s[i]];
	}
	for (int32_t i = 1; i < kAlphabet; ++i) {
		cnt[i] += cnt[i - 1];
	}
	for (int32_t i = 0; i < n; ++i) {
		p[--cnt[s[i]]] = i;
	}
	c[p[0]] = 0;
	int32_t nClasses = 1;
	for (int32_t i = 1; i < n; ++i) {
		if (s[p[i]] != s[p[i - 1]]) {
			++nClasses;
		}
		c[p[i]] = nClasses - 1;
	}
	for (int32_t nStep = 1; nStep < n; nStep <<= 1) {
		for (int32_t i = 0; i < n; ++i) {
			pn[i] = p[i] - nStep;
			if (pn[i] < 0) {
				pn[i] += n;
			}
		}
		for (int32_t i = 0; i < nClasses; ++i) {
			cnt[i] = 0;
		}
		for (int32_t i = 0; i < n; ++i) {
			++cnt[c[pn[i]]];
		}
		for (int32_t i = 1; i < nClasses; ++i) {
			cnt[i] += cnt[i - 1];
		}
		for (int32_t i = n - 1; i >= 0; --i) {
			p[--cnt[c[pn[i]]]] = pn[i];
		}
		cn[p[0]] = 0;
		int32_t nNewClasses = 1;
		for (int32_t i = 1; i < n; ++i) {
			const int32_t nCur1 = c[p[i]];
			const int32_t nCur2 = c[(p[i] + nStep) % n];
			const int32_t nPrev1 = c[p[i - 1]];
			const int32_t nPrev2 = c[(p[i - 1] + nStep) % n];
			if (nCur1 != nPrev1 || nCur2 != nPrev2) {
				++nNewClasses;
			}
			cn[p[i]] = nNewClasses - 1;
		}
		c.swap(cn);
		nClasses = nNewClasses;
		if (nClasses == n) {
			break;
		}
	}
	return p;
}

void BuildHuffmanLens(const std::vector<uint16_t>& vecSyms, uint32_t nAlpha,
					  std::vector<uint16_t>* pLens)
{
	std::vector<uint64_t> vecFreq(nAlpha, 0);
	for (uint16_t nSym : vecSyms) {
		++vecFreq[nSym];
	}
	struct HNode {
		uint64_t m_ullWeight = 0;
		int32_t m_nLeft = -1;
		int32_t m_nRight = -1;
	};
	std::vector<HNode> vecNodes;
	vecNodes.reserve(nAlpha * 2);
	struct LessNode {
		const std::vector<HNode>* m_pNodes = nullptr;
		bool operator()(int32_t a, int32_t b) const
		{
			const uint64_t wa = (*m_pNodes)[a].m_ullWeight;
			const uint64_t wb = (*m_pNodes)[b].m_ullWeight;
			return wa != wb ? wa > wb : a > b;
		}
	};

	for (uint32_t i = 0; i < nAlpha; ++i) {
		HNode tagNode;
		tagNode.m_ullWeight = vecFreq[i] == 0 ? 1 : vecFreq[i];
		vecNodes.push_back(tagNode);
	}
	LessNode tagLess;
	tagLess.m_pNodes = &vecNodes;
	std::priority_queue<int32_t, std::vector<int32_t>, LessNode> pq(tagLess);
	for (uint32_t i = 0; i < nAlpha; ++i) {
		pq.push(static_cast<int32_t>(i));
	}
	while (pq.size() > 1) {
		const int32_t a = pq.top();
		pq.pop();
		const int32_t b = pq.top();
		pq.pop();
		HNode tagNode;
		tagNode.m_ullWeight = vecNodes[a].m_ullWeight + vecNodes[b].m_ullWeight;
		tagNode.m_nLeft = a;
		tagNode.m_nRight = b;
		const int32_t idx = static_cast<int32_t>(vecNodes.size());
		vecNodes.push_back(tagNode);
		pq.push(idx);
	}
	const int32_t nRoot = pq.top();
	std::vector<uint16_t> vecLen(nAlpha, 0);
	int32_t nMaxLen = 0;

	std::vector<std::pair<int32_t, uint32_t>> stack;
	stack.push_back({nRoot, 0});
	while (!stack.empty()) {
		const auto [idx, nDepth] = stack.back();
		stack.pop_back();
		const HNode& refNode = vecNodes[idx];
		if (refNode.m_nLeft < 0 && refNode.m_nRight < 0) {
			const uint32_t nLen = nDepth == 0 ? 1 : nDepth;
			vecLen[idx] = static_cast<uint16_t>(nLen);
			if (static_cast<int32_t>(nLen) > nMaxLen) {
				nMaxLen = static_cast<int32_t>(nLen);
			}
			continue;
		}
		stack.push_back({refNode.m_nLeft, nDepth + 1});
		stack.push_back({refNode.m_nRight, nDepth + 1});
	}
	if (nMaxLen > 20) {

		uint32_t nBits = 1;
		while ((1u << nBits) < nAlpha) {
			++nBits;
		}
		for (uint32_t i = 0; i < nAlpha; ++i) {
			vecLen[i] = static_cast<uint16_t>(nBits);
		}
	}
	*pLens = std::move(vecLen);
}

void AssignCanonicalCodes(const std::vector<uint16_t>& vecLens, std::vector<uint32_t>* pCodes)
{
	const uint32_t nAlpha = static_cast<uint32_t>(vecLens.size());
	uint32_t nMin = 32, nMax = 0;
	for (uint32_t i = 0; i < nAlpha; ++i) {
		if (vecLens[i] < nMin) {
			nMin = vecLens[i];
		}
		if (vecLens[i] > nMax) {
			nMax = vecLens[i];
		}
	}
	std::vector<uint32_t> vecCode(nAlpha, 0);
	uint32_t nVec = 0;
	for (uint32_t nLen = nMin; nLen <= nMax; ++nLen) {
		for (uint32_t i = 0; i < nAlpha; ++i) {
			if (vecLens[i] == nLen) {
				vecCode[i] = nVec++;
			}
		}
		nVec <<= 1;
	}
	*pCodes = std::move(vecCode);
}

void EmitCodeLengths(BitWriter* pBw, const std::vector<uint16_t>& vecLens, uint32_t nAlpha)
{
	uint32_t nCur = vecLens[0];
	if (nCur < 1) {
		nCur = 1;
	}
	if (nCur > 20) {
		nCur = 20;
	}
	pBw->Write(5, nCur);
	for (uint32_t i = 0; i < nAlpha; ++i) {
		const uint32_t nTarget = vecLens[i];
		while (nCur < nTarget) {
			pBw->Write(1, 1);
			pBw->Write(1, 0);
			++nCur;
		}
		while (nCur > nTarget) {
			pBw->Write(1, 1);
			pBw->Write(1, 1);
			--nCur;
		}
		pBw->Write(1, 0);
	}
}

void EncodeMtfRle2(const std::vector<uint8_t>& vecLast, std::vector<uint16_t>* pSyms,
				   std::vector<uint8_t>* pUsed)
{
	bool aUsed[256] = {false};
	for (uint8_t b : vecLast) {
		aUsed[b] = true;
	}
	std::vector<uint8_t> vecUsed;
	for (uint32_t b = 0; b < 256; ++b) {
		if (aUsed[b]) {
			vecUsed.push_back(static_cast<uint8_t>(b));
		}
	}
	const uint32_t nUsed = static_cast<uint32_t>(vecUsed.size());

	int16_t aIndexOf[256];
	for (uint32_t i = 0; i < nUsed; ++i) {
		aIndexOf[vecUsed[i]] = static_cast<int16_t>(i);
	}

	std::vector<uint8_t> vecMtf(nUsed);
	std::vector<uint8_t> vecPos(nUsed);
	for (uint32_t i = 0; i < nUsed; ++i) {
		vecMtf[i] = static_cast<uint8_t>(i);
		vecPos[i] = static_cast<uint8_t>(i);
	}
	std::vector<uint16_t> vecSyms;
	vecSyms.reserve(vecLast.size() + vecLast.size() / 8 + 16);
	uint64_t nZero = 0;
	auto flush_zeros = [&]() {
		uint64_t z = nZero;
		nZero = 0;
		while (z > 0) {
			if (z & 1ull) {
				vecSyms.push_back(0);
				z = (z - 1) / 2;
			} else {
				vecSyms.push_back(1);
				z = (z - 2) / 2;
			}
		}
	};
	for (uint8_t ucByte : vecLast) {
		const uint8_t nValue = static_cast<uint8_t>(aIndexOf[ucByte]);
		const uint32_t nPos = vecPos[nValue];
		if (nPos == 0) {
			++nZero;
			continue;
		}
		flush_zeros();
		vecSyms.push_back(static_cast<uint16_t>(nPos + 1));
		for (uint32_t k = nPos; k > 0; --k) {
			vecMtf[k] = vecMtf[k - 1];
			vecPos[vecMtf[k]] = static_cast<uint8_t>(k);
		}
		vecMtf[0] = nValue;
		vecPos[nValue] = 0;
	}
	flush_zeros();
	vecSyms.push_back(static_cast<uint16_t>(nUsed + 1));
	*pUsed = std::move(vecUsed);
	*pSyms = std::move(vecSyms);
}

void EmitEncodedBlock(BitWriter* pBw, const uint8_t* pRaw, size_t nRaw, std::vector<uint8_t>* pRle1,
					  uint32_t* pCombinedCrc)
{
	const size_t n = pRle1->size();
	std::vector<int32_t> vecSa = BuildCyclicSuffixArray(*pRle1);
	std::vector<uint8_t> vecLast(n);
	uint32_t nOrigPtr = 0;
	for (size_t i = 0; i < n; ++i) {
		const int32_t nStart = vecSa[i];
		if (nStart == 0) {
			nOrigPtr = static_cast<uint32_t>(i);
		}
		vecLast[i] = (*pRle1)[(static_cast<size_t>(nStart) + n - 1) % n];
	}
	uint32_t nBlockCrc = ~CrcUpdate(0xFFFFFFFFu, pRaw, nRaw);
	*pCombinedCrc = ((*pCombinedCrc << 1) | (*pCombinedCrc >> 31)) ^ nBlockCrc;

	std::vector<uint16_t> vecSyms;
	std::vector<uint8_t> vecUsed;
	EncodeMtfRle2(vecLast, &vecSyms, &vecUsed);
	const uint32_t nUsed = static_cast<uint32_t>(vecUsed.size());
	const uint32_t nAlpha = nUsed + 2;
	std::vector<uint16_t> vecLens;
	BuildHuffmanLens(vecSyms, nAlpha, &vecLens);
	std::vector<uint32_t> vecCode;
	AssignCanonicalCodes(vecLens, &vecCode);

	pBw->Write(24, static_cast<uint32_t>(kBlockMagic >> 24));
	pBw->Write(24, static_cast<uint32_t>(kBlockMagic & 0xFFFFFFu));
	pBw->Write(32, nBlockCrc);
	pBw->Write(1, 0);
	pBw->Write(24, nOrigPtr);

	uint32_t nInUse16 = 0;
	bool aGroupUsed[16] = {false};
	for (uint8_t b : vecUsed) {
		aGroupUsed[b >> 4] = true;
	}
	for (uint32_t g = 0; g < 16; ++g) {
		if (aGroupUsed[g]) {
			nInUse16 |= (1u << (15 - g));
		}
	}
	pBw->Write(16, nInUse16);
	for (uint32_t g = 0; g < 16; ++g) {
		if (!aGroupUsed[g]) {
			continue;
		}
		uint32_t nMap = 0;
		for (uint32_t b = 0; b < 16; ++b) {
			bool bUsed = false;
			for (uint8_t uc : vecUsed) {
				if ((uc >> 4) == g && (uc & 0xF) == b) {
					bUsed = true;
					break;
				}
			}
			if (bUsed) {
				nMap |= (1u << (15 - b));
			}
		}
		pBw->Write(16, nMap);
	}

	const uint32_t nSyms = static_cast<uint32_t>(vecSyms.size());
	const uint32_t nSelectors = (nSyms + 49) / 50;
	pBw->Write(3, 2);
	pBw->Write(15, nSelectors);
	for (uint32_t i = 0; i < nSelectors; ++i) {
		pBw->Write(1, 0);
	}

	EmitCodeLengths(pBw, vecLens, nAlpha);
	EmitCodeLengths(pBw, vecLens, nAlpha);

	for (uint32_t i = 0; i < nSyms; ++i) {
		const uint16_t nSym = vecSyms[i];
		pBw->Write(vecLens[nSym], vecCode[nSym]);
	}
}

}

bool Bz2Compress(const uint8_t* pIn, size_t nIn, std::vector<uint8_t>* pOut, int nLevel,
				 string* pErr)
{
	if (!pOut) {
		return false;
	}
	pOut->clear();
	if (nLevel < 1 || nLevel > 9) {
		nLevel = 9;
	}
	if (pIn == nullptr && nIn != 0) {
		if (pErr) {
			*pErr = "bzip2: input is a null pointer";
		}
		return false;
	}
	pOut->push_back('B');
	pOut->push_back('Z');
	pOut->push_back('h');
	pOut->push_back(static_cast<uint8_t>('0' + nLevel));
	BitWriter tagBw(pOut);
	uint32_t nCombinedCrc = 0;
	if (nIn == 0) {
		tagBw.Write(24, static_cast<uint32_t>(kEndMagic >> 24));
		tagBw.Write(24, static_cast<uint32_t>(kEndMagic & 0xFFFFFFu));
		tagBw.Write(32, 0);
		tagBw.Flush();
		return true;
	}
	const uint32_t nBlockMax = static_cast<uint32_t>(nLevel) * 100000u;
	std::vector<uint8_t> vecRle1;
	vecRle1.reserve(nBlockMax);
	size_t nRawBlockBegin = 0;
	size_t nRawConsumed = 0;
	try {
		while (nRawConsumed < nIn) {
			const uint8_t ucCh = pIn[nRawConsumed];
			size_t nRun = 1;
			while (nRawConsumed + nRun < nIn && pIn[nRawConsumed + nRun] == ucCh) {
				++nRun;
			}

			while (nRun > 0) {
				const uint32_t nPiece = static_cast<uint32_t>(nRun > 259 ? 259 : nRun);
				const uint32_t nPieceBytes = Rle1PieceBytes(nPiece);
				if (vecRle1.size() + nPieceBytes > nBlockMax) {
					if (!vecRle1.empty()) {
						EmitEncodedBlock(&tagBw, pIn + nRawBlockBegin,
										 nRawConsumed - nRawBlockBegin, &vecRle1, &nCombinedCrc);
						vecRle1.clear();
					}
					nRawBlockBegin = nRawConsumed;
				}
				AppendRle1Piece(ucCh, nPiece, &vecRle1);
				nRawConsumed += nPiece;
				nRun -= nPiece;
			}
		}
		if (!vecRle1.empty()) {
			EmitEncodedBlock(&tagBw, pIn + nRawBlockBegin, nRawConsumed - nRawBlockBegin, &vecRle1,
							 &nCombinedCrc);
			vecRle1.clear();
		}
	} catch (const std::bad_alloc&) {
		if (pErr) {
			*pErr = "bzip2: out of memory while compressing";
		}
		return false;
	} catch (const std::exception& ex) {
		if (pErr) {
			*pErr = string("bzip2: compression exception: ") + ex.what();
		}
		return false;
	}
	tagBw.Write(24, static_cast<uint32_t>(kEndMagic >> 24));
	tagBw.Write(24, static_cast<uint32_t>(kEndMagic & 0xFFFFFFu));
	tagBw.Write(32, nCombinedCrc);
	tagBw.Flush();
	return true;
}

}
