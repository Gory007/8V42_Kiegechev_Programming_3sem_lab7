#include "bayan.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <unordered_map>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/crc.hpp>
#include <boost/regex.hpp>
#include <boost/filesystem.hpp>
#include <boost/uuid/detail/md5.hpp>

namespace bayan {
namespace fs = boost::filesystem;

/*
 * Преобразует массив байтов в hex-строку.
 * Используется, чтобы привести бинарный хэш к удобному виду для сравнения/ключей в map.
 * На вход: указатель на данные и количество байт.
 */
static std::string bytes_to_hex(const unsigned char* data, std::size_t n) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < n; ++i) {
        oss << std::setw(2) << static_cast<unsigned>(data[i]);
    }
    return oss.str();
}


/*
 * Считает CRC32 для блока фиксированного размера.
 * Возвращает hex-строку из 8 символов (32 бита), которая используется как "отпечаток" блока.
 */
static std::string hash_block_crc32(const std::vector<char>& block) {
    boost::crc_32_type crc;
    crc.process_bytes(block.data(), block.size());
    std::ostringstream oss;
    oss << std::hex << std::setw(8) << std::setfill('0') << crc.checksum();
    return oss.str();
}


/*
 * Считает MD5 для блока фиксированного размера.
 * Возвращает hex-строку из 32 символов.
 */
static std::string hash_block_md5(const std::vector<char>& block) {
    boost::uuids::detail::md5 md5;
    md5.process_bytes(block.data(), block.size());
    boost::uuids::detail::md5::digest_type digest;
    md5.get_digest(digest);

    // digest хранится как 4 x 32-bit слова; перекладываем в 16 байт.
    unsigned char bytes[16];
    for (int i = 0; i < 4; ++i) {
        const auto w = static_cast<std::uint32_t>(digest[i]);
        bytes[i * 4 + 0] = static_cast<unsigned char>((w >> 24) & 0xFF);
        bytes[i * 4 + 1] = static_cast<unsigned char>((w >> 16) & 0xFF);
        bytes[i * 4 + 2] = static_cast<unsigned char>((w >> 8) & 0xFF);
        bytes[i * 4 + 3] = static_cast<unsigned char>((w) & 0xFF);
    }
    return bytes_to_hex(bytes, 16);
}

/*
 * Конвертирует wildcard-маску (* и ?) в regex-строку.
 * Нужна для поддержки масок наподобие "*.txt" или "file??.bin".
 */
static std::string wildcard_to_regex(const std::string& mask_lc) {
    // Преобразование маски вида *.txt, file??.bin в regex.
    std::string r;
    r.reserve(mask_lc.size() * 2);
    r.push_back('^');
    for (char c : mask_lc) {
        switch (c) {
            case '*': r += ".*"; break;
            case '?': r += "."; break;
            case '.': r += "\\."; break;
            case '\\': r += "\\\\"; break;
            case '+': case '(': case ')': case '[': case ']':
            case '{': case '}': case '^': case '$': case '|':
                r.push_back('\\'); r.push_back(c); break;
            default:
                r.push_back(c);
        }
    }
    r.push_back('$');
    return r;
}

/*
 * Проверяет, подходит ли имя файла под список масок (без учета регистра).
 * - Если масок нет, принимаем все файлы.
 * - Если маска без '*'/'?' — сравнение по точному совпадению имени.
 * - Если есть wildcard — используем regex.
 */
static bool match_masks_case_insensitive(const fs::path& p, const std::vector<std::string>& masks) {
    if (masks.empty()) return true;

    std::string name = p.filename().string();
    boost::algorithm::to_lower(name);

    for (const auto& m : masks) {
        std::string mask_lc = m;
        boost::algorithm::to_lower(mask_lc);

        // Простая проверка: если маска без wildcard — сравниваем напрямую.
        const bool has_wild = (mask_lc.find('*') != std::string::npos) || (mask_lc.find('?') != std::string::npos);
        if (!has_wild) {
            if (name == mask_lc) return true;
            continue;
        }

        // Regex из wildcard.
        try {
            const auto re_str = wildcard_to_regex(mask_lc);
            const boost::regex re(re_str);
            if (boost::regex_match(name, re)) return true;
        } catch (...) {
            // Некорректную маску игнорируем.
        }
    }
    return false;
}


