/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWakeLock/SystemSleepInhibitor.h>

#include <AK/Format.h>
#include <AK/Windows.h>

namespace WakeLock {

namespace Detail {

struct SystemSleepInhibitorImpl {
    AK_ALLOC_WITH_KMALLOC;

    explicit SystemSleepInhibitorImpl(HANDLE request)
        : request(request)
    {
    }

    ~SystemSleepInhibitorImpl()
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
    if (!PowerSetRequest(request, PowerRequestSystemRequired)) {
        CloseHandle(request);
        return INVALID_HANDLE_VALUE;
    }
    return request;
}

SystemSleepInhibitor SystemSleepInhibitor::create(StringView reason)
{
    auto request = create_request(reason);
    if (request == INVALID_HANDLE_VALUE)
        dbgln("WakeLock: Unable to inhibit system sleep for \"{}\"", reason);
    return SystemSleepInhibitor { make<Detail::SystemSleepInhibitorImpl>(request) };
}

SystemSleepInhibitor::SystemSleepInhibitor(NonnullOwnPtr<Detail::SystemSleepInhibitorImpl> impl)
    : m_impl(move(impl))
{
}

SystemSleepInhibitor::SystemSleepInhibitor(SystemSleepInhibitor&&) = default;

SystemSleepInhibitor& SystemSleepInhibitor::operator=(SystemSleepInhibitor&&) = default;

SystemSleepInhibitor::~SystemSleepInhibitor() = default;

}
