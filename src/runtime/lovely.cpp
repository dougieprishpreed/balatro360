// Lovely's patch engine for Balatro360 (lovely.h). Ported from
// lovely-injector 0.10.0 (crates/lovely-core: lib.rs, patch/*.rs): the same
// files are read in the same order, the patches applied in the same order
// with the same matching rules, so a mod's patches land where they do on the
// PC. Differences: no .zip mods yet; dumps of patched files only when asked
// (B360_LOVELY_DUMP); the log goes to b360.log; the nativefs library many
// mods carry (it reaches the PC's C library through LuaJIT's FFI) is swapped
// for Balatro360's own (src/lua/nativefs.lua) when a module patch loads it.
#include "lovely.h"
#include "lovely_regex.h"
#include "filesystem.h"
#include "data_objects.h"
#include "embedded_lua.h"

#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace rt {
namespace lovely {

namespace {

const char* kVersion = "0.10.0";
const char* kRepo = "https://github.com/ethangreen-dev/lovely-injector";

// ================================================================== TOML
// The part of TOML 1.0 patch files use: tables, arrays of tables, dotted
// keys, strings of all four kinds, integers, floats, booleans, arrays and
// inline tables (no dates).

struct TValue {
    enum Type { NONE, STRING, INT, FLOAT, BOOL, ARRAY, TABLE };
    int type;
    std::string s;
    double n;
    bool b;
    bool arrayOfTables;
    std::vector<TValue> items;          // ARRAY
    std::vector<std::string> keys;      // TABLE
    std::vector<TValue> vals;

    TValue() : type(NONE), n(0), b(false), arrayOfTables(false) {}

    TValue* get(const std::string& k) {
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == k) return &vals[i];
        return NULL;
    }
    TValue& add(const std::string& k) {
        keys.push_back(k);
        vals.push_back(TValue());
        return vals.back();
    }
};

class TomlParser {
public:
    TomlParser(const std::string& text) : t(text), i(0), line(1) {}

    bool parse(TValue& root, std::string& err) {
        root.type = TValue::TABLE;
        TValue* cur = &root;
        for (;;) {
            skipSpaceNewlinesComments();
            if (i >= t.size()) break;
            if (t[i] == '[') {
                bool aot = i + 1 < t.size() && t[i + 1] == '[';
                i += aot ? 2 : 1;
                std::vector<std::string> path;
                if (!readKeyPath(path)) return fail(err, "bad table header");
                skipSpace();
                if (aot) {
                    if (i + 1 >= t.size() || t[i] != ']' || t[i + 1] != ']') return fail(err, "expected ]]");
                    i += 2;
                } else {
                    if (i >= t.size() || t[i] != ']') return fail(err, "expected ]");
                    ++i;
                }
                cur = &root;
                for (size_t k = 0; k < path.size(); ++k) {
                    bool last = k + 1 == path.size();
                    TValue* next = cur->get(path[k]);
                    if (last && aot) {
                        if (!next) {
                            next = &cur->add(path[k]);
                            next->type = TValue::ARRAY;
                            next->arrayOfTables = true;
                        }
                        if (next->type != TValue::ARRAY) return fail(err, "key is not an array of tables");
                        next->items.push_back(TValue());
                        next->items.back().type = TValue::TABLE;
                        cur = &next->items.back();
                        break;
                    }
                    if (!next) {
                        next = &cur->add(path[k]);
                        next->type = TValue::TABLE;
                    }
                    if (next->type == TValue::ARRAY && next->arrayOfTables && !next->items.empty())
                        next = &next->items.back();
                    if (next->type != TValue::TABLE) return fail(err, "key is not a table");
                    cur = next;
                }
                if (!endOfLine()) return fail(err, "text after table header");
                continue;
            }
            if (!readKeyValue(*cur, err)) return false;
            if (!endOfLine()) return fail(err, "text after value");
        }
        return true;
    }

private:
    const std::string& t;
    size_t i;
    int line;

    bool fail(std::string& err, const char* what) {
        char num[16];
        int v = line, k = 0;
        char tmp[16];
        do {
            tmp[k++] = (char)('0' + v % 10);
            v /= 10;
        } while (v && k < 15);
        for (int j = 0; j < k; ++j) num[j] = tmp[k - 1 - j];
        num[k] = 0;
        err = std::string(what) + " on line " + num;
        return false;
    }

    void skipSpace() {
        while (i < t.size() && (t[i] == ' ' || t[i] == '\t')) ++i;
    }
    void skipComment() {
        if (i < t.size() && t[i] == '#')
            while (i < t.size() && t[i] != '\n') ++i;
    }
    void skipSpaceNewlinesComments() {
        for (;;) {
            skipSpace();
            skipComment();
            if (i < t.size() && (t[i] == '\n' || t[i] == '\r')) {
                if (t[i] == '\n') ++line;
                ++i;
                continue;
            }
            break;
        }
    }
    bool endOfLine() {
        skipSpace();
        skipComment();
        if (i >= t.size()) return true;
        if (t[i] == '\r') ++i;
        if (i < t.size() && t[i] == '\n') {
            ++line;
            ++i;
            return true;
        }
        return i >= t.size();
    }

    static bool bareKeyChar(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    }

    bool readKey(std::string& key) {
        skipSpace();
        if (i >= t.size()) return false;
        if (t[i] == '"') {
            ++i;
            return readBasic(key, false);
        }
        if (t[i] == '\'') {
            ++i;
            return readLiteral(key, false);
        }
        size_t start = i;
        while (i < t.size() && bareKeyChar(t[i])) ++i;
        if (i == start) return false;
        key = t.substr(start, i - start);
        return true;
    }

    bool readKeyPath(std::vector<std::string>& path) {
        for (;;) {
            std::string k;
            if (!readKey(k)) return false;
            path.push_back(k);
            skipSpace();
            if (i < t.size() && t[i] == '.') {
                ++i;
                continue;
            }
            return true;
        }
    }

    bool readKeyValue(TValue& table, std::string& err) {
        std::vector<std::string> path;
        if (!readKeyPath(path)) return fail(err, "expected a key");
        skipSpace();
        if (i >= t.size() || t[i] != '=') return fail(err, "expected =");
        ++i;
        skipSpace();
        TValue* cur = &table;
        for (size_t k = 0; k + 1 < path.size(); ++k) {
            TValue* next = cur->get(path[k]);
            if (!next) {
                next = &cur->add(path[k]);
                next->type = TValue::TABLE;
            }
            if (next->type != TValue::TABLE) return fail(err, "dotted key is not a table");
            cur = next;
        }
        if (cur->get(path.back())) return fail(err, "duplicate key");
        TValue v;
        if (!readValue(v, err)) return false;
        cur->add(path.back()) = v;
        return true;
    }

