#include <novainfra/config/error.h>

#include <sstream>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {

std::string Error::message() const
{
    std::ostringstream out;
    for (std::size_t i = 0; i < diagnostics.size(); ++i) {
        if (i)
            out << "\n";
        const auto &d = diagnostics[i];

        // Severity and error code prefix for better categorization
        out << (d.severity == Severity::WARNING ? "[Config Warning - " : "[Config Error - ");
        switch (d.code) {
            case ErrorCode::FILE_NOT_FOUND:
                out << "File Not Found] ";
                break;
            case ErrorCode::FILE_READ:
                out << "File Read] ";
                break;
            case ErrorCode::PARSE:
                out << "Parse Error] ";
                break;
            case ErrorCode::INVALID_COMMAND_LINE:
                out << "Invalid Command Line] ";
                break;
            case ErrorCode::TYPE_MISMATCH:
                out << "Type Mismatch] ";
                break;
            case ErrorCode::MISSING_REQUIRED:
                out << "Missing Required Key] ";
                break;
            case ErrorCode::INVALID_VALUE:
                out << "Invalid Value] ";
                break;
            case ErrorCode::UNKNOWN_KEY:
                out << "Unknown Key] ";
                break;
            case ErrorCode::DUPLICATE_KEY:
                out << "Duplicate Key] ";
                break;
            case ErrorCode::RELOAD_FAILED:
                out << "Reload Failed] ";
                break;
        }

        // Location information; line and column only for sources that have them
        if (!d.source.empty()) {
            out << d.source;
            if (d.line)
                out << ':' << d.line << ':' << d.column;
            out << ": ";
        }

        // Key information
        if (!d.key.empty())
            out << "'" << d.key << "': ";

        // Error message
        out << d.message;
    }
    return out.str();
}

}  // namespace config
NOVAINFRA_NAMESPACE_END
