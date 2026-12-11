#pragma once

#include <novainfra/logger/export.h>
#include <novainfra/core/namespace.h>
#include <novainfra/core/macros.h>
#include <novainfra/logger/sinks/file_event_handlers.h>

#include <cstdio>
#include <system_error>
#include <tuple>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

class NOVAINFRA_LOGGER_API FileAssistant
{
public:
    FileAssistant() = default;
    explicit FileAssistant(const sinks::FileEventHandlers &eventHandlers) : eventHandlers_(eventHandlers) {}
    NOVAINFRA_DISABLE_COPY(FileAssistant)
    ~FileAssistant() NOVAINFRA_NOEXCEPT;

    void open(const Filename &fname, bool truncate = false);
    void reopen(bool truncate);
    // Open filename() again as a new stream (one attempt, no sleeping) and only
    // then close the current one. On failure returns false, sets `error`, and
    // keeps the current stream open, so callers can keep writing to it.
    bool replace(bool truncate, std::error_code &error);
    void flush();
    void sync();
    void close();
    void write(const std::string &buf);
    size_t size() const;
    const Filename &filename() const { return filename_; }

    static std::tuple<Filename, Filename> splitByExtension(const Filename &fname);

private:
    void ensureOpen(const char *operation) const;
    void closeNoThrow() NOVAINFRA_NOEXCEPT;
    std::FILE *openStream(const Filename &fname, bool truncate, int tries, std::error_code &error);
    void closeStream(std::FILE *stream);

    const int openTries_ = 5;
    const unsigned int openInterval_ = 10;
    std::FILE *fd_{nullptr};
    Filename filename_;
    sinks::FileEventHandlers eventHandlers_;
};

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
