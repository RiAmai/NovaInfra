#include <novainfra/logger/detail/file_assistant.h>
#include <novainfra/core/os_utils.h>

#include <cerrno>
#include <exception>
#include <stdexcept>
#include <system_error>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

FileAssistant::~FileAssistant() NOVAINFRA_NOEXCEPT
{
    closeNoThrow();
}

void FileAssistant::ensureOpen(const char *operation) const
{
    if (fd_ == nullptr) {
        NOVAINFRA_THROW(std::runtime_error(std::string("Cannot ") + operation + " closed file " +
                                           core::filenameToStr(filename_)));
    }
}

void FileAssistant::closeNoThrow() NOVAINFRA_NOEXCEPT
{
    NOVAINFRA_TRY
    {
        close();
    }
    NOVAINFRA_CATCH_STD_BODY(
        { std::fprintf(stderr, "[*** LOG FILE ERROR ***] close failed: %s\n", ex.what()); })
    NOVAINFRA_CATCH_ALL_BODY(
        { std::fputs("[*** LOG FILE ERROR ***] close failed with an unknown exception\n", stderr); })
}

std::FILE *FileAssistant::openStream(const Filename &fname, bool truncate, int tries, std::error_code &error)
{
    auto *mode = NOVAINFRA_FILENAME("ab");
    auto *truncMode = NOVAINFRA_FILENAME("wb");

    if (eventHandlers_.beforeOpen) {
        eventHandlers_.beforeOpen(fname);
    }
    for (int attempt = 0; attempt < tries; ++attempt) {
        if (attempt > 0) {
            core::sleepForMillis(openInterval_);
        }
        // create containing folder if not exists already.
        core::createDir(core::dirName(fname));
        if (truncate) {
            std::FILE *tmp;
            if (core::openFile(&tmp, fname, truncMode)) {
                error = std::error_code(errno, std::generic_category());
                continue;
            }
            std::fclose(tmp);
        }
        std::FILE *stream = nullptr;
        if (!core::openFile(&stream, fname, mode)) {
            if (eventHandlers_.afterOpen) {
                NOVAINFRA_TRY
                {
                    eventHandlers_.afterOpen(fname, stream);
                }
                NOVAINFRA_CATCH_ALL_BODY({
                    std::fclose(stream);
                    NOVAINFRA_RETHROW_CURRENT();
                })
            }
            return stream;
        }
        error = std::error_code(errno, std::generic_category());
    }
    return nullptr;
}

void FileAssistant::open(const Filename &fname, bool truncate)
{
    close();
    filename_ = fname;

    std::error_code error;
    fd_ = openStream(filename_, truncate, openTries_, error);
    if (fd_ == nullptr) {
        NOVAINFRA_THROW(std::system_error(error, "Failed opening file " + core::filenameToStr(filename_) +
                                                     " for writing"));
    }
}

void FileAssistant::reopen(bool truncate)
{
    if (filename_.empty()) {
        NOVAINFRA_THROW(std::runtime_error("Failed reopening file: no file was opened previously"));
    }
    this->open(filename_, truncate);
}

bool FileAssistant::replace(bool truncate, std::error_code &error)
{
    if (filename_.empty()) {
        NOVAINFRA_THROW(std::runtime_error("Failed reopening file: no file was opened previously"));
    }
    auto *fresh = openStream(filename_, truncate, 1, error);
    if (fresh == nullptr) {
        return false;
    }
    if (auto *previous = std::exchange(fd_, fresh)) {
        closeStream(previous);
    }
    return true;
}

void FileAssistant::flush()
{
    ensureOpen("flush");
    if (std::fflush(fd_) != 0) {
        NOVAINFRA_THROW(std::system_error(std::error_code(errno, std::generic_category()),
                                          "Failed flush to file " + core::filenameToStr(filename_)));
    }
}

void FileAssistant::sync()
{
    ensureOpen("sync");
    if (!core::fsyncFile(fd_)) {
        NOVAINFRA_THROW(std::system_error(std::error_code(errno, std::generic_category()),
                                          "Failed to fsync file " + core::filenameToStr(filename_)));
    }
}

void FileAssistant::close()
{
    if (fd_ == nullptr) {
        return;
    }
    closeStream(std::exchange(fd_, nullptr));
}

void FileAssistant::closeStream(std::FILE *closingFile)
{
    std::exception_ptr firstFailure;
    NOVAINFRA_TRY
    {
        if (eventHandlers_.beforeClose) {
            eventHandlers_.beforeClose(filename_, closingFile);
        }
    }
    NOVAINFRA_CATCH_ALL_BODY({ firstFailure = std::current_exception(); })

    const auto closeResult = std::fclose(closingFile);
    const auto closeError = errno;

    NOVAINFRA_TRY
    {
        if (eventHandlers_.afterClose) {
            eventHandlers_.afterClose(filename_);
        }
    }
    NOVAINFRA_CATCH_ALL_BODY({
        if (!firstFailure) {
            firstFailure = std::current_exception();
        }
    })

    if (firstFailure) {
        NOVAINFRA_RETHROW_EXCEPTION(firstFailure);
    }
    if (closeResult != 0) {
        NOVAINFRA_THROW(std::system_error(std::error_code(closeError, std::generic_category()),
                                          "Failed closing file " + core::filenameToStr(filename_)));
    }
}

void FileAssistant::write(const std::string &buf)
{
    ensureOpen("write to");
    size_t msgSize = buf.size();
    auto data = buf.data();

    if (!core::writeBytes(data, msgSize, fd_)) {
        NOVAINFRA_THROW(std::system_error(std::error_code(errno, std::generic_category()),
                                          "Failed writing to file " + core::filenameToStr(filename_)));
    }
}

size_t FileAssistant::size() const
{
    ensureOpen("get size of");
    return core::fileSize(fd_);
}

std::tuple<Filename, Filename> FileAssistant::splitByExtension(const Filename &fname)
{
    auto extIndex = fname.rfind('.');

    if (extIndex == Filename::npos || extIndex == 0 || extIndex == fname.size() - 1) {
        return std::make_tuple(fname, Filename());
    }

    auto folder_index = fname.find_last_of(core::kFolderSepsFilename);
    if (folder_index != Filename::npos && folder_index >= extIndex - 1) {
        return std::make_tuple(fname, Filename());
    }

    return std::make_tuple(fname.substr(0, extIndex), fname.substr(extIndex));
}

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
