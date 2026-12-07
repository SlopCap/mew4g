/**
 * OpenAL cross platform audio library
 * Copyright (C) 2024 by authors.
 * This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Library General Public
 *  License as published by the Free Software Foundation; either
 *  version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 *  License along with this library; if not, write to the
 *  Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 * Or go to http://www.gnu.org/copyleft/lgpl.html
 */

#include "config.h"

#include "sdl3.h"

#include <concepts>
#include <cstddef>
#include <cstring>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "alformat.hpp"
#include "alnumeric.h"
#include "altypes.hpp"
#include "core/device.h"
#include "gsl/gsl"
#include "pragmadefs.h"
#include "ringbuffer.h"

DIAGNOSTIC_PUSH
std_pragma("GCC diagnostic ignored \"-Wold-style-cast\"")
#include "SDL3/SDL_audio.h"
#include "SDL3/SDL_init.h"
#include "SDL3/SDL_stdinc.h"

#include "bridge/audio_out.h"

namespace {
constexpr auto DefaultPlaybackDeviceID = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
constexpr auto DefaultCaptureDeviceID = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
} /* namespace */
DIAGNOSTIC_POP;

#if HAVE_CXXMODULES
import logging;
#else
#include "core/logging.h"
#endif


namespace {

using namespace std::string_view_literals;

template<typename T>
using unique_sdl_ptr = std::unique_ptr<T, decltype([](gsl::owner<T*> ptr) { SDL_free(ptr); })>;


struct DeviceEntry {
    std::string mName;
    SDL_AudioDeviceID mPhysDeviceID{};
};

void EnumerateDevices(std::invocable<int*> auto&& get_devices, std::vector<DeviceEntry> &list)
    requires(std::same_as<std::invoke_result_t<decltype(get_devices), int*>, SDL_AudioDeviceID*>)
{
    auto numdevs = sys_int{};
    auto const devicelist = unique_sdl_ptr<SDL_AudioDeviceID>{get_devices(&numdevs.c_val)};
    if(!devicelist || numdevs < 0)
    {
        ERR("Failed to get playback devices: {}", SDL_GetError());
        return;
    }

    auto devids = std::span{devicelist.get(), numdevs.cast_to<usize>().c_val};
    auto newlist = std::vector<DeviceEntry>{};

    newlist.reserve(devids.size());
    std::ranges::transform(devids, std::back_inserter(newlist), [](SDL_AudioDeviceID const id)
    {
        auto *name = SDL_GetAudioDeviceName(id);
        if(!name) return DeviceEntry{};

        TRACE("Got device \"{}\", ID {}", name, id);
        return DeviceEntry{.mName = name, .mPhysDeviceID = id};
    });

    /* De-duplicate device names (append #2, #3, etc, as needed). */
    if(newlist.size() > 1)
    {
        for(auto const idx : std::views::iota(1_uz, newlist.size()))
        {
            auto &entry = newlist[idx];
            auto const namelist = newlist | std::views::take(idx)
                | std::views::transform(&DeviceEntry::mName);
            auto name_exists = [namelist](std::string_view const name) -> bool
            { return std::ranges::find(namelist, name) != namelist.end(); };

            if(name_exists(entry.mName))
            {
                auto count = 1u;
                auto newname = std::string{};
                do {
                    newname = al::format("{} #{}", entry.mName, ++count);
                } while(name_exists(newname));
                entry.mName = std::move(newname);
            }
        }
    }

    list.swap(newlist);
}

auto gPlaybackDevices = std::vector<DeviceEntry>{};
auto gCaptureDevices = std::vector<DeviceEntry>{};


[[nodiscard]] auto getDefaultDeviceName() noexcept -> std::string_view
{ return std::string_view{audio_out_device_name()}; }


struct Sdl3Playback final : BackendBase {
    explicit Sdl3Playback(gsl::not_null<DeviceBase*> const device) noexcept : BackendBase{device}
    { }
    ~Sdl3Playback() final;

    void fillBuffer(void *data, unsigned bytes) noexcept;

    void open(std::string_view name) final;
    auto reset() -> bool final;
    void start() final;
    void stop() final;

