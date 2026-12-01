#pragma once
#ifndef DB_FORMAT_WRITE_H48CEB2F82B312432383FF0B7EF8029A8
#define DB_FORMAT_WRITE_H48CEB2F82B312432383FF0B7EF8029A8

#include "ev/index.h"

#include <cstdint>
#include <string>

namespace ev::index::db_format {

inline constexpr std::uint32_t kWriteMagic = 0x62445345u;
inline constexpr std::uint32_t kWriteVersion = 0x01070014u;
inline constexpr std::uint32_t kWriteStructureFlags = 0x00002505u;

struct WriteStats {
	std::uint64_t folders = 0;
	std::uint64_t files = 0;
	std::uint64_t bytes = 0;
	std::uint64_t volumes = 0;
	std::uint64_t header_end = 0;
	std::uint64_t folder_parent_off = 0;
	std::uint64_t folder_pool_off = 0;
	std::uint64_t file_pool_off = 0;
	std::uint64_t tail_start = 0;
	std::uint64_t tail_folder_arrays = 0;
	std::uint64_t tail_file_arrays = 0;
	std::uint64_t folder_orphans = 0;
	std::uint64_t file_orphans = 0;
	std::uint64_t unknown_volume = 0;
	std::uint64_t skipped = 0;
	double collect_ms = 0.0;
	double sort_ms = 0.0;
	double write_ms = 0.0;
};

bool SaveDbFormat(const ev::index::Index& index, const std::wstring& path, WriteStats* stats,
				  std::string* err);

}

#endif DB_FORMAT_WRITE_H48CEB2F82B312432383FF0B7EF8029A8
