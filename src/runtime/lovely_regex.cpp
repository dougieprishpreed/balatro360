// Backtracking regular expressions with Rust's regex syntax (lovely_regex.h).
//
// The pattern is parsed into a tree, then compiled to a small program for a
// backtracking machine with an explicit stack (no recursion while matching,
// so a long `[\s\S]*` over a 200 KB file needs one stack entry, not one per
// character). A repeat of a single-character matcher is one instruction that
// remembers how far it got; other repeats are SPLIT loops, which check that
// each pass consumed something (Rust's empty-loop rule).
#include "lovely_regex.h"

#include <stdlib.h>
#include <string.h>

namespace rt {
namespace lovely {

namespace {

enum NodeKind {
    N_EMPTY, N_CHAR, N_CLASS, N_ANY, N_ANYNL, N_BOL, N_EOL, N_BOT, N_EOT, N_WORDB, N_NWORDB,
    N_CAT, N_ALT, N_GROUP, N_REPEAT
};

enum Op {
    OP_CHAR, OP_CHARI, OP_CLASS, OP_ANY, OP_ANYNL, OP_SPLIT, OP_JMP, OP_SAVE, OP_MARK, OP_PROGRESS, OP_REPEAT1,
    OP_BOL, OP_EOL, OP_BOT, OP_EOT, OP_WORDB, OP_NWORDB, OP_MATCH, OP_SOLBOL, OP_SOLEOL
};

enum FrameKind { F_BRANCH, F_SLOT, F_MARK, F_REP_GREEDY, F_REP_LAZY };

const long kStepBudget = 50000000L;

// One UTF-8 character at pos (pos < size). A byte that doesn't start a
// valid sequence is a character of its own.
unsigned decode(const std::string& s, long pos, long& next) {
    const unsigned char c = (unsigned char)s[pos];
    if (c < 0x80) {
        next = pos + 1;
        return c;
    }
    int len = c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1));
    if (len == 1 || pos + len > (long)s.size()) {
        next = pos + 1;
        return c;
    }
    unsigned cp = c & (0xFF >> (len + 1));
    for (int k = 1; k < len; ++k) {
        const unsigned char cc = (unsigned char)s[pos + k];
        if ((cc & 0xC0) != 0x80) {
            next = pos + 1;
            return c;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    next = pos + len;
    return cp;
}

long backOne(const std::string& s, long pos) {
    --pos;
    int k = 0;
    while (pos > 0 && k < 3 && ((unsigned char)s[pos] & 0xC0) == 0x80) {
        --pos;
        ++k;
    }
    return pos;
}

bool isSpace(unsigned cp) {
    return (cp >= 9 && cp <= 13) || cp == 32 || cp == 0x85 || cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
           cp == 0x3000;
}

bool isWordCp(unsigned cp) {
    if (cp < 0x80) return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || cp == '_';
    if (isSpace(cp)) return false;
    if (cp >= 0x2000 && cp <= 0x206F) return false;   // general punctuation
    return cp == 0xAA || cp == 0xB5 || cp == 0xBA || cp >= 0xC0;
}

unsigned lowerAscii(unsigned cp) { return (cp >= 'A' && cp <= 'Z') ? cp + 32 : cp; }

}  // namespace

// ----------------------------------------------------------------- parsing

struct Regex::Parser {
    struct Flags {
        bool i, m, s, x;
    };

    const std::string& p;
    size_t i;
    std::vector<Node>& nodes;
    std::vector<Class>& classes;
    std::vector<std::string>& names;
    std::string err;
    Flags f;

    Parser(const std::string& pattern, std::vector<Node>& n, std::vector<Class>& c, std::vector<std::string>& g)
        : p(pattern), i(0), nodes(n), classes(c), names(g) {
        f.i = false;
        f.m = true;
        f.s = false;
        f.x = false;
    }

    int node(int kind, int value = 0) {
        Node n;
        n.kind = kind;
        n.value = value;
        n.min = n.max = 0;
        n.greedy = true;
        n.icase = f.i;
        nodes.push_back(n);
        return (int)nodes.size() - 1;
    }

    bool fail(const char* what) {
        if (err.empty()) {
            err = what;
            err += " at offset ";
            char buf[16];
            size_t v = i, k = 0;
            char tmp[16];
            do {
                tmp[k++] = (char)('0' + v % 10);
                v /= 10;
            } while (v && k < 15);
            for (size_t j = 0; j < k; ++j) buf[j] = tmp[k - 1 - j];
            buf[k] = 0;
            err += buf;
        }
        return false;
    }

    void skipVerbose() {
        if (!f.x) return;
        for (;;) {
            while (i < p.size() && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r' || p[i] == '\f' ||
                                    p[i] == '\v'))
                ++i;
            if (i < p.size() && p[i] == '#') {
                while (i < p.size() && p[i] != '\n') ++i;
                continue;
            }
            break;
        }
    }

    bool more() {
        skipVerbose();
        return i < p.size();
    }

    unsigned nextCp() {
        long next = 0;
        unsigned cp = decode(p, (long)i, next);
        i = (size_t)next;
        return cp;
    }

    int parseAlt() {
        std::vector<int> branches;
        branches.push_back(parseCat());
        while (err.empty() && more() && p[i] == '|') {
            ++i;
            branches.push_back(parseCat());
        }
        if (!err.empty()) return -1;
        if (branches.size() == 1) return branches[0];
        int n = node(N_ALT);
        nodes[n].kids = branches;
        return n;
    }

