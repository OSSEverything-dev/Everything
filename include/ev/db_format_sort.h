#pragma once
#ifndef DB_FORMAT_SORT_H5C34795A50B2FEF21939C27DA0281F82
#define DB_FORMAT_SORT_H5C34795A50B2FEF21939C27DA0281F82

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ev::index::db_format {

inline constexpr std::uint32_t kEsdbMagic = 0x62445345u;
inline constexpr std::uint32_t kEsdbVersion = 0x01070014u;

extern const std::uint8_t kCollateCI[256];
extern const std::uint8_t kCollateCS[256];

inline constexpr std::uint32_t kCodepointCount = 3614;
extern const std::uint32_t kCodepointTable[kCodepointCount];
extern const std::uint32_t kCodepointWeight[kCodepointCount];

std::uint32_t FoldCodepoint(std::uint32_t codepoint);

void EncodeCollate(std::string_view utf8, bool caseSensitive, std::vector<std::uint32_t>* weights);

struct PathSortKey {
	std::vector<std::uint32_t> parentCI;
	std::vector<std::uint32_t> nameCI;
	std::vector<std::uint32_t> parentCS;
	std::vector<std::uint32_t> nameCS;
	std::string_view name;
	std::int64_t topParent = -1;
};

int ComparePathSortKey(const PathSortKey& a, const PathSortKey& b);

struct TailArrayReport {
	std::string name;
	std::string segmentKind;
	std::uint32_t flagsBit = 0;
	std::uint64_t offset = 0;
	std::uint64_t elements = 0;
	std::uint64_t violations = 0;
	bool modeled = false;
	bool exact = false;
};

struct TailRawSegment {
	std::string kind;
	std::uint64_t offset = 0;
	std::uint64_t count = 0;
};

struct TailOrderReport {
	std::wstring db_path;
	std::uint64_t file_size = 0;
	std::uint32_t magic = 0;
	std::uint32_t version = 0;
	std::uint32_t structure_flags = 0;
	std::uint32_t folder_count = 0;
	std::uint32_t file_count = 0;
	std::uint32_t folder_record_extra = 0;
	std::uint32_t file_record_extra = 0;
	std::uint64_t tail_start = 0;
	std::uint64_t model_end = 0;
	std::uint64_t delta = 0;
	bool tail_model_ok = false;
	std::vector<TailRawSegment> raw_segments;
	std::vector<TailArrayReport> arrays;
	std::uint64_t total_violations = 0;
	bool all_exact = false;
	std::string error;

	std::string ToText() const;
};

bool VerifyTailOrder(const std::wstring& db_path, std::string* report);

bool VerifyTailOrderEx(const std::wstring& db_path, TailOrderReport* report);

}

#endif DB_FORMAT_SORT_H5C34795A50B2FEF21939C27DA0281F82
