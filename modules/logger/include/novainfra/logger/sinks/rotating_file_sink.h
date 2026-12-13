#pragma once

#include <novainfra/logger/detail/file_assistant.h>
#include <novainfra/logger/detail/mutex.h>
#include <novainfra/logger/sinks/base_sink.h>
#include <novainfra/logger/sinks/file_event_handlers.h>

#include <fmt/format.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <mutex>
#include <string>
#include <stdexcept>
#include <system_error>
#include <tuple>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::sinks {

/**
 * @brief File sink that rotates app.log -> app.1.log -> ... once maxSize is reached.
 *
 * Rotation renames the history files while the current file is still open and
 * opens the new file before closing the old one. If any step fails (full disk,
 * permissions, a file locked by another process), the message is still written
 * to the file that is open, the failure is reported once through the logger's
 * error handler, and rotation is retried after a backoff (kInitialRetryDelay,
 * doubling up to kMaxRetryDelay) instead of on every message. No step sleeps
 * while holding the sink lock.
 */
template <typename Mutex>
class RotatingFileSink : public BaseSink<Mutex>
{
public:
    static constexpr int kMaxFileNum = 200000;
    static constexpr std::chrono::milliseconds kInitialRetryDelay{250};
    static constexpr std::chrono::milliseconds kMaxRetryDelay{30000};

    explicit RotatingFileSink(const Filename &filename, std::size_t maxSize, std::size_t maxFileNum,
                              bool rotateOnOpen = false, const FileEventHandlers &eventHandlers = {})
        : baseFilename_(filename), maxSize_(maxSize), maxFileNum_(maxFileNum), fileAssistant_{eventHandlers}
    {
        validateMaxSize(maxSize);
        validateMaxFileNum(maxFileNum);
        fileAssistant_.open(baseFilename_);
        curSize_ = fileAssistant_.size();
        if (rotateOnOpen && curSize_ > 0) {
            rotateOrThrow();
        }
    }

    static Filename calcFilename(const Filename &name, std::size_t idx)
    {
        if (idx == 0U) {
            return name;
        }

        Filename basename;
        Filename ext;
        std::tie(basename, ext) = detail::FileAssistant::splitByExtension(name);
        return fmt::format(FMT_STRING(NOVAINFRA_FILENAME("{}.{}{}")), basename, idx, ext);
    }

    Filename filename() const
    {
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        return fileAssistant_.filename();
    }

    // Rotate immediately, ignoring any retry backoff. Throws if rotation fails;
    // the current file stays open and usable.
    void rotateNow()
    {
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        rotateOrThrow();
    }

    void setMaxSize(std::size_t size)
    {
        validateMaxSize(size);
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        maxSize_ = size;
    }
    std::size_t maxSize() const
    {
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        return maxSize_;
    }

    void setMaxFileNum(std::size_t size)
    {
        validateMaxFileNum(size);
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        maxFileNum_ = size;
    }
    std::size_t maxFileNum() const
    {
        std::lock_guard<Mutex> lock(BaseSink<Mutex>::mutex_);
        return maxFileNum_;
    }

protected:
    void _log(const detail::LogMsg &msg) NOVAINFRA_FINAL NOVAINFRA_OVERRIDE
    {
        const auto &formatted = BaseSink<Mutex>::formatMessage(msg);

        Failure failure;
        const auto exceedsLimit = curSize_ > maxSize_ || formatted.size() > maxSize_ - curSize_;
        if (exceedsLimit && Clock::now() >= nextAttempt_) {
            tryRotateIfNonEmpty(failure);
        }
        // Written even if rotation failed: the open file is still valid.
        fileAssistant_.write(formatted);
        curSize_ += formatted.size();
        failure.report();
    }
    void _flush() NOVAINFRA_FINAL NOVAINFRA_OVERRIDE { fileAssistant_.flush(); }

private:
    using Clock = std::chrono::steady_clock;

    // A rotation failure, reported after the current message has been written.
    struct Failure {
        std::error_code error;
        std::string what;
        std::exception_ptr exception;

        void report() const
        {
            if (exception) {
                NOVAINFRA_RETHROW_EXCEPTION(exception);
            }
            if (!error && what.empty()) {
                return;
            }
#ifdef NOVAINFRA_NO_EXCEPTIONS
            std::fprintf(stderr, "[*** LOG FILE ERROR ***] %s: %s\n", what.c_str(), error.message().c_str());
#else
            throw std::system_error(error, what);
#endif
        }
    };

