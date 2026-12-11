#include <novainfra/logger/logger.h>
#include <novainfra/logger/sinks/rotating_file_sink.h>
#include <novainfra/core/os_utils.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>

namespace novainfra_log = novainfra::log;

int main()
{
    constexpr auto kLogFile = "/tmp/novainfra_rotating_example.log";
    constexpr std::size_t kMaxFileSize = 128;
    constexpr std::size_t kMaxHistoryFiles = 3;
    using RotatingSink = novainfra::log::sinks::RotatingFileSink<std::mutex>;

    for (std::size_t index = 0; index <= kMaxHistoryFiles; ++index) {
        const auto filename = RotatingSink::calcFilename(kLogFile, index);
        if (novainfra::core::removeIfExists(filename) != 0) {
            std::cerr << "Failed removing old example log: " << filename << '\n';
            return 1;
        }
    }

    {
        auto sink = std::make_shared<RotatingSink>(kLogFile, kMaxFileSize, kMaxHistoryFiles);
        sink->setPattern("[%l] %v");
        novainfra_log::Logger logger("RotatingExample", sink);
        const std::string payload(40, 'x');

        for (int index = 0; index < 12; ++index) {
            logger.info("record {:02d}: {}", index, payload);
        }
        logger.flush();
    }

    std::cout << "Rotating log files:\n";
    for (std::size_t index = 0; index <= kMaxHistoryFiles; ++index) {
        const auto filename = RotatingSink::calcFilename(kLogFile, index);
        if (novainfra::core::pathExists(filename)) {
            std::cout << filename << " (" << std::filesystem::file_size(filename) << " bytes)\n";
        }
    }

    return 0;
}
