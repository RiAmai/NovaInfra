#include <novainfra/config/config_manager.h>

#include "environment.h"

#define TOML_EXCEPTIONS 0
#include <toml++/toml.hpp>

#include <novainfra/core/macros.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <locale>
#include <map>
#include <mutex>
#include <sstream>
#include <string_view>
#include <unordered_map>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {

namespace {
Diagnostic diagnostic(ErrorCode code, const std::string &source, const std::string &message,
                      const std::string &key = {})
{
    return Diagnostic{Severity::ERROR, code, key, source, 0, 0, message};
}

std::string joinPath(const std::string &prefix, std::string_view part)
{
    std::string path;
    path.reserve(prefix.size() + 1 + part.size());
    if (!prefix.empty())
        path.append(prefix).push_back('.');
    path.append(part.data(), part.size());
    return path;
}

// A configuration path is one or more nonempty segments separated by '.'.
bool validPath(std::string_view path)
{
    return !path.empty() && path.front() != '.' && path.back() != '.' &&
           path.find("..") == std::string_view::npos;
}

// Converts a parsed TOML table into a Value tree. A quoted key containing '.'
// ("server.port" = 1) addresses the same path as server.port, because Value paths
// cannot tell them apart; it is expanded, and defining one path both ways is a
// DUPLICATE_KEY error instead of one spelling silently shadowing the other.
class TomlConverter
{
public:
    TomlConverter(const std::string &source, Error &error) : source_(source), error_(error) {}

    Value convert(const toml::node &node, const std::string &path)
    {
        if (node.is_boolean())
            return Value(*node.value<bool>());
        if (node.is_integer())
            return Value(*node.value<std::int64_t>());
        if (node.is_floating_point())
            return Value(*node.value<double>());
        if (node.is_string())
            return Value(*node.value<std::string>());
        // Value has no date/time type; keep the RFC 3339 text (declare such keys as strings).
        if (const auto date = node.as_date())
            return text(date->get());
        if (const auto time = node.as_time())
            return text(time->get());
        if (const auto dateTime = node.as_date_time())
            return text(dateTime->get());
        if (const auto array = node.as_array()) {
            Value::Array result;
            result.reserve(array->size());
            for (const auto &item : *array)
                result.push_back(convert(item, path));
            return Value(std::move(result));
        }
        if (const auto table = node.as_table()) {
            Value::Object result;
            for (const auto &[key, item] : *table)
                insert(result, path, key.str(), key.source(), item);
            return Value(std::move(result));
        }
        return Value{};
    }

private:
    template <typename T>
    static Value text(const T &value)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << value;
        return Value(out.str());
    }

    void report(ErrorCode code, const std::string &key, const toml::source_region &where, const char *message)
    {
        error_.diagnostics.push_back(
            {Severity::ERROR, code, key, source_, where.begin.line, where.begin.column, message});
    }

    void insert(Value::Object &target, const std::string &parent, std::string_view key,
                const toml::source_region &where, const toml::node &item)
    {
        const auto path = joinPath(parent, key);
        if (!validPath(key)) {
            report(ErrorCode::INVALID_VALUE, path, where,
                   "configuration key must not be empty or contain empty path segments");
            return;
        }
        auto *current = &target;
        auto currentPath = parent;
        for (auto dot = key.find('.'); dot != std::string_view::npos; dot = key.find('.')) {
            const auto segment = key.substr(0, dot);
            key.remove_prefix(dot + 1);
            currentPath = joinPath(currentPath, segment);
            auto it = current->find(segment);
            if (it == current->end())
                it = current->emplace(std::string(segment), Value(Value::Object{})).first;
            current = std::get_if<Value::Object>(&it->second.storage());
            if (!current) {
                report(ErrorCode::DUPLICATE_KEY, currentPath, where, "configuration key is defined more than once");
                return;
            }
        }
        merge(*current, std::string(key), convert(item, path), path, where);
    }

    void merge(Value::Object &target, std::string name, Value value, const std::string &path,
               const toml::source_region &where)
    {
        const auto it = target.find(name);
        if (it == target.end()) {
            target.emplace(std::move(name), std::move(value));
            return;
        }
        const auto existing = std::get_if<Value::Object>(&it->second.storage());
        const auto incoming = std::get_if<Value::Object>(&value.storage());
        if (!existing || !incoming) {
            report(ErrorCode::DUPLICATE_KEY, path, where, "configuration key is defined more than once");
            return;
        }
        for (auto &entry : *incoming)
            merge(*existing, entry.first, std::move(entry.second), joinPath(path, entry.first), where);
    }

