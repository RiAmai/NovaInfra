#pragma once

#include <novainfra/config/export.h>
#include <novainfra/core/macros.h>
#include <novainfra/core/namespace.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {

class NOVAINFRA_CONFIG_API Value
{
public:
    using Array = std::vector<Value>;
    // Transparent comparator: lookups by std::string_view do not allocate.
    using Object = std::map<std::string, Value, std::less<>>;
    using Storage =
        std::variant<std::monostate, bool, std::int64_t, std::uint64_t, double, std::string, Array, Object>;

    enum class Type {
        NULL_VALUE,
        BOOLEAN,
        SIGNED_INTEGER,
        UNSIGNED_INTEGER,
        FLOATING,
        STRING,
        ARRAY,
        OBJECT
    };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool value) : storage_(value) {}
    Value(std::int64_t value) : storage_(value) {}
    Value(std::uint64_t value) : storage_(value) {}
    Value(double value) : storage_(value) {}
    Value(const char *value) : storage_(std::string(value)) {}
    Value(std::string value) : storage_(std::move(value)) {}
    Value(Array value) : storage_(std::move(value)) {}
    Value(Object value) : storage_(std::move(value)) {}

    Type type() const NOVAINFRA_NOEXCEPT;
    bool isScalar() const NOVAINFRA_NOEXCEPT;
    const Storage &storage() const NOVAINFRA_NOEXCEPT { return storage_; }
    Storage &storage() NOVAINFRA_NOEXCEPT { return storage_; }

    // Paths are '.'-separated object keys; empty segments are skipped.
    const Value *find(std::string_view path) const NOVAINFRA_NOEXCEPT;
    Value *find(std::string_view path) NOVAINFRA_NOEXCEPT;
    const Value &at(std::string_view path) const;
    Value &operator[](std::string_view path);
    void merge(const Value &overlay);
    // JSON-like text. By default every string is replaced with "<redacted>"; pass
    // false for the original text. Value has no secret metadata, so numbers and
    // booleans are never masked here: use Snapshot::dump() for schema secrets.
    std::string toString(bool redact = true) const;

private:
    Storage storage_;
};

}  // namespace config
NOVAINFRA_NAMESPACE_END
