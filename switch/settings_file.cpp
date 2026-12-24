#include "settings_file.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

namespace settings_file {

namespace {

// where the value that starts at `at` ends: past a quoted string, or before the blanks and comment after it
size_t ValueEnd(const std::string& line, size_t at) {
    if (at < line.size() && (line[at] == '"' || line[at] == '\'')) {
        const char quote = line[at];
        for (size_t i = at + 1; i < line.size(); i++) {
            if (line[i] == '\\' && quote == '"') i++;
            else if (line[i] == quote) return i + 1;
        }
        return line.size();
    }
    size_t end = line.find('#', at);
    if (end == std::string::npos) end = line.size();
    while (end > at && std::isspace(static_cast<unsigned char>(line[end - 1]))) end--;
    return end;
}

}  // namespace

std::string WithValues(const std::string& text, const std::map<std::string, std::string>& values) {
    std::map<std::string, std::string> left = values;
    std::string out;
    bool top = true;  // before any [table]
    size_t tables = std::string::npos;  // where the first one starts in `out`
    for (size_t at = 0; at < text.size();) {
        size_t nl = text.find('\n', at);
        const size_t next = nl == std::string::npos ? text.size() : nl + 1;
        std::string line = text.substr(at, next - at);
        at = next;
        const size_t k = line.find_first_not_of(" \t");
        if (top && k != std::string::npos && line[k] == '[') {
            top = false;
            tables = out.size();
        }
        if (top && k != std::string::npos && line[k] != '#') {
            const size_t eq = line.find('=', k);
            if (eq != std::string::npos) {
                size_t ke = eq;
                while (ke > k && (line[ke - 1] == ' ' || line[ke - 1] == '\t')) ke--;
                auto it = left.find(line.substr(k, ke - k));
                if (it != left.end()) {
                    size_t v = line.find_first_not_of(" \t", eq + 1);
                    if (v == std::string::npos) v = line.size();
                    line = line.substr(0, v) + it->second + line.substr(ValueEnd(line, v));
                    left.erase(it);
                }
            }
        }
        out += line;
    }
    if (left.empty()) return out;
    std::string added;
    for (const auto& [key, value] : left) added += key + " = " + value + "\n";
    if (tables != std::string::npos) return out.substr(0, tables) + added + "\n" + out.substr(tables);
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out + added;
}

}  // namespace settings_file

namespace release {

namespace {

// just enough JSON: values are walked in order, strings and numbers handed over with the path of keys to them
struct Reader {
    const std::string& s;
    size_t at = 0;
    int depth = 0;
    bool ok = true;

    void Blank() {
        while (at < s.size() && std::isspace(static_cast<unsigned char>(s[at]))) at++;
    }
    bool Take(char c) {
        Blank();
        if (at < s.size() && s[at] == c) return at++, true;
        return false;
    }
    std::string String() {
        std::string out;
        if (!Take('"')) return ok = false, out;
        while (at < s.size() && s[at] != '"') {
            char c = s[at++];
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at >= s.size()) break;
            c = s[at++];
            if (c == 'n') out += '\n';
            else if (c == 'u') at += 4, out += '?';  // no field read here has any
            else if (c != 'r') out += c;
        }
        if (at >= s.size()) return ok = false, out;
        at++;
        return out;
    }
    // f(key, value text, is string) for each scalar member; o(key) before each nested value, c(key) after it
    template <class F, class O, class C>
    void Value(const std::string& key, F& f, O& o, C& c) {
        if (!ok || ++depth > 32) {
            ok = false;
            return;
        }
        Blank();
        const char ch = at < s.size() ? s[at] : 0;
        if (ch == '"') {
            f(key, String(), true);
        } else if (ch == '{' || ch == '[') {
            const char end = ch == '{' ? '}' : ']';
            at++;
            o(key, ch);
            if (!Take(end)) {
                do {
                    std::string name = key;
                    if (ch == '{') {
                        Blank();
                        name = String();
                        if (!Take(':')) ok = false;
                    }
                    Value(name, f, o, c);
                } while (ok && Take(','));
                if (!Take(end)) ok = false;
            }
            c(key, ch);
        } else {
            const size_t from = at;
            while (at < s.size() && (std::isalnum(static_cast<unsigned char>(s[at])) || s[at] == '-' || s[at] == '+' ||
                                     s[at] == '.'))
                at++;
            if (at == from) ok = false;
            else f(key, s.substr(from, at - from), false);
        }
        depth--;
    }
};

bool Numbers(const std::string& v, std::vector<unsigned>& out) {
    unsigned n = 0;
    bool digit = false;
    for (size_t i = !v.empty() && (v[0] == 'v' || v[0] == 'V') ? 1 : 0; i < v.size(); i++) {
        if (v[i] == '.') {
            if (!digit) return false;
            out.push_back(n);
            n = 0, digit = false;
        } else if (v[i] >= '0' && v[i] <= '9' && n < 100000) {
            n = n * 10 + unsigned(v[i] - '0');
            digit = true;
        } else {
            return false;
        }
    }
    if (digit) out.push_back(n);
    return digit;
}

}  // namespace

bool Later(const std::string& a, const std::string& b) {
    std::vector<unsigned> x, y;
    if (!Numbers(a, x) || !Numbers(b, y)) return false;
    x.resize(std::max(x.size(), y.size()));
    y.resize(x.size());
    return x > y;
}

bool Parse(const std::string& json, const char* asset, Info& out) {
    struct Asset {
        std::string name, url, digest;
        uint64_t bytes = 0;
    } now;
    int objects = 0;  // 1 the release, 2 an asset or another object in it
    bool in_assets = false;
    out = {};
    auto scalar = [&](const std::string& key, const std::string& v, bool text) {
        if (objects == 1 && key == "tag_name" && text) out.version = v;
        if (!in_assets || objects != 2) return;
        if (key == "name") now.name = v;
        else if (key == "browser_download_url") now.url = v;
        else if (key == "digest" && text) now.digest = v;
        else if (key == "size" && !text) std::sscanf(v.c_str(), "%llu", reinterpret_cast<unsigned long long*>(&now.bytes));
    };
    auto open = [&](const std::string& key, char kind) {
        if (kind == '[' && objects == 1 && key == "assets") in_assets = true;
        if (kind == '{' && ++objects == 2) now = {};
    };
    auto close = [&](const std::string& key, char kind) {
        if (kind == '[' && objects == 1 && key == "assets") in_assets = false;
        if (kind != '{') return;
        if (objects-- != 2 || !in_assets) return;
        if (now.name != asset || !now.bytes || now.digest.size() != 7 + 64 || now.digest.compare(0, 7, "sha256:") ||
            now.url.compare(0, 8, "https://"))
            return;
        out.url = now.url;
        out.sha256 = now.digest.substr(7);
        out.bytes = now.bytes;
    };
    Reader r{json};
    r.Value("", scalar, open, close);
    if (!out.version.empty() && (out.version[0] == 'v' || out.version[0] == 'V')) out.version.erase(0, 1);
    return r.ok && !out.version.empty() && !out.url.empty();
}

}  // namespace release
