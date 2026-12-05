/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWakeLock/DisplaySleepInhibitor.h>

#include <AK/Format.h>
#include <AK/Windows.h>

namespace WakeLock {

namespace Detail {

struct DisplaySleepInhibitorImpl {
    AK_ALLOC_WITH_KMALLOC;

    explicit DisplaySleepInhibitorImpl(HANDLE request)
        : request(request)
    {
    }

    ~DisplaySleepInhibitorImpl()
    {
        if (request != INVALID_HANDLE_VALUE)
            CloseHandle(request);
    }

    HANDLE request { INVALID_HANDLE_VALUE };
};

}

static HANDLE create_request(StringView reason)
{
    auto reason_string = to_wide_string(reason);
    if (reason_string.is_error())
        return INVALID_HANDLE_VALUE;

    REASON_CONTEXT context {};
    context.Version = POWER_REQUEST_CONTEXT_VERSION;
    context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    context.Reason.SimpleReasonString = reason_string.value().data();

    auto request = PowerCreateRequest(&context);
    if (request == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;
    if (!PowerSetRequest(request, PowerRequestDisplayRequired)) {
        CloseHandle(request);
        return INVALID_HANDLE_VALUE;
    }
    return request;
}

DisplaySleepInhibitor DisplaySleepInhibitor::create(StringView reason)
{
    auto request = create_request(reason);
    if (request == INVALID_HANDLE_VALUE)
        dbgln("WakeLock: Unable to inhibit display sleep for \"{}\"", reason);
    return DisplaySleepInhibitor { make<Detail::DisplaySleepInhibitorImpl>(request) };
}

DisplaySleepInhibitor::DisplaySleepInhibitor(NonnullOwnPtr<Detail::DisplaySleepInhibitorImpl> impl)
    : m_impl(move(impl))
{
}

DisplaySleepInhibitor::DisplaySleepInhibitor(DisplaySleepInhibitor&&) = default;

DisplaySleepInhibitor& DisplaySleepInhibitor::operator=(DisplaySleepInhibitor&&) = default;

DisplaySleepInhibitor::~DisplaySleepInhibitor() = default;

}
