#pragma once

/*
 *  mdf4-parser record export: every record of an MDF4 file's channel groups
 *  as JSON Lines, UTF-8, each value raw as stored. mdf4_export (main.cpp) is
 *  its command line; write() takes any stream.
 *
 *    {"start_time_ns":N}                                the file's start time
 *    {"group":G,"name":"…","records":N,"channels":[…]}  per group, then its N records
 *    {"g":G,"t":T,"v":[…]}                              per record, in the header's channel order
 *
 *  A channel is {"name","unit","type","bits","conversion"} and, for an
 *  identity or a linear conversion, "offset" and "factor": physical = raw *
 *  factor + offset. An integer is written as an integer, any other number as
 *  %.17g; null is a value the file marks invalid, or a number that is not
 *  finite, which JSON cannot carry - the reader delivers an invalid value as
 *  NaN, so a float stored as NaN is null too. t is the group's time axis in
 *  seconds (Reader::axis), relative to start_time_ns as recorded.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "mdf4/reader.h"

namespace record_export {

// Records of one group read at once; every exported channel's values for them
// are held together.
constexpr std::uint64_t kWindow = std::uint64_t{1} << 16;

// Writes `groups` of `reader` - File.groups indices, each once in file order,
// every group when empty - to `out`, and names each channel left out on `log`
// with its reason: a master, text, Byte, array or undecodable channel. False on
// a refusal, named on `log`: a reader that is not ready, an unknown group, a
// group without a time master or an integer channel wider than 53 bits,
// refused before anything is written; or a read that is not Ok or falls short
// of the group's records, which leaves `out` where it stood. `window`, at
// least 1, is the records read at once.
inline bool write(mdf4::Reader& reader, std::vector<std::uint32_t> groups, std::ostream& out, std::ostream& log,
                  std::uint64_t window = kWindow) {
    if (!reader.ready()) {
        log << "refused: reader not ready: " << reader.openOutcome().message;
        if (!reader.openOutcome().location.empty())
            log << " at " << reader.openOutcome().location;
        log << '\n';
        return false;
    }
    const mdf4::File& file = reader.metadata();
    const auto groupCount = static_cast<std::uint32_t>(file.groups_size());
    if (groups.empty())
        for (std::uint32_t g = 0; g < groupCount; ++g)
            groups.push_back(g);
    std::sort(groups.begin(), groups.end());
    groups.erase(std::unique(groups.begin(), groups.end()), groups.end());

    // Each group's exported channels, decided before anything is written.
    std::vector<std::vector<std::uint32_t>> exported;
    for (const std::uint32_t g : groups) {
        if (g >= groupCount) {
            log << "refused: group " << g << ": no such group\n";
            return false;
        }
        const mdf4::ChannelGroup& group = file.groups(int(g));
        if (reader.axis(g).kind != mdf4::AxisKind::Master) {
            log << "refused: group " << g << " \"" << group.name() << "\": no time master\n";
            return false;
        }
        exported.emplace_back();
        for (int c = 0; c < group.channels_size(); ++c) {
            const mdf4::Channel& channel = group.channels(c);
            const mdf4::DataType type = channel.data_type();
            const char* reason = channel.is_master()      ? "master"
                                 : type == mdf4::STRING    ? "text"
                                 : type == mdf4::BYTE_ARRAY || type == mdf4::MIME_SAMPLE || type == mdf4::MIME_STREAM
                                     ? "byte"
                                 : channel.has_array()     ? "array"
                                 : !channel.decodable()    ? "not decodable"
                                                           : nullptr;
            if (reason != nullptr) {
                log << "left out: group " << g << " channel " << c << " \"" << channel.name() << "\": " << reason;
                if (!channel.decodable() && !channel.not_decodable_reason().empty())
                    log << ", " << channel.not_decodable_reason();
                log << '\n';
                continue;
            }
            // A raw integer travels as a double: exact up to 2^53.
            if (type != mdf4::FLOAT_LE && type != mdf4::FLOAT_BE && channel.bit_count() > 53) {
                log << "refused: group " << g << " channel " << c << " \"" << channel.name() << "\": integer of "
                    << channel.bit_count() << " bits, wider than 53\n";
                return false;
            }
            exported.back().push_back(std::uint32_t(c));
        }
    }

    // A JSON string: quote, backslash and control characters escaped, UTF-8
    // as it stands.
    const auto text = [&out](const std::string& value) {
        out << '"';
        for (const char c : value) {
            const auto byte = static_cast<unsigned char>(c);
            if (c == '"' || c == '\\') {
                out << '\\' << c;
            } else if (byte < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof escaped, "\\u%04x", unsigned(byte));
                out << escaped;
            } else {
                out << c;
            }
        }
        out << '"';
    };
    const auto number = [&out](double value) {
        if (!std::isfinite(value)) {
            out << "null";
            return;
        }
        char digits[32];
        std::snprintf(digits, sizeof digits, "%.17g", value);
        out << digits;
    };
    // One window's read of one channel: Ok, complete and every record asked
    // for, or the refusal named.
    const auto complete = [&](const mdf4::ReadResult& read, std::uint32_t g, std::uint32_t c, std::uint64_t n) {
        const bool whole = read.outcome.status == mdf4::Status::Ok && read.coverage == mdf4::Coverage::Complete;
        if (whole && read.samplesRead == n)
            return true;
        log << "refused: group " << g << " channel " << c << " \"" << file.groups(int(g)).channels(int(c)).name()
            << "\": " << (whole ? "time master holds fewer records than its group" : read.outcome.message);
        if (!read.outcome.location.empty())
            log << " at " << read.outcome.location;
        log << '\n';
        return false;
    };

    out << "{\"start_time_ns\":" << file.start_time_ns() << "}\n";
    for (size_t k = 0; k < groups.size(); ++k) {
        const std::uint32_t g = groups[k];
        const mdf4::ChannelGroup& group = file.groups(int(g));
        const std::vector<std::uint32_t>& channels = exported[k];
        std::vector<bool> integer;
        out << "{\"group\":" << g << ",\"name\":";
        text(group.name());
        out << ",\"records\":" << group.cycle_count() << ",\"channels\":[";
        for (size_t i = 0; i < channels.size(); ++i) {
            const mdf4::Channel& channel = group.channels(int(channels[i]));
            const mdf4::Conversion& conversion = channel.conversion();
            const bool linear = conversion.kind() == mdf4::LINEAR;
            integer.push_back(channel.data_type() != mdf4::FLOAT_LE && channel.data_type() != mdf4::FLOAT_BE);
            out << (i > 0 ? ",{\"name\":" : "{\"name\":");
            text(channel.name());
            out << ",\"unit\":";
            text(channel.unit());
            out << ",\"type\":\"" << mdf4::DataType_Name(channel.data_type()) << "\",\"bits\":"
                << channel.bit_count() << ",\"conversion\":\"" << mdf4::ConversionKind_Name(conversion.kind()) << '"';
            // cc_val of a linear conversion is (P1, P2): physical = raw * P2 + P1.
            if (linear || conversion.kind() == mdf4::IDENTITY) {
                out << ",\"offset\":";
                number(linear ? conversion.params(0) : 0.0);
                out << ",\"factor\":";
                number(linear ? conversion.params(1) : 1.0);
            }
            out << '}';
        }
        out << "]}\n";

        // Window by window, each channel's raw values; the time from the first
        // of them, or from the time master when no channel is exported.
        const mdf4::Axis axis = reader.axis(g);
        std::vector<std::vector<double>> values(channels.size());
        std::vector<double> time;
        for (std::uint64_t first = 0; first < group.cycle_count(); first += window) {
            const std::uint64_t n = std::min(window, group.cycle_count() - first);
            for (size_t i = 0; i < channels.size(); ++i) {
                mdf4::ReadResult read = reader.read(g, channels[i], first, n, {}, mdf4::Values::Raw);
                if (!complete(read, g, channels[i], n))
                    return false;
                if (i == 0)
                    time = std::move(read.series.time);
                values[i] = std::move(read.series.value);
            }
            if (channels.empty()) {
                mdf4::ReadResult read = reader.read(axis.group, axis.channel, first, n);
                if (!complete(read, axis.group, axis.channel, n))
                    return false;
                time = std::move(read.series.time);
            }
            for (std::uint64_t s = 0; s < n; ++s) {
                out << "{\"g\":" << g << ",\"t\":";
                number(time[s]);
                out << ",\"v\":[";
                for (size_t i = 0; i < channels.size(); ++i) {
                    if (i > 0)
                        out << ',';
                    const double value = values[i][s];
                    if (!integer[i])
                        number(value);
                    else if (std::isnan(value))
                        out << "null";
                    else
                        out << static_cast<long long>(value);
                }
                out << "]}\n";
            }
        }
    }
    return true;
}

} // namespace record_export