    void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    // After the opening quote(s).
    bool readBasic(std::string& out, bool multi) {
        out.clear();
        if (multi) {
            if (i < t.size() && t[i] == '\n') {
                ++line;
                ++i;
            } else if (i + 1 < t.size() && t[i] == '\r' && t[i + 1] == '\n') {
                ++line;
                i += 2;
            }
        }
        for (;;) {
            if (i >= t.size()) return false;
            char c = t[i];
            if (multi && c == '"' && i + 2 < t.size() && t[i + 1] == '"' && t[i + 2] == '"') {
                // up to two more quotes belong to the string
                size_t q = i + 3;
                int extra = 0;
                while (q < t.size() && t[q] == '"' && extra < 2) {
                    ++q;
                    ++extra;
                }
                out.append((size_t)extra, '"');
                i = q;
                return true;
            }
            if (!multi && c == '"') {
                ++i;
                return true;
            }
            if (!multi && c == '\n') return false;
            if (c == '\n') ++line;
            if (c == '\\') {
                ++i;
                if (i >= t.size()) return false;
                char e = t[i++];
                switch (e) {
                case 'b': out += '\b'; break;
                case 't': out += '\t'; break;
                case 'n': out += '\n'; break;
                case 'f': out += '\f'; break;
                case 'r': out += '\r'; break;
                case 'e': out += (char)27; break;
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case 'u': case 'U': {
                    int digits = e == 'u' ? 4 : 8;
                    if (i + digits > t.size()) return false;
                    unsigned cp = (unsigned)strtoul(t.substr(i, digits).c_str(), NULL, 16);
                    i += digits;
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    if (multi && (e == ' ' || e == '\t' || e == '\n' || e == '\r')) {
                        // line-ending backslash: drop whitespace up to the next text
                        --i;
                        while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) {
                            if (t[i] == '\n') ++line;
                            ++i;
                        }
                        break;
                    }
                    return false;
                }
                continue;
            }
            out += c;
            ++i;
        }
    }

    bool readLiteral(std::string& out, bool multi) {
        out.clear();
        if (multi) {
            if (i < t.size() && t[i] == '\n') {
                ++line;
                ++i;
            } else if (i + 1 < t.size() && t[i] == '\r' && t[i + 1] == '\n') {
                ++line;
                i += 2;
            }
        }
        for (;;) {
            if (i >= t.size()) return false;
            char c = t[i];
            if (multi && c == '\'' && i + 2 < t.size() && t[i + 1] == '\'' && t[i + 2] == '\'') {
                size_t q = i + 3;
                int extra = 0;
                while (q < t.size() && t[q] == '\'' && extra < 2) {
                    ++q;
                    ++extra;
                }
                out.append((size_t)extra, '\'');
                i = q;
                return true;
            }
            if (!multi && c == '\'') {
                ++i;
                return true;
            }
            if (!multi && c == '\n') return false;
            if (c == '\n') ++line;
            out += c;
            ++i;
        }
    }

    void skipArraySpace() {
        for (;;) {
            skipSpace();
            skipComment();
            if (i < t.size() && (t[i] == '\n' || t[i] == '\r')) {
                if (t[i] == '\n') ++line;
                ++i;
                continue;
            }
            break;
        }
    }

    bool readValue(TValue& v, std::string& err) {
        if (i >= t.size()) return fail(err, "expected a value");
        char c = t[i];
        if (c == '"') {
            v.type = TValue::STRING;
            if (t.compare(i, 3, "\"\"\"") == 0) {
                i += 3;
                if (!readBasic(v.s, true)) return fail(err, "unclosed string");
            } else {
                ++i;
                if (!readBasic(v.s, false)) return fail(err, "bad string");
            }
            return true;
        }
        if (c == '\'') {
            v.type = TValue::STRING;
            if (t.compare(i, 3, "'''") == 0) {
                i += 3;
                if (!readLiteral(v.s, true)) return fail(err, "unclosed string");
            } else {
                ++i;
                if (!readLiteral(v.s, false)) return fail(err, "bad string");
            }
            return true;
        }
        if (c == '[') {
            ++i;
            v.type = TValue::ARRAY;
            for (;;) {
                skipArraySpace();
                if (i >= t.size()) return fail(err, "unclosed array");
                if (t[i] == ']') {
                    ++i;
                    return true;
                }
                TValue item;
                if (!readValue(item, err)) return false;
                v.items.push_back(item);
                skipArraySpace();
                if (i < t.size() && t[i] == ',') {
                    ++i;
                    continue;
                }
                skipArraySpace();
                if (i < t.size() && t[i] == ']') {
                    ++i;
                    return true;
                }
                return fail(err, "expected , or ]");
            }
        }
        if (c == '{') {
            ++i;
            v.type = TValue::TABLE;
            skipSpace();
            if (i < t.size() && t[i] == '}') {
                ++i;
                return true;
            }
            for (;;) {
                if (!readKeyValue(v, err)) return false;
                skipSpace();
                if (i < t.size() && t[i] == ',') {
                    ++i;
                    skipSpace();
                    continue;
                }
                if (i < t.size() && t[i] == '}') {
                    ++i;
                    return true;
                }
                return fail(err, "expected , or }");
            }
        }
        if (t.compare(i, 4, "true") == 0) {
            i += 4;
            v.type = TValue::BOOL;
            v.b = true;
            return true;
        }
        if (t.compare(i, 5, "false") == 0) {
            i += 5;
            v.type = TValue::BOOL;
            v.b = false;
            return true;
        }
        size_t start = i;
        bool isFloat = false;
        while (i < t.size() && (t[i] == '+' || t[i] == '-' || t[i] == '_' || t[i] == '.' || t[i] == 'e' ||
                                t[i] == 'E' || t[i] == 'x' || t[i] == 'o' || t[i] == 'b' ||
                                (t[i] >= '0' && t[i] <= '9') || (t[i] >= 'a' && t[i] <= 'f') ||
                                (t[i] >= 'A' && t[i] <= 'F'))) {
            if (t[i] == '.' || t[i] == 'e' || t[i] == 'E') isFloat = true;
            ++i;
        }
        if (i == start) return fail(err, "unknown value");
        std::string num;
        for (size_t k = start; k < i; ++k)
            if (t[k] != '_') num += t[k];
        bool hexNum = num.size() > 2 && num[0] == '0' && (num[1] == 'x' || num[1] == 'o' || num[1] == 'b');
        if (hexNum) {
            int base = num[1] == 'x' ? 16 : (num[1] == 'o' ? 8 : 2);
            v.type = TValue::INT;
            v.n = (double)strtol(num.c_str() + 2, NULL, base);
            return true;
        }
        v.type = isFloat ? TValue::FLOAT : TValue::INT;
        v.n = strtod(num.c_str(), NULL);
        return true;
    }
};

// ================================================================ patches

enum Kind { K_PATTERN, K_REGEX, K_COPY, K_MODULE };
enum Position { P_AT, P_BEFORE, P_AFTER, P_PREPEND, P_APPEND };

struct Patch {
    int kind;
    int priority;
    std::string file;                    // the patch file, for messages
    std::vector<std::string> targets;    // pattern, regex, copy
    std::string pattern;                 // pattern, regex
    std::string payload;
    bool hasPayload;
    int position;
    bool matchIndent;
    int times;                           // -1: every match
    std::string linePrepend;             // regex
    std::string rootCapture;
    Regex* re;
    std::vector<std::string> contents;   // copy: the sources' text
    std::string name;                    // module
    std::string source;
    std::string before;
    bool loadNow;
    std::string moduleText;
    bool quiet;                          // Balatro360's own (mod_speedups.toml)

    Patch()
        : kind(K_PATTERN), priority(0), hasPayload(false), position(P_AT), matchIndent(false), times(-1), re(NULL),
          loadNow(false), quiet(false) {}

