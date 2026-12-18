#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace std;

namespace {

// ошибка хранит номер строки, чтобы пользователь сразу нашёл проблему в .asm-файле
struct AssemblyError : runtime_error {
    size_t line;
    AssemblyError(size_t line_number, const string& message)
        : runtime_error(message), line(line_number) {}
};

string trim(const string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

string upper(string value) {
    transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(toupper(ch)); });
    return value;
}

bool is_identifier(const string& value) {
    if (value.empty() || !(isalpha(static_cast<unsigned char>(value[0])) ||
                           value[0] == '_')) return false;
    return all_of(value.begin() + 1, value.end(), [](unsigned char ch) {
        return isalnum(ch) || ch == '_';
    });
}

string strip_comment(const string& line) {
    size_t cut = line.size();
    const auto semicolon = line.find(';');
    if (semicolon != string::npos) cut = min(cut, semicolon);
    const auto slash = line.find("//");
    if (slash != string::npos) cut = min(cut, slash);
    return line.substr(0, cut);
}

// запятые внутри foreign(...) не разделяют операнды команды
vector<string> split_top_level(const string& text, char delimiter) {
    vector<string> result;
    int round = 0;
    int square = 0;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        switch (text[i]) {
            case '(': ++round; break;
            case ')': --round; break;
            case '[': ++square; break;
            case ']': --square; break;
            default: break;
        }
        if (round < 0 || square < 0) throw runtime_error("unexpected closing bracket");
        if (text[i] == delimiter && round == 0 && square == 0) {
            result.push_back(trim(text.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (round != 0 || square != 0) throw runtime_error("unclosed bracket");
    result.push_back(trim(text.substr(start)));
    return result;
}

optional<size_t> find_top_level_last(const string& text, char wanted) {
    int round = 0;
    int square = 0;
    optional<size_t> found;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '(') ++round;
        else if (text[i] == ')') --round;
        else if (text[i] == '[') ++square;
        else if (text[i] == ']') --square;
        else if (text[i] == wanted && round == 0 && square == 0) found = i;
    }
    return found;
}

struct Statement {
    size_t line = 0;
    string label;
    string operation;
    vector<string> arguments;
    string source;
};

// на этом этапе строки превращаются в метки, названия команд и текстовые операнды
vector<Statement> parse_source(istream& input) {
    vector<Statement> statements;
    map<string, size_t> label_lines;
    string raw;
    size_t line_number = 0;
    while (getline(input, raw)) {
        ++line_number;
        string line = trim(strip_comment(raw));
        if (line.empty()) continue;

        Statement statement;
        statement.line = line_number;
        statement.source = trim(raw);

        const auto colon = line.find(':');
        if (colon != string::npos) {
            const string candidate = trim(line.substr(0, colon));
            if (is_identifier(candidate)) {
                if (label_lines.count(candidate)) {
                    throw AssemblyError(line_number, "label '" + candidate +
                        "' was already declared at line " + to_string(label_lines[candidate]));
                }
                label_lines[candidate] = line_number;
                statement.label = candidate;
                line = trim(line.substr(colon + 1));
            }
        }

        if (!line.empty()) {
            const auto space = line.find_first_of(" \t");
            statement.operation = upper(line.substr(0, space));
            const string rest = space == string::npos
                ? string{} : trim(line.substr(space + 1));
            if (!rest.empty()) {
                try {
                    statement.arguments = split_top_level(rest, ',');
                } catch (const runtime_error& error) {
                    throw AssemblyError(line_number, error.what());
                }
                if (any_of(statement.arguments.begin(), statement.arguments.end(),
                                [](const string& arg) { return arg.empty(); })) {
                    throw AssemblyError(line_number, "empty operand");
                }
            }
        }
        statements.push_back(move(statement));
    }
    return statements;
}

// биты временно хранятся строкой: так код проще читать и удобно печатать listing
class Bits {
public:
    void append_bit(bool bit) { data_.push_back(bit ? '1' : '0'); }

    void append_text(const string& bits) {
        for (char bit : bits) {
            if (bit != '0' && bit != '1')
                throw runtime_error("a bit string may contain only 0 and 1");
            data_.push_back(bit);
        }
    }

    void append_uint(uint64_t value, unsigned count) {
        if (count > 64) throw runtime_error("cannot encode an integer longer than 64 bits");
        for (unsigned index = count; index > 0; --index)
            append_bit(((value >> (index - 1)) & 1u) != 0);
    }

    void append(const Bits& other) { data_ += other.data_; }
    size_t size() const { return data_.size(); }
    const string& text() const { return data_; }

private:
    string data_;
};

using Symbols = unordered_map<string, uint64_t>;

// числа можно писать в десятичном, шестнадцатеричном и двоичном виде
uint64_t parse_numeric(string token, size_t line) {
    token.erase(remove(token.begin(), token.end(), '_'), token.end());
    if (token.empty()) throw AssemblyError(line, "expected a number");
    if (token[0] == '-') throw AssemblyError(line, "negative values are not supported yet");
    int base = 10;
    size_t start = 0;
    if (token.size() > 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        base = 16; start = 2;
    } else if (token.size() > 2 && token[0] == '0' && (token[1] == 'b' || token[1] == 'B')) {
        base = 2; start = 2;
    }
    if (start == token.size()) throw AssemblyError(line, "expected digits after the numeric prefix");
    const auto valid_digit = [base](char ch) {
        if (ch >= '0' && ch <= '9') return ch - '0' < base;
        if (ch >= 'a' && ch <= 'f') return base == 16;
        if (ch >= 'A' && ch <= 'F') return base == 16;
        return false;
    };
    if (!all_of(token.begin() + static_cast<ptrdiff_t>(start), token.end(), valid_digit))
        throw AssemblyError(line, "invalid number '" + token + "'");
    try {
        size_t used = 0;
        const auto value = stoull(token.substr(start), &used, base);
        if (used != token.size() - start) throw AssemblyError(line, "invalid number '" + token + "'");
        return value;
    } catch (const out_of_range&) {
        throw AssemblyError(line, "number does not fit in uint64: '" + token + "'");
    }
}

uint64_t evaluate(const string& expression, const Symbols& current,
                       const Symbols& previous, size_t line,
                       bool allow_unresolved) {
    const string token = trim(expression);
    if (is_identifier(token)) {
        if (const auto found = current.find(token); found != current.end()) return found->second;
        if (const auto found = previous.find(token); found != previous.end()) return found->second;
        if (allow_unresolved) return 0;
        throw AssemblyError(line, "unknown label '" + token + "'");
    }
    return parse_numeric(token, line);
}

unsigned minimal_bits(uint64_t value) {
    unsigned count = 1;
    while (value > 1) { value >>= 1; ++count; }
    return count;
}

void encode_variable_size(Bits& output, uint64_t value) {
    unsigned bytes = 1;
    uint64_t copy = value;
    while (copy > 0xFF && bytes < 8) { copy >>= 8; ++bytes; }
    output.append_uint(bytes - 1, 3);
    output.append_uint(value, bytes * 8);
}

void encode_integer(Bits& output, uint64_t value) {
    const unsigned count = minimal_bits(value);
    encode_variable_size(output, count);
    output.append_uint(value, count);
}

// классы регистров повторяют двухбитные значения из encoding.h виртуальной машины
enum class RegisterClass : uint8_t {
    Procedure = 0, Local = 1, Superlocal = 2, Global = 3
};

struct RegisterSelector {
    RegisterClass kind;
    uint8_t number;
};

RegisterSelector parse_register(const string& text, size_t line) {
    const string token = trim(text);
    if (token.size() < 2) throw AssemblyError(line, "expected a register such as g20");
    RegisterClass kind;
    switch (static_cast<char>(tolower(static_cast<unsigned char>(token[0])))) {
        case 'p': kind = RegisterClass::Procedure; break;
        case 'l': kind = RegisterClass::Local; break;
        case 's': kind = RegisterClass::Superlocal; break;
        case 'g': kind = RegisterClass::Global; break;
        default: throw AssemblyError(line, "unknown register class in '" + token + "'");
    }
    const auto number = parse_numeric(token.substr(1), line);
    if (number > 31) throw AssemblyError(line, "logical register number must be between 0 and 31");
    return {kind, static_cast<uint8_t>(number)};
}

void encode_register(Bits& output, const RegisterSelector& reg) {
    output.append_uint(static_cast<uint8_t>(reg.kind), 2);
    output.append_uint(reg.number, 5);
}

struct Address {
    enum class Mode { Immediate, Indirect, Direct, Foreign } mode = Mode::Direct;
    RegisterSelector reg{RegisterClass::Global, 0};
    uint64_t offset = 0;
    uint64_t immediate = 0;
    unsigned immediate_bits = 1;
    optional<pair<shared_ptr<Address>, shared_ptr<Address>>> foreign;
};

// здесь разбираются immediate, прямые, косвенные и foreign-адреса
Address parse_address(const string& original, const Symbols& current,
                      const Symbols& previous, size_t line,
                      bool allow_unresolved, bool allow_foreign = true) {
    string text = trim(original);
    if (text.empty()) throw AssemblyError(line, "expected an address");

    if (text[0] == '#') {
        string value_text = trim(text.substr(1));
        optional<unsigned> explicit_bits;
        if (const auto colon = find_top_level_last(value_text, ':')) {
            const auto bit_count = parse_numeric(value_text.substr(*colon + 1), line);
            if (bit_count == 0 || bit_count > 64)
                throw AssemblyError(line, "immediate size must be between 1 and 64 bits");
            explicit_bits = static_cast<unsigned>(bit_count);
            value_text = trim(value_text.substr(0, *colon));
        }
        const auto value = evaluate(value_text, current, previous, line, allow_unresolved);
        const unsigned bit_count = explicit_bits.value_or(minimal_bits(value));
        if (bit_count < 64 && value >= (uint64_t{1} << bit_count))
            throw AssemblyError(line, "value does not fit in the requested immediate size");
        Address address;
        address.mode = Address::Mode::Immediate;
        address.immediate = value;
        address.immediate_bits = bit_count;
        return address;
    }

    const string lowered = [&] {
        string result = text;
        transform(result.begin(), result.end(), result.begin(),
                       [](unsigned char ch) { return static_cast<char>(tolower(ch)); });
        return result;
    }();
    if (lowered.rfind("foreign(", 0) == 0 && text.back() == ')') {
        if (!allow_foreign) throw AssemblyError(line, "nested foreign addresses are not allowed by the VM format");
        vector<string> parts;
        try { parts = split_top_level(text.substr(8, text.size() - 9), ','); }
        catch (const runtime_error& error) { throw AssemblyError(line, error.what()); }
        if (parts.size() != 2) throw AssemblyError(line, "foreign requires two addresses");
        auto depth = make_shared<Address>(parse_address(parts[0], current, previous,
                                                              line, allow_unresolved, false));
        auto working = make_shared<Address>(parse_address(parts[1], current, previous,
                                                                line, allow_unresolved, false));
        Address address;
        address.mode = Address::Mode::Foreign;
        address.foreign = make_pair(move(depth), move(working));
        return address;
    }

    Address::Mode mode = Address::Mode::Direct;
    if (!text.empty() && text[0] == '*') {
        mode = Address::Mode::Indirect;
        text = trim(text.substr(1));
    }
    const auto open = text.find('[');
    const auto close = text.rfind(']');
    if (open == string::npos || close != text.size() - 1 || close <= open)
        throw AssemblyError(line, "address must look like g20[0], *g20[0], or foreign(...)");
    Address address;
    address.mode = mode;
    address.reg = parse_register(trim(text.substr(0, open)), line);
    address.offset = evaluate(text.substr(open + 1, close - open - 1),
                              current, previous, line, allow_unresolved);
    return address;
}

void encode_address(Bits& output, const Address& address) {
    switch (address.mode) {
        case Address::Mode::Immediate:
            output.append_uint(0, 2);
            encode_variable_size(output, address.immediate_bits);
            output.append_uint(address.immediate, address.immediate_bits);
            break;
        case Address::Mode::Indirect:
            output.append_uint(1, 2);
            encode_register(output, address.reg);
            encode_variable_size(output, address.offset);
            break;
        case Address::Mode::Direct:
            output.append_uint(2, 2);
            encode_register(output, address.reg);
            encode_variable_size(output, address.offset);
            break;
        case Address::Mode::Foreign:
            output.append_uint(3, 2);
            encode_address(output, *address.foreign->first);
            encode_address(output, *address.foreign->second);
            break;
    }
}

struct SourceOperand {
    Address address;
    optional<uint64_t> size;
};

SourceOperand parse_source_operand(const string& original, const Symbols& current,
                                   const Symbols& previous, size_t line,
                                   bool allow_unresolved) {
    string text = trim(original);
    if (!text.empty() && text[0] == '#') {
        return {parse_address(text, current, previous, line, allow_unresolved), nullopt};
    }
    const auto colon = find_top_level_last(text, ':');
    if (!colon) throw AssemblyError(line, "a register source requires a size, for example g20[0]:8");
    const auto size = evaluate(text.substr(*colon + 1), current, previous, line, allow_unresolved);
    return {parse_address(text.substr(0, *colon), current, previous, line, allow_unresolved), size};
}

void encode_source(Bits& output, const SourceOperand& source) {
    encode_address(output, source.address);
    if (source.address.mode != Address::Mode::Immediate) encode_variable_size(output, *source.size);
}

Address parse_destination(const string& text, const Symbols& current,
                          const Symbols& previous, size_t line,
                          bool allow_unresolved) {
    Address result = parse_address(text, current, previous, line, allow_unresolved);
    if (result.mode == Address::Mode::Immediate)
        throw AssemblyError(line, "immediate cannot be used as a destination");
    return result;
}

void require_arguments(const Statement& statement, size_t wanted) {
    if (statement.arguments.size() != wanted) {
        throw AssemblyError(statement.line, "command " + statement.operation + " expects " +
            to_string(wanted) + " operand(s), got " +
            to_string(statement.arguments.size()));
    }
}

const unordered_map<string, unsigned> operation_codes = {
    {"ADD", 0}, {"SUB", 1}, {"MUL", 2}, {"DIV", 3}, {"MOD", 4},
    {"POW", 5}, {"BAND", 6}, {"BOR", 7}, {"EQ", 8}, {"NE", 9},
    {"GT", 10}, {"GE", 11}, {"LT", 12}, {"LE", 13},
    {"LAND", 14}, {"LOR", 15}, {"LNOT", 22}, {"BNOT", 23}
};

// каждая ветка добавляет код команды, а затем операнды в формате виртуальной машины
Bits encode_statement(const Statement& statement, const Symbols& current,
                      const Symbols& previous, bool allow_unresolved) {
    Bits output;
    const auto& op = statement.operation;
    if (op.empty()) return output;

    if (op == ".BITS") {
        require_arguments(statement, 1);
        string bits = statement.arguments[0];
        bits.erase(remove_if(bits.begin(), bits.end(), [](unsigned char ch) {
            return isspace(ch) || ch == '_';
        }), bits.end());
        try { output.append_text(bits); }
        catch (const runtime_error& error) { throw AssemblyError(statement.line, error.what()); }
        return output;
    }
    if (op == ".ZERO" || op == ".ZEROS") {
        require_arguments(statement, 1);
        const auto count = evaluate(statement.arguments[0], current, previous,
                                    statement.line, allow_unresolved);
        if (count > 10'000'000) throw AssemblyError(statement.line, ".zeros value is too large");
        output.append_text(string(static_cast<size_t>(count), '0'));
        return output;
    }

    if (op == "READ") {
        require_arguments(statement, 1); output.append_text("0000");
        encode_integer(output, evaluate(statement.arguments[0], current, previous,
                                        statement.line, allow_unresolved));
    } else if (op == "WRITE") {
        require_arguments(statement, 1); output.append_text("0001");
        encode_integer(output, evaluate(statement.arguments[0], current, previous,
                                        statement.line, allow_unresolved));
    } else if (op == "IF") {
        require_arguments(statement, 1); output.append_text("0010");
        encode_address(output, parse_address(statement.arguments[0], current, previous,
                                             statement.line, allow_unresolved));
    } else if (op == "SELECT") {
        require_arguments(statement, 1); output.append_text("0011");
        const auto bit = evaluate(statement.arguments[0], current, previous,
                                  statement.line, allow_unresolved);
        if (bit > 1) throw AssemblyError(statement.line, "SELECT accepts only 0 or 1");
        output.append_bit(bit != 0);
    } else if (op == "COMPUTE") {
        if (statement.arguments.empty()) throw AssemblyError(statement.line, "COMPUTE requires an operation name");
        const auto name = upper(statement.arguments[0]);
        const auto found = operation_codes.find(name);
        if (found == operation_codes.end()) throw AssemblyError(statement.line, "unknown COMPUTE operation '" + name + "'");
        const bool binary = found->second < 16;
        require_arguments(statement, binary ? 4 : 3);
        output.append_text("0100"); output.append_uint(found->second, 5);
        encode_source(output, parse_source_operand(statement.arguments[1], current, previous,
                                                   statement.line, allow_unresolved));
        if (binary) encode_source(output, parse_source_operand(statement.arguments[2], current, previous,
                                                               statement.line, allow_unresolved));
        const size_t destination_index = binary ? 3 : 2;
        encode_address(output, parse_destination(statement.arguments[destination_index], current,
                                                 previous, statement.line, allow_unresolved));
    } else if (op == "COPY") {
        require_arguments(statement, 2); output.append_text("0101");
        encode_source(output, parse_source_operand(statement.arguments[0], current, previous,
                                                   statement.line, allow_unresolved));
        encode_address(output, parse_destination(statement.arguments[1], current, previous,
                                                 statement.line, allow_unresolved));
    } else if (op == "CALL_PROC") {
        require_arguments(statement, 1); output.append_text("0110");
        encode_address(output, parse_destination(statement.arguments[0], current, previous,
                                                 statement.line, allow_unresolved));
    } else if (op == "CALL_NETWORK") {
        require_arguments(statement, 1); output.append_text("0111");
        encode_address(output, parse_destination(statement.arguments[0], current, previous,
                                                 statement.line, allow_unresolved));
    } else if (op == "CALL_BOTH") {
        require_arguments(statement, 2); output.append_text("1000");
        encode_address(output, parse_destination(statement.arguments[0], current, previous,
                                                 statement.line, allow_unresolved));
        encode_address(output, parse_destination(statement.arguments[1], current, previous,
                                                 statement.line, allow_unresolved));
    } else if (op == "RETURN") {
        require_arguments(statement, 1); output.append_text("1001");
        encode_source(output, parse_source_operand(statement.arguments[0], current, previous,
                                                   statement.line, allow_unresolved));
    } else if (op == "JUMP") {
        require_arguments(statement, 1); output.append_text("1010");
        string operand = trim(statement.arguments[0]);
        if (is_identifier(operand)) operand = "#" + operand;
        encode_source(output, parse_source_operand(operand, current, previous,
                                                   statement.line, allow_unresolved));
    } else if (op == "EXIT" || op == "END") {
        require_arguments(statement, 0); output.append_text("1011");
    } else if (op == "RESIZE") {
        require_arguments(statement, 2); output.append_text("1100");
        encode_register(output, parse_register(statement.arguments[0], statement.line));
        encode_source(output, parse_source_operand(statement.arguments[1], current, previous,
                                                   statement.line, allow_unresolved));
    } else if (op == "GET_SIZE") {
        require_arguments(statement, 2); output.append_text("1101");
        encode_register(output, parse_register(statement.arguments[0], statement.line));
        encode_address(output, parse_destination(statement.arguments[1], current, previous,
                                                 statement.line, allow_unresolved));
    } else {
        throw AssemblyError(statement.line, "unknown command '" + statement.operation + "'");
    }
    return output;
}

struct AssemblyResult {
    Bits bits;
    Symbols labels;
    vector<pair<size_t, size_t>> ranges;
};

// проходы повторяются, пока битовые позиции всех меток не перестанут меняться
AssemblyResult assemble(const vector<Statement>& statements) {
    Symbols labels;
    for (int pass = 0; pass < 64; ++pass) {
        Symbols next;
        size_t position = 0;
        for (const auto& statement : statements) {
            if (!statement.label.empty()) next[statement.label] = position;
            position += encode_statement(statement, next, labels, true).size();
        }
        if (next == labels) {
            Bits final_bits;
            vector<pair<size_t, size_t>> ranges;
            for (const auto& statement : statements) {
                const size_t start = final_bits.size();
                final_bits.append(encode_statement(statement, labels, labels, false));
                ranges.emplace_back(start, final_bits.size());
            }
            return {move(final_bits), move(labels), move(ranges)};
        }
        labels = move(next);
    }
    throw runtime_error("label positions did not converge after 64 passes");
}

// последний неполный байт дополняется нулями справа, как ожидает загрузчик .ubc
void write_binary(const filesystem::path& path, const Bits& bits) {
    ofstream output(path, ios::binary);
    if (!output) throw runtime_error("cannot open output file: " + path.string());
    for (size_t index = 0; index < bits.size(); index += 8) {
        uint8_t byte = 0;
        for (size_t bit = 0; bit < 8; ++bit) {
            byte <<= 1;
            if (index + bit < bits.size() && bits.text()[index + bit] == '1') byte |= 1;
        }
        output.put(static_cast<char>(byte));
    }
    if (!output) throw runtime_error("failed to write output file: " + path.string());
}

void write_listing(const filesystem::path& path,
                   const vector<Statement>& statements,
                   const AssemblyResult& result) {
    ofstream output(path);
    if (!output) throw runtime_error("cannot open listing file: " + path.string());
    output << "UBCM assembler listing\n";
    output << "significant bits: " << result.bits.size() << "\n";
    output << "file bytes: " << (result.bits.size() + 7) / 8 << "\n\n";
    for (size_t index = 0; index < statements.size(); ++index) {
        const auto [start, end] = result.ranges[index];
        output << setw(8) << start << "  ";
        const auto length = end - start;
        if (length <= 72) output << result.bits.text().substr(start, length);
        else output << result.bits.text().substr(start, 69) << "...";
        output << "\n          " << statements[index].source << "\n";
    }
    if (!result.labels.empty()) {
        map<string, uint64_t> sorted(result.labels.begin(), result.labels.end());
        output << "\nlabels (bit offsets):\n";
        for (const auto& [name, position] : sorted)
            output << "  " << setw(24) << left << name << right << position << "\n";
    }
}

void print_usage() {
    cout <<
        "UBCM assembler\n"
        "Usage: ubcm-as [options] input.asm\n\n"
        "Options:\n"
        "  -o, --output FILE    output .ubc file\n"
        "  -l, --listing FILE   write offsets and encoded bits\n"
        "  --dump-bits          print significant bits to stdout\n"
        "  -h, --help           show this help\n";
}

} // безымянное пространство имён

