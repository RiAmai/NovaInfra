// Log files must be opened with O_CLOEXEC by default (NOVAINFRA_PREVENT_CHILD_FD
// = ON) so a fork()+exec() child does not inherit the descriptor.
#include <novainfra/logger/logger.h>
#include <novainfra/logger/sinks/basic_file_sink.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 3 && std::string(argv[1]) == "--child") {
        // In the exec'd child: the parent's log fd must be closed.
        const int fd = std::atoi(argv[2]);
        return ::fcntl(fd, F_GETFD) == -1 ? 0 : 3;
    }

    const auto path = std::filesystem::temp_directory_path() /
                      ("novainfra_cloexec_" + std::to_string(::getpid()) + ".log");
    int result = 1;
    {
        auto sink = std::make_shared<novainfra::log::sinks::BasicFileSinkSt>(path.string(), true);
        int fd = -1;
        // Identify the log fd by its path.
        for (int candidate = 3; candidate < 1024; ++candidate) {
            char link[64];
            std::snprintf(link, sizeof(link), "/proc/self/fd/%d", candidate);
            std::error_code error;
            const auto target = std::filesystem::read_symlink(link, error);
            if (!error && target == path) {
                fd = candidate;
                break;
            }
        }
        if (fd < 0) {
            std::fputs("log fd not found\n", stderr);
            return 2;
        }
#ifdef NOVAINFRA_PREVENT_CHILD_FD
        const bool expectClosed = true;
#else
        const bool expectClosed = false;
#endif
        const pid_t child = ::fork();
        if (child == 0) {
            const std::string fdText = std::to_string(fd);
            ::execl("/proc/self/exe", argv[0], "--child", fdText.c_str(), static_cast<char *>(nullptr));
            ::_exit(4);
        }
        int status = 0;
        ::waitpid(child, &status, 0);
        const bool closedInChild = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        result = closedInChild == expectClosed ? 0 : 1;
        if (result != 0) {
            std::fprintf(stderr, "child status %d, expected fd %s in child\n", status,
                         expectClosed ? "closed" : "open");
        }
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return result;
}