    bool targets_(const std::string& target) const {
        for (size_t k = 0; k < targets.size(); ++k)
            if (targets[k] == target) return true;
        return false;
    }
};

struct Table {
    std::vector<Patch> patches;
    std::set<std::string> targets;
    std::map<std::string, std::string> vars;
    std::vector<int> moduleOrder;     // modules loaded with the lovely module, by priority
    std::vector<int> loadNowOrder;    // modules run before their target, by priority
    std::vector<int> copyOrder;
    std::vector<int> editOrder;       // patterns then regexes, by priority
};

struct PriorityLess {
    const std::vector<Patch>* p;
    bool operator()(int a, int b) const { return (*p)[a].priority < (*p)[b].priority; }
};

bool g_active = false;
bool g_dump = false;
std::string g_modsDir;
Table* g_table = NULL;
std::vector<Table*> g_oldTables;   // kept: other threads may still be using them
plat::Mutex& varMutex() {
    static plat::Mutex m;
    return m;
}
std::map<std::string, std::string>& luaVars() {
    static std::map<std::string, std::string> v;
    return v;
}

std::string lower(const std::string& s) {
    std::string out = s;
    for (size_t k = 0; k < out.size(); ++k)
        if (out[k] >= 'A' && out[k] <= 'Z') out[k] = (char)(out[k] + 32);
    return out;
}

bool endsWith(const std::string& s, const char* suffix) {
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

struct NameLess {
    bool operator()(const std::string& a, const std::string& b) const {
        std::string la = lower(a.substr(a.rfind('/') + 1)), lb = lower(b.substr(b.rfind('/') + 1));
        return la < lb;
    }
};

bool readText(const std::string& path, std::string& out) {
    std::vector<u8> data;
    if (!plat::fileRead(path, data)) return false;
    out.assign(data.begin(), data.end());
    return true;
}

bool isDir(const std::string& path) {
    plat::PathInfo info;
    return plat::pathInfo(path, info) && info.type == plat::PATH_DIR;
}

bool isFile(const std::string& path) {
    plat::PathInfo info;
    return plat::pathInfo(path, info) && info.type == plat::PATH_FILE;
}

void walkToml(const std::string& dir, std::vector<std::string>& out) {
    std::vector<std::string> names;
    plat::dirList(dir, names);
    for (size_t k = 0; k < names.size(); ++k) {
        std::string p = plat::joinPath(dir, names[k]);
        if (isDir(p)) walkToml(p, out);
        else if (endsWith(lower(names[k]), ".toml")) out.push_back(p);
    }
}

std::string getString(TValue& t, const char* key, bool& ok, bool required, std::string& err) {
    TValue* v = t.get(key);
    if (!v) {
        if (required) {
            ok = false;
            err = std::string("missing `") + key + "`";
        }
        return std::string();
    }
    if (v->type != TValue::STRING) {
        ok = false;
        err = std::string("`") + key + "` should be a string";
        return std::string();
    }
    return v->s;
}

bool readTargets(TValue& t, Patch& p, std::string& err) {
    TValue* v = t.get("target");
    if (!v) {
        err = "missing `target`";
        return false;
    }
    if (v->type == TValue::STRING) {
        p.targets.push_back(v->s);
        return true;
    }
    if (v->type == TValue::ARRAY) {
        for (size_t k = 0; k < v->items.size(); ++k) {
            if (v->items[k].type != TValue::STRING) {
                err = "`target` should hold strings";
                return false;
            }
            p.targets.push_back(v->items[k].s);
        }
        return true;
    }
    err = "`target` should be a string or a list";
    return false;
}

bool readPosition(TValue& t, Patch& p, bool copy, std::string& err) {
    bool ok = true;
    std::string pos = getString(t, "position", ok, true, err);
    if (!ok) return false;
    if (copy) {
        if (pos == "prepend") p.position = P_PREPEND;
        else if (pos == "append") p.position = P_APPEND;
        else {
            err = "`position` should be prepend or append";
            return false;
        }
        return true;
    }
    if (pos == "at") p.position = P_AT;
    else if (pos == "before") p.position = P_BEFORE;
    else if (pos == "after") p.position = P_AFTER;
    else {
        err = "`position` should be at, before or after";
        return false;
    }
    return true;
}

void warnUnknownKeys(TValue& t, const char* const* known, const std::string& where) {
    for (size_t k = 0; k < t.keys.size(); ++k) {
        bool found = false;
        for (const char* const* n = known; *n; ++n)
            if (t.keys[k] == *n) found = true;
        if (!found) plat::log("[lovely] unknown key `%s` in %s, ignoring it", t.keys[k].c_str(), where.c_str());
    }
}

// One patch file of a mod in modDir. False (and err) if it can't be used.
bool loadPatchText(const std::string& modDir, std::string text, const std::string& rel, Table& table,
                   std::string& err) {
    // Lovely's {{lovely_hack:patch_dir}}: the mod's folder, escaped for TOML
    std::string dir;
    for (size_t k = 0; k < modDir.size(); ++k) {
        if (modDir[k] == '\\') dir += "\\\\";
        else dir += modDir[k];
    }
    const std::string hack = "{{lovely_hack:patch_dir}}";
    for (size_t at = text.find(hack); at != std::string::npos; at = text.find(hack, at + dir.size()))
        text.replace(at, hack.size(), dir);

    TValue root;
    TomlParser parser(text);
    if (!parser.parse(root, err)) return false;
    TValue* manifest = root.get("manifest");
    if (!manifest || manifest->type != TValue::TABLE) {
        err = "missing [manifest]";
        return false;
    }
    int priority = 0;
    TValue* prio = manifest->get("priority");
    if (prio && (prio->type == TValue::INT || prio->type == TValue::FLOAT)) priority = (int)prio->n;
    TValue* patches = root.get("patches");
    std::vector<Patch> parsed;
    if (patches && patches->type == TValue::ARRAY) {
        for (size_t k = 0; k < patches->items.size(); ++k) {
            TValue& entry = patches->items[k];
            if (entry.type != TValue::TABLE || entry.keys.size() != 1 || entry.vals[0].type != TValue::TABLE) {
                err = "a [[patches]] entry should hold exactly one of pattern, regex, copy or module";
                return false;
            }
            const std::string& kind = entry.keys[0];
            TValue& t = entry.vals[0];
            Patch p;
            p.priority = priority;
            p.file = rel;
            bool ok = true;
            if (kind == "pattern") {
                static const char* const known[] = {"pattern", "position", "target", "payload", "match_indent",
                                                    "times", "overwrite", "name", NULL};
                warnUnknownKeys(t, known, rel);
                p.kind = K_PATTERN;
                p.name = getString(t, "name", ok, false, err);
                if (ok) p.pattern = getString(t, "pattern", ok, true, err);
                if (ok) p.payload = getString(t, "payload", ok, true, err);
                if (!ok || !readTargets(t, p, err) || !readPosition(t, p, false, err)) return false;
                TValue* mi = t.get("match_indent");
                if (mi && mi->type == TValue::BOOL) p.matchIndent = mi->b;
                else plat::log("[lovely] %s: a pattern patch has no match_indent (false)", rel.c_str());
            } else if (kind == "regex") {
                static const char* const known[] = {"target", "pattern", "position", "root_capture", "payload",
                                                    "line_prepend", "times", "verbose", "name", NULL};
                warnUnknownKeys(t, known, rel);
                p.kind = K_REGEX;
                p.pattern = getString(t, "pattern", ok, true, err);
                if (ok) p.payload = getString(t, "payload", ok, true, err);
                if (ok) p.linePrepend = getString(t, "line_prepend", ok, false, err);
                if (ok) p.rootCapture = getString(t, "root_capture", ok, false, err);
                if (!ok || !readTargets(t, p, err) || !readPosition(t, p, false, err)) return false;
                TValue* vb = t.get("verbose");
                p.re = new Regex;
                std::string reErr;
                if (!p.re->compile(p.pattern, vb && vb->type == TValue::BOOL && vb->b, reErr)) {
                    // Lovely panics here; one bad pattern shouldn't stop the game
                    plat::log("[lovely] %s: regex '%s' doesn't compile (%s); patch skipped", rel.c_str(),
                              p.pattern.c_str(), reErr.c_str());
                    delete p.re;
                    continue;
                }
            } else if (kind == "copy") {
                static const char* const known[] = {"position", "target", "sources", "payload", "name", NULL};
                warnUnknownKeys(t, known, rel);
                p.kind = K_COPY;
                if (!readTargets(t, p, err) || !readPosition(t, p, true, err)) return false;
                TValue* src = t.get("sources");
                if (src && src->type == TValue::ARRAY) {
                    for (size_t s = 0; s < src->items.size(); ++s) {
                        std::string content;
                        if (src->items[s].type != TValue::STRING ||
                            !readText(plat::joinPath(modDir, src->items[s].s), content)) {
                            err = "copy source " + src->items[s].s + " not found";
                            return false;
                        }
                        p.contents.push_back(content);
                    }
                }
                TValue* pl = t.get("payload");
                if (pl && pl->type == TValue::STRING) {
                    p.payload = pl->s;
                    p.hasPayload = true;
                }
            } else if (kind == "module") {
                static const char* const known[] = {"source", "before", "name", "load_now", NULL};
                warnUnknownKeys(t, known, rel);
                p.kind = K_MODULE;
                p.source = getString(t, "source", ok, true, err);
                if (ok) p.name = getString(t, "name", ok, true, err);
                if (ok) p.before = getString(t, "before", ok, false, err);
                if (!ok) return false;
                TValue* ln = t.get("load_now");
                p.loadNow = ln && ln->type == TValue::BOOL && ln->b;
                if (p.loadNow && p.before.empty()) {
                    err = "module \"" + p.name + "\" has load_now but no before";
                    return false;
                }
                if (!readText(plat::joinPath(modDir, p.source), p.moduleText)) {
                    err = "module source " + p.source + " not found";
                    return false;
                }
                // nativefs reaches the PC's C library and PhysFS through the
                // FFI; Balatro360's does the same with the console's files.
                if (p.moduleText.find("PHYSFS_mount") != std::string::npos &&
                    p.moduleText.find("nativefs") != std::string::npos) {
                    p.moduleText.assign((const char*)kLua_nativefs, kLua_nativefs_size);
                    plat::log("[lovely] module %s: Balatro360's nativefs in place of %s", p.name.c_str(),
                              p.source.c_str());
                }
            } else {
                err = "unknown patch kind " + kind;
                return false;
            }
            parsed.push_back(p);
        }
    }
    table.patches.insert(table.patches.end(), parsed.begin(), parsed.end());
    TValue* vars = root.get("vars");
    if (vars && vars->type == TValue::TABLE) {
        for (size_t k = 0; k < vars->keys.size(); ++k)
            if (vars->vals[k].type == TValue::STRING) table.vars[vars->keys[k]] = vars->vals[k].s;
    }
    return true;
}

bool loadPatchFile(const std::string& modDir, const std::string& tomlPath, const std::string& rel, Table& table,
                   std::string& err) {
    std::string text;
    if (!readText(tomlPath, text)) {
        err = "could not read it";
        return false;
    }
    return loadPatchText(modDir, text, rel, table, err);
}

bool configOff(const char* name);

Table* loadTable(const std::string& modsDir) {
    Table* table = new Table;
    std::set<std::string> blacklist;
    std::string bl;
    if (readText(plat::joinPath(modsDir, "lovely/blacklist.txt"), bl)) {
        size_t at = 0;
        while (at <= bl.size()) {
            size_t end = bl.find('\n', at);
            if (end == std::string::npos) end = bl.size();
            std::string ln = bl.substr(at, end - at);
            if (!ln.empty() && ln[ln.size() - 1] == '\r') ln.erase(ln.size() - 1);
            if (!ln.empty() && ln[0] != '#') blacklist.insert(ln);
            at = end + 1;
        }
    }
    std::vector<std::string> names;
    plat::dirList(modsDir, names);
    std::vector<std::string> dirs;
    for (size_t k = 0; k < names.size(); ++k) {
        std::string p = plat::joinPath(modsDir, names[k]);
        if (blacklist.count(names[k])) {
            plat::log("[lovely] '%s' is in blacklist.txt, skipping it", names[k].c_str());
            continue;
        }
        if (isDir(p)) {
            if (isFile(plat::joinPath(p, ".lovelyignore"))) {
                plat::log("[lovely] found .lovelyignore in '%s', skipping it", names[k].c_str());
                continue;
            }
            dirs.push_back(p);
        } else if (endsWith(lower(names[k]), ".zip")) {
            plat::log("[lovely] %s: mods in .zip files aren't supported yet; unzip it into a folder",
                      names[k].c_str());
        }
    }
    std::stable_sort(dirs.begin(), dirs.end(), NameLess());
    for (size_t d = 0; d < dirs.size(); ++d) {
        const std::string& modDir = dirs[d];
        std::vector<std::string> files;
        std::string single = plat::joinPath(modDir, "lovely.toml");
        if (isFile(single)) files.push_back(single);
        std::vector<std::string> sub;
        std::string subDir = plat::joinPath(modDir, "lovely");
        if (isDir(subDir)) walkToml(subDir, sub);
        std::stable_sort(sub.begin(), sub.end(), NameLess());
        files.insert(files.end(), sub.begin(), sub.end());
        for (size_t f = 0; f < files.size(); ++f) {
            std::string rel = files[f].substr(modsDir.size() + 1);
            std::string err;
            size_t before = table->patches.size();
            if (!loadPatchFile(modDir, files[f], rel, *table, err)) {
                plat::log("[lovely] %s: %s; the file's patches are skipped", rel.c_str(), err.c_str());
                table->patches.resize(before);
            }
        }
    }
    // Balatro360's own patches, after every mod's (mod_speedups.toml says why)
    if (!table->patches.empty() && !configOff("B360_MOD_SPEEDUPS")) {
        std::string err;
        size_t before = table->patches.size();
        std::string text((const char*)kLua_mod_speedups, kLua_mod_speedups_size);
        if (loadPatchText(modsDir, text, "[balatro360 mod speedups]", *table, err)) {
            for (size_t k = before; k < table->patches.size(); ++k) table->patches[k].quiet = true;
        } else {
            plat::log("[lovely] Balatro360's mod speedups: %s; left out", err.c_str());
            table->patches.resize(before);
        }
    }
    // targets and orders
    std::vector<int> modules, loadNow, copies, patterns, regexes;
    for (size_t k = 0; k < table->patches.size(); ++k) {
        Patch& p = table->patches[k];
        if (p.kind == K_MODULE) {
            table->targets.insert(p.before);
            (p.loadNow ? loadNow : modules).push_back((int)k);
        } else {
            for (size_t t = 0; t < p.targets.size(); ++t) table->targets.insert(p.targets[t]);
            if (p.kind == K_COPY) copies.push_back((int)k);
            else if (p.kind == K_PATTERN) patterns.push_back((int)k);
            else regexes.push_back((int)k);
        }
    }
    PriorityLess less;
    less.p = &table->patches;
    std::stable_sort(modules.begin(), modules.end(), less);
    std::stable_sort(loadNow.begin(), loadNow.end(), less);
    std::stable_sort(copies.begin(), copies.end(), less);
    std::vector<int> edits = patterns;
    edits.insert(edits.end(), regexes.begin(), regexes.end());
    std::stable_sort(edits.begin(), edits.end(), less);
    table->moduleOrder = modules;
    table->loadNowOrder = loadNow;
    table->copyOrder = copies;
    table->editOrder = edits;
    plat::log("[lovely] %u patches from %u mod folders, %u targets", (unsigned)table->patches.size(),
              (unsigned)dirs.size(), (unsigned)table->targets.size());
    return table;
}

// ------------------------------------------------------------- patching

// Rust's str::trim (ASCII whitespace and NBSP; enough for Lua source).
void trimmed(const std::string& s, size_t from, size_t to, size_t& a, size_t& b) {
    a = from;
    b = to;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n' || s[a] == '\f' || s[a] == '\v'))
        ++a;
    while (b > a &&
           (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n' || s[b - 1] == '\f' ||
            s[b - 1] == '\v'))
        --b;
}

size_t utf8Len(unsigned char c) { return c < 0x80 ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1))); }

