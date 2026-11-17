/*
 *  mdf4-parser record export example.
 *  Writes every record of an MDF4 file's channel groups as JSON Lines, each
 *  value raw as stored, beside each group's channels and their conversions
 *  (the format: record_export.h). The channels left out and a refusal go to
 *  stderr; a refusal exits 1.
 *
 *  Build:
 *    cd examples/record_export
 *    cmake -B build
 *    cmake --build build
 *
 *  Run:
 *    ./build/mdf4_export path/to/file.mf4                       # every group to stdout
 *    ./build/mdf4_export path/to/file.mf4 --group 2 out.jsonl   # group 2 to a file
 */

#include <charconv>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#include "record_export.h"

using namespace std;

int main(int argc, char* argv[]) {
    const auto usage = [] {
        cerr << "usage: mdf4_export <file.mf4> [--group <index>]... [<out.jsonl>]\n";
        return 2;
    };
    vector<string> paths;
    vector<uint32_t> groups;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--group") != 0) {
            paths.emplace_back(argv[i]);
            continue;
        }
        if (++i == argc)
            return usage();
        const char* end = argv[i] + strlen(argv[i]);
        uint32_t group = 0;
        const from_chars_result parsed = from_chars(argv[i], end, group);
        if (parsed.ec != errc() || parsed.ptr != end)
            return usage();
        groups.push_back(group);
    }
    if (paths.empty() || paths.size() > 2)
        return usage();

    ios::sync_with_stdio(false);
    mdf4::Reader reader(paths[0]);
    if (paths.size() == 1)
        return record_export::write(reader, groups, cout, cerr) ? 0 : 1;

    // Binary, so every line ends in LF alone.
    ofstream out(paths[1], ios::binary | ios::trunc);
    if (!out) {
        cerr << "refused: " << paths[1] << ": cannot be opened for writing\n";
        return 1;
    }
    const bool written = record_export::write(reader, groups, out, cerr);
    out.close();
    if (!out) {
        cerr << "refused: " << paths[1] << ": write failed\n";
        return 1;
    }
    return written ? 0 : 1;
}
