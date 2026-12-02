#include "pike_regex/pike_regex.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace pike_regex {
namespace {

constexpr std::size_t kInfinite = kNpos;

enum class AnchorKind { StartLine, EndLine };

enum class Op : std::uint8_t {
    Jump,
    Split,
    Save,
    Anchor,
    Char,
    Match,
    LoopEnter,
    LoopContinue,
};

struct Range {
    int lo;
    int hi;
};

struct Matcher {
    enum Kind { Ranges, AnyByte, Dot } kind = Ranges;
    bool negated = false;
    std::vector<Range> ranges;

    bool matches(char ch, bool dot_matches_newline) const {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (kind == AnyByte) return true;
        if (kind == Dot) return dot_matches_newline || c != static_cast<unsigned char>('\n');

        bool in_range = false;
        for (const Range& range : ranges) {
            if (c >= range.lo && c <= range.hi) {
                in_range = true;
                break;
            }
        }
        return negated ? !in_range : in_range;
    }
};

struct Inst {
    Op op = Op::Jump;
    int a = 0;
    int b = 0;
    int group = 0;
    bool save_begin = true;
    bool lazy = false;
    std::size_t min_repeat = 0;
    std::size_t max_repeat = kInfinite;
    AnchorKind anchor = AnchorKind::StartLine;
    Matcher matcher;
};

struct Program {
    std::vector<Inst> code;
    int start = 0;
    int search_start = -1;
    std::size_t group_count = 0;
    Options options;
};

struct Node {
    enum Kind { Empty, Char, Anchor, Seq, Alt, Group, Quant } kind = Empty;

    Matcher matcher;
    AnchorKind anchor = AnchorKind::StartLine;

    std::vector<Node> children;
    int group = 0;
    bool capturing = false;

    std::size_t min_repeat = 1;
    std::size_t max_repeat = 1;
    bool lazy = false;
    std::unique_ptr<Node> atom;
};

struct QuantSpec {
    std::size_t min_repeat = 1;
    std::size_t max_repeat = 1;
    bool lazy = false;
};

class ParseError : public std::runtime_error {
public:
    explicit ParseError(const std::string& message) : std::runtime_error(message) {}
};

int byte_value(char ch) {
    return static_cast<int>(static_cast<unsigned char>(ch));
}

void append_shorthand_ranges(std::vector<Range>& ranges, char escape) {
    std::vector<Range> base;
    switch (escape) {
        case 'd':
        case 'D':
            base = {{'0', '9'}};
            break;
        case 'w':
        case 'W':
            base = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}};
            break;
        case 's':
        case 'S':
            base = {{'\t', '\t'}, {'\n', '\n'}, {'\v', '\v'}, {'\f', '\f'}, {'\r', '\r'}, {' ', ' '}};
            break;
        default:
            return;
    }

    const bool uppercase = escape >= 'A' && escape <= 'Z';
    if (!uppercase) {
        ranges.insert(ranges.end(), base.begin(), base.end());
        return;
    }

    int previous = 0;
    for (const Range& range : base) {
        if (range.lo > previous) ranges.push_back({previous, range.lo - 1});
        previous = std::max(previous, range.hi + 1);
    }
        if (previous <= 255) ranges.push_back({previous, 255});
}

char decode_simple_escape(char escape) {
    switch (escape) {
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'v': return '\v';
        case 'f': return '\f';
        case '0': return '\0';
        default: return escape;
    }
}

int hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

class Parser {
public:
    explicit Parser(std::string source) : source_(std::move(source)) {}

    Node parse() {
        Node root = parse_alternation();
        if (position_ != source_.size()) fail("unexpected closing parenthesis");
        return root;
    }

    std::size_t capture_count() const noexcept { return static_cast<std::size_t>(next_group_ - 1); }

private:
    std::string source_;
    std::size_t position_ = 0;
    int next_group_ = 1;

    [[noreturn]] void fail(const std::string& message) const {
        throw ParseError("invalid regex at byte " + std::to_string(position_) + ": " + message);
    }

    bool at_end() const { return position_ >= source_.size(); }

    char peek(std::size_t offset = 0) const {
        const std::size_t index = position_ + offset;
        return index < source_.size() ? source_[index] : '\0';
    }

    char take() { return source_[position_++]; }