    AudioOutStream *mStream{nullptr};
    unsigned mNumChannels{0};
    unsigned mFrameSize{0};
};

Sdl3Playback::~Sdl3Playback()
{
    if(mStream)
        audio_out_close_stream(mStream);
    mStream = nullptr;
}


static auto BridgeFormat(DevFmtType type) noexcept -> uint16_t
{
    switch(type)
    {
    case DevFmtUByte: return static_cast<uint16_t>(AUDIO_OUT_U8);
    case DevFmtByte:  return static_cast<uint16_t>(AUDIO_OUT_S8);
    case DevFmtUShort:
    case DevFmtShort: return static_cast<uint16_t>(AUDIO_OUT_S16LSB);
    case DevFmtUInt:
    case DevFmtInt:   return static_cast<uint16_t>(AUDIO_OUT_S32LSB);
    case DevFmtFloat: return static_cast<uint16_t>(AUDIO_OUT_F32LSB);
    }
    return static_cast<uint16_t>(AUDIO_OUT_S16LSB);
}

static auto BridgeType(uint16_t format, DevFmtType fallback) noexcept -> DevFmtType
{
    switch(format)
    {
    case AUDIO_OUT_U8:     return DevFmtUByte;
    case AUDIO_OUT_S8:     return DevFmtByte;
    case AUDIO_OUT_S16LSB: return DevFmtShort;
    case AUDIO_OUT_S32LSB: return DevFmtInt;
    case AUDIO_OUT_F32LSB: return DevFmtFloat;
    default: return fallback;
    }
}

static void BridgeFill(void *user, void *data, uint32_t bytes) noexcept
{
    static_cast<Sdl3Playback*>(user)->fillBuffer(data, bytes);
}

void Sdl3Playback::fillBuffer(void *data, unsigned bytes) noexcept
{
    if(!bytes || !mFrameSize)
        return;
    mDevice->renderSamples(data, bytes / mFrameSize, mNumChannels);
}

void Sdl3Playback::open(std::string_view name)
{
    (void)name;
    mDeviceName = getDefaultDeviceName();
}

auto Sdl3Playback::reset() -> bool
{
    if(mStream)
        audio_out_close_stream(mStream);
    mStream = nullptr;

    audio_out_init();
    mStream = audio_out_open_stream(BridgeFormat(mDevice->FmtType),
        2u, mDevice->mSampleRate, BridgeFill, this);
    if(!mStream)
        throw al::backend_exception{al::backend_error::DeviceError,
            "Failed to create SDL audio bridge stream"};

    auto actual_format = uint16_t{};
    auto actual_channels = uint32_t{};
    auto actual_rate = uint32_t{};
    if(!audio_out_stream_format(mStream, &actual_format, &actual_channels, &actual_rate))
        throw al::backend_exception{al::backend_error::DeviceError,
            "Failed to get SDL audio bridge format"};

    mDevice->FmtType = BridgeType(actual_format, mDevice->FmtType);
    mNumChannels = actual_channels ? actual_channels : mDevice->channelsFromFmt();

    if(mNumChannels == 8)
        mDevice->FmtChans = DevFmtX71;
    else if(mNumChannels == 7)
        mDevice->FmtChans = DevFmtX61;
    else if(mNumChannels == 6)
        mDevice->FmtChans = DevFmtX51;
    else if(mNumChannels == 4)
        mDevice->FmtChans = DevFmtQuad;
    else if(mNumChannels >= 2)
        mDevice->FmtChans = DevFmtStereo;
    else
        mDevice->FmtChans = DevFmtMono;
    mDevice->mAmbiOrder = 0;

    if(actual_rate >= unsigned{MinOutputRate})
        mDevice->mSampleRate = actual_rate;

    mFrameSize = mDevice->bytesFromFmt() * mNumChannels;
    auto update_size = audio_out_stream_update_size(mStream);
    if(update_size >= 64)
    {
        mDevice->mUpdateSize = update_size;
        mDevice->mBufferSize = update_size * 2u;
    }
    else
        ERR("Invalid update size from SDL audio bridge: {}", static_cast<unsigned>(update_size));

    setDefaultWFXChannelOrder();
    return true;
}

void Sdl3Playback::start()
{ audio_out_start_stream(mStream); }

void Sdl3Playback::stop()
{ audio_out_stop_stream(mStream); }


struct Sdl3Capture final : BackendBase {
    explicit Sdl3Capture(gsl::not_null<DeviceBase*> const device) : BackendBase{device} { }
    ~Sdl3Capture() final;

    void audioCallback(SDL_AudioStream *stream, int additional_amount, int total_amount) noexcept;

    void open(std::string_view name) override;
    void start() override;
    void stop() override;
    void captureSamples(std::span<std::byte> outbuffer) override;
    auto availableSamples() -> std::size_t override;