    int parseCat() {
        std::vector<int> items;
        while (err.empty() && more() && p[i] != '|' && p[i] != ')') {
            int a = parseRepeat();
            if (a == -2) continue;   // a flag group like (?i): nothing to match
            if (a < 0) return -1;
            items.push_back(a);
        }
        if (!err.empty()) return -1;
        if (items.empty()) return node(N_EMPTY);
        if (items.size() == 1) return items[0];
        int n = node(N_CAT);
        nodes[n].kids = items;
        return n;
    }

    bool readNumber(int& out) {
        size_t start = i;
        long v = 0;
        while (i < p.size() && p[i] >= '0' && p[i] <= '9') {
            v = v * 10 + (p[i] - '0');
            if (v > 100000) return fail("repeat count too large");
            ++i;
        }
        out = (int)v;
        return i > start;
    }

    // {n}, {n,}, {n,m}, {,m} after an atom; false (and i unchanged) if `{`
    // doesn't start one.
    bool readCounted(int& lo, int& hi) {
        size_t save = i;
        ++i;   // {
        lo = 0;
        hi = -1;
        bool haveLo = readNumber(lo);
        if (i < p.size() && p[i] == '}') {
            if (!haveLo) {
                i = save;
                return false;
            }
            hi = lo;
            ++i;
            return true;
        }
        if (i < p.size() && p[i] == ',') {
            ++i;
            int m = 0;
            bool haveHi = readNumber(m);
            if (i < p.size() && p[i] == '}' && (haveLo || haveHi)) {
                ++i;
                hi = haveHi ? m : -1;
                return true;
            }
        }
        i = save;
        return false;
    }

    int parseRepeat() {
        int atom = parseAtom();
        if (atom < 0) return atom;
        for (;;) {
            if (!more()) break;
            char c = p[i];
            int lo, hi;
            if (c == '*') {
                lo = 0;
                hi = -1;
                ++i;
            } else if (c == '+') {
                lo = 1;
                hi = -1;
                ++i;
            } else if (c == '?') {
                lo = 0;
                hi = 1;
                ++i;
            } else if (c == '{') {
                if (!readCounted(lo, hi)) break;
                if (hi >= 0 && hi < lo) {
                    fail("repeat range out of order");
                    return -1;
                }
            } else {
                break;
            }
            bool greedy = true;
            if (i < p.size() && p[i] == '?') {
                greedy = false;
                ++i;
            }
            int n = node(N_REPEAT);
            nodes[n].min = lo;
            nodes[n].max = hi;
            nodes[n].greedy = greedy;
            nodes[n].kids.push_back(atom);
            atom = n;
        }
        return atom;
    }

    void addRange(Class& c, unsigned lo, unsigned hi) {
        Range r;
        r.lo = lo;
        r.hi = hi;
        c.ranges.push_back(r);
    }

    void addPerl(Class& c, char e) {
        Class tmp;
        tmp.negated = false;
        switch (e) {
        case 'd': case 'D':
            addRange(tmp, '0', '9');
            break;
        case 's': case 'S':
            addRange(tmp, 9, 13);
            addRange(tmp, 32, 32);
            addRange(tmp, 0x85, 0x85);
            addRange(tmp, 0xA0, 0xA0);
            addRange(tmp, 0x1680, 0x1680);
            addRange(tmp, 0x2000, 0x200A);
            addRange(tmp, 0x2028, 0x2029);
            addRange(tmp, 0x202F, 0x202F);
            addRange(tmp, 0x205F, 0x205F);
            addRange(tmp, 0x3000, 0x3000);
            break;
        default:   // w, W
            addRange(tmp, '0', '9');
            addRange(tmp, 'A', 'Z');
            addRange(tmp, 'a', 'z');
            addRange(tmp, '_', '_');
            addRange(tmp, 0xAA, 0xAA);
            addRange(tmp, 0xB5, 0xB5);
            addRange(tmp, 0xBA, 0xBA);
            addRange(tmp, 0xC0, 0x167F);
            addRange(tmp, 0x1681, 0x1FFF);
            addRange(tmp, 0x2070, 0x2FFF);
            addRange(tmp, 0x3001, 0x10FFFF);
            break;
        }
        if (e >= 'A' && e <= 'Z') {
            // complement
            unsigned at = 0;
            std::vector<Range> rs = tmp.ranges;
            // ranges above are already sorted and disjoint
            for (size_t k = 0; k < rs.size(); ++k) {
                if (rs[k].lo > at) addRange(c, at, rs[k].lo - 1);
                at = rs[k].hi + 1;
            }
            if (at <= 0x10FFFF) addRange(c, at, 0x10FFFF);
        } else {
            c.ranges.insert(c.ranges.end(), tmp.ranges.begin(), tmp.ranges.end());
        }
    }

    bool hex(unsigned& out, int digits) {
        out = 0;
        for (int k = 0; k < digits; ++k) {
            if (i >= p.size()) return fail("short hex escape");
            char c = p[i++];
            unsigned d;
            if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
            else return fail("bad hex escape");
            out = out * 16 + d;
        }
        return true;
    }

    // An escape that stands for one character (after the backslash).
    // Returns false (with err set) if it isn't one.
    bool escapedChar(char e, unsigned& cp) {
        switch (e) {
        case 't': cp = '\t'; return true;
        case 'n': cp = '\n'; return true;
        case 'r': cp = '\r'; return true;
        case 'f': cp = '\f'; return true;
        case 'v': cp = '\v'; return true;
        case 'a': cp = 7; return true;
        case 'e': cp = 27; return true;
        case '0': cp = 0; return true;
        case 'x':
            if (i < p.size() && p[i] == '{') {
                ++i;
                cp = 0;
                size_t start = i;
                while (i < p.size() && p[i] != '}') ++i;
                if (i >= p.size() || i == start) return fail("bad \\x{} escape");
                std::string h = p.substr(start, i - start);
                ++i;
                cp = (unsigned)strtoul(h.c_str(), NULL, 16);
                return true;
            }
            return hex(cp, 2);
        case 'u':
            return hex(cp, 4);
        case 'U':
            return hex(cp, 8);
        default:
            if ((e >= 'a' && e <= 'z') || (e >= 'A' && e <= 'Z') || (e >= '0' && e <= '9'))
                return fail("unsupported escape");
            cp = (unsigned char)e;
            return true;
        }
    }