    bool consume(char expected) {
        if (!at_end() && source_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    bool read_decimal(std::size_t& value) {
        if (at_end() || !std::isdigit(static_cast<unsigned char>(source_[position_]))) return false;
        value = 0;
        while (!at_end() && std::isdigit(static_cast<unsigned char>(source_[position_]))) {
            value = value * 10 + static_cast<std::size_t>(source_[position_] - '0');
            ++position_;
        }
        return true;
    }

    static bool is_quantifier_start(char ch) {
        return ch == '*' || ch == '+' || ch == '?' || ch == '{';
    }

    bool parse_quantifier(QuantSpec& spec) {
        const std::size_t saved = position_;
        const char marker = take();

        if (marker == '*') {
            spec = {0, kInfinite, false};
        } else if (marker == '+') {
            spec = {1, kInfinite, false};
        } else if (marker == '?') {
            spec = {0, 1, false};
        } else if (marker == '{') {
            std::size_t minimum = 0;
            const bool has_minimum = read_decimal(minimum);
            std::size_t maximum = minimum;

            if (!has_minimum && peek() != ',') {
                position_ = saved;
                return false;
            }

            if (consume('}')) {
                if (!has_minimum) {
                    position_ = saved;
                    return false;
                }
                maximum = minimum;
            } else if (consume(',')) {
                maximum = kInfinite;
                std::size_t upper = 0;
                if (read_decimal(upper)) maximum = upper;
                if (!consume('}')) {
                    position_ = saved;
                    return false;
                }
                if (maximum != kInfinite && minimum > maximum) fail("quantifier minimum exceeds maximum");
            } else {
                position_ = saved;
                return false;
            }
            spec = {minimum, maximum, false};
        } else {
            position_ = saved;
            return false;
        }

        if (consume('?')) spec.lazy = true;
        return true;
    }

    Node parse_alternation() {
        std::vector<Node> branches;
        branches.push_back(parse_sequence());
        while (consume('|')) branches.push_back(parse_sequence());

        if (branches.size() == 1) return std::move(branches.front());
        Node alternation;
        alternation.kind = Node::Alt;
        alternation.children = std::move(branches);
        return alternation;
    }

    Node parse_sequence() {
        Node sequence;
        sequence.kind = Node::Seq;

        while (!at_end() && peek() != ')' && peek() != '|') {
            Node atom = parse_atom();

            if (!at_end() && is_quantifier_start(peek())) {
                QuantSpec quant;
                if (parse_quantifier(quant)) {
                    Node repeated;
                    repeated.kind = Node::Quant;
                    repeated.min_repeat = quant.min_repeat;
                    repeated.max_repeat = quant.max_repeat;
                    repeated.lazy = quant.lazy;
                    repeated.atom = std::make_unique<Node>(std::move(atom));
                    sequence.children.push_back(std::move(repeated));
                    continue;
                }
            }

            sequence.children.push_back(std::move(atom));
        }

        if (sequence.children.empty()) {
            sequence.kind = Node::Empty;
            return sequence;
        }
        if (sequence.children.size() == 1) return std::move(sequence.children.front());
        return sequence;
    }

    Node parse_atom() {
        const char ch = peek();
        if (ch == '(') return parse_group();
        if (ch == '[') return parse_character_class();
        if (ch == '.') {
            take();
            Node node;
            node.kind = Node::Char;
            node.matcher.kind = Matcher::Dot;
            return node;
        }
        if (ch == '^') {
            take();
            Node node;
            node.kind = Node::Anchor;
            node.anchor = AnchorKind::StartLine;
            return node;
        }
        if (ch == '$') {
            take();
            Node node;
            node.kind = Node::Anchor;
            node.anchor = AnchorKind::EndLine;
            return node;
        }
        if (ch == '\\') return parse_escaped_atom();
        if (ch == '*' || ch == '+' || ch == '?' || ch == '{') {
            fail("quantifier without a preceding atom");
        }
        if (ch == ')' || ch == '|') fail("unexpected regex operator");

        take();
        Node node;
        node.kind = Node::Char;
        node.matcher.kind = Matcher::Ranges;
        node.matcher.ranges.push_back({byte_value(ch), byte_value(ch)});
        return node;
    }

    Node parse_group() {
        take();  // '('
        bool capturing = true;
        if (peek() == '?') {
            take();
            if (peek() != ':') fail("unsupported group extension; only (?:...) is supported");
            take();  // ':'
            capturing = false;
        }

        const int group_id = capturing ? next_group_++ : 0;
        Node body = parse_alternation();
        if (at_end() || take() != ')') fail("missing closing parenthesis");

        Node group;
        group.kind = Node::Group;
        group.capturing = capturing;
        group.group = group_id;
        group.children.push_back(std::move(body));
        return group;
    }

    int read_hex(int digits) {
        int value = 0;
        for (int i = 0; i < digits; ++i) {
            if (at_end()) fail("truncated hexadecimal escape");
            const int digit = hex_digit(take());
            if (digit < 0) fail("invalid hexadecimal escape");
            value = value * 16 + digit;
        }
        return value;
    }

    Node parse_escaped_atom() {
        take();  // backslash
        if (at_end()) fail("trailing backslash");
        const char escape = take();

        Node node;
        node.kind = Node::Char;
        node.matcher.kind = Matcher::Ranges;

        if (escape == 'x') {
            const int value = read_hex(2);
            node.matcher.ranges.push_back({value, value});
            return node;
        }
        if (escape == 'u') fail("Unicode escapes are not supported by the byte-oriented matcher");
        if (escape == 'd' || escape == 'D' || escape == 'w' || escape == 'W' ||
            escape == 's' || escape == 'S') {
            append_shorthand_ranges(node.matcher.ranges, escape);
            return node;
        }

        const char literal = decode_simple_escape(escape);
        node.matcher.ranges.push_back({byte_value(literal), byte_value(literal)});
        return node;
    }

    int parse_class_endpoint() {
        if (at_end()) fail("unterminated character class");
        if (peek() != '\\') return byte_value(take());

        take();
        if (at_end()) fail("trailing backslash in character class");
        const char escape = take();
        if (escape == 'x') return read_hex(2);
        if (escape == 'u') fail("Unicode escapes are not supported by the byte-oriented matcher");
        if (escape == 'd' || escape == 'D' || escape == 'w' || escape == 'W' ||
            escape == 's' || escape == 'S') {
            fail("character-class shorthand cannot be used as a range endpoint");
        }
        return byte_value(decode_simple_escape(escape));
    }

    void parse_class_item(std::vector<Range>& ranges) {
        if (peek() == '\\') {
            const std::size_t saved = position_;
            take();
            if (at_end()) fail("trailing backslash in character class");
            const char escape = take();
            if (escape == 'd' || escape == 'D' || escape == 'w' || escape == 'W' ||
                escape == 's' || escape == 'S') {
                append_shorthand_ranges(ranges, escape);
                return;
            }
            if (escape == 'x') {
                const int value = read_hex(2);
                add_class_range_or_pair(ranges, value);
                return;
            }
            if (escape == 'u') fail("Unicode escapes are not supported by the byte-oriented matcher");
            position_ = saved;
        }

        const int low = parse_class_endpoint();
        add_class_range_or_pair(ranges, low);
    }

    void add_class_range_or_pair(std::vector<Range>& ranges, int low) {
        if (peek() == '-' && peek(1) != ']' && peek(1) != '\0') {
            take();  // '-'
            const int high = parse_class_endpoint();
            if (low > high) fail("invalid character-class range");
            ranges.push_back({low, high});
        } else {
            ranges.push_back({low, low});
        }
    }

    Node parse_character_class() {
        take();  // '['
        Node node;
        node.kind = Node::Char;
        node.matcher.kind = Matcher::Ranges;

        if (consume('^')) node.matcher.negated = true;

        // A ']' immediately after '[' or '[^' is a literal member.
        if (peek() == ']') {
            take();
            node.matcher.ranges.push_back({byte_value(']'), byte_value(']')});
        }

        while (!at_end() && peek() != ']') parse_class_item(node.matcher.ranges);
        if (at_end()) fail("missing closing ']'");
        take();  // ']'

        std::sort(node.matcher.ranges.begin(), node.matcher.ranges.end(),
                  [](const Range& left, const Range& right) {
                      return left.lo != right.lo ? left.lo < right.lo : left.hi < right.hi;
                  });
        return node;
    }
};

struct Fragment {
    int entry = -1;
    int exit = -1;
};

class Compiler {
public:
    Compiler(Options options, bool compact_quantifiers)
        : options_(options), compact_quantifiers_(compact_quantifiers) {}

    Program build(const Node& root, std::size_t group_count) {
        Program program;
        program.options = options_;
        program.group_count = group_count;

        const Fragment body = compile(root);
        Inst accept_instruction;
        accept_instruction.op = Op::Match;
        const int accept = emit(std::move(accept_instruction));
        Inst end_whole;
        end_whole.op = Op::Save;
        end_whole.group = 0;
        end_whole.save_begin = false;
        end_whole.a = accept;
        const int end_whole_pc = emit(std::move(end_whole));
        patch(body.exit, end_whole_pc);

        Inst begin_whole;
        begin_whole.op = Op::Save;
        begin_whole.group = 0;
        begin_whole.save_begin = true;
        begin_whole.a = body.entry;
        program.start = emit(std::move(begin_whole));

        add_search_wrapper(program);
        return program;
    }

private:
    Options options_;
    bool compact_quantifiers_;
    std::vector<Inst> code_;

    int emit(Inst instruction) {
        code_.push_back(std::move(instruction));
        return static_cast<int>(code_.size() - 1);
    }

    int emit_jump(int target = 0) {
        Inst instruction;
        instruction.op = Op::Jump;
        instruction.a = target;
        return emit(std::move(instruction));
    }

    void patch(int pc, int target) { code_[pc].a = target; }

    void add_search_wrapper(Program& program) {
        const int head = static_cast<int>(code_.size());
        Inst split;
        split.op = Op::Split;
        split.a = program.start;  // High priority: try a match at this position.
        split.b = -1;            // Low priority: consume one byte and retry.
        code_.push_back(std::move(split));

        const int any_byte = static_cast<int>(code_.size());
        Inst consume;
        consume.op = Op::Char;
        consume.matcher.kind = Matcher::AnyByte;
        consume.a = head;
        code_.push_back(std::move(consume));

        code_[head].b = any_byte;
        program.code = std::move(code_);
        program.search_start = head;
    }

    Fragment empty_fragment() {
        const int pc = emit_jump();
        return {pc, pc};
    }

    Fragment compile(const Node& node) {
        switch (node.kind) {
            case Node::Empty:
                return empty_fragment();
            case Node::Char:
                return compile_char(node);
            case Node::Anchor:
                return compile_anchor(node);
            case Node::Seq:
                return compile_sequence(node);
            case Node::Alt:
                return compile_alternation(node);
            case Node::Group:
                return compile_group(node);
            case Node::Quant:
                return compile_quantifier(node);
        }
        return empty_fragment();
    }

    Fragment compile_char(const Node& node) {
        const int exit = emit_jump();
        Inst instruction;
        instruction.op = Op::Char;
        instruction.matcher = node.matcher;
        instruction.a = exit;
        const int entry = emit(std::move(instruction));
        return {entry, exit};
    }

    Fragment compile_anchor(const Node& node) {
        const int exit = emit_jump();
        Inst instruction;
        instruction.op = Op::Anchor;
        instruction.anchor = node.anchor;
        instruction.a = exit;
        const int entry = emit(std::move(instruction));
        return {entry, exit};
    }

    Fragment compile_sequence(const Node& node) {
        if (node.children.empty()) return empty_fragment();
        Fragment current = compile(node.children.front());
        for (std::size_t i = 1; i < node.children.size(); ++i) {
            Fragment next = compile(node.children[i]);
            patch(current.exit, next.entry);
            current.exit = next.exit;
        }
        return current;
    }

    int build_alternation_chain(const std::vector<Fragment>& branches, std::size_t index, int common_exit) {
        if (index + 1 == branches.size()) {
            patch(branches[index].exit, common_exit);
            return branches[index].entry;
        }
        const int lower = build_alternation_chain(branches, index + 1, common_exit);
        patch(branches[index].exit, common_exit);

        Inst split;
        split.op = Op::Split;
        split.a = branches[index].entry;  // Left alternative has higher priority.
        split.b = lower;
        return emit(std::move(split));
    }

    Fragment compile_alternation(const Node& node) {
        std::vector<Fragment> branches;
        branches.reserve(node.children.size());
        for (const Node& child : node.children) branches.push_back(compile(child));

        const int common_exit = emit_jump();
        const int entry = build_alternation_chain(branches, 0, common_exit);
        return {entry, common_exit};
    }

    Fragment compile_group(const Node& node) {
        if (!node.capturing) return compile(node.children.front());

        const Fragment body = compile(node.children.front());
        const int outer_exit = emit_jump();

        Inst end_save;
        end_save.op = Op::Save;
        end_save.group = node.group;
        end_save.save_begin = false;
        end_save.a = outer_exit;
        const int end_pc = emit(std::move(end_save));
        patch(body.exit, end_pc);

        Inst begin_save;
        begin_save.op = Op::Save;
        begin_save.group = node.group;
        begin_save.save_begin = true;
        begin_save.a = body.entry;
        const int begin_pc = emit(std::move(begin_save));
        return {begin_pc, outer_exit};
    }

    Fragment compile_repeated_mandatory(const Node& atom, std::size_t count) {
        if (count == 0) return empty_fragment();
        Fragment current = compile(atom);
        for (std::size_t repetition = 1; repetition < count; ++repetition) {
            Fragment next = compile(atom);
            patch(current.exit, next.entry);
            current.exit = next.exit;
        }
        return current;
    }

    Fragment compile_star_loop(const Node& atom, bool lazy) {
        const Fragment body = compile(atom);
        const int exit = emit_jump();
        Inst continue_instruction;
        continue_instruction.op = Op::LoopContinue;
        const int continue_pc = emit(std::move(continue_instruction));
        patch(body.exit, continue_pc);

        Inst enter;
        enter.op = Op::LoopEnter;
        enter.a = body.entry;
        enter.b = exit;
        enter.group = continue_pc;
        enter.lazy = lazy;
        const int enter_pc = emit(std::move(enter));

        code_[continue_pc].a = body.entry;  // Repeat the body.
        code_[continue_pc].b = exit;        // Leave the quantifier.
        code_[continue_pc].group = enter_pc;
        code_[continue_pc].lazy = lazy;
        return {enter_pc, exit};
    }

    Fragment compile_optional_once(const Node& atom, bool lazy) {
        const Fragment body = compile(atom);
        const int exit = emit_jump();
        patch(body.exit, exit);

        Inst split_instruction;
        split_instruction.op = Op::Split;
        const int split = emit(std::move(split_instruction));
        if (!lazy) {
            code_[split].a = body.entry;
            code_[split].b = exit;
        } else {
            code_[split].a = exit;
            code_[split].b = body.entry;
        }
        return {split, exit};
    }

    Fragment compile_quantifier(const Node& node) {
        const Node& atom = *node.atom;
        if (node.min_repeat == 0 && node.max_repeat == 0) return empty_fragment();
        if (compact_quantifiers_) {
            return compile_bounded_loop(atom, node.min_repeat, node.max_repeat, node.lazy);
        }

        if (node.max_repeat == kInfinite) {
            Fragment current = compile_repeated_mandatory(atom, node.min_repeat);
            const Fragment extra = compile_star_loop(atom, node.lazy);
            patch(current.exit, extra.entry);
            return {current.entry, extra.exit};
        }

        Fragment current = compile_repeated_mandatory(atom, node.min_repeat);
        for (std::size_t repetition = node.min_repeat; repetition < node.max_repeat; ++repetition) {
            Fragment optional = compile_optional_once(atom, node.lazy);
            patch(current.exit, optional.entry);
            current.exit = optional.exit;
        }
        return current;
    }

    Fragment compile_bounded_loop(const Node& atom, std::size_t minimum,
                                  std::size_t maximum, bool lazy) {
        const Fragment body = compile(atom);
        const int exit = emit_jump();
        Inst continue_instruction;
        continue_instruction.op = Op::LoopContinue;
        const int continue_pc = emit(std::move(continue_instruction));
        patch(body.exit, continue_pc);

        Inst enter;
        enter.op = Op::LoopEnter;
        enter.a = body.entry;
        enter.b = exit;
        enter.group = continue_pc;
        enter.lazy = lazy;
        enter.min_repeat = minimum;
        enter.max_repeat = maximum;
        const int enter_pc = emit(std::move(enter));

        code_[continue_pc].a = body.entry;
        code_[continue_pc].b = exit;
        code_[continue_pc].group = enter_pc;
        code_[continue_pc].lazy = lazy;
        code_[continue_pc].min_repeat = minimum;
        code_[continue_pc].max_repeat = maximum;
        return {enter_pc, exit};
    }
};

struct LoopFrame {
    int id = -1;
    std::size_t body_start = 0;
    std::size_t iteration = 0;
    bool lazy = false;

    bool operator==(const LoopFrame& other) const {
        return id == other.id && body_start == other.body_start &&
               iteration == other.iteration && lazy == other.lazy;
    }
};

struct Thread {
    int pc = 0;
    std::size_t position = 0;
    std::size_t origin = 0;
    std::vector<std::size_t> captures;
    std::vector<LoopFrame> loops;
};

struct StateKey {
    int pc = 0;
    std::size_t position = 0;
    std::vector<LoopFrame> loops;

    bool operator==(const StateKey& other) const {
        return pc == other.pc && position == other.position && loops == other.loops;
    }
};

struct StateKeyHash {
    std::size_t operator()(const StateKey& key) const noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::size_t>(key.pc));
        h ^= static_cast<std::uint64_t>(key.position) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        for (const LoopFrame& frame : key.loops) {
            std::uint64_t fh = static_cast<std::uint64_t>(frame.id);
            fh ^= static_cast<std::uint64_t>(frame.body_start) + 0x9e3779b97f4a7c15ULL + (fh << 6) + (fh >> 2);
            fh ^= static_cast<std::uint64_t>(frame.iteration) + 0x9e3779b97f4a7c15ULL + (fh << 6) + (fh >> 2);
            fh ^= static_cast<std::uint64_t>(frame.lazy ? 0x9e3779b97f4a7c15ULL : 0xbf58476d1ce4e5b9ULL);
            h ^= fh + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        }
        h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
        h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
        h ^= h >> 31;
        return static_cast<std::size_t>(h);
    }
};

