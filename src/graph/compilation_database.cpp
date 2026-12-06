#include "graph/compilation_database.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string_view>

namespace buildflow {
namespace {

namespace fs = std::filesystem;
using Arguments = std::vector<std::string>;

// The database schema needs strings, arrays and objects. Reject unsupported extensions explicitly.
struct Value {
    enum Kind { String, Array, Object } kind;
    std::string text;
    std::vector<Value> items;
    std::map<std::string, Value> fields;

    explicit Value(Kind type) : kind(type) {}
    const Value& require(Kind expected) const {
        if (kind != expected) throw std::runtime_error("unexpected JSON field type");
        return *this;
    }
    const Value& field(const char* name) const {
        const auto found = fields.find(name);
        if (found == fields.end()) throw std::runtime_error(std::string("missing field ") + name);
        return found->second;
    }
};

class Reader {
public:
    explicit Reader(std::string_view input) : input_(input) {}
    Value parse() {
        auto root = value(0);
        if (peek() != '\0' || pos_ != input_.size()) fail("trailing data");
        return root;
    }

private:
    std::string_view input_;
    std::size_t pos_ = 0;

    [[noreturn]] void fail(const char* reason) const {
        throw std::runtime_error("database byte " + std::to_string(pos_) + ": " + reason);
    }
    char peek() {
        pos_ = input_.find_first_not_of(" \r\n\t", pos_);
        if (pos_ == input_.npos) pos_ = input_.size();
        return pos_ == input_.size() ? '\0' : input_[pos_];
    }
    char take() {
        if (pos_ >= input_.size()) fail("unexpected end of input");
        return input_[pos_++];
    }
    void expect(char expected) {
        if (peek() != expected) fail("unexpected JSON token");
        ++pos_;
    }
    unsigned hex4() {
        auto digits = input_.substr(pos_, 4);
        unsigned code = 0;
        auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), code, 16);
        if (digits.size() != 4 || error != std::errc{} || end != digits.data() + 4)
            fail("invalid Unicode escape");
        pos_ += 4;
        return code;
    }
    void unicode(std::string& out) {
        unsigned code = hex4();
        if (code >= 0xd800 && code <= 0xdbff) {
            if (take() != '\\' || take() != 'u') fail("missing low surrogate");
            unsigned low = hex4();
            if (low < 0xdc00 || low > 0xdfff) fail("invalid low surrogate");
            code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
        }
        if (!code || (code >= 0xdc00 && code <= 0xdfff)) fail("invalid command character");
        if (code < 128) {
            out += static_cast<char>(code);
            return;
        }
        int shift = code < 0x800 ? 6 : (code < 0x10000 ? 12 : 18);
        unsigned prefix = shift == 6 ? 0xc0 : (shift == 12 ? 0xe0 : 0xf0);
        out += static_cast<char>(prefix | (code >> shift));
        while (shift > 0) {
            shift -= 6;
            out += static_cast<char>(0x80 | ((code >> shift) & 63));
        }
    }
    std::string string() {
        expect('"');
        std::string result;
        for (char ch = take(); ch != '"'; ch = take()) {
            if (static_cast<unsigned char>(ch) < 32) fail("control character in string");
            if (ch != '\\') {
                result += ch;
                continue;
            }
            switch (take()) {
                case '"': result += '"'; break;
                case '\\': result += '\\'; break;
                case '/': result += '/'; break;
                case 'b': result += '\b'; break;
                case 'f': result += '\f'; break;
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case 'u': unicode(result); break;
                default: fail("unknown string escape");
            }
        }
        return result;
    }
    Value value(unsigned depth) {
        if (depth > 32) fail("excessive nesting");
        if (peek() == '"') {
            Value result(Value::String);
            result.text = string();
            return result;
        }
        const char start = take();
        if (start != '[' && start != '{') fail("expected a string, object or array");
        const bool object = start == '{';
        const char close = object ? '}' : ']';
        Value result(object ? Value::Object : Value::Array);
        if (peek() != close) {
            for (;;) {
                if (object) {
                    auto name = string();
                    expect(':');
                    if (!result.fields.emplace(name, value(depth + 1)).second) fail("duplicate field");
                } else {
                    result.items.push_back(value(depth + 1));
                }
                if (peek() == close) break;
                expect(',');
            }
        }
        expect(close);
        return result;
    }
};

Arguments split_command(std::string_view command) {
    Arguments args;
    std::string word;
    char quote = 0;
    bool started = false;
    for (std::size_t i = 0; i < command.size(); ++i) {
        const char ch = command[i];
        if (!quote && (ch == ' ' || ch == '\t')) {
            if (started) args.push_back(word);
            word.clear();
            started = false;
            continue;
        }
        started = true;
        if (quote && ch == quote) {
            quote = 0;
        } else if (!quote && (ch == '\'' || ch == '"')) {
            quote = ch;
        } else if (ch == '\\' && quote != '\'') {
            if (++i == command.size()) throw std::runtime_error("dangling command escape");
            if (quote == '"' && std::string_view("\"\\$\x60").find(command[i]) == command.npos)
                word += '\\';
            word += command[i];
        } else {
            if ((!quote && std::string_view("|&;<>()*?[]~\n\r").find(ch) != command.npos) ||
                (quote != '\'' && (ch == '$' || ch == '\x60')))
                throw std::runtime_error("shell expansion is unsupported, supply literal arguments");
            word += ch;
        }
    }
    if (quote) throw std::runtime_error("unterminated command quote");
    if (started) args.push_back(word);
    return args;
}