// The wildmatch crate: * any run of characters, ? exactly one; the whole
// text must match.
bool wildMatch(const std::string& pat, const char* s, size_t n) {
    size_t p = 0, i = 0;
    size_t starP = std::string::npos, starI = 0;
    while (i < n) {
        if (p < pat.size() && pat[p] == '?') {
            ++p;
            i += utf8Len((unsigned char)s[i]);
            if (i > n) i = n;
        } else if (p < pat.size() && pat[p] == '*') {
            starP = p++;
            starI = i;
        } else if (p < pat.size() && pat[p] == s[i]) {
            ++p;
            ++i;
        } else if (starP != std::string::npos) {
            p = starP + 1;
            starI += utf8Len((unsigned char)s[starI]);
            i = starI;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

void lineStarts(const std::string& text, std::vector<size_t>& starts) {
    starts.clear();
    if (text.empty()) return;
    starts.push_back(0);
    for (size_t k = 0; k < text.size(); ++k)
        if (text[k] == '\n' && k + 1 < text.size()) starts.push_back(k + 1);
}

void splitInclusive(const std::string& s, std::vector<std::string>& out) {
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        else ++end;
        out.push_back(s.substr(at, end - at));
        at = end;
    }
}

// Rust's str::lines: split at \n, drop a \r before it, no empty last line.
void rustLines(const std::string& s, std::vector<std::string>& out) {
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        std::string ln = s.substr(at, (end == std::string::npos ? s.size() : end) - at);
        if (!ln.empty() && ln[ln.size() - 1] == '\r') ln.erase(ln.size() - 1);
        out.push_back(ln);
        if (end == std::string::npos) break;
        at = end + 1;
    }
}

std::string oneLine(const std::string& s) {
    std::string out;
    for (size_t k = 0; k < s.size() && out.size() < 120; ++k) out += s[k] == '\n' ? '|' : s[k];
    return out;
}

bool applyPattern(const Patch& p, const std::string& target, std::string& text) {
    std::vector<std::string> patLines;
    rustLines(p.pattern, patLines);
    for (size_t k = 0; k < patLines.size(); ++k) {
        size_t a, b;
        trimmed(patLines[k], 0, patLines[k].size(), a, b);
        patLines[k] = patLines[k].substr(a, b - a);
    }
    if (patLines.empty()) {
        plat::log("[lovely] WARN pattern on target '%s' for pattern patch from %s has no lines", target.c_str(),
                  p.file.c_str());
        return false;
    }
    std::vector<size_t> starts;
    lineStarts(text, starts);
    const size_t nLines = starts.size(), w = patLines.size();
    std::vector<size_t> matchLine;
    std::vector<std::string> indents;
    size_t li = 0;
    while (li + w <= nLines) {
        bool all = true;
        for (size_t k = 0; k < w && all; ++k) {
            size_t s = starts[li + k];
            size_t e = li + k + 1 < nLines ? starts[li + k + 1] - 1 : text.size();
            if (e > s && text[e - 1] == '\n') --e;   // raw line: without its \n
            size_t a, b;
            trimmed(text, s, e, a, b);
            all = wildMatch(patLines[k], text.data() + a, b - a);
        }
        if (all) {
            matchLine.push_back(li);
            std::string indent;
            if (p.matchIndent) {
                size_t s = starts[li];
                while (s < text.size() && (text[s] == ' ' || text[s] == '\t')) indent += text[s++];
            }
            indents.push_back(indent);
            li += w;
        } else {
            ++li;
        }
    }
    if (matchLine.empty()) {
        if (p.quiet) return false;   // a mod version these weren't made for
        plat::log("[lovely] WARN pattern '%s' on target '%s' for pattern patch from %s resulted in no matches",
                  oneLine(p.pattern).c_str(), target.c_str(), p.file.c_str());
        return false;
    }
    if (p.times >= 0 && (int)matchLine.size() != p.times) {
        if (p.quiet) return false;
        plat::log("[lovely] WARN pattern '%s' on target '%s' for pattern patch from %s resulted in %u matches, "
                  "wanted %d",
                  oneLine(p.pattern).c_str(), target.c_str(), p.file.c_str(), (unsigned)matchLine.size(), p.times);
        if ((int)matchLine.size() > p.times) {
            matchLine.resize((size_t)p.times);
            indents.resize((size_t)p.times);
        }
    }
    std::vector<std::string> payloadLines;
    splitInclusive(p.payload, payloadLines);
    // from the last match back, so earlier offsets stay right
    for (size_t m = matchLine.size(); m-- > 0;) {
        size_t start = starts[matchLine[m]];
        size_t end = matchLine[m] + w < nLines ? starts[matchLine[m] + w] : text.size();
        std::string payload;
        for (size_t k = 0; k < payloadLines.size(); ++k) payload += indents[m] + payloadLines[k];
        if (p.payload.empty() || p.payload[p.payload.size() - 1] != '\n') payload += '\n';
        if (p.position == P_BEFORE) text.insert(start, payload);
        else if (p.position == P_AFTER) text.insert(end, payload);
        else text.replace(start, end - start, payload);
    }
    if (p.quiet) plat::log("[lovely] Balatro360 speedup: %s", p.name.c_str());
    return true;
}

bool wordByte(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool applyRegex(const Patch& p, const std::string& target, std::string& text) {
    const Regex& re = *p.re;
    const std::string orig = text;
    std::vector<std::vector<long> > all;
    std::vector<long> caps;
    Regex::Memo memo;
    long at = 0, lastEnd = -1;
    const long n = (long)orig.size();
    while (at <= n) {
        int r = re.search(orig, (size_t)at, caps, &memo);
        if (r < 0) {
            plat::log("[lovely] WARN regex '%s' on target '%s' for regex patch from %s took too long; "
                      "matches after offset %ld skipped",
                      oneLine(p.pattern).c_str(), target.c_str(), p.file.c_str(), at);
            break;
        }
        if (r == 0) break;
        long s = caps[0], e = caps[1];
        if (s == e && s == lastEnd) {
            at = s + (long)utf8Len((unsigned char)orig[(size_t)s < orig.size() ? s : 0]);
            continue;
        }
        all.push_back(caps);
        lastEnd = e;
        at = e > s ? e : e + (e < n ? (long)utf8Len((unsigned char)orig[e]) : 1);
    }
    if (all.empty()) {
        if (p.quiet) return false;
        plat::log("[lovely] WARN regex '%s' on target '%s' for regex patch from %s resulted in no matches",
                  oneLine(p.pattern).c_str(), target.c_str(), p.file.c_str());
        return false;
    }
    if (p.times >= 0 && (int)all.size() != p.times) {
        plat::log("[lovely] WARN regex '%s' on target '%s' for regex patch from %s resulted in %u matches, "
                  "wanted %d",
                  oneLine(p.pattern).c_str(), target.c_str(), p.file.c_str(), (unsigned)all.size(), p.times);
        if ((int)all.size() > p.times) all.resize((size_t)p.times);
    }
    std::string rootName = p.rootCapture.empty() ? std::string("0") : p.rootCapture;
    std::string clean;
    for (size_t k = 0; k < rootName.size(); ++k)
        if (rootName[k] != '$') clean += rootName[k];
    bool digits = !clean.empty();
    for (size_t k = 0; k < clean.size(); ++k)
        if (clean[k] < '0' || clean[k] > '9') digits = false;
    int rootIdx = digits ? atoi(clean.c_str()) : re.groupIndex(clean);
    if (rootIdx < 0 || rootIdx >= re.groupCount()) {
        plat::log("[lovely] ERROR the capture group '%s' isn't in regex '%s' for regex patch from %s",
                  clean.c_str(), oneLine(p.pattern).c_str(), p.file.c_str());
        return false;
    }
    std::vector<std::string> payloadLines;
    splitInclusive(p.payload, payloadLines);
    long delta = 0;
    for (size_t m = 0; m < all.size(); ++m) {
        const std::vector<long>& c = all[m];
        if (c[(size_t)rootIdx * 2] < 0) {
            plat::log("[lovely] ERROR capture group '%s' took no part in a match of regex '%s' (%s)", clean.c_str(),
                      oneLine(p.pattern).c_str(), p.file.c_str());
            continue;
        }
        std::string prepend = interpolate(p.linePrepend, re, orig, c);
        std::string joined;
        for (size_t k = 0; k < payloadLines.size(); ++k) joined += prepend + payloadLines[k];
        std::string payload = interpolate(joined, re, orig, c);
        long tStart = c[(size_t)rootIdx * 2] + delta, tEnd = c[(size_t)rootIdx * 2 + 1] + delta;
        // keep identifiers apart from the text around the insertion
        if (!payload.empty() && wordByte((unsigned char)payload[0])) {
            long pre = p.position == P_AFTER ? tEnd : tStart;
            if (pre > 0 && wordByte((unsigned char)text[(size_t)pre - 1])) payload.insert(0, " ");
        }
        if (!payload.empty() && wordByte((unsigned char)payload[payload.size() - 1])) {
            long post = p.position == P_BEFORE ? tStart : tEnd;
            if (post < (long)text.size() && wordByte((unsigned char)text[(size_t)post])) payload += ' ';
        }
        if (p.position == P_BEFORE) {
            text.insert((size_t)tStart, payload);
            delta += (long)payload.size();
        } else if (p.position == P_AFTER) {
            text.insert((size_t)tEnd, payload);
            delta += (long)payload.size();
        } else {
            text.replace((size_t)tStart, (size_t)(tEnd - tStart), payload);
            delta += (long)payload.size() - (tEnd - tStart);
        }
    }
    return true;
}

bool applyCopy(const Patch& p, std::string& text) {
    std::vector<const std::string*> parts;
    for (size_t k = 0; k < p.contents.size(); ++k) parts.push_back(&p.contents[k]);
    if (p.hasPayload) parts.push_back(&p.payload);
    for (size_t k = 0; k < parts.size(); ++k) {
        if (p.position == P_PREPEND) {
            text.insert(0, "\n");
            text.insert(0, *parts[k]);
        } else {
            text += "\n";
            text += *parts[k];
        }
    }
    return true;
}

bool applyVars(const Table& table, const std::string& target, std::string& text) {
    const std::string open = "{{lovely:";
    size_t at = 0;
    while ((at = text.find(open, at)) != std::string::npos) {
        size_t nameStart = at + open.size(), k = nameStart;
        while (k < text.size() && wordByte((unsigned char)text[k])) ++k;
        if (k == nameStart || text.compare(k, 2, "}}") != 0) {
            at = nameStart;
            continue;
        }
        std::string name = text.substr(nameStart, k - nameStart);
        std::map<std::string, std::string>::const_iterator it = table.vars.find(name);
        if (it == table.vars.end()) {
            plat::log("[lovely] ERROR '%s' uses the unregistered variable '%s'", target.c_str(), name.c_str());
            at = k;
            continue;
        }
        text.replace(at, k + 2 - at, it->second);
        at += it->second.size();
    }
    return true;
}

std::string prettyName(const std::string& name) {
    // =[f1 f2 "f3"] -> f1/f2/f3 (dots in f2 are folders), else without @
    if (name.size() > 3 && name[0] == '=' && name[1] == '[' && name[name.size() - 1] == ']') {
        std::string inner = name.substr(2, name.size() - 3);
        size_t q = inner.find(" \"");
        if (q != std::string::npos && inner.size() > q + 2 && inner[inner.size() - 1] == '"') {
            std::string head = inner.substr(0, q), f3 = inner.substr(q + 2, inner.size() - q - 3);
            size_t sp = head.find(' ');
            std::string f1 = head.substr(0, sp), f2 = sp == std::string::npos ? std::string() : head.substr(sp + 1);
            for (size_t k = 0; k < f2.size(); ++k)
                if (f2[k] == '.') f2[k] = '/';
            return f1 + "/" + f2 + "/" + f3;
        }
    }
    return !name.empty() && name[0] == '@' ? name.substr(1) : name;
}

void writeDump(const std::string& kind, const std::string& name, const std::string& text) {
    std::string rel = prettyName(name);
    std::string clean;
    for (size_t k = 0; k < rel.size(); ++k) {
        char c = rel[k];
        clean += (c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') ? '_' : c;
    }
    std::string path = plat::joinPath(plat::joinPath(g_modsDir, "lovely/" + kind), clean);
    size_t slash = path.rfind('/');
    if (slash != std::string::npos) plat::dirCreate(path.substr(0, slash));
    plat::fileWrite(path, text.data(), text.size(), false);
}

int luaPatchError(lua_State* L, const std::string& msg) {
    lua_pushlstring(L, msg.data(), msg.size());
    return LUA_ERRSYNTAX;
}

// package.preload[name] = f, with f on top of the stack (popped).
void setPreload(lua_State* L, const std::string& name) {
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "preload");
    lua_pushvalue(L, -3);
    lua_setfield(L, -2, name.c_str());
    lua_pop(L, 3);
}

int identityClosure(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    return 1;
}

int errorClosure(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    return lua_error(L);
}

std::string moduleChunkName(const Patch& p) { return "=[lovely " + p.name + " \"" + p.source + "\"]"; }

// ------------------------------------------------------------ Lua module

void openLovelyModule(lua_State* L);

bool injected(lua_State* L) {
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return true;   // too early: nothing to put it in yet
    }
    lua_getfield(L, -1, "preload");
    bool have = true;
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "lovely");
        have = !lua_isnil(L, -1);
        lua_pop(L, 1);
    }
    lua_pop(L, 2);
    return have;
}