bool anchor_matches(AnchorKind kind, std::size_t position, std::string_view text, bool line_anchors) {
    if (kind == AnchorKind::StartLine) {
        return position == 0 || (line_anchors && position < text.size() && text[position - 1] == '\n');
    }
    if (position == text.size()) return true;
    if (line_anchors && text[position] == '\n') return true;
    // Common whole-text behavior: '$' can sit immediately before a final LF.
    return !line_anchors && position + 1 == text.size() && text[position] == '\n';
}

void enter_quantifier_loop(Thread& thread, int enter_pc, const Inst& instruction,
                           std::vector<Thread>& out) {
    LoopFrame frame;
    frame.id = enter_pc;
    frame.body_start = thread.position;
    frame.iteration = 0;
    frame.lazy = instruction.lazy;

    Thread body_thread = thread;
    body_thread.loops.push_back(frame);
    body_thread.pc = instruction.a;

    if (instruction.min_repeat > 0) {
        out.push_back(std::move(body_thread));
        return;
    }

    Thread exit_thread = thread;
    exit_thread.pc = instruction.b;

    if (!instruction.lazy) {
        out.push_back(std::move(exit_thread));
        out.push_back(std::move(body_thread));
    } else {
        out.push_back(std::move(body_thread));
        out.push_back(std::move(exit_thread));
    }
}

