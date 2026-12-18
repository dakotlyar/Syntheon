// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/protocol.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace sb::npu::worker {

Value Value::ofBool(bool b)
{
    Value v;
    v.kind = Kind::Bool;
    v.boolean = b;
    return v;
}
Value Value::ofNumber(double n)
{
    Value v;
    v.kind = Kind::Number;
    v.number = n;
    return v;
}
Value Value::ofString(std::string s)
{
    Value v;
    v.kind = Kind::String;
    v.text = std::move(s);
    return v;
}
Value Value::ofNumbers(std::vector<double> a)
{
    Value v;
    v.kind = Kind::Numbers;
    v.numbers = std::move(a);
    return v;
}

namespace {

void appendString(std::string &out, const std::string &s)
{
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += char(c);
            }
        }
    }
    out += '"';
}

void appendNumber(std::string &out, double n)
{
    if (!std::isfinite(n)) {
        out += "null";
        return;
    }
    if (n == std::floor(n) && std::fabs(n) < 9007199254740992.0) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(n));
        out += buf;
        return;
    }
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", n);
    out += buf;
}

class Parser
{
public:
    explicit Parser(std::string_view s) : m_s(s) {}

    bool object(Object *out, std::string *problem)
    {
        m_problem = problem;
        skip();
        if (!eat('{'))
            return fail("not an object");
        skip();
        Object o;
        if (peek() == '}') {
            ++m_i;
        } else {
            for (;;) {
                skip();
                std::string key;
                if (!string(&key))
                    return fail("expected a key");
                skip();
                if (!eat(':'))
                    return fail("expected ':'");
                skip();
                Value v;
                if (!value(&v))
                    return false;
                o[std::move(key)] = std::move(v);
                skip();
                if (eat(','))
                    continue;
                if (eat('}'))
                    break;
                return fail("expected ',' or '}'");
            }
        }
        skip();
        if (m_i != m_s.size())
            return fail("text after the object");
        *out = std::move(o);
        return true;
    }

private:
    bool fail(const char *why)
    {
        if (m_problem)
            *m_problem = std::string(why) + " at offset " + std::to_string(m_i);
        return false;
    }
    char peek() const { return m_i < m_s.size() ? m_s[m_i] : '\0'; }
    bool eat(char c)
    {
        if (m_i < m_s.size() && m_s[m_i] == c) {
            ++m_i;
            return true;
        }
        return false;
    }
    void skip()
    {
        while (m_i < m_s.size() && (m_s[m_i] == ' ' || m_s[m_i] == '\t' || m_s[m_i] == '\r' || m_s[m_i] == '\n'))
            ++m_i;
    }
    bool literal(std::string_view word)
    {
        if (m_s.substr(m_i, word.size()) == word) {
            m_i += word.size();
            return true;
        }
        return false;
    }
    bool number(double *out)
    {
        const std::size_t start = m_i;
        while (m_i < m_s.size()) {
            const char c = m_s[m_i];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
                ++m_i;
            else
                break;
        }
        if (m_i == start)
            return fail("expected a value");
        const std::string token(m_s.substr(start, m_i - start));
        char *end = nullptr;
        const double d = std::strtod(token.c_str(), &end);
        if (end != token.c_str() + token.size() || !std::isfinite(d))
            return fail("bad number");
        *out = d;
        return true;
    }
    static void utf8(std::string &out, unsigned cp)
    {
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xC0 | (cp >> 6));
            out += char(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18));
            out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(unsigned *out)
    {
        if (m_i + 4 > m_s.size())
            return false;
        unsigned v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = m_s[m_i + k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
            else return false;
        }
        m_i += 4;
        *out = v;
        return true;
    }
    bool string(std::string *out)
    {
        if (!eat('"'))
            return false;
        std::string s;
        for (;;) {
            if (m_i >= m_s.size())
                return fail("the string never ends");
            const char c = m_s[m_i++];
            if (c == '"')
                break;
            if (static_cast<unsigned char>(c) < 0x20)
                return fail("a control character in a string");
            if (c != '\\') {
                s += c;
                continue;
            }
            if (m_i >= m_s.size())
                return fail("the string never ends");
            const char e = m_s[m_i++];
            switch (e) {
            case '"': s += '"'; break;
            case '\\': s += '\\'; break;
            case '/': s += '/'; break;
            case 'b': s += '\b'; break;
            case 'f': s += '\f'; break;
            case 'n': s += '\n'; break;
            case 'r': s += '\r'; break;
            case 't': s += '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(&cp))
                    return fail("bad \\u escape");
                if (cp >= 0xD800 && cp < 0xDC00) {
                    unsigned lo = 0;
                    if (!(m_i + 1 < m_s.size() && m_s[m_i] == '\\' && m_s[m_i + 1] == 'u'))
                        return fail("a lone surrogate");
                    m_i += 2;
                    if (!hex4(&lo) || lo < 0xDC00 || lo >= 0xE000)
                        return fail("a lone surrogate");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp < 0xE000) {
                    return fail("a lone surrogate");
                }
                utf8(s, cp);
                break;
            }
            default:
                return fail("bad escape");
            }
        }
        *out = std::move(s);
        return true;
    }
    bool value(Value *out)
    {
        const char c = peek();
        if (c == '"') {
            std::string s;
            if (!string(&s))
                return false;
            *out = Value::ofString(std::move(s));
            return true;
        }
        if (c == '[') {
            ++m_i;
            std::vector<double> a;
            skip();
            if (eat(']')) {
                *out = Value::ofNumbers({});
                return true;
            }
            for (;;) {
                skip();
                double d = 0;
                if (!number(&d))
                    return false;
                a.push_back(d);
                skip();
                if (eat(','))
                    continue;
                if (eat(']'))
                    break;
                return fail("expected ',' or ']'");
            }
            *out = Value::ofNumbers(std::move(a));
            return true;
        }
        if (literal("true")) {
            *out = Value::ofBool(true);
            return true;
        }
        if (literal("false")) {
            *out = Value::ofBool(false);
            return true;
        }
        if (literal("null")) {
            *out = Value{};
            return true;
        }
        if (c == '{')
            return fail("nested objects aren't part of the protocol");
        double d = 0;
        if (!number(&d))
            return false;
        *out = Value::ofNumber(d);
        return true;
    }

    std::string_view m_s;
    std::size_t m_i = 0;
    std::string *m_problem = nullptr;
};

} // namespace