    bool posixClass(Class& c, const std::string& name) {
        bool neg = !name.empty() && name[0] == '^';
        std::string n = neg ? name.substr(1) : name;
        Class tmp;
        tmp.negated = false;
        if (n == "alnum") { addRange(tmp, '0', '9'); addRange(tmp, 'A', 'Z'); addRange(tmp, 'a', 'z'); }
        else if (n == "alpha") { addRange(tmp, 'A', 'Z'); addRange(tmp, 'a', 'z'); }
        else if (n == "ascii") addRange(tmp, 0, 0x7F);
        else if (n == "blank") { addRange(tmp, ' ', ' '); addRange(tmp, '\t', '\t'); }
        else if (n == "cntrl") { addRange(tmp, 0, 0x1F); addRange(tmp, 0x7F, 0x7F); }
        else if (n == "digit") addRange(tmp, '0', '9');
        else if (n == "graph") addRange(tmp, '!', '~');
        else if (n == "lower") addRange(tmp, 'a', 'z');
        else if (n == "print") addRange(tmp, ' ', '~');
        else if (n == "punct") { addRange(tmp, '!', '/'); addRange(tmp, ':', '@'); addRange(tmp, '[', '`'); addRange(tmp, '{', '~'); }
        else if (n == "space") { addRange(tmp, 9, 13); addRange(tmp, ' ', ' '); }
        else if (n == "upper") addRange(tmp, 'A', 'Z');
        else if (n == "word") { addRange(tmp, '0', '9'); addRange(tmp, 'A', 'Z'); addRange(tmp, 'a', 'z'); addRange(tmp, '_', '_'); }
        else if (n == "xdigit") { addRange(tmp, '0', '9'); addRange(tmp, 'A', 'F'); addRange(tmp, 'a', 'f'); }
        else return fail("unknown POSIX class");
        if (!neg) {
            c.ranges.insert(c.ranges.end(), tmp.ranges.begin(), tmp.ranges.end());
            return true;
        }
        unsigned at = 0;
        for (size_t k = 0; k < tmp.ranges.size(); ++k) {   // listed in order above
            if (tmp.ranges[k].lo > at) addRange(c, at, tmp.ranges[k].lo - 1);
            at = tmp.ranges[k].hi + 1;
        }
        addRange(c, at, 0x10FFFF);
        return true;
    }

