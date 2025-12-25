#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace bayan {

enum class HashType { crc32, md5 };

struct Options {
    std::vector<boost::filesystem::path> include_dirs;
    std::vector<boost::filesystem::path> exclude_dirs;

    std::size_t scan_level = 0;          // 0 = только указанная директория
    std::uintmax_t min_size = 1;         // по умолчанию > 1 байта
    std::vector<std::string> masks;      // маски имён (case-insensitive)

    std::size_t block_size = 4096;       // S
    HashType hash_type = HashType::crc32;// H
};

int run(const Options& opt);

} // namespace bayan
