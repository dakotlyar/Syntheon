// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/amd_rules.h"

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace sb::npu::worker {

namespace {

// A forward-only reader over JSON text. It parses what it needs and skips the rest without building anything.
class Cursor
{
public:
    explicit Cursor(std::string_view text) : m_t(text) {}

    void space()
    {
        while (m_i < m_t.size() && std::isspace(static_cast<unsigned char>(m_t[m_i])))
            ++m_i;
    }
    bool atEnd() { space(); return m_i >= m_t.size(); }
    char peek() { space(); return m_i < m_t.size() ? m_t[m_i] : '\0'; }
    bool eat(char c)
    {
        if (peek() != c)
            return false;
        ++m_i;
        return true;
    }

    bool string(std::string *out)
    {
        if (!eat('"'))
            return false;
        if (out)
            out->clear();
        while (m_i < m_t.size()) {
            const char c = m_t[m_i++];
            if (c == '"')
                return true;
            if (c == '\\') {
                if (m_i >= m_t.size())
                    return false;
                const char e = m_t[m_i++];
                if (e == 'u')
                    m_i += 4;   // the report's keys and names are plain ASCII; an escape is only ever skipped
                if (out && e != 'u')
                    out->push_back(e == 'n' ? '\n' : e == 't' ? '\t' : e);
                continue;
            }
            if (out)
                out->push_back(c);
        }
        return false;
    }

    bool number(double *out)
    {
        space();
        const std::size_t start = m_i;
        while (m_i < m_t.size() && (std::isdigit(static_cast<unsigned char>(m_t[m_i])) || m_t[m_i] == '-' || m_t[m_i] == '+' || m_t[m_i] == '.'
                                    || m_t[m_i] == 'e' || m_t[m_i] == 'E'))
            ++m_i;
        if (m_i == start)
            return false;
        const std::string s(m_t.substr(start, m_i - start));
        char *end = nullptr;
        const double v = std::strtod(s.c_str(), &end);
        if (end != s.c_str() + s.size() || !std::isfinite(v))
            return false;
        if (out)
            *out = v;
        return true;
    }

    // Skips one value of any kind.
    bool skip(int depth = 0)
    {
        if (depth > 64)
            return false;
        const char c = peek();
        if (c == '"')
            return string(nullptr);
        if (c == '{' || c == '[') {
            const char close = c == '{' ? '}' : ']';
            ++m_i;
            if (eat(close))
                return true;
            for (;;) {
                if (c == '{') {
                    if (!string(nullptr) || !eat(':'))
                        return false;
                }
                if (!skip(depth + 1))
                    return false;
                if (eat(','))
                    continue;
                return eat(close);
            }
        }
        for (const char *word : {"true", "false", "null"}) {
            const std::string_view w(word);
            if (m_t.substr(m_i, w.size()) == w) {
                m_i += w.size();
                return true;
            }
        }
        return number(nullptr);
    }

private:
    std::string_view m_t;
    std::size_t m_i = 0;
};

// An array of objects: `member(key, cursor)` must consume the value of each member (read it or skip it); `done()` runs after each
// object.
template <typename M, typename D>
bool eachObject(Cursor &c, M &&member, D &&done, std::string *problem)
{
    if (!c.eat('[')) {
        *problem = "an array was expected";
        return false;
    }
    if (c.eat(']'))
        return true;
    for (;;) {
        if (!c.eat('{')) {
            *problem = "an object was expected";
            return false;
        }
        if (!c.eat('}')) {
            for (;;) {
                std::string key;
                if (!c.string(&key) || !c.eat(':') || !member(key, c)) {
                    *problem = "an object member couldn't be read";
                    return false;
                }
                if (c.eat(','))
                    continue;
                if (!c.eat('}')) {
                    *problem = "an object wasn't closed";
                    return false;
                }
                break;
            }
        }
        done();
        if (c.eat(','))
            continue;
        if (!c.eat(']')) {
            *problem = "an array wasn't closed";
            return false;
        }
        return true;
    }
}

int toCount(double v)
{
    return v < 0 || v > 1e9 ? 0 : int(v);
}

} // namespace

bool parseVitisReport(std::string_view json, VitisReport *out, std::string *problem)
{
    std::string why;
    std::string *p = problem ? problem : &why;
    *out = VitisReport{};
    Cursor c(json);
    if (!c.eat('{')) {
        *p = "the operator report isn't a JSON object";
        return false;
    }
    bool sawDevice = false, sawSubgraph = false;
    if (!c.eat('}')) {
        for (;;) {
            std::string key;
            if (!c.string(&key) || !c.eat(':')) {
                *p = "the operator report isn't valid JSON";
                return false;
            }
            if (key == "deviceStat") {
                sawDevice = true;
                std::string name;
                double nodes = 0;
                const auto member = [&](const std::string &k, Cursor &cur) {
                    if (k == "name")
                        return cur.string(&name);
                    if (k == "nodeNum")
                        return cur.number(&nodes);
                    return cur.skip();   // supportedOpType and anything else
                };
                const auto done = [&] {
                    if (name == "NPU")
                        out->npuOps += toCount(nodes);
                    else if (name == "CPU")
                        out->cpuOps += toCount(nodes);
                    else if (name == "VITIS_EP_CPU")
                        out->vitisCpuOps += toCount(nodes);
                    name.clear();
                    nodes = 0;
                };
                if (!eachObject(c, member, done, p))
                    return false;
            } else if (key == "subgraphStat") {
                sawSubgraph = true;
                std::string device;
                double count = 0;
                const auto member = [&](const std::string &k, Cursor &cur) {
                    if (k == "device")
                        return cur.string(&device);
                    if (k == "count")
                        return cur.number(&count);
                    return cur.skip();
                };
                const auto done = [&] {
                    if (device == "DPU" || device == "NPU")
                        out->npuSubgraphs += toCount(count);
                    else
                        out->otherSubgraphs += toCount(count);
                    device.clear();
                    count = 0;
                };
                if (!eachObject(c, member, done, p))
                    return false;
            } else if (!c.skip()) {
                *p = "the operator report isn't valid JSON";
                return false;
            }
            if (c.eat(','))
                continue;
            if (!c.eat('}')) {
                *p = "the operator report isn't valid JSON";
                return false;
            }
            break;
        }
    }
    if (!sawDevice || !sawSubgraph) {
        *p = "the operator report has no deviceStat or subgraphStat";
        return false;
    }
    return true;
}

std::string checkPlacement(const VitisReport &r, int allowedVitisCpu, int expectedSubgraphs)
{
    if (r.cpuOps > 0)
        return "Part of the model ran on the CPU instead of the NPU";
    if (r.otherSubgraphs > 0)
        return "Part of the model ran on the CPU instead of the NPU";
    if (r.npuOps < 1 || r.npuSubgraphs != expectedSubgraphs)
        return "The model didn't run on the NPU as one piece (" + std::to_string(r.npuSubgraphs) + " NPU parts)";
    if (r.vitisCpuOps > allowedVitisCpu)
        return "Part of the model ran on the CPU instead of the NPU";
    return {};
}

std::string checkMemlock(std::uint64_t limitBytes, bool llm)
{
    const std::uint64_t need = llm ? kMemlockLlmBytes : kMemlockClassifyBytes;
    if (limitBytes >= need)
        return {};
    return "The NPU needs more locked memory than this account may use (" + std::to_string(limitBytes >> 20) + " MB, it needs " + std::to_string(need >> 20) + " MB)";
}

const std::vector<std::int32_t> &amdLlmPromptIds()
{
    // <|begin_of_text|><|start_header_id|>user<|end_header_id|>\n\nThe capital of France is<|eot_id|><|start_header_id|>assistant<|end_header_id|>\n\n
    static const std::vector<std::int32_t> ids = {128000, 128006, 882, 128007, 271, 791, 6864, 315, 9822, 374, 128009, 128006, 78191, 128007, 271};
    return ids;
}

} // namespace sb::npu::worker