    const std::string &source_;
    Error &error_;
};

Result<Value> readToml(const FileSpec &file)
{
    const auto path = file.path.string();
    std::error_code ec;
    const auto status = std::filesystem::status(file.path, ec);
    if (status.type() == std::filesystem::file_type::not_found ||
        ec == std::errc::no_such_file_or_directory) {
        if (!file.required)
            return Value(Value::Object{});
        return Error(diagnostic(ErrorCode::FILE_NOT_FOUND, path, "configuration file does not exist"));
    }
    if (ec || !std::filesystem::is_regular_file(status))
        return Error(
            diagnostic(ErrorCode::FILE_READ, path, "configuration file is not a readable regular file"));
    std::ifstream stream(file.path);
    if (!stream)
        return Error(diagnostic(ErrorCode::FILE_READ, path, "configuration file could not be opened"));
    auto parsed = toml::parse(stream, path);
    if (stream.bad())
        return Error(diagnostic(ErrorCode::FILE_READ, path, "configuration file could not be read"));
    if (!parsed) {
        const auto &err = parsed.error();
        auto item = diagnostic(ErrorCode::PARSE, path, std::string(err.description()));
        item.line = err.source().begin.line;
        item.column = err.source().begin.column;
        return Error(std::move(item));
    }
    Error error;
    auto root = TomlConverter(path, error).convert(parsed.table(), {});
    return error.empty() ? Result<Value>(std::move(root)) : Result<Value>(std::move(error));
}

std::string lowerCase(std::string_view text)
{
    std::string result;
    result.reserve(text.size());
    for (const unsigned char c : text)
        result.push_back(static_cast<char>(std::tolower(c)));
    return result;
}

// APP_DATABASE__POOL_SIZE -> database.pool_size: "__" separates levels, a single
// '_' stays part of the key, and names are matched in lower case.
std::string environmentKey(std::string_view name)
{
    std::string key;
    key.reserve(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name[i] == '_' && i + 1 < name.size() && name[i + 1] == '_') {
            key.push_back('.');
            ++i;
        } else
            key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(name[i]))));
    }
    return key;
}

std::string unknownVariableMessage(std::string_view suffix, const std::string &prefix, const Schema &schema)
{
    std::string message = "no schema key matches this variable; ignored";
    // 0.1 mapped every '_' to a level separator. Point users of that spelling to the new one.
    auto legacy = lowerCase(suffix);
    std::replace(legacy.begin(), legacy.end(), '_', '.');
    if (validPath(legacy) && schema.knows(legacy)) {
        std::string name = prefix;
        for (const char c : legacy)
            name += c == '.' ? std::string("__")
                             : std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        message += " (levels are separated by \"__\"; did you mean " + name + "?)";
    }
    return message;
}

// Variables that carry the prefix but match no schema key are skipped with a
// warning: platforms add such variables on their own (Kubernetes service links
// such as APP_PORT=tcp://...), and they must not break load() or reload().
// Diagnostics never contain a variable's value.
Result<Value> readEnvironment(const std::vector<std::string> &environment, const std::string &prefix,
                              const Schema &schema, std::vector<Diagnostic> &warnings)
{
    Value root(Value::Object{});
    if (prefix.empty())
        return root;
    Error error;
    std::map<std::string, std::string, std::less<>> names;  // configuration key -> variable name
    for (const auto &entry : environment) {
        const auto separator = entry.find('=');
        if (separator == std::string::npos || separator < prefix.size() ||
            entry.compare(0, prefix.size(), prefix) != 0)
            continue;
        const auto name = entry.substr(0, separator);
        const auto suffix = std::string_view(name).substr(prefix.size());
        const auto key = environmentKey(suffix);
        const auto source = "environment variable " + name;
        if (!validPath(key)) {
            warnings.push_back({Severity::WARNING, ErrorCode::INVALID_VALUE, key, source, 0, 0,
                                "variable name does not map to a configuration key; ignored"});
            continue;
        }
        if (!schema.knows(key)) {
            warnings.push_back({Severity::WARNING, ErrorCode::UNKNOWN_KEY, key, source, 0, 0,
                                unknownVariableMessage(suffix, prefix, schema)});
            continue;
        }
        const auto inserted = names.emplace(key, name);
        if (!inserted.second) {
            error.diagnostics.push_back({Severity::ERROR, ErrorCode::DUPLICATE_KEY, key, source, 0, 0,
                                         "also set by environment variable " + inserted.first->second});
            continue;
        }
        auto parsed = schema.parse(key, entry.substr(separator + 1));
        if (!parsed) {
            for (auto item : parsed.error().diagnostics) {
                item.source = source;
                error.diagnostics.push_back(std::move(item));
            }
        } else
            root[key] = std::move(parsed.value());
    }
    // environ has no defined order, so a key and one of its children (possible under a
    // Value field or an allowUnknown() prefix) cannot be layered deterministically.
    for (const auto &[key, name] : names)
        for (auto dot = key.find('.'); dot != std::string::npos; dot = key.find('.', dot + 1))
            if (const auto parent = names.find(std::string_view(key).substr(0, dot)); parent != names.end())
                error.diagnostics.push_back({Severity::ERROR, ErrorCode::DUPLICATE_KEY, key,
                                             "environment variable " + name, 0, 0,
                                             "overlaps environment variable " + parent->second});
    return error.empty() ? Result<Value>(std::move(root)) : Result<Value>(std::move(error));
}