/*
 * Приводит путь к абсолютному и нормализованному виду.
 * weakly_canonical старается "почистить" .. и . даже если часть пути отсутствует.
 * Нужна, чтобы корректно сравнивать пути при проверке исключений.
 */
static fs::path abs_norm(const fs::path& p) {
    boost::system::error_code ec;
    auto ap = fs::absolute(p, ec);
    if (ec) return p;
    auto cp = fs::weakly_canonical(ap, ec);
    if (ec) return ap;
    return cp;
}


/*
 * Проверяет, находится ли target "внутри" dir (по компонентам пути).
 * Используется для исключения директорий: если файл/папка лежит под исключённой, её пропускаем.
 */
static bool is_under_dir(const fs::path& target, const fs::path& dir) {
    // target начинается с dir по компонентам пути
    auto t = target;
    auto d = dir;

    auto itT = t.begin();
    auto itD = d.begin();
    for (; itD != d.end(); ++itD, ++itT) {
        if (itT == t.end()) return false;
        if (*itT != *itD) return false;
    }
    return true;
}

struct FileEntry {
    fs::path path;
    std::uintmax_t size = 0;
    std::size_t blocks = 0;

    // Кэш хешей блоков: block_index -> hash
    std::vector<std::string> hashes;

    /*
     * Возвращает хэш конкретного блока файла (block_index), используя кэш.
     * Ключевое для "бережного" I/O: блок читается с диска только если он реально нужен
     * (когда дошли до сравнения и предыдущие блоки совпали).
     */
    std::string get_block_hash(std::size_t block_index, std::size_t block_size, HashType ht) {
        if (block_index < hashes.size() && !hashes[block_index].empty()) {
            return hashes[block_index];
        }
        if (hashes.size() <= block_index) {
            hashes.resize(block_index + 1);
        }

        const std::uintmax_t offset = static_cast<std::uintmax_t>(block_index) * block_size;

        std::ifstream in(path.string(), std::ios::binary);
        if (!in) {
            hashes[block_index] = "";
            return hashes[block_index];
        }

        in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);

        // Читаем block_size байт; если не хватает.
        std::vector<char> buf(block_size, 0);
        in.read(buf.data(), static_cast<std::streamsize>(block_size));
        const std::streamsize got = in.gcount();
        if (got < static_cast<std::streamsize>(block_size)) {
            std::fill(buf.begin() + got, buf.end(), 0);
        }

        hashes[block_index] = (ht == HashType::crc32) ? hash_block_crc32(buf) : hash_block_md5(buf);
        return hashes[block_index];
    }
};


/*
 * Собирает список файлов для сравнения, учитывая параметры:
 * - include_dirs / exclude_dirs
 * - scan_level (0 = без вложенных)
 * - min_size
 * - masks (без учёта регистра)
 *
 * Возвращает список FileEntry, где заранее посчитаны размер и количество блоков.
 */
