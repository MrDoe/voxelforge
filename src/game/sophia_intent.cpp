#include "game/sophia_intent.hpp"

#include <algorithm>
#include <cctype>

namespace vf::game {
namespace {

std::string lower(std::string s)
{
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// The string value of "key" inside `obj`, unescaped.
bool field(const std::string& obj, const char* key, std::string& out)
{
    const std::string quoted = std::string("\"") + key + "\"";
    size_t at = obj.find(quoted);
    if (at == std::string::npos)
        return false;
    at = obj.find(':', at + quoted.size());
    if (at == std::string::npos)
        return false;
    at = obj.find_first_not_of(" \t\r\n", at + 1);
    if (at == std::string::npos || obj[at] != '"')
        return false;
    out.clear();
    for (size_t i = at + 1; i < obj.size(); ++i) {
        char c = obj[i];
        if (c == '"')
            return true;
        if (c == '\\' && i + 1 < obj.size()) {
            c = obj[++i];
            if (c == 'n' || c == 't' || c == 'r')
                c = ' ';
            else if (c == 'u' && i + 4 < obj.size()) {
                i += 4; // a typographic mark: the voice does without it
                c = '\'';
            }
        }
        out += c;
    }
    return false; // unterminated
}

} // namespace

SophReply parseSophiaReply(const std::string& text, const std::vector<std::string>& known)
{
    SophReply r;
    const size_t open = text.find('{');
    const size_t close = text.rfind('}');
    std::string say, action;
    bool structured = false;
    if (open != std::string::npos) {
        const std::string obj =
            text.substr(open, close != std::string::npos && close > open
                                  ? close - open + 1
                                  : std::string::npos);
        const bool hasSay = field(obj, "say", say);
        const bool hasAction = field(obj, "action", action);
        structured = hasSay || hasAction;
    }
    r.say = trim(structured ? say : text);
    if (!structured && open != std::string::npos)
        r.say = trim(text.substr(0, open)); // a broken object is never spoken
    if (r.say.rfind("Sophia:", 0) == 0)
        r.say = trim(r.say.substr(7));
    action = lower(trim(action));
    if (std::find(known.begin(), known.end(), action) != known.end())
        r.action = action;
    return r;
}

std::string sophiaActionFromRequest(const std::string& text,
                                    const std::vector<SophPhrase>& words)
{
    const std::string t = lower(text);
    for (const SophPhrase& w : words)
        for (const std::string& p : w.phrases)
            if (!p.empty() && t.find(p) != std::string::npos)
                return w.action;
    return "none";
}

} // namespace vf::game