void appendDiagnostics(Error &error, const Error &source, const char *where)
{
    for (auto item : source.diagnostics) {
        item.source = where;
        error.diagnostics.push_back(std::move(item));
    }
}

Result<Value> readCommandLine(int argc, const char *const *argv, const Schema &schema)
{
    Value root(Value::Object{});
    Error error;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i] ? argv[i] : "");
        if (arg == "--")
            break;
        if (arg == "--set") {
            if (i + 1 >= argc) {
                error.diagnostics.push_back(
                    diagnostic(ErrorCode::INVALID_COMMAND_LINE, "command line", "--set requires key=value"));
                break;
            }
            ++i;
            arg = argv[i] ? argv[i] : "";
        } else if (arg.rfind("--", 0) == 0) {
            arg.erase(0, 2);
            if (arg.rfind("no-", 0) == 0) {
                const auto key = arg.substr(3);
                if (!validPath(key)) {
                    error.diagnostics.push_back(diagnostic(ErrorCode::INVALID_COMMAND_LINE, "command line",
                                                           "invalid configuration path in --no- option", key));
                    continue;
                }
                auto parsed = schema.parse(key, "false");
                if (!parsed)
                    appendDiagnostics(error, parsed.error(), "command line");
                else
                    root[key] = std::move(parsed.value());
                continue;
            }
        } else
            continue;
        const auto equal = arg.find('=');
        if (equal == std::string::npos || equal == 0)
            error.diagnostics.push_back(
                diagnostic(ErrorCode::INVALID_COMMAND_LINE, "command line", "expected --key=value"));
        else {
            const auto key = arg.substr(0, equal);
            if (!validPath(key)) {
                error.diagnostics.push_back(diagnostic(ErrorCode::INVALID_COMMAND_LINE, "command line",
                                                       "invalid configuration path", key));
                continue;
            }
            auto parsed = schema.parse(key, arg.substr(equal + 1));
            if (!parsed)
                appendDiagnostics(error, parsed.error(), "command line");
            else
                root[key] = std::move(parsed.value());
        }
    }
    return error.empty() ? Result<Value>(std::move(root)) : Result<Value>(std::move(error));
}

// Modification time and size: the size also catches a rewrite within one
// timestamp tick on file systems with coarse modification times.
struct FileState {
    std::filesystem::file_time_type time;
    std::uintmax_t size = 0;
    bool operator==(const FileState &other) const { return time == other.time && size == other.size; }
};
using FileStates = std::unordered_map<std::string, FileState>;

FileStates fileStates(const std::vector<FileSpec> &files)
{
    FileStates result;
    for (const auto &file : files) {
        std::error_code ec;
        auto &state = result[file.path.string()];
        state.time = std::filesystem::last_write_time(file.path, ec);
        state.size = std::filesystem::file_size(file.path, ec);
    }
    return result;
}
}  // namespace

struct ConfigManager::Impl {
    Schema schema;
    std::vector<FileSpec> files;
    std::string envPrefix;
    // Prefixed variables as of the last load()/reload(); guarded by reloadMutex.
    // The watcher reuses them instead of reading environ, which would race with
    // setenv() on application threads.
    std::vector<std::string> environment;
    int argc = 0;
    std::vector<std::string> argvStorage;
    std::mutex reloadMutex;
    mutable std::mutex watchMutex;
    std::condition_variable wake;
    std::shared_ptr<const Snapshot> current = std::make_shared<const Snapshot>();
    std::atomic<bool> watching{false};
    bool workerRunning = false;
    bool stopRequested = false;
    bool joining = false;
    std::thread::id workerId;
    std::thread watcher;
    WatchOptions watchOptions;
    ChangeCallback callback;
    std::exception_ptr failure;
    FileStates states;