void continue_quantifier_loop(Thread& thread, const Inst& instruction,
                              std::vector<Thread>& out) {
    if (thread.loops.empty() || thread.loops.back().id != instruction.group) return;

    LoopFrame frame = thread.loops.back();
    ++frame.iteration;
    thread.loops.back().iteration = frame.iteration;

    const bool zero_width_body = frame.body_start == thread.position;
    if (zero_width_body || frame.iteration >= instruction.max_repeat) {
        if (zero_width_body && frame.iteration < instruction.min_repeat &&
            frame.iteration < instruction.max_repeat) {
            thread.loops.back().body_start = thread.position;
            thread.pc = instruction.a;
            out.push_back(std::move(thread));
            return;
        }
        // Zero-width repetition is protected at the same boundary; a bounded
        // quantifier also leaves once its upper bound is reached.
        thread.loops.pop_back();
        thread.pc = instruction.b;
        out.push_back(std::move(thread));
        return;
    }

    if (frame.iteration < instruction.min_repeat) {
        thread.loops.back().body_start = thread.position;
        thread.pc = instruction.a;
        out.push_back(std::move(thread));
        return;
    }

    Thread exit_thread = thread;
    exit_thread.loops.pop_back();
    exit_thread.pc = instruction.b;

    Thread repeat_thread = thread;
    repeat_thread.loops.back().body_start = thread.position;
    repeat_thread.pc = instruction.a;

    if (!instruction.lazy) {
        out.push_back(std::move(exit_thread));
        out.push_back(std::move(repeat_thread));
    } else {
        out.push_back(std::move(repeat_thread));
        out.push_back(std::move(exit_thread));
    }
}