    // After the opening `[`; fills c (negation kept in c.negated).
    bool parseClassBody(Class& c) {
        c.negated = false;
        if (i < p.size() && p[i] == '^') {
            c.negated = true;
            ++i;
        }
        bool first = true;
        for (;;) {
            if (i >= p.size()) return fail("unclosed class");
            char ch = p[i];
            if (ch == ']' && !first) {
                ++i;
                break;
            }
            first = false;
            if (f.x && (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r')) {
                ++i;
                continue;
            }
            if (ch == '[') {
                if (i + 1 < p.size() && p[i + 1] == ':') {
                    size_t end = p.find(":]", i + 2);
                    if (end == std::string::npos) return fail("unclosed POSIX class");
                    if (!posixClass(c, p.substr(i + 2, end - i - 2))) return false;
                    i = end + 2;
                    continue;
                }
                ++i;
                Class inner;
                if (!parseClassBody(inner)) return false;
                if (inner.negated) {
                    // complement of the inner set
                    std::vector<Range> rs = inner.ranges;
                    normalise(rs);
                    unsigned at = 0;
                    for (size_t k = 0; k < rs.size(); ++k) {
                        if (rs[k].lo > at) addRange(c, at, rs[k].lo - 1);
                        at = rs[k].hi + 1;
                    }
                    if (at <= 0x10FFFF) addRange(c, at, 0x10FFFF);
                } else {
                    c.ranges.insert(c.ranges.end(), inner.ranges.begin(), inner.ranges.end());
                }
                continue;
            }
            unsigned lo;
            if (ch == '\\') {
                ++i;
                if (i >= p.size()) return fail("trailing backslash");
                char e = p[i++];
                if (e == 'd' || e == 'D' || e == 's' || e == 'S' || e == 'w' || e == 'W') {
                    addPerl(c, e);
                    continue;
                }
                if (!escapedChar(e, lo)) return false;
            } else {
                lo = nextCp();
            }
            unsigned hi = lo;
            if (i + 1 < p.size() && p[i] == '-' && p[i + 1] != ']') {
                ++i;
                if (p[i] == '\\') {
                    ++i;
                    if (i >= p.size()) return fail("trailing backslash");
                    char e = p[i++];
                    if (!escapedChar(e, hi)) return false;
                } else {
                    hi = nextCp();
                }
                if (hi < lo) return fail("class range out of order");
            }
            addRange(c, lo, hi);
        }
        return true;
    }

    static void normalise(std::vector<Range>& rs) {
        // insertion sort by lo (classes are small), then merge
        for (size_t a = 1; a < rs.size(); ++a) {
            Range r = rs[a];
            size_t b = a;
            while (b > 0 && rs[b - 1].lo > r.lo) {
                rs[b] = rs[b - 1];
                --b;
            }
            rs[b] = r;
        }
        std::vector<Range> out;
        for (size_t a = 0; a < rs.size(); ++a) {
            if (!out.empty() && rs[a].lo <= out.back().hi + 1) {
                if (rs[a].hi > out.back().hi) out.back().hi = rs[a].hi;
            } else {
                out.push_back(rs[a]);
            }
        }
        rs.swap(out);
    }

    int classNode(Class& c) {
        if (f.i) {
            size_t n = c.ranges.size();
            for (size_t k = 0; k < n; ++k) {
                unsigned lo = c.ranges[k].lo, hi = c.ranges[k].hi;
                for (unsigned cp = lo; cp <= hi && cp < 0x80; ++cp) {
                    if (cp >= 'A' && cp <= 'Z') addRange(c, cp + 32, cp + 32);
                    else if (cp >= 'a' && cp <= 'z') addRange(c, cp - 32, cp - 32);
                }
            }
        }
        normalise(c.ranges);
        classes.push_back(c);
        return node(N_CLASS, (int)classes.size() - 1);
    }

    int parseGroup() {
        // after `(`
        if (i < p.size() && p[i] == '?') {
            ++i;
            if (i < p.size() && (p[i] == '<' || p[i] == 'P')) {
                if (p[i] == 'P') ++i;
                if (i >= p.size() || p[i] != '<') {
                    fail("bad group name");
                    return -1;
                }
                ++i;
                size_t end = p.find('>', i);
                if (end == std::string::npos) {
                    fail("unclosed group name");
                    return -1;
                }
                std::string name = p.substr(i, end - i);
                i = end + 1;
                return capture(name);
            }
            // flags: (?imsx-imsx) or (?imsx-imsx:...)
            Flags nf = f;
            bool on = true;
            while (i < p.size() && p[i] != ')' && p[i] != ':') {
                char c = p[i++];
                if (c == '-') on = false;
                else if (c == 'i') nf.i = on;
                else if (c == 'm') nf.m = on;
                else if (c == 's') nf.s = on;
                else if (c == 'x') nf.x = on;
                else if (c == 'U' || c == 'u' || c == 'R') {
                    // swap-greed / unicode / CRLF: accepted, not acted on
                } else {
                    fail("unknown group flag");
                    return -1;
                }
            }
            if (i >= p.size()) {
                fail("unclosed group");
                return -1;
            }
            if (p[i] == ')') {
                ++i;
                f = nf;   // to the end of the enclosing group
                return -2;
            }
            ++i;   // ':'
            Flags saved = f;
            f = nf;
            int body = parseAlt();
            f = saved;
            if (body < 0) return -1;
            if (!more() || p[i] != ')') {
                fail("unclosed group");
                return -1;
            }
            ++i;
            return body;
        }
        return capture(std::string());
    }

    int capture(const std::string& name) {
        names.push_back(name);
        int idx = (int)names.size() - 1;
        Flags saved = f;
        int body = parseAlt();
        f = saved;
        if (body < 0) return -1;
        if (!more() || p[i] != ')') {
            fail("unclosed group");
            return -1;
        }
        ++i;
        int n = node(N_GROUP, idx);
        nodes[n].kids.push_back(body);
        return n;
    }

    int parseAtom() {
        char c = p[i];
        if (c == '(') {
            ++i;
            return parseGroup();
        }
        if (c == '[') {
            ++i;
            Class cl;
            if (!parseClassBody(cl)) return -1;
            return classNode(cl);
        }
        if (c == '.') {
            ++i;
            return node(f.s ? N_ANYNL : N_ANY);
        }
        if (c == '^') {
            ++i;
            return node(f.m ? N_BOL : N_BOT);
        }
        if (c == '$') {
            ++i;
            return node(f.m ? N_EOL : N_EOT);
        }
        if (c == '*' || c == '+' || c == '?') {
            fail("repeat with nothing to repeat");
            return -1;
        }
        if (c == '\\') {
            ++i;
            if (i >= p.size()) {
                fail("trailing backslash");
                return -1;
            }
            char e = p[i++];
            switch (e) {
            case 'd': case 'D': case 's': case 'S': case 'w': case 'W': {
                Class cl;
                cl.negated = false;
                addPerl(cl, e);
                return classNode(cl);
            }
            case 'b': return node(N_WORDB);
            case 'B': return node(N_NWORDB);
            case 'A': return node(N_BOT);
            case 'z': return node(N_EOT);
            default: {
                unsigned cp;
                if (!escapedChar(e, cp)) return -1;
                return charNode(cp);
            }
            }
        }
        unsigned cp = nextCp();
        return charNode(cp);
    }

    int charNode(unsigned cp) {
        if (f.i && ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))) {
            int n = node(N_CHAR, (int)lowerAscii(cp));
            nodes[n].icase = true;
            return n;
        }
        int n = node(N_CHAR, (int)cp);
        nodes[n].icase = false;
        return n;
    }
};

// ---------------------------------------------------------------- compiling

Regex::Regex() : nGroups(0), nMarks(0), nSlots(0), lineLocal(false), useFirst(false) { memset(firstOk, 0, sizeof(firstOk)); }

int Regex::emit(int op, int a, int b) {
    Inst in;
    in.op = op;
    in.a = a;
    in.b = b;
    in.c = 0;
    in.d = 0;
    in.greedy = true;
    prog.push_back(in);
    return (int)prog.size() - 1;
}

