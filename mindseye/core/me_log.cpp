#include "me_log.h"

#include "quill/Backend.h"
#include "quill/Frontend.h"
#include "quill/sinks/ConsoleSink.h"
#include "quill/sinks/RotatingFileSink.h"
#include "platform/me_os.h"
#ifdef OS_WINDOWS
#include <windows.h>
#endif

#ifdef OS_WINDOWS
class DebuggerSink : public quill::Sink
{
public:
    void write_log(const quill::MacroMetadata*, uint64_t, std::string_view, std::string_view,
                   const std::string&, std::string_view, quill::LogLevel, std::string_view,
                   std::string_view, const std::vector<std::pair<std::string, std::string>>*,
                   std::string_view, std::string_view statement) override
    {
        line.clear();
        line.append(statement);
        line.push_back('\0');
        OutputDebugStringA(line.data());
    }

    void flush_sink() override
    {
    }

private:
    // Only Quill backend thread writes to this buffer
    fmtquill::basic_memory_buffer<char, 512> line;
};
#endif

// Shared ownership and sink types are required by Quill's API.
std::vector<std::shared_ptr<quill::Sink>> sinks;
const quill::PatternFormatterOptions pattern{
    "%(time) [%(thread_id)] [%(log_level)] [%(logger)] %(short_source_location) %(message)",
    "%H:%M:%S.%Qms", quill::Timezone::LocalTime};

ME_DEFINE_LOG_CATEGORY(Default);

MEAPI void LogCompileRunMessage(const char* category, const char* message, fmtquill::format_args args)
{
    if (!meOSHasStdout())
    {
        return;
    }
    fmtquill::print("[{}] ", category);
    fmtquill::vprint(message, args);
    fmtquill::print("\n");
    fflush(stdout);
}

bool meLoggerSystem::Init(EngineContext*)
{
    return InitializeLogger();
}

bool InitializeLogger(const LoggerConfig& config)
{
    if (!sinks.empty())
    {
        return true;
    }
    if (!config.filename || !*config.filename || config.maxFileSize < 512)
    {
        return false;
    }
    // log file always sits next to the executable
    char filename[ME_PATH_MAX];
    const char* logPath = config.filename;
    StringView folder = meOSGetExeFileFolder();
    if (folder.len + 1 + CStringLength(logPath) >= sizeof(filename))
    {
        return false;
    }
    StringFormatIntoBuf({filename, sizeof(filename)}, STRING_FMT "/%s", STRING_VAARGS(folder), logPath);
    logPath = filename;

    quill::RotatingFileSinkConfig fileConfig;
    fileConfig.set_open_mode('a');
    fileConfig.set_rotation_on_creation(true);
    fileConfig.set_rotation_max_file_size(config.maxFileSize);
    fileConfig.set_max_backup_files(config.maxBackupFiles);
    sinks.push_back(quill::Frontend::create_or_get_sink<quill::RotatingFileSink>(logPath, fileConfig));
    if (meOSHasStdout())
    {
        quill::ConsoleSinkConfig consoleConfig;
        consoleConfig.set_colour_mode(quill::ConsoleSinkConfig::ColourMode::Automatic);
        sinks.push_back(quill::Frontend::create_or_get_sink<quill::ConsoleSink>("stdout", consoleConfig));
    }
#ifdef OS_WINDOWS
    if (AmIBeingDebugged())
    {
        sinks.push_back(quill::Frontend::create_or_get_sink<DebuggerSink>("debugger"));
    }
#endif
    quill::Backend::start();
    return true;
}

quill::Logger* GetLogCategoryLogger(const char* name)
{
    if (sinks.empty())
    {
        return nullptr;
    }
    quill::Logger* logger = quill::Frontend::get_logger(name);
    if (!logger)
    {
        logger = quill::Frontend::create_or_get_logger(name, sinks, pattern);
        logger->set_log_level(quill::LogLevel::TraceL3);
    }
    return logger;
}

void SetLogLevel(quill::LogLevel minimumLevel)
{
    for (auto* logger : quill::Frontend::get_all_loggers())
    {
        logger->set_log_level(minimumLevel);
    }
}

void SetLogCategoryEnabled(const char* name, bool enabled)
{
    if (auto* logger = GetLogCategoryLogger(name))
    {
        logger->set_log_level(enabled ? quill::LogLevel::TraceL3 : quill::LogLevel::None);
    }
}

void FlushLogger()
{
    for (auto* logger : quill::Frontend::get_all_loggers())
    {
        logger->flush_log();
    }
}

void ShutdownLogger()
{
    for (auto* logger : quill::Frontend::get_all_loggers())
    {
        quill::Frontend::remove_logger_blocking(logger);
    }
    quill::Backend::stop();
    sinks.clear();
}