bool execute_pikevm(const Program& program, std::string_view text, std::size_t initial_position,
                    bool use_search_wrapper, bool require_full_match, Match& result) {
    if (initial_position > text.size()) return false;

    std::vector<Thread> active;
    std::unordered_set<StateKey, StateKeyHash> visited;
    visited.reserve(512);
    visited.max_load_factor(0.7f);

    Thread initial;
    initial.pc = use_search_wrapper ? program.search_start : program.start;
    initial.position = initial_position;
    initial.captures.assign(2 * (program.group_count + 1), kNpos);
    active.push_back(std::move(initial));

    while (!active.empty()) {
        Thread thread = std::move(active.back());
        active.pop_back();

        const StateKey key{thread.pc, thread.position, thread.loops};
        if (!visited.insert(key).second) continue;

        const Inst& instruction = program.code[static_cast<std::size_t>(thread.pc)];
        switch (instruction.op) {
            case Op::Jump:
                thread.pc = instruction.a;
                active.push_back(std::move(thread));
                break;

            case Op::Save: {
                const std::size_t slot =
                    2 * static_cast<std::size_t>(instruction.group) + (instruction.save_begin ? 0 : 1);
                thread.captures[slot] = thread.position;
                thread.pc = instruction.a;
                active.push_back(std::move(thread));
                break;
            }

            case Op::Anchor:
                if (anchor_matches(instruction.anchor, thread.position, text,
                                   program.options.line_anchors)) {
                    thread.pc = instruction.a;
                    active.push_back(std::move(thread));
                }
                break;

            case Op::Split: {
                Thread lower_priority = thread;
                lower_priority.pc = instruction.b;
                active.push_back(std::move(lower_priority));

                thread.pc = instruction.a;
                active.push_back(std::move(thread));
                break;
            }

            case Op::Char:
                if (thread.position >= text.size() ||
                    !instruction.matcher.matches(text[thread.position],
                                                program.options.dot_matches_newline)) {
                    break;
                }
                ++thread.position;
                thread.pc = instruction.a;
                active.push_back(std::move(thread));
                break;

            case Op::Match:
                if (require_full_match && thread.position != text.size()) break;

                result.found = true;
                result.begin = thread.captures[0];
                result.end = thread.captures[1];
                result.groups.resize(program.group_count);
                for (std::size_t group = 1; group <= program.group_count; ++group) {
                    result.groups[group - 1] = {
                        thread.captures[2 * group],
                        thread.captures[2 * group + 1],
                    };
                }
                return true;

            case Op::LoopEnter: {
                enter_quantifier_loop(thread, thread.pc, instruction, active);
                break;
            }

            case Op::LoopContinue: {
                continue_quantifier_loop(thread, instruction, active);
                break;
            }
        }
    }

    return false;
}