int Regex::compileNode(const std::vector<Node>& nodes, int n) {
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case N_EMPTY: break;
    case N_CHAR: emit(nd.icase ? OP_CHARI : OP_CHAR, nd.value); break;
    case N_CLASS: emit(OP_CLASS, nd.value); break;
    case N_ANY: emit(OP_ANY); break;
    case N_ANYNL: emit(OP_ANYNL); break;
    case N_BOL: emit(OP_BOL); break;
    case N_EOL: emit(OP_EOL); break;
    case N_BOT: emit(OP_BOT); break;
    case N_EOT: emit(OP_EOT); break;
    case N_WORDB: emit(OP_WORDB); break;
    case N_NWORDB: emit(OP_NWORDB); break;
    case N_CAT:
        for (size_t k = 0; k < nd.kids.size(); ++k) compileNode(nodes, nd.kids[k]);
        break;
    case N_ALT: {
        std::vector<int> jumps;
        for (size_t k = 0; k < nd.kids.size(); ++k) {
            if (k + 1 < nd.kids.size()) {
                int split = emit(OP_SPLIT);
                prog[split].a = (int)prog.size();
                compileNode(nodes, nd.kids[k]);
                jumps.push_back(emit(OP_JMP));
                prog[split].b = (int)prog.size();
            } else {
                compileNode(nodes, nd.kids[k]);
            }
        }
        for (size_t k = 0; k < jumps.size(); ++k) prog[jumps[k]].a = (int)prog.size();
        break;
    }
    case N_GROUP:
        emit(OP_SAVE, nd.value * 2);
        compileNode(nodes, nd.kids[0]);
        emit(OP_SAVE, nd.value * 2 + 1);
        break;
    case N_REPEAT: {
        const Node& kid = nodes[nd.kids[0]];
        if (kid.kind == N_CHAR || kid.kind == N_CLASS || kid.kind == N_ANY || kid.kind == N_ANYNL) {
            int op = kid.kind == N_CHAR ? (kid.icase ? OP_CHARI : OP_CHAR)
                                        : (kid.kind == N_CLASS ? OP_CLASS : (kid.kind == N_ANY ? OP_ANY : OP_ANYNL));
            int r = emit(OP_REPEAT1, nd.min, nd.max);
            prog[r].c = op;
            prog[r].d = kid.value;
            prog[r].greedy = nd.greedy;
            break;
        }
        for (int k = 0; k < nd.min; ++k) compileNode(nodes, nd.kids[0]);
        if (nd.max < 0) {
            // A body that can match nothing gets a progress check (an empty
            // pass ends the loop); others always progress.
            bool first[256];
            bool nullable = true;
            firstBytes(nodes, nd.kids[0], first, nullable);
            int loop = emit(OP_SPLIT);
            int mark = nullable ? nMarks++ : -1;
            int body = nullable ? emit(OP_MARK, mark) : (int)prog.size();
            compileNode(nodes, nd.kids[0]);
            if (nullable) emit(OP_PROGRESS, mark);
            emit(OP_JMP, loop);
            int out = (int)prog.size();
            prog[loop].a = nd.greedy ? body : out;
            prog[loop].b = nd.greedy ? out : body;
        } else {
            std::vector<int> splits;
            for (int k = nd.min; k < nd.max; ++k) {
                splits.push_back(emit(OP_SPLIT));
                prog[splits.back()].c = (int)prog.size();   // body start
                compileNode(nodes, nd.kids[0]);
            }
            int out = (int)prog.size();
            for (size_t k = 0; k < splits.size(); ++k) {
                Inst& s = prog[splits[k]];
                int body = s.c;
                s.a = nd.greedy ? body : out;
                s.b = nd.greedy ? out : body;
                s.c = 0;
            }
        }
        break;
    }
    }
    return (int)prog.size();
}

void Regex::firstBytes(const std::vector<Node>& nodes, int n, bool out[256], bool& nullable) const {
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case N_CHAR: {
        unsigned cp = (unsigned)nd.value;
        if (cp < 0x80) {
            out[cp] = true;
            if (nd.icase && cp >= 'a' && cp <= 'z') out[cp - 32] = true;
        } else {
            for (int b = 0xC0; b < 256; ++b) out[b] = true;
        }
        nullable = false;
        return;
    }
    case N_CLASS: {
        const Class& c = classes[nd.value];
        for (unsigned b = 0; b < 0x80; ++b)
            if (classHas(c, b)) out[b] = true;
        for (int b = 0x80; b < 256; ++b) out[b] = true;
        nullable = false;
        return;
    }
    case N_ANY:
        for (int b = 0; b < 256; ++b)
            if (b != '\n' && b != '\r') out[b] = true;
        nullable = false;
        return;
    case N_ANYNL:
        for (int b = 0; b < 256; ++b) out[b] = true;
        nullable = false;
        return;
    case N_GROUP:
        firstBytes(nodes, nd.kids[0], out, nullable);
        return;
    case N_CAT:
        for (size_t k = 0; k < nd.kids.size(); ++k) {
            bool kn = true;
            firstBytes(nodes, nd.kids[k], out, kn);
            if (!kn) {
                nullable = false;
                return;
            }
        }
        nullable = true;
        return;
    case N_ALT: {
        bool any = false;
        for (size_t k = 0; k < nd.kids.size(); ++k) {
            bool kn = true;
            firstBytes(nodes, nd.kids[k], out, kn);
            if (kn) any = true;
        }
        nullable = any;
        return;
    }
    case N_REPEAT: {
        bool kn = true;
        firstBytes(nodes, nd.kids[0], out, kn);
        nullable = kn || nd.min == 0;
        return;
    }
    default:   // empty and assertions match no character
        nullable = true;
        return;
    }
}

