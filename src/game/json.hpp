#pragma once
// A small DOM JSON reader/writer for the game's own data files (game.json and
// save.json). Objects keep their insertion order. `//` line comments are
// accepted so authored files can be annotated. Nesting is bounded (kMaxDepth),
// and any trailing garbage is an error: a truncated or damaged save must never
// parse as a shorter, valid one.
#include <string>
#include <string_view>
#include <utility> // std::move
#include <vector>

namespace vf::game {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    static constexpr int kMaxDepth = 64;

    Type type = Type::Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<Json> arr;
    std::vector<std::string> keys; // object only: keys[i] names arr[i]

    static bool parse(std::string_view text, Json& out, std::string& err);

    static Json makeBool(bool v);
    static Json makeNumber(double v);
    static Json makeString(std::string v);
    static Json makeArray();
    static Json makeObject();

    // Object member, or nullptr (also nullptr when this is not an object).
    const Json* find(std::string_view key) const;
    double num(double def) const { return type == Type::Number ? n : def; }
    bool boolean(bool def) const { return type == Type::Bool ? b : def; }
    std::string str(const std::string& def = {}) const
    {
        return type == Type::String ? s : def;
    }
    // Builders (the node must already be an object / array).
    void set(std::string key, Json v)
    {
        keys.push_back(std::move(key));
        arr.push_back(std::move(v));
    }
    void push(Json v) { arr.push_back(std::move(v)); }

    std::string dump() const;
};

} // namespace vf::game
