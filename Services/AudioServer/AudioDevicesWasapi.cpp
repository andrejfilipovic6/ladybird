/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Atomic.h>
#include <AK/NeverDestroyed.h>
#include <AK/ScopeGuard.h>
#include <AK/Utf16View.h>
#include <AudioServer/AudioDevicesWasapi.h>
#include <AudioServer/PlatformAudio.h>
#include <LibAudio/AudioDevices.h>
#include <LibCore/EventLoop.h>

#include <AK/Windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>

#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <wrl/client.h>

namespace Audio {

using Microsoft::WRL::ComPtr;

static ByteString wide_string_to_byte_string(wchar_t const* string)
{
    if (string == nullptr)
        return {};
    auto result = Utf16View { reinterpret_cast<char16_t const*>(string), wcslen(string) }.to_byte_string();
    return result.is_error() ? ByteString {} : result.release_value();
}

static ByteString device_id(IMMDevice* device)
{
    LPWSTR id = nullptr;
    if (FAILED(device->GetId(&id)))
        return {};
    ScopeGuard free_id { [&] { CoTaskMemFree(id); } };
    return wide_string_to_byte_string(id);
}

static ByteString default_device_id(IMMDeviceEnumerator* enumerator, EDataFlow flow)
{
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device)))
        return {};
    return device_id(device.Get());
}

static ErrorOr<Vector<AudioDeviceInfo>> enumerate_wasapi_devices(IMMDeviceEnumerator* enumerator, EDataFlow flow)
{
    ComPtr<IMMDeviceCollection> collection;
    if (auto result = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection); FAILED(result))
        return Error::from_windows_error(result);
    UINT count = 0;
    if (auto result = collection->GetCount(&count); FAILED(result))
        return Error::from_windows_error(result);

    auto default_id = default_device_id(enumerator, flow);
    auto prefix = flow == eCapture ? "wasapi:input:"sv : "wasapi:output:"sv;

    Vector<AudioDeviceInfo> devices;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, &device)))
            continue;
        auto id = device_id(device.Get());
        if (id.is_empty())
            continue;

        ByteString label;
        u32 sample_rate = 0;
        u32 channel_count = 0;
        ComPtr<IPropertyStore> properties;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
            PROPVARIANT name;
            PropVariantInit(&name);
            if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR)
                label = wide_string_to_byte_string(name.pwszVal);
            PropVariantClear(&name);

            PROPVARIANT format;
            PropVariantInit(&format);
            if (SUCCEEDED(properties->GetValue(PKEY_AudioEngine_DeviceFormat, &format)) && format.vt == VT_BLOB && format.blob.cbSize >= sizeof(WAVEFORMATEX)) {
                auto const& wave_format = *reinterpret_cast<WAVEFORMATEX const*>(format.blob.pBlobData);
                sample_rate = wave_format.nSamplesPerSec;
                channel_count = wave_format.nChannels;
            }
            PropVariantClear(&format);
        }
        if (label.is_empty())
            label = id;

        devices.append({
            .dom_device_id = ByteString::formatted("{}{}", prefix, id),
            .label = move(label),
            .group_id = {},
            .sample_rate_hz = sample_rate,
            .channel_count = channel_count,
            .is_default = id == default_id,
        });
    }
    return devices;
}

static ErrorOr<AudioDeviceEnumeration> enumerate_wasapi_devices(IMMDeviceEnumerator* enumerator)
{
    AudioDeviceEnumeration enumeration;
    enumeration.inputs = TRY(enumerate_wasapi_devices(enumerator, eCapture));
    enumeration.outputs = TRY(enumerate_wasapi_devices(enumerator, eRender));
    return enumeration;
}

class DeviceNotificationClient final : public IMMNotificationClient {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *object = static_cast<IMMNotificationClient*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return report_changes(); }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return report_changes(); }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return report_changes(); }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole role, LPCWSTR) override
    {
        // NB: This comes once for each role, and the defaults that are reported are those of eConsole
        if (role != eConsole)
            return S_OK;
        return report_changes();
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, PROPERTYKEY const key) override
    {
        if (key != PKEY_Device_FriendlyName && key != PKEY_AudioEngine_DeviceFormat)
            return S_OK;
        return report_changes();
    }

private:
    static HRESULT report_changes();
};

struct AudioDeviceWatch {
    Atomic<Core::EventLoop*> event_loop { nullptr };
    AudioDeviceListCallback on_device_list;
    ComPtr<IMMDeviceEnumerator> enumerator;
    DeviceNotificationClient notification_client;
};

// The watch lasts for the rest of the process, so the notification client is never unregistered
static NeverDestroyed<AudioDeviceWatch> s_audio_device_watch;

static void report_devices()
{
    s_audio_device_watch->on_device_list(enumerate_wasapi_devices(s_audio_device_watch->enumerator.Get()));
}

// WASAPI notifies on a thread of its own, so the listing hops back to the loop that asked
HRESULT DeviceNotificationClient::report_changes()
{
    // NB: What changes before the watch starts is in the list that it starts with
    if (auto* event_loop = s_audio_device_watch->event_loop.load())
        event_loop->deferred_invoke([] { report_devices(); });
    return S_OK;
}

static ErrorOr<void> create_enumerator_and_register_for_notifications()
{
    // NB: COM stays initialized on this thread for the rest of the process, as the watch does
    if (auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED); FAILED(result))
        return Error::from_windows_error(result);
    if (auto result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&s_audio_device_watch->enumerator)); FAILED(result))
        return Error::from_windows_error(result);
    if (auto result = s_audio_device_watch->enumerator->RegisterEndpointNotificationCallback(&s_audio_device_watch->notification_client); FAILED(result))
        warnln("Unable to watch WASAPI devices for changes: {}", Error::from_windows_error(result));
    return {};
}

ErrorOr<void> prepare_to_watch_wasapi_devices()
{
    return create_enumerator_and_register_for_notifications();
}

void watch_platform_audio_devices(AudioDeviceListCallback on_device_list)
{
    if (!s_audio_device_watch->enumerator) {
        if (auto result = create_enumerator_and_register_for_notifications(); result.is_error()) {
            on_device_list(result.release_error());
            return;
        }
    }

    // Without an event loop there is nobody to tell of changes, so this is a one-off listing
    if (!Core::EventLoop::is_running()) {
        on_device_list(enumerate_wasapi_devices(s_audio_device_watch->enumerator.Get()));
        return;
    }

    VERIFY(s_audio_device_watch->event_loop.load() == nullptr);
    s_audio_device_watch->on_device_list = move(on_device_list);
    s_audio_device_watch->event_loop.store(&Core::EventLoop::current());
    report_devices();
}

}