Match make_match_from_thread(const Thread& thread, std::size_t group_count) {
    Match result;
    result.found = true;
    result.begin = thread.captures[0];
    result.end = thread.captures[1];
    result.groups.resize(group_count);
    for (std::size_t group = 1; group <= group_count; ++group) {
        result.groups[group - 1] = {
            thread.captures[2 * group],
            thread.captures[2 * group + 1],
        };
    }
    return result;
}

struct SyncClosure {
    std::vector<Thread> waiting;
    bool has_accept = false;
    Thread accept;
};

void close_boundary(std::vector<Thread> seeds, const Program& program, std::string_view text,
                    bool require_full_match, std::vector<std::size_t>& seen, std::size_t stamp,
                    SyncClosure& closure) {
    std::vector<Thread> stack;
    stack.reserve(seeds.size() + 32);
    for (auto it = seeds.rbegin(); it != seeds.rend(); ++it) {
        stack.push_back(std::move(*it));
    }

    while (!stack.empty()) {
        Thread thread = std::move(stack.back());
        stack.pop_back();

        if (seen[static_cast<std::size_t>(thread.pc)] == stamp) continue;
        seen[static_cast<std::size_t>(thread.pc)] = stamp;

        const int current_pc = thread.pc;
        const Inst& instruction = program.code[static_cast<std::size_t>(current_pc)];
        switch (instruction.op) {
            case Op::Jump:
                thread.pc = instruction.a;
                stack.push_back(std::move(thread));
                break;

            case Op::Save: {
                const std::size_t slot =
                    2 * static_cast<std::size_t>(instruction.group) + (instruction.save_begin ? 0 : 1);
                thread.captures[slot] = thread.position;
                thread.pc = instruction.a;
                stack.push_back(std::move(thread));
                break;
            }

            case Op::Anchor:
                if (anchor_matches(instruction.anchor, thread.position, text,
                                   program.options.line_anchors)) {
                    thread.pc = instruction.a;
                    stack.push_back(std::move(thread));
                }
                break;

            case Op::Split: {
                Thread lower_priority = thread;
                lower_priority.pc = instruction.b;

                Thread higher_priority = std::move(thread);
                higher_priority.pc = instruction.a;

                if (current_pc == program.search_start) {
                    lower_priority.origin = higher_priority.position;
                    higher_priority.origin = higher_priority.position;
                }

                stack.push_back(std::move(lower_priority));
                stack.push_back(std::move(higher_priority));
                break;
            }

            case Op::Char:
                closure.waiting.push_back(std::move(thread));
                break;

            case Op::Match:
                if (require_full_match && thread.position != text.size()) break;
                if (!closure.has_accept) {
                    closure.has_accept = true;
                    closure.accept = std::move(thread);
                }
                break;

            case Op::LoopEnter: {
                enter_quantifier_loop(thread, current_pc, instruction, stack);
                break;
            }

            case Op::LoopContinue: {
                continue_quantifier_loop(thread, instruction, stack);
                break;
            }
        }
    }
}