int main(int argc, char** argv) {
    try {
        filesystem::path input_path;
        filesystem::path output_path;
        optional<filesystem::path> listing_path;
        bool dump_bits = false;

        for (int index = 1; index < argc; ++index) {
            const string argument = argv[index];
            if (argument == "-h" || argument == "--help") {
                print_usage(); return 0;
            } else if (argument == "--dump-bits") {
                dump_bits = true;
            } else if (argument == "-o" || argument == "--output") {
                if (++index >= argc) throw runtime_error(argument + " requires a file name");
                output_path = argv[index];
            } else if (argument == "-l" || argument == "--listing") {
                if (++index >= argc) throw runtime_error(argument + " requires a file name");
                listing_path = filesystem::path(argv[index]);
            } else if (!argument.empty() && argument[0] == '-') {
                throw runtime_error("unknown option: " + argument);
            } else if (input_path.empty()) {
                input_path = argument;
            } else {
                throw runtime_error("only one input file may be provided");
            }
        }
        if (input_path.empty()) { print_usage(); return 2; }
        if (output_path.empty()) { output_path = input_path; output_path.replace_extension(".ubc"); }

        ifstream input(input_path);
        if (!input) throw runtime_error("cannot open input file: " + input_path.string());
        const auto statements = parse_source(input);
        const auto result = assemble(statements);
        write_binary(output_path, result.bits);
        if (listing_path) write_listing(*listing_path, statements, result);
        if (dump_bits) cout << result.bits.text() << '\n';
        cout << "OK: " << result.bits.size() << " significant bits, "
                  << (result.bits.size() + 7) / 8 << " bytes -> "
                  << output_path.string() << '\n';
        return 0;
    } catch (const AssemblyError& error) {
        cerr << "assembly error at line " << error.line << ": " << error.what() << '\n';
        return 1;
    } catch (const exception& error) {
        cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
