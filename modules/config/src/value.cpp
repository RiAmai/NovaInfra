#include <novainfra/config/value.h>

#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {

namespace {
// Calls visit(segment, last) for each nonempty '.'-separated segment of path,
// stopping early when visit returns false. Does not allocate.
template <typename Visit>
void forEachSegment(std::string_view path, Visit visit)
{
    while (!path.empty()) {
        const auto end = path.find('.');
        const auto segment = path.substr(0, end);
        path.remove_prefix(end == std::string_view::npos ? path.size() : end + 1);
        if (segment.empty())
            continue;
        bool last = true;
        for (const char c : path)
            if (c != '.') {
                last = false;
                break;
            }
        if (!visit(segment, last))
            return;
    }
}

void quote(std::ostringstream &out, const std::string &text)
{
    static constexpr char hex[] = "0123456789abcdef";
    out << '"';
    for (unsigned char c : text) {
        switch (c) {
            case '"':
                out << "\\\"";
                break;
            case '\\':
                out << "\\\\";
                break;
            case '\b':
                out << "\\b";
                break;
            case '\f':
                out << "\\f";
                break;
            case '\n':
                out << "\\n";
                break;
            case '\r':
                out << "\\r";
                break;
            case '\t':
                out << "\\t";
                break;
            default:
                if (c < 0x20)
                    out << "\\u00" << hex[c >> 4] << hex[c & 15];
                else
                    out << static_cast<char>(c);
        }
    }
    out << '"';
}

void dumpValue(std::ostringstream &out, const Value &value, bool redact)
{
    if (std::holds_alternative<std::monostate>(value.storage()))
        out << "null";
    else if (const auto bp = std::get_if<bool>(&value.storage()))
        out << (*bp ? "true" : "false");
    else if (const auto ip = std::get_if<std::int64_t>(&value.storage()))
        out << *ip;
    else if (const auto up = std::get_if<std::uint64_t>(&value.storage()))
        out << *up;
    else if (const auto dp = std::get_if<double>(&value.storage()))
        out << *dp;
    else if (const auto sp = std::get_if<std::string>(&value.storage())) {
        if (redact)
            out << "\"<redacted>\"";
        else
            quote(out, *sp);
    } else if (const auto p = std::get_if<Value::Array>(&value.storage())) {
        out << '[';
        for (std::size_t i = 0; i < p->size(); ++i) {
            if (i)
                out << ',';
            dumpValue(out, (*p)[i], redact);
        }
        out << ']';
    } else {
        const auto &object = std::get<Value::Object>(value.storage());
        out << '{';
        bool first = true;
        for (const auto &item : object) {
            if (!first)
                out << ',';
            first = false;
            quote(out, item.first);
            out << ':';
            dumpValue(out, item.second, redact);
        }
        out << '}';
    }
}
}  // namespace

Value::Type Value::type() const NOVAINFRA_NOEXCEPT
{
    switch (storage_.index()) {
        case 1:
            return Type::BOOLEAN;
        case 2:
            return Type::SIGNED_INTEGER;
        case 3:
            return Type::UNSIGNED_INTEGER;
        case 4:
            return Type::FLOATING;
        case 5:
            return Type::STRING;
        case 6:
            return Type::ARRAY;
        case 7:
            return Type::OBJECT;
        default:
            return Type::NULL_VALUE;
    }
}

bool Value::isScalar() const NOVAINFRA_NOEXCEPT
{
    return type() != Type::ARRAY && type() != Type::OBJECT;
}

const Value *Value::find(std::string_view path) const NOVAINFRA_NOEXCEPT
{
    const Value *current = this;
    forEachSegment(path, [&](std::string_view segment, bool) {
        const auto object = std::get_if<Object>(&current->storage_);
        const auto found = object ? object->find(segment) : Object::const_iterator{};
        current = object && found != object->end() ? &found->second : nullptr;
        return current != nullptr;
    });
    return current;
}

Value *Value::find(std::string_view path) NOVAINFRA_NOEXCEPT
{
    return const_cast<Value *>(static_cast<const Value &>(*this).find(path));
}

const Value &Value::at(std::string_view path) const
{
    const auto *value = find(path);
    static const Value empty;
    return value ? *value : empty;
}

Value &Value::operator[](std::string_view path)
{
    if (!std::holds_alternative<Object>(storage_))
        storage_ = Object{};
    Value *current = this;
    forEachSegment(path, [&](std::string_view segment, bool last) {
        auto &object = std::get<Object>(current->storage_);
        auto found = object.find(segment);
        if (found == object.end())
            found = object.emplace(std::string(segment), Value{}).first;
        current = &found->second;
        if (!last && !std::holds_alternative<Object>(current->storage_))
            current->storage_ = Object{};
        return true;
    });
    return *current;
}

void Value::merge(const Value &overlay)
{
    if (auto base = std::get_if<Object>(&storage_)) {
        if (const auto incoming = std::get_if<Object>(&overlay.storage_)) {
            for (const auto &entry : *incoming) {
                auto it = base->find(entry.first);
                if (it == base->end())
                    base->emplace(entry.first, entry.second);
                else
                    it->second.merge(entry.second);
            }
            return;
        }
    }
    storage_ = overlay.storage_;
}

std::string Value::toString(bool redact) const
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    dumpValue(out, *this, redact);
    return out.str();
}

}  // namespace config
NOVAINFRA_NAMESPACE_END