std::vector<Thread> advance_waiting(const SyncClosure& closure, const Program& program,
                                   std::string_view text) {
    std::vector<Thread> next_seeds;
    next_seeds.reserve(closure.waiting.size());

    for (const Thread& waiting_thread : closure.waiting) {
        const Inst& instruction = program.code[static_cast<std::size_t>(waiting_thread.pc)];
        if (instruction.op != Op::Char || waiting_thread.position >= text.size() ||
            !instruction.matcher.matches(text[waiting_thread.position],
                                         program.options.dot_matches_newline)) {
            continue;
        }

        Thread next = waiting_thread;
        ++next.position;
        next.pc = instruction.a;
        next_seeds.push_back(std::move(next));
    }
    return next_seeds;
}

bool scan_earliest_start(const Program& program, std::string_view text, std::size_t start,
                         std::size_t& earliest_start) {
    if (start > text.size() || program.search_start < 0 || program.code.empty()) return false;

    std::vector<std::size_t> seen(program.code.size(), 0);
    std::size_t stamp = 0;
    std::vector<Thread> seeds(1);
    seeds[0].pc = program.search_start;
    seeds[0].position = start;
    seeds[0].origin = start;
    seeds[0].captures.assign(2 * (program.group_count + 1), kNpos);

    earliest_start = kNpos;
    std::size_t position = start;
    while (true) {
        ++stamp;
        SyncClosure closure;
        close_boundary(std::move(seeds), program, text, false, seen, stamp, closure);

        if (closure.has_accept) {
            earliest_start = std::min(earliest_start, closure.accept.origin);
        }
        if (position == text.size()) break;

        seeds = advance_waiting(closure, program, text);
        ++position;
        if (seeds.empty()) break;
    }

    return earliest_start != kNpos;
}

