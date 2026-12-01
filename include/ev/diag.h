#pragma once
#ifndef DIAG_HD97D9526CBD622158639E0029226AF9E
#define DIAG_HD97D9526CBD622158639E0029226AF9E

#include <atomic>
#include <cstdint>

namespace ev::diag {

inline std::atomic<uint64_t>& Applied()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& Deleted()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& RemoveOk()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& Loops()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<int64_t>& LastReason()
{
	static std::atomic<int64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& NoName()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& ParseFails()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline char* LastParseErrBuf()
{
	static char b[192] = {0};
	return b;
}
inline std::atomic<int>& LastParseErrLen()
{
	static std::atomic<int> v{0};
	return v;
}

inline std::atomic<uint64_t>& ReadCalls()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& RecordsSeen()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& DeleteSeen()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& GapNoRecords()
{
	static std::atomic<uint64_t> v{0};
	return v;
}
inline std::atomic<int64_t>& LastStart()
{
	static std::atomic<int64_t> v{0};
	return v;
}
inline std::atomic<int64_t>& LastNext()
{
	static std::atomic<int64_t> v{0};
	return v;
}
inline std::atomic<uint64_t>& LastRecords()
{
	static std::atomic<uint64_t> v{0};
	return v;
}

}

#endif DIAG_HD97D9526CBD622158639E0029226AF9E
