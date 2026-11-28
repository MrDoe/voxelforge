#include "game/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace vf::game {

namespace {

struct Parser {
    std::string_view s;
    size_t i = 0;
    std::string err;

    bool fail(const char* what)
    {
        if (err.empty()) {
            size_t line = 1;
            for (size_t k = 0; k < i && k < s.size(); ++k)
                line += s[k] == '\n';
            err = std::string(what) + " at line " + std::to_string(line);
        }
        return false;
    }
    void skipWs()
    {
        while (i < s.size()) {
            const char c = s[i];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++i;
            } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n')
                    ++i;
            } else {
                break;
            }
        }
    }
    bool eat(char c)
    {
        skipWs();
        if (i < s.size() && s[i] == c) {
            ++i;
            return true;
        }
        return false;
    }
    bool hex4(unsigned& out)
    {
        if (i + 4 > s.size())
            return false;
        out = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i++];
            out <<= 4;
            if (c >= '0' && c <= '9')
                out |= unsigned(c - '0');
            else if (c >= 'a' && c <= 'f')
                out |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                out |= unsigned(c - 'A' + 10);
            else
                return false;
        }
        return true;
    }
    static void utf8(std::string& out, unsigned cp)
    {
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xC0 | (cp >> 6));
            out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xE0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        }
    }
    bool string(std::string& out)
    {
        if (!eat('"'))
            return fail("expected a string");
        out.clear();
        while (i < s.size()) {
            const char c = s[i++];
            if (c == '"')
                return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size())
                break;
            const char e = s[i++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(cp))
                    return fail("bad \\u escape");
                utf8(out, cp);
                break;
            }
            default: return fail("unknown escape");
            }
        }
        return fail("unterminated string");
    }
    bool word(const char* w)
    {
        const std::string_view v(w);
        if (s.substr(i, v.size()) != v)
            return false;
        i += v.size();
        return true;
    }
    bool value(Json& out, int depth)
    {
        if (depth > Json::kMaxDepth)
            return fail("nested too deeply");
        skipWs();
        if (i >= s.size())
            return fail("unexpected end of input");
        const char c = s[i];
        if (c == '{') {
            ++i;
            out = Json::makeObject();
            if (eat('}'))
                return true;
            for (;;) {
                std::string key;
                if (!string(key))
                    return false;
                if (!eat(':'))
                    return fail("expected ':'");
                Json v;
                if (!value(v, depth + 1))
                    return false;
                out.set(std::move(key), std::move(v));
                if (eat('}'))
                    return true;
                if (!eat(','))
                    return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++i;
            out = Json::makeArray();
            if (eat(']'))
                return true;
            for (;;) {
                Json v;
                if (!value(v, depth + 1))
                    return false;
                out.push(std::move(v));
                if (eat(']'))
                    return true;
                if (!eat(','))
                    return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            std::string v;
            if (!string(v))
                return false;
            out = Json::makeString(std::move(v));
            return true;
        }
        if (word("true")) {
            out = Json::makeBool(true);
            return true;
        }
        if (word("false")) {
            out = Json::makeBool(false);
            return true;
        }
        if (word("null")) {
            out = Json {};
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t j = i;
            while (j < s.size() &&
                   std::string_view("+-.eE0123456789").find(s[j]) != std::string_view::npos)
                ++j;
            const std::string num(s.substr(i, j - i));
            char* end = nullptr;
            const double v = std::strtod(num.c_str(), &end);
            if (end != num.c_str() + num.size() || !std::isfinite(v))
                return fail("bad number");
            i = j;
            out = Json::makeNumber(v);
            return true;
        }
        return fail("unexpected character");
    }
};

void writeString(std::string& out, const std::string& v)
{
    out += '"';
    for (const char c : v) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (u < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", u);
            out += buf;
        } else {
            out += c;
        }
    }
    out += '"';
}

void write(std::string& out, const Json& v, int indent)
{
    const auto pad = [&](int n) { out.append(size_t(n) * 2, ' '); };
    switch (v.type) {
    case Json::Type::Null: out += "null"; break;
    case Json::Type::Bool: out += v.b ? "true" : "false"; break;
    case Json::Type::Number: {
        char buf[40];
        std::snprintf(buf, sizeof(buf), "%.10g", v.n);
        out += buf;
        break;
    }
    case Json::Type::String: writeString(out, v.s); break;
    case Json::Type::Array:
    case Json::Type::Object: {
        const bool isObj = v.type == Json::Type::Object;
        out += isObj ? '{' : '[';
        for (size_t k = 0; k < v.arr.size(); ++k) {
            out += k ? ",\n" : "\n";
            pad(indent + 1);
            if (isObj) {
                writeString(out, v.keys[k]);
                out += ": ";
            }
            write(out, v.arr[k], indent + 1);
        }
        if (!v.arr.empty()) {
            out += '\n';
            pad(indent);
        }
        out += isObj ? '}' : ']';
        break;
    }
    }
}

} // namespace

bool Json::parse(std::string_view text, Json& out, std::string& err)
{
    Parser p { text, 0, {} };
    Json v;
    if (p.value(v, 0)) {
        p.skipWs();
        if (p.i != p.s.size())
            p.fail("trailing characters");
    }
    if (!p.err.empty()) {
        err = p.err;
        return false;
    }
    out = std::move(v);
    return true;
}

Json Json::makeBool(bool v)
{
    Json j;
    j.type = Type::Bool;
    j.b = v;
    return j;
}

Json Json::makeNumber(double v)
{
    Json j;
    j.type = Type::Number;
    j.n = v;
    return j;
}

Json Json::makeString(std::string v)
{
    Json j;
    j.type = Type::String;
    j.s = std::move(v);
    return j;
}

Json Json::makeArray()
{
    Json j;
    j.type = Type::Array;
    return j;
}

Json Json::makeObject()
{
    Json j;
    j.type = Type::Object;
    return j;
}

const Json* Json::find(std::string_view key) const
{
    if (type != Type::Object)
        return nullptr;
    for (size_t k = 0; k < keys.size(); ++k)
        if (keys[k] == key)
            return &arr[k];
    return nullptr;
}

std::string Json::dump() const
{
    std::string out;
    write(out, *this, 0);
    out += '\n';
    return out;
}

} // namespace vf::game