bool run_full_match_sync(const Program& program, std::string_view text, Match& result) {
    if (program.start < 0 || program.code.empty()) return false;

    std::vector<std::size_t> seen(program.code.size(), 0);
    std::size_t stamp = 0;
    std::vector<Thread> seeds(1);
    seeds[0].pc = program.start;
    seeds[0].position = 0;
    seeds[0].origin = 0;
    seeds[0].captures.assign(2 * (program.group_count + 1), kNpos);

    std::size_t position = 0;
    while (true) {
        ++stamp;
        SyncClosure closure;
        close_boundary(std::move(seeds), program, text, true, seen, stamp, closure);

        if (position == text.size()) {
            if (!closure.has_accept) return false;
            result = make_match_from_thread(closure.accept, program.group_count);
            return true;
        }

        seeds = advance_waiting(closure, program, text);
        ++position;
        if (seeds.empty()) return false;
    }
}

}  // namespace

class Regex::Impl {
public:
    std::string pattern;
    Options options;
    bool valid = false;
    std::string error;
    Program scan_program;
    Program capture_program;
};

Regex::Regex(std::string pattern, Options options)
    : impl_(std::make_shared<Impl>()) {
    impl_->pattern = std::move(pattern);
    impl_->options = options;

    try {
        Parser parser(impl_->pattern);
        Node root = parser.parse();
        Compiler scan_compiler(impl_->options, /*compact_quantifiers=*/false);
        impl_->scan_program = scan_compiler.build(root, parser.capture_count());
        Compiler capture_compiler(impl_->options, /*compact_quantifiers=*/true);
        impl_->capture_program = capture_compiler.build(root, parser.capture_count());
        impl_->valid = true;
    } catch (const ParseError& error) {
        impl_->error = error.what();
    } catch (const std::exception& error) {
        impl_->error = std::string("failed to compile regex: ") + error.what();
    }
}

bool Regex::valid() const noexcept { return impl_ && impl_->valid; }

const std::string& Regex::error() const noexcept {
    static const std::string empty;
    return impl_ ? impl_->error : empty;
}

const std::string& Regex::pattern() const noexcept {
    static const std::string empty;
    return impl_ ? impl_->pattern : empty;
}

std::size_t Regex::capture_count() const noexcept {
    return impl_ ? impl_->capture_program.group_count : 0;
}

bool Regex::search(std::string_view text, Match& result, std::size_t start) const {
    result = Match{};
    if (!valid() || start > text.size()) return false;

    std::size_t earliest_start = kNpos;
    if (!scan_earliest_start(impl_->scan_program, text, start, earliest_start)) return false;
    return execute_pikevm(impl_->capture_program, text, earliest_start, false, false, result);
}

bool Regex::full_match(std::string_view text, Match& result) const {
    result = Match{};
    if (!valid()) return false;

    Match linear_probe;
    if (!run_full_match_sync(impl_->scan_program, text, linear_probe)) return false;
    return execute_pikevm(impl_->scan_program, text, 0, false, true, result);
}

bool Regex::is_match(std::string_view text) const {
    Match result;
    return search(text, result);
}

Match Regex::search(std::string_view text, std::size_t start) const {
    Match result;
    search(text, result, start);
    return result;
}

Match Regex::full_match(std::string_view text) const {
    Match result;
    full_match(text, result);
    return result;
}

std::vector<Match> Regex::find_all(std::string_view text) const {
    std::vector<Match> matches;
    if (!valid()) return matches;

    std::size_t from = 0;
    while (from <= text.size()) {
        Match current;
        if (!search(text, current, from)) break;
        matches.push_back(current);

        std::size_t next = current.end;
        if (current.begin == current.end) next = current.end + 1;
        if (next <= from) next = from + 1;
        from = next;
    }
    return matches;
}

}  // namespace pike_regex
