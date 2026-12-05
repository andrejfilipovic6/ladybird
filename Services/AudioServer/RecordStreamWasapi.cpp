/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Atomic.h>
#include <AK/ScopeGuard.h>
#include <AudioServer/PlatformAudio.h>
#include <LibAudio/RecordStream.h>
#include <LibThreading/Thread.h>

#include <AK/Windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

namespace Audio {

using Microsoft::WRL::ComPtr;

#define TRY_HR(expression)                                                        \
    ({                                                                            \
        AK_IGNORE_DIAGNOSTIC("-Wshadow", HRESULT&& _temporary_hr = (expression)); \
        if (FAILED(_temporary_hr)) [[unlikely]]                                   \
            return Error::from_windows_error(_temporary_hr);                      \
    })

static ErrorOr<ComPtr<IMMDevice>> find_input_device(StringView device_id)
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    TRY_HR(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)));

    ComPtr<IMMDevice> device;
    constexpr auto wasapi_input_prefix = "wasapi:input:"sv;
    if (device_id.starts_with(wasapi_input_prefix)) {
        auto id = TRY(to_wide_string(device_id.substring_view(wasapi_input_prefix.length())));
        if (SUCCEEDED(enumerator->GetDevice(id.data(), &device)))
            return device;
    }

    TRY_HR(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device));
    return device;
}

class RecordStreamWasapi final : public RecordStream {
public:
    static ErrorOr<NonnullRefPtr<RecordStreamWasapi>> create(SampleSpecification const& requested_specification, StringView device_id, RecordCallback callback)
    {
        auto stream = TRY(adopt_nonnull_ref_or_enomem(new (nothrow) RecordStreamWasapi(move(callback))));
        TRY(stream->initialize(requested_specification, device_id));
        return stream;
    }

    virtual ~RecordStreamWasapi() override
    {
        if (m_capture_thread) {
            m_exit_requested.store(true);
            SetEvent(m_buffer_event);
            (void)m_capture_thread->join();
        }
        if (m_audio_client)
            m_audio_client->Stop();
        if (m_buffer_event)
            CloseHandle(m_buffer_event);
    }

    virtual SampleSpecification const& sample_specification() const override { return m_specification; }

private:
    explicit RecordStreamWasapi(RecordCallback callback)
        : m_callback(move(callback))
    {
    }

    ErrorOr<void> initialize(SampleSpecification const& requested_specification, StringView device_id)
    {
        TRY_HR(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

        auto device = TRY(find_input_device(device_id));
        TRY_HR(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &m_audio_client));

        // FIXME: Support channel layouts beyond mono and stereo.
        auto channel_count = requested_specification.channel_count() == 1 ? 1u : 2u;
        m_specification = SampleSpecification(requested_specification.sample_rate(), channel_count == 1 ? ChannelMap::mono() : ChannelMap::stereo());

        WAVEFORMATEXTENSIBLE format {};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = channel_count;
        format.Format.nSamplesPerSec = m_specification.sample_rate();
        format.Format.nBlockAlign = channel_count * sizeof(float);
        format.Format.nAvgBytesPerSec = format.Format.nSamplesPerSec * format.Format.nBlockAlign;
        format.Format.wBitsPerSample = 32;
        format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = 32;
        format.dwChannelMask = channel_count == 1 ? KSAUDIO_SPEAKER_MONO : KSAUDIO_SPEAKER_STEREO;
        format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

        // NB: The audio engine converts from the format of the device to this one
        DWORD stream_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | AUDCLNT_STREAMFLAGS_NOPERSIST;
        TRY_HR(m_audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, stream_flags, 0, 0, &format.Format, nullptr));
        TRY_HR(m_audio_client->GetService(IID_PPV_ARGS(&m_capture_client)));

        m_buffer_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!m_buffer_event)
            return Error::from_windows_error();
        TRY_HR(m_audio_client->SetEventHandle(m_buffer_event));
        TRY_HR(m_audio_client->Start());

        m_capture_thread = TRY(Threading::Thread::try_create("Audio Capture"sv, [this] { return capture_thread_loop(); }));
        m_capture_thread->start();
        return {};
    }

    intptr_t capture_thread_loop()
    {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
            return 1;
        ScopeGuard uninitialize_com = [] { CoUninitialize(); };

        DWORD task_index = 0;
        HANDLE task_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
        ScopeGuard revert_thread_priority = [&] {
            if (task_handle)
                AvRevertMmThreadCharacteristics(task_handle);
        };

        auto channel_count = m_specification.channel_count();
        while (!m_exit_requested.load()) {
            WaitForSingleObject(m_buffer_event, INFINITE);

            while (!m_exit_requested.load()) {
                BYTE* data = nullptr;
                UINT32 frame_count = 0;
                DWORD flags = 0;
                UINT64 position_in_100ns = 0;
                auto result = m_capture_client->GetBuffer(&data, &frame_count, &flags, nullptr, &position_in_100ns);
                if (result == AUDCLNT_S_BUFFER_EMPTY)
                    break;
                if (FAILED(result)) {
                    warnln("Unable to capture audio: {}", Error::from_windows_error(result));
                    return 1;
                }

                auto sample_count = static_cast<size_t>(frame_count) * channel_count;
                auto samples = ReadonlyBytes { data, sample_count * sizeof(float) };
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    m_silence.resize(sample_count);
                    samples = m_silence.span().reinterpret<u8 const>();
                }

                // NB: The position is on the clock of QueryPerformanceCounter, as MonotonicTime is
                auto now = MonotonicTime::now();
                auto captured_at = now - AK::Duration::from_nanoseconds(now.nanoseconds() - static_cast<i64>(position_in_100ns) * 100);
                if (frame_count > 0)
                    m_callback(samples, m_specification, captured_at);

                m_capture_client->ReleaseBuffer(frame_count);
            }
        }
        return 0;
    }

    SampleSpecification m_specification;
    ComPtr<IAudioClient> m_audio_client;
    ComPtr<IAudioCaptureClient> m_capture_client;
    HANDLE m_buffer_event { nullptr };
    RefPtr<Threading::Thread> m_capture_thread;
    Atomic<bool> m_exit_requested { false };
    Vector<float> m_silence;
    RecordCallback m_callback;
};

NonnullRefPtr<RecordStream::CreatePromise> create_platform_record_stream(SampleSpecification const& specification, u32, StringView device_id, RecordStream::RecordCallback callback)
{
    auto promise = RecordStream::CreatePromise::construct();
    auto stream_or_error = RecordStreamWasapi::create(specification, device_id, move(callback));
    if (stream_or_error.is_error()) {
        promise->reject(stream_or_error.release_error());
        return promise;
    }

    NonnullRefPtr<RecordStream> stream = stream_or_error.release_value();
    promise->resolve(move(stream));
    return promise;
}

}