    ~Impl() { stop(); }
    void stop()
    {
        std::unique_lock<std::mutex> lock(watchMutex);
        stopRequested = true;
        watching.store(false);
        wake.notify_all();
        if (joining) {
            if (workerId == std::this_thread::get_id())
                return;
            wake.wait(lock, [this] { return !joining; });
            // The completed join satisfies this stop; watcher may now belong to a restart.
            return;
        }
        if (!watcher.joinable()) {
            // If the watcher was detached by a re-entrant stopWatching() inside
            // its own callback, external callers (including ~ConfigManager) must
            // still wait until the callback and worker loop finish.
            if (workerRunning && workerId != std::this_thread::get_id()) {
                wake.wait(lock, [this] { return !workerRunning; });
            }
            return;
        }
        if (watcher.get_id() == std::this_thread::get_id()) {
            watcher.detach();
            return;
        }
        joining = true;
        auto thread = std::move(watcher);
        lock.unlock();
        thread.join();
        lock.lock();
        joining = false;
        wake.notify_all();
    }
};

ConfigManager::ConfigManager() : impl_(std::make_shared<Impl>()) {}
ConfigManager &ConfigManager::operator=(ConfigManager &&other) NOVAINFRA_NOEXCEPT
{
    if (this != &other) {
        if (impl_)
            impl_->stop();
        impl_ = std::move(other.impl_);
    }
    return *this;
}
ConfigManager::~ConfigManager()
{
    if (impl_)
        impl_->stop();
}

Result<Snapshot> ConfigManager::buildSnapshot(ConfigManager::Impl &impl)
{
    std::vector<Diagnostic> warnings;
    // Warnings explain many errors (an ignored variable leaves a required key
    // missing), so a failed build reports them after its errors.
    const auto fail = [&warnings](Error error) {
        error.diagnostics.insert(error.diagnostics.end(), warnings.begin(), warnings.end());
        return Result<Snapshot>(std::move(error));
    };
    Value root(Value::Object{});
    for (const auto &file : impl.files) {
        auto result = readToml(file);
        if (!result)
            return fail(result.error());
        root.merge(result.value());
    }
    auto environment = readEnvironment(impl.environment, impl.envPrefix, impl.schema, warnings);
    if (!environment)
        return fail(environment.error());
    root.merge(environment.value());
    if (impl.argc > 0) {
        std::vector<const char *> pointers;
        pointers.reserve(impl.argvStorage.size());
        for (const auto &arg : impl.argvStorage)
            pointers.push_back(arg.c_str());
        auto commandLine = readCommandLine(impl.argc, pointers.data(), impl.schema);
        if (!commandLine)
            return fail(commandLine.error());
        root.merge(commandLine.value());
    }
    auto validation = impl.schema.validate(root);
    if (!validation)
        return fail(validation.error());
    std::vector<std::string> secrets;
    for (const auto &field : impl.schema.fields_)
        if (field.secret)
            secrets.push_back(field.path);
    return Snapshot(std::move(root), std::move(secrets), std::move(warnings));
}

Result<ConfigManager> ConfigManager::load(Schema schema, std::vector<FileSpec> files, std::string envPrefix,
                                          int argc, const char *const *argv)
{
    auto impl = std::make_shared<Impl>();
    impl->schema = std::move(schema);
    impl->files = std::move(files);
    impl->envPrefix = std::move(envPrefix);
    impl->environment = detail::currentEnvironment(impl->envPrefix);
    impl->argc = argv && argc > 0 ? argc : 0;
    if (impl->argc > 0)
        for (int i = 0; i < impl->argc; ++i)
            impl->argvStorage.emplace_back(argv[i] ? argv[i] : "");
    auto snapshot = buildSnapshot(*impl);
    if (!snapshot)
        return snapshot.error();
    std::atomic_store(&impl->current, std::make_shared<const Snapshot>(std::move(snapshot.value())));
    return ConfigManager(std::move(impl));
}

Result<void> ConfigManager::reload()
{
    if (!impl_)
        return Error(diagnostic(ErrorCode::RELOAD_FAILED, "manager", "configuration manager is empty"));
    std::lock_guard<std::mutex> lock(impl_->reloadMutex);
    auto previousEnvironment = std::move(impl_->environment);
    impl_->environment = detail::currentEnvironment(impl_->envPrefix);
    auto built = buildSnapshot(*impl_);
    if (!built) {
        impl_->environment = std::move(previousEnvironment);
        return built.error();
    }
    std::atomic_store(&impl_->current, std::make_shared<const Snapshot>(std::move(built.value())));
    return {};
}

