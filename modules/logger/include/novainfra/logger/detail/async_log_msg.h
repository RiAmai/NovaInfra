#pragma once

#include <novainfra/logger/detail/log_buffer.h>
#include <novainfra/logger/detail/log_msg.h>
#include <novainfra/logger/types.h>

#include <novainfra/core/namespace.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::async {
class AsyncLogger;
}

namespace log::detail {

enum class AsyncMsgType { LOG, FLUSH, CONTROL, TERMINATE };

// Work run on the worker thread for a CONTROL message, in queue order.
using AsyncControl = std::function<void(async::AsyncLogger &)>;

struct AsyncLogMsg : LogMsg {
    AsyncLogMsg() = default;
    ~AsyncLogMsg() = default;

    AsyncLogMsg(const AsyncLogMsg &) = delete;
    AsyncLogMsg &operator=(const AsyncLogMsg &) = delete;

    AsyncLogMsg(std::shared_ptr<async::AsyncLogger> &&logger, AsyncMsgType type, const LogMsg &msg)
        : LogMsg{msg}, msgType{type}, loggerPtr{std::move(logger)}
    {
        ownMessage();
        ownDynamicSource();
    }

    AsyncLogMsg(std::shared_ptr<async::AsyncLogger> &&logger, AsyncMsgType type)
        : LogMsg{}, msgType{type}, loggerPtr{std::move(logger)}
    {
    }

    explicit AsyncLogMsg(AsyncMsgType type) : AsyncLogMsg{nullptr, type} {}

    AsyncLogMsg(std::shared_ptr<async::AsyncLogger> &&logger, AsyncControl &&work)
        : LogMsg{}, msgType{AsyncMsgType::CONTROL}, loggerPtr{std::move(logger)},
          dynamicSource_{std::make_unique<OwnedSource>()}
    {
        dynamicSource_->control = std::move(work);
    }

    // The work of a CONTROL message; nullptr for other message types.
    const AsyncControl *control() const NOVAINFRA_NOEXCEPT
    {
        return dynamicSource_ && dynamicSource_->control ? &dynamicSource_->control : nullptr;
    }

    AsyncLogMsg(AsyncLogMsg &&other) NOVAINFRA_NOEXCEPT { *this = std::move(other); }

    AsyncLogMsg &operator=(AsyncLogMsg &&other) NOVAINFRA_NOEXCEPT
    {
        if (this == &other) {
            return *this;
        }

        LogMsg::operator=(std::move(other));
        msgType = other.msgType;
        loggerPtr = std::move(other.loggerPtr);
        messageBuffer_ = std::move(other.messageBuffer_);
        dynamicSource_ = std::move(other.dynamicSource_);
        rebindMessage();
        rebindDynamicSource();
        other.loggerName = {};
        other.message = {};
        other.source = SourceLocation{};
        return *this;
    }

    AsyncMsgType msgType{AsyncMsgType::LOG};
    std::shared_ptr<async::AsyncLogger> loggerPtr;

private:
    void ownMessage()
    {
        if (!message.empty()) {
            messageBuffer_.append(message.data(), message.data() + message.size());
        }
        rebindMessage();
    }

    void ownDynamicSource()
    {
        if (source.hasStaticStorage()) {
            return;
        }
        if (source.file.empty() && source.function.empty()) {
            source.file = {};
            source.function = {};
            return;
        }

        dynamicSource_ = std::make_unique<OwnedSource>();
        if (!source.file.empty()) {
            dynamicSource_->file.assign(source.file.data(), source.file.size());
        }
        if (!source.function.empty()) {
            dynamicSource_->function.assign(source.function.data(), source.function.size());
        }
        rebindDynamicSource();
    }

    void rebindMessage() { message = std::string_view(messageBuffer_.data(), messageBuffer_.size()); }

    void rebindDynamicSource()
    {
        if (!source.hasStaticStorage() && dynamicSource_) {
            source.file = dynamicSource_->file;
            source.function = dynamicSource_->function;
        }
    }

    // Out-of-line parts of rare messages, kept off the queue slot so LOG
    // messages stay compact: a borrowed source location, or CONTROL work.
    struct OwnedSource {
        std::string file;
        std::string function;
        AsyncControl control;
    };

    LogMemoryBuffer messageBuffer_;
    std::unique_ptr<OwnedSource> dynamicSource_;
};

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
