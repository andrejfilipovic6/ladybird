/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>

namespace Audio {

// The audio service of the system refuses a client in the sandbox a watch on its devices, but keeps one that was set up
// before, so the AudioServer sets it up before it enters the sandbox
ErrorOr<void> prepare_to_watch_wasapi_devices();

}
