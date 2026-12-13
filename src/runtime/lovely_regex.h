// Regular expressions for Lovely's regex patches (lovely.cpp).
//
// Lovely compiles its patterns with Rust's regex engine (regex-cursor, the
// regex crate's syntax) with multi-line and CRLF mode on. This is a
// backtracking matcher for that syntax: the same leftmost-first answers as
// Rust's engine (its alternation prefers the left branch, its greedy and
// lazy repeats take as many / as few as they can), over UTF-8 text a
// character at a time. Rust's syntax has no backreferences or lookaround, so
// neither is here.
//
// Supported: literals and escapes (\t \n \r \f \v \a \e \0 \xHH \x{H..}, any
// escaped punctuation), . \s \S \d \D \w \W \b \B \A \z ^ $, classes with
// ranges, negation, escapes, nested classes and [:posix:] names, groups
// (...), (?:...), (?<name>...), (?P<name>...), flags (?imsx-imsx) and
// (?flags:...), repeats * + ? {n} {n,} {n,m} and their lazy forms.
// Unicode classes (\p) are not; \d and \w are ASCII plus, for \w, every
// non-ASCII character that isn't whitespace.
#ifndef B360_LOVELY_REGEX_H
#define B360_LOVELY_REGEX_H

#include <string>
#include <vector>

namespace rt {
namespace lovely {

class Regex {
public:
    Regex();

    // ^ and $ match at line ends, as with Lovely's multi_line(true);
    // verbose is the patch's `verbose` key, (?x) for the whole pattern.
    bool compile(const std::string& pattern, bool verbose, std::string& error);

    // The leftmost-first match starting at or after `from` (a character
    // boundary). caps gets 2 entries per group, group 0 the whole match; -1
    // for a group that took no part. Returns 1 for a match, 0 for none, -1
    // when the search gave up after too many steps (a pattern that
    // backtracks without end).
    //
    // Repeated searches of one text can share a Memo: failed (instruction,
    // position) states are remembered across start positions, so a search
    // costs at most program size x text length steps, as with Rust's
    // engines (without it, `.*literal` is quadratic per line).
    struct Memo {
        std::vector<unsigned> bits;
        long lo, hi;   // positions marked since the last clear
        // Per greedy single-character repeat: its continuation was tried at
        // every position in [repLo, repHi] (repHi: the end of the run).
        std::vector<long> repLo, repHi;
        std::vector<long> repStart;   // the run from here on ends at repHi
        Memo() : lo(0), hi(-1) {}
    };
    int search(const std::string& text, size_t from, std::vector<long>& caps, Memo* memo = NULL) const;

    int groupCount() const { return nGroups; }   // including group 0
    int groupIndex(const std::string& name) const;   // -1 if no such name

private:
    struct Range {
        unsigned lo, hi;
    };
    struct Class {
        std::vector<Range> ranges;
        bool negated;
    };
    struct Inst {
        int op;
        int a, b;       // operands (targets, slots, class index, min/max)
        int c;          // REPEAT1: the single-character matcher's op
        int d;          // REPEAT1: its operand
        bool greedy;
    };
    struct Node {
        int kind;
        int value;        // codepoint, class index, group index, op
        int min, max;     // repeats; max -1: no limit
        bool greedy;
        bool icase;
        std::vector<int> kids;
    };
    struct Parser;

    std::vector<Inst> prog;
    std::vector<Class> classes;
    std::vector<std::string> groupNames;   // per group, "" if unnamed
    int nGroups;
    int nMarks;
    // Memo slot per instruction, -1 for none: only where paths join (the
    // start, branch and jump targets, after a repeat) can a state be reached
    // twice; straight runs between them follow from where they began.
    std::vector<int> memoSlot;
    int nSlots;
    // A literal every match contains (the longest run of plain characters in
    // the top-level sequence); searches skip text without it. lineLocal: what
    // comes before it can't cross a line end, so a match starts on the line
    // the literal is on.
    std::string literal;
    bool lineLocal;
    bool noNewline(const std::vector<Node>& nodes, int n) const;
    bool firstOk[256];      // bytes a match can start with
    bool useFirst;          // false when the pattern can match empty

    int compileNode(const std::vector<Node>& nodes, int n);
    int emit(int op, int a = 0, int b = 0);
    void firstBytes(const std::vector<Node>& nodes, int n, bool out[256], bool& nullable) const;
    bool matchOne(int op, int operand, const std::string& text, long pos, long& next) const;
    bool classHas(const Class& c, unsigned cp) const;
    struct Frame {
        int kind;
        int pc;
        long pos;
        long x;   // greedy REPEAT1: the lowest position to give back to
        long y;   // REPEAT1: where the run ended
    };
    // 1 match, 0 none, -1 out of budget
    int runAt(const std::string& text, long start, std::vector<long>& slots, std::vector<long>& marks,
              std::vector<Frame>& stack, long& budget, Memo* memo) const;
};

// Lovely's ${name} / $name / $1 / $$ interpolation of capture groups.
std::string interpolate(const std::string& tmpl, const Regex& re, const std::string& text,
                        const std::vector<long>& caps);

}  // namespace lovely
}  // namespace rt

#endif
