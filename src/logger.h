#pragma once

#include <chrono>
#include <memory>
#include <spdlog/async.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>
#include <string>

class Logger {
public:
    static Logger& getInstance() {
        static Logger instance;
        return instance;
    }

    void log(const std::string& message, bool to_console = false) {
        file_logger_->info(message);
        if (to_console) {
            console_logger_->info(message);
        }
    }

    void flush() {
        file_logger_->flush();
        console_logger_->flush();
    }

private:
    Logger() {
        spdlog::init_thread_pool(8192, 1);
        file_logger_ = spdlog::basic_logger_mt<spdlog::async_factory>(
            "hft_file", "hft_system.log", true);
        console_logger_ = spdlog::stdout_color_mt<spdlog::async_factory>("hft_console");

        file_logger_->set_pattern("%Y-%m-%d %H:%M:%S.%f [%l] %v");
        console_logger_->set_pattern("%v");
        file_logger_->set_level(spdlog::level::info);
        console_logger_->set_level(spdlog::level::info);
        file_logger_->flush_on(spdlog::level::err);
        console_logger_->flush_on(spdlog::level::err);
        spdlog::flush_every(std::chrono::seconds(1));
    }

    ~Logger() {
        spdlog::shutdown();
    }

    std::shared_ptr<spdlog::logger> file_logger_;
    std::shared_ptr<spdlog::logger> console_logger_;

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;
};