static std::vector<FileEntry> collect_files(const Options& opt) {
    std::vector<FileEntry> out;

    std::vector<fs::path> inc;
    inc.reserve(opt.include_dirs.size());
    for (const auto& p : opt.include_dirs) inc.push_back(abs_norm(p));

    std::vector<fs::path> exc;
    exc.reserve(opt.exclude_dirs.size());
    for (const auto& p : opt.exclude_dirs) exc.push_back(abs_norm(p));

    for (const auto& root : inc) {
        boost::system::error_code ec;
        if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) continue;

        if (opt.scan_level == 0) {
            fs::directory_iterator it(root, ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                const fs::path p = it->path();
                boost::system::error_code ec2;
                if (!fs::is_regular_file(p, ec2)) continue;

                const fs::path pn = abs_norm(p);
                bool excluded = false;
                for (const auto& e : exc) {
                    if (is_under_dir(pn, e)) { excluded = true; break; }
                }
                if (excluded) continue;

                if (!match_masks_case_insensitive(pn, opt.masks)) continue;

                const auto sz = fs::file_size(pn, ec2);
                if (ec2) continue;
                if (sz <= opt.min_size) continue;

                FileEntry fe;
                fe.path = pn;
                fe.size = sz;
                fe.blocks = (opt.block_size == 0) ? 0 : static_cast<std::size_t>((sz + opt.block_size - 1) / opt.block_size);
                out.push_back(std::move(fe));
            }
        } else {
            fs::recursive_directory_iterator it(root, ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                const fs::path p = it->path();

                // Ограничение по глубине
                if (it.depth() >= static_cast<int>(opt.scan_level)) {
                    it.disable_recursion_pending();
                }

                // Исключения: если текущая директория/путь под исключённой — не углубляемся и пропускаем.
                const fs::path pn = abs_norm(p);
                bool excluded = false;
                for (const auto& e : exc) {
                    if (is_under_dir(pn, e)) { excluded = true; break; }
                }
                if (excluded) {
                    if (fs::is_directory(pn)) it.disable_recursion_pending();
                    continue;
                }

                boost::system::error_code ec2;
                if (!fs::is_regular_file(pn, ec2)) continue;

                if (!match_masks_case_insensitive(pn, opt.masks)) continue;

                const auto sz = fs::file_size(pn, ec2);
                if (ec2) continue;
                if (sz <= opt.min_size) continue;

                FileEntry fe;
                fe.path = pn;
                fe.size = sz;
                fe.blocks = (opt.block_size == 0) ? 0 : static_cast<std::size_t>((sz + opt.block_size - 1) / opt.block_size);
                out.push_back(std::move(fe));
            }
        }
    }

    return out;
}

/*
 * Основная функция утилиты:
 * 1) собирает список файлов по заданным параметрам;
 * 2) группирует по размеру (разные размеры => точно не дубликаты);
 * 3) внутри каждой группы размера сравнивает файлы по блокам, читая блоки "по необходимости";
 * 4) печатает группы одинаковых файлов в требуемом формате.
 */
int run(const Options& opt) {
    if (opt.include_dirs.empty()) return 1;
    if (opt.block_size == 0) return 1;

    auto files = collect_files(opt);

    // Группируем по размеру: файлы с разными размерами не могут быть идентичны.
    std::unordered_map<std::uintmax_t, std::vector<FileEntry*>> by_size;
    by_size.reserve(files.size());
    for (auto& f : files) by_size[f.size].push_back(&f);

    bool first_group_printed = false;

    for (auto& kv : by_size) {
        auto& vec = kv.second;
        if (vec.size() < 2) continue;

        // Кол-во блоков одинаково у файлов одинакового размера.
        const std::size_t blocks = vec.front()->blocks;
        if (blocks == 0) continue;

        // Текущие «живые» корзины кандидатов; внутри корзины все совпали по предыдущим блокам.
        std::vector<std::vector<FileEntry*>> buckets;
        buckets.push_back(vec);

        for (std::size_t bi = 0; bi < blocks; ++bi) {
            std::vector<std::vector<FileEntry*>> next_buckets;

            for (auto& b : buckets) {
                if (b.size() < 2) continue;

                std::map<std::string, std::vector<FileEntry*>> m;
                for (auto* fe : b) {
                    const auto h = fe->get_block_hash(bi, opt.block_size, opt.hash_type);
                    m[h].push_back(fe);
                }

                for (auto& mh : m) {
                    if (mh.second.size() >= 2) {
                        next_buckets.push_back(std::move(mh.second));
                    }
                }
            }

            buckets = std::move(next_buckets);
            if (buckets.empty()) break;
        }

        // Печать итоговых групп (дубликатов)
        for (auto& b : buckets) {
            if (b.size() < 2) continue;

            if (first_group_printed) std::cout << "\n";
            first_group_printed = true;

            std::sort(b.begin(), b.end(), [](const FileEntry* a, const FileEntry* c) {
                return a->path.string() < c->path.string();
            });

            for (auto* fe : b) {
                std::cout << fe->path.string() << "\n";
            }
        }
    }

    return 0;
}

} // namespace bayan
