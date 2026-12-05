/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Platform.h>
#include <AK/StringView.h>
#include <AudioServer/SandboxPolicy.h>

#if !defined(AK_OS_LINUX) && !defined(AK_OS_MACOS) && !defined(AK_OS_WINDOWS)
#    include <LibSandbox/Sandbox.h>
#endif

namespace AudioServer {

#if defined(AK_OS_LINUX) || defined(AK_OS_MACOS) || defined(AK_OS_WINDOWS)
// Linux and macOS have a process confine itself, and each has the AudioServer reach things of its own.
// Windows confines it from outside, but has it set up first what the sandbox would refuse it
[[nodiscard]] ErrorOr<void> apply_sandbox(StringView mach_server_name);
#else
[[nodiscard]] inline ErrorOr<void> apply_sandbox(StringView)
{
    return Sandbox::enter(sandbox_policy());
}
#endif

}
