/*---------------------------------------------------------*\
| FakeLogManager.h                                          |
|                                                           |
|   LogManager for standalone tests: keeps the level and    |
|   text of every entry instead of writing a log file       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include "LogManager.h"

static std::mutex   fake_log_mutex;
static std::string  fake_log;

const char* LogManager::LOG_CODES[] = {"Fatal", "Error", "Warning", "Info", "Verbose", "Debug", "Trace", "Dialog"};

LogManager::LogManager()
{
}

LogManager::~LogManager()
{
}

LogManager* LogManager::get()
{
    static LogManager* log_manager = new LogManager();
    return(log_manager);
}

void LogManager::LogEntry(const char*, int, unsigned int level, const char* fmt, ...)
{
    char    text[1024];
    va_list va;

    va_start(va, fmt);
    vsnprintf(text, sizeof(text), fmt, va);
    va_end(va);

    std::lock_guard<std::mutex> lock(fake_log_mutex);
    fake_log += LOG_CODES[level];
    fake_log += " ";
    fake_log += text;
    fake_log += "\n";
}