Snapshot ConfigManager::snapshot() const
{
    return impl_ ? *std::atomic_load(&impl_->current) : Snapshot{};
}

Result<void> ConfigManager::startWatching(WatchOptions options, ChangeCallback callback)
{
    if (!impl_)
        return Error(diagnostic(ErrorCode::RELOAD_FAILED, "manager", "configuration manager is empty"));
    if (options.interval <= std::chrono::milliseconds::zero() ||
        options.debounce < std::chrono::milliseconds::zero())
        return Error(diagnostic(ErrorCode::INVALID_VALUE, "watch options",
                                "interval must be positive and debounce nonnegative"));
    std::unique_lock<std::mutex> startLock(impl_->watchMutex);
    if (impl_->joining)
        return Error(diagnostic(ErrorCode::RELOAD_FAILED, "manager", "previous watcher is still stopping"));
    if (impl_->workerRunning)
        return impl_->watching.load() ? Result<void>()
                                      : Result<void>(Error(diagnostic(ErrorCode::RELOAD_FAILED, "manager",
                                                                      "previous watcher is still stopping")));
    if (impl_->watcher.joinable())
        impl_->watcher.join();
    impl_->watchOptions = options;
    impl_->callback.swap(callback);
    impl_->states = fileStates(impl_->files);
    impl_->failure = nullptr;
    impl_->stopRequested = false;
    impl_->workerRunning = true;
    impl_->watching.store(true);
    NOVAINFRA_TRY
    {
        impl_->watcher = std::thread([impl = impl_] {
            std::unique_lock<std::mutex> lock(impl->watchMutex);
            impl->workerId = std::this_thread::get_id();
            // A failed reload is retried every interval even if the files look
            // unchanged: a reader can see a half-written file whose final write
            // lands within the same timestamp tick and leaves the size unchanged.
            bool retry = false;
            NOVAINFRA_TRY
            {
                while (!impl->stopRequested) {
                    if (impl->wake.wait_for(lock, impl->watchOptions.interval,
                                            [&] { return impl->stopRequested; }))
                        break;
                    lock.unlock();
                    auto now = fileStates(impl->files);
                    lock.lock();
                    if (impl->stopRequested)
                        break;
                    const bool changed = !(now == impl->states);
                    if (!changed && !retry)
                        continue;
                    if (changed) {
                        if (impl->wake.wait_for(lock, impl->watchOptions.debounce,
                                                [&] { return impl->stopRequested; }))
                            break;
                        lock.unlock();
                        now = fileStates(impl->files);
                        lock.lock();
                        if (impl->stopRequested)
                            break;
                        impl->states = std::move(now);
                    }
                    lock.unlock();
                    std::unique_lock<std::mutex> reloadLock(impl->reloadMutex);
                    auto result = ConfigManager::buildSnapshot(*impl);
                    std::shared_ptr<const Snapshot> published;
                    if (result) {
                        published = std::make_shared<const Snapshot>(std::move(result.value()));
                        std::atomic_store(&impl->current, published);
                    }
                    reloadLock.unlock();
                    retry = !result;
                    // A retry that fails again for unchanged files is not reported again.
                    if (impl->callback && (result || changed)) {
                        auto current = published ? published : std::atomic_load(&impl->current);
                        impl->callback(*current, result ? nullptr : &result.error());
                    }
                    lock.lock();
                }
            }
            NOVAINFRA_CATCH_ALL_BODY({
                if (!lock.owns_lock())
                    lock.lock();
                impl->failure = std::current_exception();
                impl->stopRequested = true;
            })
            impl->workerId = {};
            impl->workerRunning = false;
            impl->watching.store(false);
            impl->wake.notify_all();
        });
    }
    NOVAINFRA_CATCH_ALL_BODY({
        impl_->workerRunning = false;
        impl_->watching.store(false);
        impl_->stopRequested = true;
        return Error(diagnostic(ErrorCode::RELOAD_FAILED, "manager", "watcher thread could not be started"));
    })
    return {};
}

void ConfigManager::stopWatching()
{
    if (impl_)
        impl_->stop();
}
bool ConfigManager::watching() const NOVAINFRA_NOEXCEPT
{
    return impl_ && impl_->watching.load();
}

std::exception_ptr ConfigManager::watchFailure() const NOVAINFRA_NOEXCEPT
{
    if (!impl_)
        return nullptr;
    std::lock_guard<std::mutex> lock(impl_->watchMutex);
    return impl_->failure;
}

}  // namespace config
NOVAINFRA_NAMESPACE_END
