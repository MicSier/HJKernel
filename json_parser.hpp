#ifndef JSON_HPP
#define JSON_HPP

#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

struct JsonValue;

using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object, Raw } type = Null; // Raw: s is JSON already
    bool b = false;
    double n = 0;
    std::string s;
    JsonArray a;
    JsonObject o;

    std::string to_string() const;

    // Missing keys read as null, so optional fields can be probed safely.
    const JsonValue& operator[](const std::string& key) const {
        static const JsonValue null_value;
        auto it = o.find(key);
        return it == o.end() ? null_value : it->second;
    }
};

inline JsonValue json_object() { JsonValue v; v.type = JsonValue::Object; return v; }
inline JsonValue json_array() { JsonValue v; v.type = JsonValue::Array; return v; }
inline JsonValue json_string(const std::string& s) { JsonValue v; v.type = JsonValue::String; v.s = s; return v; }
inline JsonValue json_number(double n) { JsonValue v; v.type = JsonValue::Number; v.n = n; return v; }
inline JsonValue json_bool(bool b) { JsonValue v; v.type = JsonValue::Bool; v.b = b; return v; }
inline JsonValue json_raw(const std::string& json) { JsonValue v; v.type = JsonValue::Raw; v.s = json; return v; }

struct Parser {
    const std::string& text;
    size_t pos;
    bool failed = false; // the text is not valid JSON; what was parsed so far is returned

    Parser(const std::string& t) : text(t), pos(0) {}

    void skip() {
        while (pos < text.size() && std::isspace((unsigned char)text[pos])) pos++;
    }

    bool match(char c) {
        skip();
        if (pos < text.size() && text[pos] == c) {
            pos++;
            return true;
        }
        return false;
    }

    static void append_utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }

    unsigned parse_hex4() {
        unsigned cp = (unsigned)std::strtoul(text.substr(pos, 4).c_str(), nullptr, 16);
        pos += 4;
        return cp;
    }

    std::string parse_string() {
        std::string out;
        if (pos >= text.size() || text[pos] != '"') return out;
        pos++;
        bool closed = false;
        while (pos < text.size()) {
            char c = text[pos++];
            if (c == '"') { closed = true; break; }
            if (c != '\\') { out += c; continue; }
            if (pos >= text.size()) break;
            char next = text[pos++];
            if (next == 'b') out += '\b';
            else if (next == 'f') out += '\f';
            else if (next == 'n') out += '\n';
            else if (next == 'r') out += '\r';
            else if (next == 't') out += '\t';
            else if (next == 'u') {
                unsigned cp = parse_hex4();
                if (cp >= 0xD800 && cp < 0xDC00 && text.compare(pos, 2, "\\u") == 0) { // surrogate pair
                    pos += 2;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (parse_hex4() - 0xDC00);
                }
                append_utf8(out, cp);
            }
            else out += next; // '"', '\\', '/'
        }
        if (!closed) failed = true;
        return out;
    }

    double parse_number() {
        skip();
        size_t start = pos;
        if (text[pos] == '-') pos++;
        while (pos < text.size() && std::isdigit((unsigned char)text[pos])) pos++;
        if (pos < text.size() && text[pos] == '.') {
            pos++;
            while (pos < text.size() && std::isdigit((unsigned char)text[pos])) pos++;
        }
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            pos++;
            if (text[pos] == '+' || text[pos] == '-') pos++;
            while (pos < text.size() && std::isdigit((unsigned char)text[pos])) pos++;
        }
        std::string digits = text.substr(start, pos - start);
        char* end = nullptr;
        double n = std::strtod(digits.c_str(), &end);
        if (digits.empty() || *end != '\0') failed = true;
        return n;
    }

    JsonValue parse_value() {
        skip();
        if (pos >= text.size()) { failed = true; return JsonValue(); }

        if (text[pos] == '"') {
            return json_string(parse_string());
        }
        if (std::isdigit((unsigned char)text[pos]) || text[pos] == '-') {
            return json_number(parse_number());
        }
        if (text.compare(pos, 4, "true") == 0) {
            pos += 4;
            return json_bool(true);
        }
        if (text.compare(pos, 5, "false") == 0) {
            pos += 5;
            return json_bool(false);
        }
        if (text.compare(pos, 4, "null") == 0) {
            pos += 4;
            return JsonValue();
        }
        if (text[pos] == '[') {
            pos++;
            JsonValue arr = json_array();
            if (match(']')) return arr;
            while (!failed) {
                arr.a.push_back(parse_value());
                if (match(']')) return arr;
                if (!match(',')) failed = true;
            }
            return arr;
        }
        if (text[pos] == '{') {
            pos++;
            JsonValue obj = json_object();
            if (match('}')) return obj;
            while (!failed) {
                skip();
                if (pos >= text.size() || text[pos] != '"') { failed = true; break; }
                std::string key = parse_string();
                if (!match(':')) { failed = true; break; }
                obj.o[key] = parse_value();
                if (match('}')) return obj;
                if (!match(',')) failed = true;
            }
            return obj;
        }
        failed = true;
        return JsonValue();
    }
};

inline JsonValue parse_json(const std::string& text) {
    Parser p(text);
    return p.parse_value();
}

// Like parse_json, and false unless the whole text is one valid JSON value.
inline bool parse_json_strictly(const std::string& text, JsonValue& value) {
    Parser p(text);
    value = p.parse_value();
    p.skip();
    return !p.failed && p.pos == text.size();
}

inline std::string JsonValue::to_string() const {
    std::ostringstream os;

    switch (type) {
    case Null:
        os << "null";
        break;
    case Raw:
        os << s;
        break;
    case Bool:
        os << (b ? "true" : "false");
        break;
    case Number:
        os << n;
        break;
    case String:
        os << '"';
        for (char c : s) {
            if (c == '\\') os << "\\\\";
            else if (c == '"') os << "\\\"";
            else if (c == '\n') os << "\\n";
            else if (c == '\r') os << "\\r";
            else if (c == '\t') os << "\\t";
            else if ((unsigned char)c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char)c);
                os << buf;
            }
            else os << c;
        }
        os << '"';
        break;
    case Array:
        os << '[';
        for (size_t i = 0; i < a.size(); ++i) {
            if (i > 0) os << ',';
            os << a[i].to_string();
        }
        os << ']';
        break;
    case Object:
        os << '{';
        bool first = true;
        for (const auto& [key, val] : o) {
            if (!first) os << ',';
            first = false;
            os << json_string(key).to_string() << ':' << val.to_string();
        }
        os << '}';
        break;
    }

    return os.str();
}

#endif // JSON_HPP