bool Regex::compile(const std::string& pattern, bool verbose, std::string& error) {
    prog.clear();
    classes.clear();
    groupNames.clear();
    nMarks = 0;
    std::vector<Node> nodes;
    Parser ps(pattern, nodes, classes, groupNames);
    ps.f.x = verbose;
    groupNames.push_back(std::string());   // group 0
    int root = ps.parseAlt();
    if (root >= 0 && ps.more()) ps.fail("unmatched )");
    if (root < 0 || !ps.err.empty()) {
        error = ps.err.empty() ? std::string("bad pattern") : ps.err;
        return false;
    }
    nGroups = (int)groupNames.size();
    emit(OP_SAVE, 0);
    compileNode(nodes, root);
    emit(OP_SAVE, 1);
    emit(OP_MATCH);
    std::vector<bool> join(prog.size(), false);
    join[0] = true;
    for (size_t k = 0; k < prog.size(); ++k) {
        const Inst& in = prog[k];
        if (in.op == OP_SPLIT) {
            join[(size_t)in.a] = true;
            join[(size_t)in.b] = true;
        } else if (in.op == OP_JMP) {
            join[(size_t)in.a] = true;
        } else if (in.op == OP_REPEAT1 && k + 1 < prog.size()) {
            join[k + 1] = true;
        }
    }
    memoSlot.assign(prog.size(), -1);
    nSlots = 0;
    for (size_t k = 0; k < prog.size(); ++k)
        if (join[k]) memoSlot[k] = nSlots++;
    literal.clear();
    lineLocal = false;
    {
        std::vector<int> seq;
        if (nodes[root].kind == N_CAT) seq = nodes[root].kids;
        else seq.push_back(root);
        size_t k = 0;
        while (k < seq.size()) {
            if (nodes[seq[k]].kind != N_CHAR || nodes[seq[k]].icase) {
                ++k;
                continue;
            }
            std::string run;
            size_t first = k;
            for (; k < seq.size() && nodes[seq[k]].kind == N_CHAR && !nodes[seq[k]].icase; ++k) {
                unsigned cp = (unsigned)nodes[seq[k]].value;
                if (cp < 0x80) {
                    run += (char)cp;
                } else if (cp < 0x800) {
                    run += (char)(0xC0 | (cp >> 6));
                    run += (char)(0x80 | (cp & 0x3F));
                } else if (cp < 0x10000) {
                    run += (char)(0xE0 | (cp >> 12));
                    run += (char)(0x80 | ((cp >> 6) & 0x3F));
                    run += (char)(0x80 | (cp & 0x3F));
                } else {
                    run += (char)(0xF0 | (cp >> 18));
                    run += (char)(0x80 | ((cp >> 12) & 0x3F));
                    run += (char)(0x80 | ((cp >> 6) & 0x3F));
                    run += (char)(0x80 | (cp & 0x3F));
                }
            }
            if (run.size() > literal.size()) {
                literal = run;
                lineLocal = run.find('\n') == std::string::npos && run.find('\r') == std::string::npos;
                for (size_t j = 0; j < first && lineLocal; ++j) lineLocal = noNewline(nodes, seq[j]);
            }
        }
    }
    bool nullable = true;
    memset(firstOk, 0, sizeof(firstOk));
    firstBytes(nodes, root, firstOk, nullable);
    useFirst = !nullable;
    return true;
}

bool Regex::noNewline(const std::vector<Node>& nodes, int n) const {
    const Node& nd = nodes[n];
    switch (nd.kind) {
    case N_CHAR: return nd.value != '\n' && nd.value != '\r';
    case N_CLASS: return !classHas(classes[nd.value], '\n') && !classHas(classes[nd.value], '\r');
    case N_ANYNL: return false;
    case N_CAT: case N_ALT: case N_GROUP: case N_REPEAT:
        for (size_t k = 0; k < nd.kids.size(); ++k)
            if (!noNewline(nodes, nd.kids[k])) return false;
        return true;
    default: return true;   // ., assertions, empty
    }
}

int Regex::groupIndex(const std::string& name) const {
    for (size_t k = 1; k < groupNames.size(); ++k)
        if (groupNames[k] == name) return (int)k;
    return -1;
}

// ----------------------------------------------------------------- matching

bool Regex::classHas(const Class& c, unsigned cp) const {
    // ranges are sorted and disjoint: binary search
    size_t lo = 0, hi = c.ranges.size();
    bool in = false;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (cp < c.ranges[mid].lo) hi = mid;
        else if (cp > c.ranges[mid].hi) lo = mid + 1;
        else {
            in = true;
            break;
        }
    }
    return in != c.negated;
}

bool Regex::matchOne(int op, int operand, const std::string& text, long pos, long& next) const {
    if (pos >= (long)text.size()) return false;
    const unsigned char b = (unsigned char)text[pos];
    switch (op) {
    case OP_CHAR:
        if (operand < 0x80) {
            if (b != (unsigned)operand) return false;
            next = pos + 1;
            return true;
        }
        return decode(text, pos, next) == (unsigned)operand;
    case OP_CHARI:
        if (lowerAscii(b) != (unsigned)operand) return false;
        next = pos + 1;
        return true;
    case OP_CLASS: {
        unsigned cp = decode(text, pos, next);
        return classHas(classes[operand], cp);
    }
    case OP_ANY:
        if (b == '\n' || b == '\r') return false;
        decode(text, pos, next);
        return true;
    case OP_ANYNL:
        decode(text, pos, next);
        return true;
    }
    return false;
}