// The lovely module and the mods' modules, the first time this state loads
// anything (Lovely: apply_buffer_patches, before its first patch).
void inject(lua_State* L) {
    if (injected(L)) return;
    openLovelyModule(L);
    Table* table = g_table;
    for (size_t k = 0; k < table->moduleOrder.size(); ++k) {
        const Patch& p = table->patches[table->moduleOrder[k]];
        std::string chunk = moduleChunkName(p);
        if (loadBuffer(L, p.moduleText.data(), p.moduleText.size(), chunk.c_str()) != 0) {
            plat::log("[lovely] ERROR failed to load module %s for module patch from %s: %s", p.name.c_str(),
                      p.file.c_str(), lua_tostring(L, -1));
            lua_pushcclosure(L, errorClosure, 1);
        }
        setPreload(L, p.name);
    }
}

}  // namespace

// The patches for target applied to text (Lovely: PatchTable::apply_patches).
// False (and err) only when a load_now module fails.
static bool applyAll(lua_State* L, const Table& table, const std::string& target, std::string& text,
                     std::string& err, bool quiet = false) {
    int applied = 0;
    const double t0 = plat::getTime();
    for (size_t k = 0; k < table.loadNowOrder.size() && !quiet; ++k) {
        const Patch& p = table.patches[table.loadNowOrder[k]];
        if (p.before != target) continue;
        std::string chunk = moduleChunkName(p);
        if (loadBuffer(L, p.moduleText.data(), p.moduleText.size(), chunk.c_str()) != 0) {
            err = std::string("An error occured loading a load_now module:\n\nError: ") +
                  (lua_tostring(L, -1) ? lua_tostring(L, -1) : "?");
            lua_pushcclosure(L, errorClosure, 1);
            setPreload(L, p.name);
            return false;
        }
        if (lua_pcall(L, 0, 1, 0) != 0) {
            err = std::string("An error occured evaluating a load_now module:\n\nError: ") +
                  (lua_tostring(L, -1) ? lua_tostring(L, -1) : "?");
            plat::log("[lovely] ERROR evaluation of module %s failed for module patch from %s: %s", p.name.c_str(),
                      p.file.c_str(), lua_tostring(L, -1));
            lua_pushcclosure(L, errorClosure, 1);
            setPreload(L, p.name);
            return false;
        }
        lua_pushcclosure(L, identityClosure, 1);
        setPreload(L, p.name);
        ++applied;
    }
    for (size_t k = 0; k < table.copyOrder.size(); ++k) {
        const Patch& p = table.patches[table.copyOrder[k]];
        if (p.targets_(target) && applyCopy(p, text)) ++applied;
    }
    for (size_t k = 0; k < table.editOrder.size(); ++k) {
        const Patch& p = table.patches[table.editOrder[k]];
        if (!p.targets_(target)) continue;
        bool done = p.kind == K_PATTERN ? applyPattern(p, target, text) : applyRegex(p, target, text);
        if (done) ++applied;
    }
    applyVars(table, target, text);
    if (!quiet)
        plat::log(applied == 1 ? "[lovely] applied %d patch to '%s' (%.0f ms)" : "[lovely] applied %d patches to '%s' (%.0f ms)",
              applied, target.c_str(), (plat::getTime() - t0) * 1000.0);
    return true;
}