    SDL_AudioDeviceID mDeviceID{0};
    SDL_AudioStream *mStream{nullptr};
    std::vector<std::byte> mBuffer;
    RingBufferPtr<std::byte> mRing;
};

Sdl3Capture::~Sdl3Capture()
{
    if(mStream)
        SDL_DestroyAudioStream(mStream);
    mStream = nullptr;
}


auto Sdl3Capture::audioCallback(SDL_AudioStream *stream, int /*additional_amount*/,
    int /*total_amount*/) noexcept -> void
try {
    auto const avail = sys_int{SDL_GetAudioStreamAvailable(stream)};
    if(auto const uavail = avail.cast_to<sys_uint>(); uavail != mBuffer.size())
        mBuffer.resize(uavail.c_val);

    auto const got = sys_int{SDL_GetAudioStreamData(stream, mBuffer.data(), avail.c_val)};
    if(got != avail)
        mBuffer.resize(got.cast_to<sys_uint>().c_val);

    std::ignore = mRing->write(mBuffer);
}
catch(std::exception &e) {
    ERR("Caught exception in capture callback: {}", e.what());
}


auto Sdl3Capture::open(std::string_view name) -> void
{
    const auto defaultDeviceName = getDefaultDeviceName();
    if(name.empty() || name == defaultDeviceName)
    {
        name = defaultDeviceName;
        mDeviceID = DefaultCaptureDeviceID;
    }
    else
    {
        if(gCaptureDevices.empty())
            EnumerateDevices(SDL_GetAudioRecordingDevices, gCaptureDevices);

        const auto iter = std::ranges::find(gCaptureDevices, name, &DeviceEntry::mName);
        if(iter == gCaptureDevices.end())
            throw al::backend_exception{al::backend_error::NoDevice, "No capture device named {}",
                name};

        mDeviceID = iter->mPhysDeviceID;
    }

    auto want = SDL_AudioSpec{};
    want.freq = gsl::narrow<int>(mDevice->mSampleRate);
    switch(mDevice->FmtType)
    {
    case DevFmtUByte:  want.format = SDL_AUDIO_U8;  break;
    case DevFmtByte:   want.format = SDL_AUDIO_S8;  break;
    case DevFmtShort:  want.format = SDL_AUDIO_S16; break;
    case DevFmtInt:    want.format = SDL_AUDIO_S32; break;
    case DevFmtFloat:  want.format = SDL_AUDIO_F32; break;
    case DevFmtUShort:
    case DevFmtUInt:
        throw al::backend_exception{al::backend_error::DeviceError,
            "Format not supported for capture: {}", DevFmtTypeString(mDevice->FmtType)};
    }
    want.channels = gsl::narrow<int>(mDevice->channelsFromFmt());

    static constexpr auto callback = [](void *ptr, SDL_AudioStream *stream, int additional_amount,
        int total_amount) noexcept
    {
        return static_cast<Sdl3Capture*>(ptr)->audioCallback(stream, additional_amount,
            total_amount);
    };
    mStream = SDL_OpenAudioDeviceStream(mDeviceID, &want, callback, this);
    if(not mStream)
        throw al::backend_exception{al::backend_error::DeviceError,
            "Failed to create capture stream: {}", SDL_GetError()};

    setDefaultWFXChannelOrder();

    /* Ensure a minimum ringbuffer size of 100ms. */
    mRing = RingBuffer<std::byte>::Create(std::max(mDevice->mBufferSize, mDevice->mSampleRate/10u),
        mDevice->frameSizeFromFmt(), false);

    mDeviceName = name;
}

void Sdl3Capture::start()
{
    if(not SDL_ResumeAudioStreamDevice(mStream))
        throw al::backend_exception{al::backend_error::DeviceError,
            "Failed to start capture device: {}", SDL_GetError()};
}

void Sdl3Capture::stop()
{
    if(not SDL_PauseAudioStreamDevice(mStream))
        ERR("Failed to stop capture device: {}", SDL_GetError());
}

auto Sdl3Capture::availableSamples() -> std::size_t
{ return mRing->readSpace(); }

void Sdl3Capture::captureSamples(std::span<std::byte> const outbuffer)
{ std::ignore = mRing->read(outbuffer); }

} // namespace

auto SDL3BackendFactory::getFactory() -> BackendFactory&
{
    static auto factory = SDL3BackendFactory{};
    return factory;
}

auto SDL3BackendFactory::init() -> bool
{
    audio_out_init();
    if(audio_out_device_count() == 0)
        return false;
    TRACE("Current SDL3 audio driver: \"{}\"", audio_out_driver_name());
    return true;
}

auto SDL3BackendFactory::querySupport(BackendType const type) -> bool
{ return type == BackendType::Playback; }

auto SDL3BackendFactory::queryEventSupport(alc::EventType const event, BackendType /*backend*/)
    -> alc::EventSupport
{
    switch(event)
    {
    case alc::EventType::DeviceAdded:
    case alc::EventType::DeviceRemoved:
        return alc::EventSupport::FullSupport;

    /* SDL3 doesn't report when the default device changes. This isn't too big
     * of a deal since we always report a separate "Default Device" as the
     * default, and SDL will automatically move between devices when using it.
     */
    case alc::EventType::DefaultDeviceChanged:
        break;
    }
    return alc::EventSupport::NoSupport;
}

auto SDL3BackendFactory::enumerate(BackendType const type) -> std::vector<std::string>
{
    auto outnames = std::vector<std::string>{};
    if(type == BackendType::Playback)
        outnames.emplace_back(getDefaultDeviceName());
    return outnames;
}

auto SDL3BackendFactory::createBackend(gsl::not_null<DeviceBase*> const device,
    BackendType const type) -> BackendPtr
{
    if(type == BackendType::Playback)
        return BackendPtr{new Sdl3Playback{device}};
    return nullptr;
}