fs::path output_path(const Arguments& args) {
    fs::path output;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& arg = args[i];
        if (arg.starts_with('@')) throw std::runtime_error("response files are unsupported");
        if (!arg.starts_with("-o")) continue;
        if (!output.empty()) throw std::runtime_error("ambiguous -o output");
        if (arg == "-o" && ++i == args.size()) throw std::runtime_error("missing -o value");
        output = arg == "-o" ? args[i] : arg.substr(2);
        if (output.empty() || output == "-") throw std::runtime_error("expected a file output");
    }
    if (output.empty()) throw std::runtime_error("command requires an explicit -o output");
    return output;
}

Task compile_task(const Value& entry, const fs::path& database_directory) {
    entry.require(Value::Object);
    Task task;
    task.directory = entry.field("directory").require(Value::String).text;
    if (!task.directory.is_absolute()) throw std::runtime_error("working directory must be absolute");
    const auto& source = entry.field("file").require(Value::String).text;
    if (source.empty()) throw std::runtime_error("empty source filename");
    task.inputs.push_back(task.directory / source);
    if (entry.fields.contains("arguments")) {
        for (const auto& arg : entry.field("arguments").require(Value::Array).items)
            task.arguments.push_back(arg.require(Value::String).text);
    } else {
        task.arguments = split_command(entry.field("command").require(Value::String).text);
    }
    if (task.arguments.empty() || task.arguments.front().empty() ||
        std::find(task.arguments.begin(), task.arguments.end(), "-c") == task.arguments.end())
        throw std::runtime_error("expected a compile command with -c");
    task.output = output_path(task.arguments);
    bool generate_deps = false;
    for (std::size_t i = 1; i < task.arguments.size(); ++i) {
        const auto& arg = task.arguments[i];
        if (arg == "-fsyntax-only" || arg == "-E" || arg == "-S" ||
            arg == "-M" || arg == "-MM" || arg == "-###")
            throw std::runtime_error("expected an object-producing compile, found " + arg);
        if (arg == "-MD" || arg == "-MMD") generate_deps = true;
        if (arg.starts_with("-MF")) {
            if (arg == "-MF" && ++i == task.arguments.size())
                throw std::runtime_error("missing -MF value");
            task.depfile = arg == "-MF" ? task.arguments[i] : arg.substr(3);
            if (task.depfile.empty() || task.depfile == "-")
                throw std::runtime_error("expected a file path for -MF");
        }
    }
    if (generate_deps && task.depfile.empty()) {
        task.depfile = task.output;
        task.depfile.replace_extension(".d");
    }
    if (entry.fields.contains("output")) {
        const fs::path declared = entry.field("output").require(Value::String).text;
        const auto actual = fs::weakly_canonical(task.directory / task.output);
        // CMake's Makefile generator can write database-relative outputs for subdirectories.
        if (declared.empty() || (fs::weakly_canonical(task.directory / declared) != actual &&
                                 fs::weakly_canonical(database_directory / declared) != actual))
            throw std::runtime_error("database output disagrees with -o");
    }
    return task;
}

}  // namespace

TaskGraph load_build(const fs::path& database, const fs::path& link_directory, Arguments link_args) {
    std::ifstream file(database);
    if (!file) throw std::runtime_error("cannot open " + database.string());
    std::string contents{std::istreambuf_iterator<char>(file), {}};
    auto root = Reader(contents).parse();
    root.require(Value::Array);
    if (root.items.empty()) throw std::runtime_error("empty compilation database");
    const auto database_directory = fs::absolute(database).parent_path();
    std::vector<Task> tasks;
    for (const auto& entry : root.items) {
        try {
            tasks.push_back(compile_task(entry, database_directory));
        } catch (const std::exception& e) {
            throw std::runtime_error("compile entry " + std::to_string(tasks.size()) + ": " + e.what());
        }
    }
    Task link;
    link.kind = TaskKind::Link;
    link.directory = fs::absolute(link_directory);
    link.output = output_path(link_args);
    link.arguments = std::move(link_args);
    link.predecessors.resize(tasks.size());
    std::iota(link.predecessors.begin(), link.predecessors.end(), TaskId{0});
    tasks.push_back(std::move(link));
    std::set<fs::path> inputs;
    std::set<fs::path> outputs;
    for (const auto& task : tasks) {
        for (const auto& input : task.inputs) inputs.insert(fs::weakly_canonical(input));
        const auto path = fs::weakly_canonical(task.directory / task.output);
        if (!outputs.insert(path).second) throw std::runtime_error("duplicate output " + path.string());
        if (!task.depfile.empty()) {
            const auto deps = fs::weakly_canonical(task.directory / task.depfile);
            if (!outputs.insert(deps).second) throw std::runtime_error("duplicate output " + deps.string());
        }
    }
    for (const auto& path : outputs)
        if (inputs.contains(path)) throw std::runtime_error("output overlaps source " + path.string());
    return TaskGraph(std::move(tasks));
}

}  // namespace buildflow