int Regex::runAt(const std::string& text, long start, std::vector<long>& slots, std::vector<long>& marks,
                 std::vector<Frame>& stack, long& budget, Memo* memo) const {
    const long n = (long)text.size();
    const size_t nInst = (size_t)nSlots;
    for (size_t k = 0; k < slots.size(); ++k) slots[k] = -1;
    for (size_t k = 0; k < marks.size(); ++k) marks[k] = -1;
    stack.clear();
    int pc = 0;
    long pos = start;
    for (;;) {
        if (--budget < 0) return -1;
        bool ok = true;
        long next = 0;
        if (memo && memoSlot[pc] >= 0) {
            // been here before: it failed then, it fails now
            size_t bit = (size_t)pos * nInst + (size_t)memoSlot[pc];
            unsigned& word = memo->bits[bit >> 5];
            unsigned mask = 1u << (bit & 31);
            if (word & mask) {
                ok = false;
                goto backtrack;
            }
            word |= mask;
            if (pos < memo->lo) memo->lo = pos;
            if (pos > memo->hi) memo->hi = pos;
        }
        {
        const Inst& in = prog[pc];
        switch (in.op) {
        case OP_CHAR: case OP_CHARI: case OP_CLASS: case OP_ANY: case OP_ANYNL:
            if (matchOne(in.op, in.a, text, pos, next)) {
                pos = next;
                ++pc;
            } else {
                ok = false;
            }
            break;
        case OP_SPLIT: {
            Frame fr = {F_BRANCH, in.b, pos, 0, 0};
            stack.push_back(fr);
            pc = in.a;
            break;
        }
        case OP_JMP:
            pc = in.a;
            break;
        case OP_SAVE: {
            Frame fr = {F_SLOT, in.a, 0, slots[in.a], 0};
            stack.push_back(fr);
            slots[in.a] = pos;
            ++pc;
            break;
        }
        case OP_MARK: {
            Frame fr = {F_MARK, in.a, 0, marks[in.a], 0};
            stack.push_back(fr);
            marks[in.a] = pos;
            ++pc;
            break;
        }
        case OP_PROGRESS:
            if (marks[in.a] == pos) ok = false;
            else ++pc;
            break;
        case OP_REPEAT1: {
            long p = pos;
            long count = 0;
            if (in.greedy) {
                while (count < in.a && matchOne(in.c, in.d, text, p, next)) {
                    p = next;
                    ++count;
                }
                if (count < in.a) {
                    ok = false;
                    break;
                }
                const long pMin = p;   // the repeat may give back down to here
                const bool track = memo && in.b < 0;
                if (track && memo->repHi[pc] >= 0 && memo->repStart[pc] <= pMin && pMin <= memo->repHi[pc]) {
                    // inside a run seen before: it ends at the same place
                    p = memo->repHi[pc];
                } else {
                    while ((in.b < 0 || count < in.b) && matchOne(in.c, in.d, text, p, next)) {
                        p = next;
                        ++count;
                        if ((count & 1023) == 0 && (budget -= 1024) < 0) return -1;
                    }
                }
                if (track) {
                    // If an earlier start already gave back through every
                    // position this one would, this start fails the same way.
                    long& lo = memo->repLo[pc];
                    long& hi = memo->repHi[pc];
                    if (hi == p && lo <= pMin) {
                        ok = false;
                        break;
                    }
                    if (hi != p) {
                        hi = p;
                        lo = p;
                        memo->repStart[pc] = pMin;
                    } else if (pMin < memo->repStart[pc]) {
                        memo->repStart[pc] = pMin;
                    }
                }
                if (p > pMin) {
                    Frame fr = {F_REP_GREEDY, pc, p, pMin, p};
                    stack.push_back(fr);
                }
            } else {
                while (count < in.a && matchOne(in.c, in.d, text, p, next)) {
                    p = next;
                    ++count;
                }
                if (count < in.a) {
                    ok = false;
                    break;
                }
                if (in.b < 0 || count < in.b) {
                    Frame fr = {F_REP_LAZY, pc, p, count, 0};
                    stack.push_back(fr);
                }
            }
            pos = p;
            ++pc;
            break;
        }
        case OP_BOL:
            // multi-line, CRLF: after \n, or after \r not followed by \n
            if (pos == 0 || text[pos - 1] == '\n' || (text[pos - 1] == '\r' && (pos >= n || text[pos] != '\n'))) ++pc;
            else ok = false;
            break;
        case OP_EOL:
            // before \r, or before \n not preceded by \r
            if (pos >= n || text[pos] == '\r' || (text[pos] == '\n' && (pos == 0 || text[pos - 1] != '\r'))) ++pc;
            else ok = false;
            break;
        case OP_BOT:
            if (pos == 0) ++pc;
            else ok = false;
            break;
        case OP_EOT:
            if (pos >= n) ++pc;
            else ok = false;
            break;
        case OP_WORDB: case OP_NWORDB: {
            bool before = false, after = false;
            if (pos > 0) {
                long b = backOne(text, pos), nx;
                before = isWordCp(decode(text, b, nx));
            }
            if (pos < n) after = isWordCp(decode(text, pos, next));
            bool boundary = before != after;
            if (boundary == (in.op == OP_WORDB)) ++pc;
            else ok = false;
            break;
        }
        case OP_MATCH:
            return 1;
        default:
            ok = false;
            break;
        }
        }
        if (ok) continue;
    backtrack:
        bool resumed = false;
        while (!resumed) {
            if (stack.empty()) return 0;
            Frame fr = stack.back();
            stack.pop_back();
            switch (fr.kind) {
            case F_SLOT:
                slots[fr.pc] = fr.x;
                break;
            case F_MARK:
                marks[fr.pc] = fr.x;
                break;
            case F_BRANCH:
                pc = fr.pc;
                pos = fr.pos;
                resumed = true;
                break;
            case F_REP_GREEDY: {
                const Inst& r = prog[fr.pc];
                long p = backOne(text, fr.pos);
                if (p < fr.x) p = fr.x;
                if (p > fr.x) {
                    Frame again = {F_REP_GREEDY, fr.pc, p, fr.x, fr.y};
                    stack.push_back(again);
                }
                if (memo && r.b < 0 && memo->repHi[fr.pc] == fr.y && p < memo->repLo[fr.pc]) memo->repLo[fr.pc] = p;
                pc = fr.pc + 1;
                pos = p;
                resumed = true;
                break;
            }
            case F_REP_LAZY: {
                const Inst& r = prog[fr.pc];
                if (!matchOne(r.c, r.d, text, fr.pos, next)) break;
                long count = fr.x + 1;
                if (r.b < 0 || count < r.b) {
                    Frame again = {F_REP_LAZY, fr.pc, next, count, 0};
                    stack.push_back(again);
                }
                pc = fr.pc + 1;
                pos = next;
                resumed = true;
                break;
            }
            }
        }
    }
}

