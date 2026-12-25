#pragma once

// Host services the app needs from the operating system, behind one
// interface so the app's sources stay free of Windows.h.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lavender_shift::platform {

bool ReplaceFileAtomically(const std::filesystem::path& temporary,
                           const std::filesystem::path& destination);
std::optional<std::string> EnvironmentVariable(const char* name);
bool EnvironmentFlag(const char* name);
std::optional<std::filesystem::path> EnvironmentPath(const char* name);
std::filesystem::path ExecutablePath();
uint64_t ProcessId();
uint64_t ThreadId();
std::array<uint8_t, 32> Sha256(std::span<const std::byte> bytes);
void ShowFatalError(std::string_view title, std::string_view text);
[[noreturn]] void ExitImmediately(uint32_t code);
std::optional<uint32_t> DisplayRefreshRate(void* native_window);
void ApplyProcessPerformancePolicy(bool disable_eco_qos);
void PurgeHostAllocator();
void ReportAndroidFrameWorkDurationNs(int64_t work_duration_ns, int64_t target_duration_ns);
void ApplyAndroidThreadQoS(bool latency_critical);

}  // namespace lavender_shift::platform
