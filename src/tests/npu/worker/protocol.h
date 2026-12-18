// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The line protocol between Syntheon and the Qualcomm NPU worker (Phase 4d §5.1).
//
// One JSON object per line. The worker's stdout also carries text it didn't write (the NPU driver prints to it, and so
// do ONNX Runtime and GenieX), so a line is protocol only if it starts with "SYNNPU1 "; every other line is noise
// and goes to the log. A line that starts with the prefix and doesn't parse is a protocol error, never ignored: the
// run fails closed (EC-P3).
//
// The objects are flat: string, number, true/false/null, or an array of numbers. That is all the protocol and the
// pack's check files need, and a codec this small is the same on both sides (the worker has no Qt).
//
// Plain C++ (no Qt).

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sb::npu::worker {

inline constexpr const char *kLinePrefix = "SYNNPU1 ";
// A line longer than this is refused (a runaway worker or a corrupted pipe).
inline constexpr std::size_t kMaxLine = 1u << 20;

struct Value {
    enum class Kind { Null, Bool, Number, String, Numbers };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<double> numbers;

    static Value ofBool(bool b);
    static Value ofNumber(double n);
    static Value ofString(std::string s);
    static Value ofNumbers(std::vector<double> v);
};

using Object = std::map<std::string, Value>;

// What the worker writes for a protocol line: a newline, the line, a newline. The first one ends whatever the NPU driver or a
// runtime wrote without finishing its own line, so a protocol line always starts at the beginning of a line (the parent reads an
// empty line as noise). One write of this whole string is one atomic line.
std::string frameLine(const std::string &line);

// "SYNNPU1 {...}" with no newline. Numbers that aren't finite are written as null.
std::string encodeLine(const Object &object);
// The JSON alone.
std::string encodeJson(const Object &object);

enum class LineKind { Noise, Message, Malformed };
struct ParsedLine {
    LineKind kind = LineKind::Noise;
    Object message;        // Message only
    std::string problem;   // Malformed only
};
// Classifies one line (a trailing '\r' is ignored).
ParsedLine parseLine(std::string_view line);

// The JSON alone (a pack's check file). False and *problem on anything that isn't a flat object.
bool parseJson(std::string_view json, Object *out, std::string *problem);

std::string getString(const Object &o, const std::string &key, const std::string &fallback = {});
double getNumber(const Object &o, const std::string &key, double fallback = 0.0);
bool getBool(const Object &o, const std::string &key, bool fallback = false);
// nullptr when the key is missing or not an array of numbers.
const std::vector<double> *getNumbers(const Object &o, const std::string &key);
bool has(const Object &o, const std::string &key);

} // namespace sb::npu::worker