std::string encodeJson(const Object &object)
{
    std::string out = "{";
    bool first = true;
    for (const auto &[key, v] : object) {
        if (!first)
            out += ',';
        first = false;
        appendString(out, key);
        out += ':';
        switch (v.kind) {
        case Value::Kind::Null: out += "null"; break;
        case Value::Kind::Bool: out += v.boolean ? "true" : "false"; break;
        case Value::Kind::Number: appendNumber(out, v.number); break;
        case Value::Kind::String: appendString(out, v.text); break;
        case Value::Kind::Numbers:
            out += '[';
            for (std::size_t i = 0; i < v.numbers.size(); ++i) {
                if (i)
                    out += ',';
                appendNumber(out, v.numbers[i]);
            }
            out += ']';
            break;
        }
    }
    out += '}';
    return out;
}

std::string frameLine(const std::string &line)
{
    return "\n" + line + "\n";
}

std::string encodeLine(const Object &object)
{
    return std::string(kLinePrefix) + encodeJson(object);
}

bool parseJson(std::string_view json, Object *out, std::string *problem)
{
    if (json.size() > kMaxLine) {
        if (problem)
            *problem = "too long";
        return false;
    }
    return Parser(json).object(out, problem);
}

ParsedLine parseLine(std::string_view line)
{
    ParsedLine p;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        line.remove_suffix(1);
    const std::string_view prefix(kLinePrefix);
    if (line.substr(0, prefix.size()) != prefix) {
        p.kind = LineKind::Noise;
        return p;
    }
    if (line.size() > kMaxLine) {
        p.kind = LineKind::Malformed;
        p.problem = "the line is too long";
        return p;
    }
    Object o;
    std::string why;
    if (!Parser(line.substr(prefix.size())).object(&o, &why)) {
        p.kind = LineKind::Malformed;
        p.problem = why;
        return p;
    }
    p.kind = LineKind::Message;
    p.message = std::move(o);
    return p;
}

std::string getString(const Object &o, const std::string &key, const std::string &fallback)
{
    const auto it = o.find(key);
    return it != o.end() && it->second.kind == Value::Kind::String ? it->second.text : fallback;
}
double getNumber(const Object &o, const std::string &key, double fallback)
{
    const auto it = o.find(key);
    return it != o.end() && it->second.kind == Value::Kind::Number ? it->second.number : fallback;
}
bool getBool(const Object &o, const std::string &key, bool fallback)
{
    const auto it = o.find(key);
    return it != o.end() && it->second.kind == Value::Kind::Bool ? it->second.boolean : fallback;
}
const std::vector<double> *getNumbers(const Object &o, const std::string &key)
{
    const auto it = o.find(key);
    return it != o.end() && it->second.kind == Value::Kind::Numbers ? &it->second.numbers : nullptr;
}
bool has(const Object &o, const std::string &key)
{
    return o.find(key) != o.end();
}

} // namespace sb::npu::worker