int Regex::search(const std::string& text, size_t from, std::vector<long>& caps, Memo* memo) const {
    // Memoising needs every state to depend on (instruction, position)
    // only: not with progress marks. Up to 4 MB of bits.
    const double bitsWanted = (double)nSlots * (double)(text.size() + 1);
    if (memo && (nMarks > 0 || bitsWanted > 32.0 * 1024 * 1024)) memo = NULL;
    if (memo) {
        size_t words = (size_t)(bitsWanted / 32) + 1;
        if (memo->bits.size() < words) {
            memo->bits.assign(words, 0);
        } else if (memo->hi >= memo->lo) {
            size_t a = ((size_t)memo->lo * (size_t)nSlots) >> 5;
            size_t z = (((size_t)memo->hi + 1) * (size_t)nSlots >> 5) + 1;
            if (z > memo->bits.size()) z = memo->bits.size();
            memset(&memo->bits[a], 0, (z - a) * sizeof(unsigned));
        }
        memo->lo = (long)text.size() + 1;
        memo->hi = -1;
        memo->repLo.assign(prog.size(), 0);
        memo->repStart.assign(prog.size(), 0);
        memo->repHi.assign(prog.size(), -1);
    }
    std::vector<long> slots((size_t)nGroups * 2, -1);
    std::vector<long> marks((size_t)nMarks, -1);
    std::vector<Frame> stack;
    long budget = kStepBudget;
    const long n = (long)text.size();
    size_t lit = std::string::npos;
    for (long start = (long)from; start <= n; ++start) {
        if (!literal.empty()) {
            if (lit == std::string::npos || (long)lit < start) {
                lit = text.find(literal, (size_t)start);
                if (lit == std::string::npos) break;   // no match can contain it
            }
            if (lineLocal) {
                // a match starts on the literal's line
                size_t ls = text.find_last_of("\r\n", lit);
                long lineStart = ls == std::string::npos ? 0 : (long)ls + 1;
                if (start < lineStart) start = lineStart;
                if (start > (long)lit) {
                    lit = std::string::npos;
                    --start;
                    continue;
                }
            }
        }
        if (start < n) {
            const unsigned char c = (unsigned char)text[start];
            if ((c & 0xC0) == 0x80 && start > 0) continue;   // inside a character
            if (useFirst && !firstOk[c]) continue;
        } else if (useFirst) {
            break;
        }
        int r = runAt(text, start, slots, marks, stack, budget, memo);
        if (r < 0) return -1;
        if (r > 0) {
            caps = slots;
            return 1;
        }
    }
    return 0;
}

// ------------------------------------------------------------ interpolation

std::string interpolate(const std::string& tmpl, const Regex& re, const std::string& text,
                        const std::vector<long>& caps) {
    std::string out;
    size_t i = 0;
    const size_t len = tmpl.size();
    while (i < len) {
        if (tmpl[i] != '$') {
            out += tmpl[i++];
            continue;
        }
        if (i + 1 < len && tmpl[i + 1] == '$') {
            out += '$';
            i += 2;
            continue;
        }
        std::string name;
        size_t j;
        if (i + 1 < len && tmpl[i + 1] == '{') {
            size_t close = tmpl.find('}', i + 2);
            if (close == std::string::npos || close == i + 2) {
                out += '$';
                ++i;
                continue;
            }
            name = tmpl.substr(i + 2, close - i - 2);
            j = close + 1;
        } else {
            j = i + 1;
            while (j < len && ((tmpl[j] >= '0' && tmpl[j] <= '9') || (tmpl[j] >= 'a' && tmpl[j] <= 'z') ||
                               (tmpl[j] >= 'A' && tmpl[j] <= 'Z') || tmpl[j] == '_'))
                ++j;
            if (j == i + 1) {
                out += '$';
                ++i;
                continue;
            }
            name = tmpl.substr(i + 1, j - i - 1);
        }
        bool digits = true;
        for (size_t k = 0; k < name.size(); ++k)
            if (name[k] < '0' || name[k] > '9') digits = false;
        int idx = digits ? atoi(name.c_str()) : re.groupIndex(name);
        if (idx >= 0 && idx < re.groupCount() && caps[(size_t)idx * 2] >= 0)
            out.append(text, (size_t)caps[(size_t)idx * 2], (size_t)(caps[(size_t)idx * 2 + 1] - caps[(size_t)idx * 2]));
        i = j;
    }
    return out;
}

}  // namespace lovely
}  // namespace rt
