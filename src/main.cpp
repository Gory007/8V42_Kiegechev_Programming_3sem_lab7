#include "bayan.hpp"

#include <iostream>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <boost/program_options.hpp>

namespace fs = boost::filesystem;
namespace po = boost::program_options;

static bayan::HashType parse_hash(const std::string& s) {
    auto t = s;
    for (auto& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (t == "crc32") return bayan::HashType::crc32;
    if (t == "md5") return bayan::HashType::md5;
    throw std::runtime_error("Unknown hash type: " + s);
}

int main(int argc, char** argv) {
    try {
        bayan::Options opt;

        po::options_description desc("bayan options");
        desc.add_options()
            ("help,h", "Show help")
            ("include-dir,i", po::value<std::vector<std::string>>()->multitoken()->composing(),
                "Directories to scan (can be multiple)")
            ("exclude-dir,e", po::value<std::vector<std::string>>()->multitoken()->composing(),
                "Directories to exclude (can be multiple)")
            ("scan-level,l", po::value<std::size_t>()->default_value(0),
                "Scan depth level (0 = only specified directory, no nested)")
            ("min-size,m", po::value<std::uintmax_t>()->default_value(1),
                "Minimal file size (bytes); by default > 1 byte")
            ("mask", po::value<std::vector<std::string>>()->multitoken()->composing(),
                "Allowed filename masks (case-insensitive), e.g. *.txt *.cpp")
            ("block-size,s", po::value<std::size_t>()->default_value(4096),
                "Read block size S (bytes)")
            ("hash", po::value<std::string>()->default_value("crc32"),
                "Hash algorithm H: crc32 or md5")
        ;

        po::variables_map vm;
        po::store(po::parse_command_line(argc, argv, desc), vm);
        po::notify(vm);

        if (vm.count("help")) {
            std::cout << desc << "\n";
            return 0;
        }

        if (vm.count("include-dir")) {
            for (const auto& s : vm["include-dir"].as<std::vector<std::string>>()) {
                opt.include_dirs.push_back(fs::path(s));
            }
        }
        if (vm.count("exclude-dir")) {
            for (const auto& s : vm["exclude-dir"].as<std::vector<std::string>>()) {
                opt.exclude_dirs.push_back(fs::path(s));
            }
        }
        if (vm.count("mask")) {
            opt.masks = vm["mask"].as<std::vector<std::string>>();
        }

        opt.scan_level = vm["scan-level"].as<std::size_t>();
        opt.min_size = vm["min-size"].as<std::uintmax_t>();
        opt.block_size = vm["block-size"].as<std::size_t>();
        opt.hash_type = parse_hash(vm["hash"].as<std::string>());

        return bayan::run(opt);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 2;
    }
}