    static void validateMaxSize(std::size_t size)
    {
        if (size == 0) {
            NOVAINFRA_THROW(std::invalid_argument("Rotating sink max size must be greater than zero"));
        }
    }

    static void validateMaxFileNum(std::size_t size)
    {
        if (size > static_cast<std::size_t>(kMaxFileNum)) {
            NOVAINFRA_THROW(std::invalid_argument("Rotating sink max file count exceeds kMaxFileNum"));
        }
    }

    void rotateOrThrow()
    {
        Failure failure;
        tryRotate(failure);
        failure.report();
    }

    void tryRotateIfNonEmpty(Failure &failure)
    {
        NOVAINFRA_TRY
        {
            fileAssistant_.flush();
            if (fileAssistant_.size() == 0) {
                curSize_ = 0;
                return;
            }
        }
        NOVAINFRA_CATCH_ALL_BODY({
            failure.exception = std::current_exception();
            nextAttempt_ = Clock::now() + retryDelay_;
            retryDelay_ = std::min(retryDelay_ * 2, kMaxRetryDelay);
            return;
        })
        tryRotate(failure);
    }

    // Attempt one rotation and update the retry schedule.
    bool tryRotate(Failure &failure)
    {
        bool rotated = false;
        NOVAINFRA_TRY
        {
            rotated = rotateOnce(failure);
        }
        NOVAINFRA_CATCH_ALL_BODY({ failure.exception = std::current_exception(); })
        if (rotated) {
            retryDelay_ = kInitialRetryDelay;
            nextAttempt_ = Clock::time_point{};
            return true;
        }
        nextAttempt_ = Clock::now() + retryDelay_;
        retryDelay_ = std::min(retryDelay_ * 2, kMaxRetryDelay);
        return false;
    }

    /**
     * @brief Rotate files:
     *        log.txt -> log.1.txt
     *        log.1.txt -> log.2.txt
     *        log.2.txt -> log.3.txt
     *        log.3.txt -> delete
     *
     * The current stream stays open throughout. If the renames succeeded but
     * opening the new file failed, the next attempt only retries the open, so
     * the history is not shifted twice.
     */
    bool rotateOnce(Failure &failure)
    {
        fileAssistant_.flush();
        if (!reopenPending_) {
            const std::size_t startIdx = renameResumeIdx_ > 0 ? std::min(renameResumeIdx_, maxFileNum_)
                                                              : maxFileNum_;
            for (std::size_t i = startIdx; i > 0; --i) {
                const Filename src = calcFilename(baseFilename_, i - 1);
                if (!core::pathExists(src)) {
                    continue;
                }
                const Filename dst = calcFilename(baseFilename_, i);
                core::removeFile(dst);
                if (core::renameFile(src, dst) != 0) {
                    renameResumeIdx_ = i;
                    failure.error = std::error_code(errno, std::generic_category());
                    failure.what = "rotating_file_sink: failed renaming " + core::filenameToStr(src) + " to " +
                                   core::filenameToStr(dst) + "; still writing to the current file";
                    return false;
                }
            }
            renameResumeIdx_ = 0;
            reopenPending_ = maxFileNum_ > 0;
        }
        if (!fileAssistant_.replace(true, failure.error)) {
            failure.what = "rotating_file_sink: failed opening " + core::filenameToStr(baseFilename_) +
                           "; still writing to the previous file";
            return false;
        }
        reopenPending_ = false;
        curSize_ = 0;
        return true;
    }

    Filename baseFilename_;
    std::size_t maxSize_;  // one size = one byte
    std::size_t maxFileNum_;
    std::size_t curSize_{0};
    detail::FileAssistant fileAssistant_;
    // History already shifted, but the new base file could not be opened yet.
    bool reopenPending_{false};
    // If a rename failed partway through a rotation, resume from that index
    // instead of shifting already-rotated archives again and deleting older ones.
    std::size_t renameResumeIdx_{0};
    Clock::time_point nextAttempt_{};
    std::chrono::milliseconds retryDelay_{kInitialRetryDelay};
};

using RotatingFileSinkMt = RotatingFileSink<std::mutex>;
using RotatingFileSinkSt = RotatingFileSink<detail::NullMutex>;

}  // namespace log::sinks
NOVAINFRA_NAMESPACE_END
