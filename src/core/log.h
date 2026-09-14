// SPDX-License-Identifier: GPL-2.0-or-later

// log.h: every line goes to both the platform's debug channel and a file.
//
// The file is what gets read afterwards, since no console has a terminal.

#pragma once

#include <string>

namespace Log {

// Truncates the previous run's log. Call once, after Platform::Init.
void Init();
void Shutdown();

// printf-style. Newline is added automatically.
void Write(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Detail that is only worth its cost when something is being chased: every
// request, every decision, every URL. Off unless the viewer asks for it.
void SetVerbose(bool on);
bool Verbose();

// A URL with its credentials taken out, for anything that reaches the log.
// ApiKey and Token are the two that appear here, and a log is something
// people paste into a chat.
std::string Redact(const std::string& url);

}  // namespace Log

#define LOGF(...) ::Log::Write(__VA_ARGS__)

// Costs a branch when off, and the arguments are not evaluated.
#define LOGV(...) do { if (::Log::Verbose()) ::Log::Write(__VA_ARGS__); } while (0)
