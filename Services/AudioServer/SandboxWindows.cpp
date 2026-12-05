/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AudioServer/AudioDevicesWasapi.h>
#include <AudioServer/Sandbox.h>
#include <AudioServer/SandboxPolicy.h>
#include <LibSandbox/Sandbox.h>

namespace AudioServer {

ErrorOr<void> apply_sandbox(StringView)
{
    if (auto result = Audio::prepare_to_watch_wasapi_devices(); result.is_error())
        warnln("Unable to watch WASAPI devices for changes: {}", result.error());
    return Sandbox::enter(sandbox_policy());
}

}