int loadBuffer(lua_State* L, const char* buf, size_t size, const char* name) {
    if (!g_active) return luaL_loadbuffer(L, buf, size, name);
    inject(L);
    Table* table = g_table;
    std::string target = name ? name : "";
    if (!target.empty() && target[0] == '@') target.erase(0, 1);
    if (!table->targets.count(target) || (size > 0 && buf[0] == 27)) return luaL_loadbuffer(L, buf, size, name);
    std::string text(buf, size);
    if (g_dump) writeDump("game-dump", name, text);
    std::string err;
    if (!applyAll(L, *table, target, text, err)) return luaPatchError(L, err);
    if (g_dump) writeDump("dump", name, text);
    return luaL_loadbuffer(L, text.data(), text.size(), name);
}

namespace {

// ----------------------------------------------------- lovely.* functions

int l_applyPatches(lua_State* L) {
    std::string name = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* buf = luaL_checklstring(L, 2, &len);
    std::string target = !name.empty() && name[0] == '@' ? name.substr(1) : name;
    Table* table = g_table;
    if (!table->targets.count(target)) {
        lua_pushvalue(L, 2);
        return 1;
    }
    std::string text(buf, len), err;
    if (!applyAll(L, *table, target, text, err)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int l_reloadPatches(lua_State* L) {
    Table* fresh = loadTable(g_modsDir);
    g_oldTables.push_back(g_table);
    g_table = fresh;
    lua_pushboolean(L, 1);
    return 1;
}

int l_setVar(lua_State* L) {
    std::string k = luaL_checkstring(L, 1), v = luaL_checkstring(L, 2);
    plat::Lock lock(varMutex());
    luaVars()[k] = v;
    return 0;
}

int l_getVar(lua_State* L) {
    std::string k = luaL_checkstring(L, 1), v;
    bool found = false;
    {
        plat::Lock lock(varMutex());
        std::map<std::string, std::string>::iterator it = luaVars().find(k);
        if (it != luaVars().end()) {
            v = it->second;
            found = true;
        }
    }
    if (!found) return 0;
    lua_pushlstring(L, v.data(), v.size());
    return 1;
}

int l_removeVar(lua_State* L) {
    std::string k = luaL_checkstring(L, 1), v;
    bool found = false;
    {
        plat::Lock lock(varMutex());
        std::map<std::string, std::string>::iterator it = luaVars().find(k);
        if (it != luaVars().end()) {
            v = it->second;
            luaVars().erase(it);
            found = true;
        }
    }
    if (!found) return 0;
    lua_pushlstring(L, v.data(), v.size());
    return 1;
}

void openLovelyModule(lua_State* L) {
    lua_newtable(L);
    lua_pushstring(L, kRepo);
    lua_setfield(L, -2, "repo");
    lua_pushstring(L, kVersion);
    lua_setfield(L, -2, "version");
    lua_pushstring(L, g_modsDir.c_str());
    lua_setfield(L, -2, "mod_dir");
    lua_pushcfunction(L, l_reloadPatches);
    lua_setfield(L, -2, "reload_patches");
    lua_pushcfunction(L, l_applyPatches);
    lua_setfield(L, -2, "apply_patches");
    lua_pushcfunction(L, l_setVar);
    lua_setfield(L, -2, "set_var");
    lua_pushcfunction(L, l_getVar);
    lua_setfield(L, -2, "get_var");
    lua_pushcfunction(L, l_removeVar);
    lua_setfield(L, -2, "remove_var");
#ifdef __XSDK__
    lua_pushstring(L, "game:/b360.log");
#else
    lua_pushstring(L, "b360.log");
#endif
    lua_setfield(L, -2, "log_path");
    lua_pushcclosure(L, identityClosure, 1);
    setPreload(L, "lovely");
}

// load(chunk, [chunkname, ...]) and loadstring(chunk, [chunkname]): a string
// chunk passes through the patches first, as LuaJIT's load() goes through
// luaL_loadbufferx, which Lovely hooks. Upvalue 1: the original function.
int l_wrappedLoad(lua_State* L) {
    if (lua_type(L, 1) == LUA_TSTRING) {
        inject(L);
        size_t len = 0;
        const char* s = lua_tolstring(L, 1, &len);
        const char* name = luaL_optstring(L, 2, s);
        std::string target = name[0] == '@' ? std::string(name + 1) : std::string(name);
        Table* table = g_table;
        if (table->targets.count(target) && !(len > 0 && s[0] == 27)) {
            std::string text(s, len), err;
            if (g_dump) writeDump("game-dump", name, text);
            if (!applyAll(L, *table, target, text, err)) {
                lua_pushnil(L);
                lua_pushstring(L, err.c_str());
                return 2;
            }
            if (g_dump) writeDump("dump", name, text);
            lua_pushlstring(L, text.data(), text.size());
            lua_replace(L, 1);
            if (lua_isnoneornil(L, 2)) {
                // the chunk's default name is its own (unpatched) text
                lua_pushstring(L, name);
                lua_replace(L, 2);
            }
        }
    }
    int n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, n, LUA_MULTRET);
    return lua_gettop(L);
}

void wrapGlobal(lua_State* L, const char* name) {
    lua_getglobal(L, name);
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    lua_pushcclosure(L, l_wrappedLoad, 1);
    lua_setglobal(L, name);
}

// b360_config.lua's `name = false` (read before Lua starts, as
// renderThreadWanted() does).
bool configOff(const char* name) {
    std::string cfg;
    if (!fs::read("b360_config.lua", cfg)) return false;
    size_t at = cfg.find(name);
    if (at == std::string::npos) return false;
    size_t end = cfg.find_first_of(",\n}", at);
    std::string setting = cfg.substr(at, end == std::string::npos ? std::string::npos : end - at);
    return setting.find("false") != std::string::npos;
}

bool configOn(const char* name) {
    std::string cfg;
    if (!fs::read("b360_config.lua", cfg)) return false;
    size_t at = cfg.find(name);
    if (at == std::string::npos) return false;
    size_t end = cfg.find_first_of(",\n}", at);
    std::string setting = cfg.substr(at, end == std::string::npos ? std::string::npos : end - at);
    return setting.find("true") != std::string::npos;
}

void removeTree(const std::string& path) {
    std::vector<std::string> names;
    plat::dirList(path, names);
    for (size_t k = 0; k < names.size(); ++k) {
        std::string p = plat::joinPath(path, names[k]);
        if (isDir(p)) removeTree(p);
        else plat::fileRemove(p);
    }
    plat::fileRemove(path);
}

// ------------------------------------------------- b360_nfs (nativefs.lua)
// Native paths with / separators; nativefs.lua resolves relative ones.

int nfs_read(lua_State* L) {
    std::vector<u8> data;
    if (!plat::fileRead(luaL_checkstring(L, 1), data)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, data.empty() ? "" : (const char*)&data[0], data.size());
    return 1;
}

// readData(path, name): the file as a FileData, read straight into it (no Lua
// string copy: Lost Edition's music is 10.7 MB).
int nfs_readData(lua_State* L) {
    FileData* f = new FileData;
    if (!plat::fileRead(luaL_checkstring(L, 1), f->bytes)) {
        f->release();
        lua_pushnil(L);
        return 1;
    }
    f->name = luaL_optstring(L, 2, luaL_checkstring(L, 1));
    if (f->bytes.size() >= 4u << 20)
        plat::log("[lovely] read %s (%.1f MB), %.0f MB free", f->name.c_str(), f->bytes.size() / 1048576.0,
                  plat::freeMemoryMB());
    luax_pushobject(L, "FileData", f);
    f->release();
    return 1;
}

int nfs_write(lua_State* L) {
    size_t len = 0;
    std::string path = luaL_checkstring(L, 1);
    const char* s = luaL_checklstring(L, 2, &len);
    bool append = lua_toboolean(L, 3) != 0;
    lua_pushboolean(L, plat::fileWrite(path, s, len, append));
    return 1;
}

int nfs_info(lua_State* L) {
    plat::PathInfo info;
    if (!plat::pathInfo(luaL_checkstring(L, 1), info) || info.type == plat::PATH_NONE) return 0;
    lua_pushstring(L, info.type == plat::PATH_DIR ? "directory" : "file");
    lua_pushnumber(L, (double)info.size);
    lua_pushnumber(L, (double)info.modtime);
    return 3;
}

int nfs_list(lua_State* L) {
    std::vector<std::string> names;
    if (!plat::dirList(luaL_checkstring(L, 1), names)) return 0;
    std::sort(names.begin(), names.end());
    lua_createtable(L, (int)names.size(), 0);
    for (size_t k = 0; k < names.size(); ++k) {
        lua_pushstring(L, names[k].c_str());
        lua_rawseti(L, -2, (int)k + 1);
    }
    return 1;
}

int nfs_mkdir(lua_State* L) {
    lua_pushboolean(L, plat::dirCreate(luaL_checkstring(L, 1)));
    return 1;
}

int nfs_remove(lua_State* L) {
    lua_pushboolean(L, plat::fileRemove(luaL_checkstring(L, 1)));
    return 1;
}

int nfs_cwd(lua_State* L) {
    // The PC's working directory is the game's folder.
    std::string root = plat::sourceRoot();
    lua_pushlstring(L, root.data(), root.size());
    return 1;
}

// love.filesystem._b360_patchedSource(name): a game file as Lovely hands it
// to Lua (its text patches applied; modules aren't run). hooks.lua checks
// the code its native versions replace in this, not in the file as shipped.
int l_patchedSource(lua_State* L) {
    std::string name = luaL_checkstring(L, 1);
    std::string text;
    if (!fs::read(name, text)) return 0;
    Table* table = g_table;
    if (g_active && table->targets.count(name)) {
        std::string err;
        applyAll(L, *table, name, text, err, true);
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int openNfs(lua_State* L) {
    static const luaL_Reg fns[] = {{"read", nfs_read},   {"write", nfs_write},   {"info", nfs_info},
                                   {"list", nfs_list},   {"mkdir", nfs_mkdir},   {"remove", nfs_remove},
                                   {"cwd", nfs_cwd},     {"readData", nfs_readData}, {NULL, NULL}};
    lua_newtable(L);
    for (const luaL_Reg* f = fns; f->name; ++f) {
        lua_pushcfunction(L, f->func);
        lua_setfield(L, -2, f->name);
    }
    return 1;
}

}  // namespace

std::string modsDir() { return g_modsDir; }
bool active() { return g_active; }

void init() {
#ifdef __XSDK__
    g_modsDir = "game:/Mods";
#else
    const char* env = getenv("B360_MODS_DIR");
    g_modsDir = (env && *env) ? std::string(env) : plat::joinPath(plat::saveRoot(), "Mods");
#endif
    while (g_modsDir.size() > 1 && g_modsDir[g_modsDir.size() - 1] == '/') g_modsDir.erase(g_modsDir.size() - 1);
    if (!isDir(g_modsDir)) return;
    if (configOff("B360_MODS")) {
        plat::log("[lovely] mods are off (B360_MODS = false in b360_config.lua)");
        return;
    }
    double t0 = plat::getTime();
    plat::log("[lovely] Lovely %s (Balatro360), mods in %s", kVersion, g_modsDir.c_str());
    const char* dumpEnv = getenv("B360_LOVELY_DUMP");
    g_dump = (dumpEnv && dumpEnv[0] == '1') || configOn("B360_LOVELY_DUMP");
    for (int k = 0; k < 2; ++k) {
        std::string d = plat::joinPath(g_modsDir, k ? "lovely/dump" : "lovely/game-dump");
        if (isDir(d)) removeTree(d);
    }
    g_table = loadTable(g_modsDir);
    if (g_table->patches.empty()) {
        // An empty Mods folder (or one holding only Lovely's dumps) leaves the
        // game as it ships, with the class flattening that only works unmodded.
        plat::log("[lovely] no patches: running unmodded");
        delete g_table;
        g_table = NULL;
        return;
    }
    g_active = true;
    plat::log("[lovely] initialised in %.0f ms", (plat::getTime() - t0) * 1000.0);
}

void open(lua_State* L) {
    lua_pushcfunction(L, openNfs);
    setPreload(L, "b360_nfs");
    lua_getglobal(L, "love");
    lua_getfield(L, -1, "filesystem");
    if (lua_istable(L, -1)) {
        lua_pushcfunction(L, l_patchedSource);
        lua_setfield(L, -2, "_b360_patchedSource");
    }
    lua_pop(L, 2);
    if (!g_active) return;
    wrapGlobal(L, "load");
    wrapGlobal(L, "loadstring");
}

}  // namespace lovely
}  // namespace rt
