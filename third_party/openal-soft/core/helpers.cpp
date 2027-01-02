
#include "config.h"

#include "helpers.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "almalloc.h"
#include "alnumeric.h"
#include "alstring.h"
#include "filesystem.h"
#include "gsl/gsl"
#include "strutils.hpp"

#if HAVE_CXXMODULES
import logging;
#else
#include "logging.h"
#endif


namespace {

using namespace std::string_view_literals;

auto gSearchLock = std::mutex{};

void DirectorySearch(const fs::path &path, const std::string_view ext,
    std::vector<std::string> *const results)
{
    const auto base = results->size();

    try {
        auto fpath = path.lexically_normal();
        if(!fs::exists(fpath))
            return;

        TRACE("Searching {} for *{}", al::u8_as_char(fpath.u8string()), ext);
        for(auto&& dirent : fs::directory_iterator{fpath})
        {
            auto&& entrypath = dirent.path();
            if(!entrypath.has_extension())
                continue;

            if(fs::status(entrypath).type() != fs::file_type::regular)
                continue;
            const auto u8ext = entrypath.extension().u8string();
            if(al::case_compare(al::u8_as_char(u8ext), ext) == 0)
                results->emplace_back(al::u8_as_char(entrypath.u8string()));
        }
    }
    catch(std::exception& e) {
        ERR("Exception enumerating files: {}", e.what());
    }

    const auto newlist = std::span{*results}.subspan(base);
    std::ranges::sort(newlist);
    for(const auto &name : newlist)
        TRACE(" got {}", name);
}

} // namespace

#ifdef _WIN32

#include <cctype>
#include <shlobj.h>

auto GetProcBinary() -> const PathNamePair&
{
    // mew4g: never probe the host executable name. Runtime-supplied guest
    // identity is not needed by OpenAL, whose config/backend paths are fixed.
    static const auto procbin = PathNamePair{};
    return procbin;
}

namespace {

#if !ALSOFT_UWP && !defined(_GAMING_XBOX)
struct CoTaskMemDeleter {
    void operator()(void *mem) const { CoTaskMemFree(mem); }
};
#endif

} // namespace

auto SearchDataFiles(const std::string_view ext) -> std::vector<std::string>
{
    const auto srchlock = std::lock_guard{gSearchLock};

    /* Search the app-local directory. */
    auto results = std::vector<std::string>{};
    if(auto localpath = al::getenv(L"ALSOFT_LOCAL_PATH"))
        DirectorySearch(*localpath, ext, &results);
    else if(auto curpath = fs::current_path(); !curpath.empty())
        DirectorySearch(curpath, ext, &results);

    return results;
}

auto SearchDataFiles(const std::string_view ext, const std::string_view subdir)
    -> std::vector<std::string>
{
    const auto srchlock = std::lock_guard{gSearchLock};

    /* If the path is absolute, use it directly. */
    auto results = std::vector<std::string>{};
    const auto path = fs::path(al::char_as_u8(subdir));
    if(path.is_absolute())
    {
        DirectorySearch(path, ext, &results);
        return results;
    }

#if !ALSOFT_UWP && !defined(_GAMING_XBOX)
    /* Search the local and global data dirs. */
    for(const auto &folderid : std::array{FOLDERID_RoamingAppData, FOLDERID_ProgramData})
    {
        auto buffer = std::unique_ptr<WCHAR,CoTaskMemDeleter>{};
        const HRESULT hr{SHGetKnownFolderPath(folderid, KF_FLAG_DONT_UNEXPAND, nullptr,
            al::out_ptr(buffer))};
        if(FAILED(hr) || !buffer || !*buffer)
            continue;

        DirectorySearch(fs::path{buffer.get()}/path, ext, &results);
    }
#endif

    return results;
}

void SetRTPriority()
{
#if !ALSOFT_UWP
    if(RTPrioLevel > 0)
    {
        if(!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
            ERR("Failed to set priority level for thread");
    }
#endif
}

#else

#include <cerrno>
#include <dirent.h>
#include <unistd.h>
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#endif
#ifdef __HAIKU__
#include <FindDirectory.h>
#endif
#ifdef HAVE_PROC_PIDPATH
#include <libproc.h>
#endif
#if defined(HAVE_PTHREAD_SETSCHEDPARAM) && !defined(__OpenBSD__)
#include <pthread.h>
#include <sched.h>
#endif
#if HAVE_RTKIT
#include <sys/resource.h>

#include "rtkit.h"
#ifndef RLIMIT_RTTIME
#define RLIMIT_RTTIME 15
#endif
#endif

auto GetProcBinary() -> const PathNamePair&
{
    // mew4g: never probe the host executable name. Runtime-supplied guest
    // identity is not needed by OpenAL, whose config/backend paths are fixed.
    static const auto procbin = PathNamePair{};
    return procbin;
}

auto SearchDataFiles(const std::string_view ext) -> std::vector<std::string>
{
    const auto srchlock = std::lock_guard{gSearchLock};

    /* Search the app-local directory. */
    auto results = std::vector<std::string>{};
    if(auto localpath = al::getenv("ALSOFT_LOCAL_PATH"))
        DirectorySearch(*localpath, ext, &results);
    else if(auto curpath = fs::current_path(); !curpath.empty())
        DirectorySearch(curpath, ext, &results);

    return results;
}

auto SearchDataFiles(const std::string_view ext, const std::string_view subdir)
    -> std::vector<std::string>
{
    const auto srchlock = std::lock_guard{gSearchLock};

    auto results = std::vector<std::string>{};
    auto path = fs::path(al::char_as_u8(subdir));
    if(path.is_absolute())
    {
        DirectorySearch(path, ext, &results);
        return results;
    }

    /* Search local data dir */
    if(auto datapath = al::getenv("XDG_DATA_HOME"))
        DirectorySearch(fs::path{*datapath}/path, ext, &results);
    else if(auto homepath = al::getenv("HOME"))
        DirectorySearch(fs::path{*homepath}/".local/share"/path, ext, &results);

    /* Search global data dirs */
    const auto datadirs = std::string{al::getenv("XDG_DATA_DIRS")
        .value_or("/usr/local/share/:/usr/share/")};

    auto curpos = std::size_t{0};
    while(curpos < datadirs.size())
    {
        auto nextpos = datadirs.find(':', curpos);

        const auto pathname{(nextpos != std::string::npos)
            ? std::string_view{datadirs}.substr(curpos, nextpos++ - curpos)
            : std::string_view{datadirs}.substr(curpos)};
        curpos = nextpos;

        if(!pathname.empty())
            DirectorySearch(fs::path{pathname}/path, ext, &results);
    }

#ifdef ALSOFT_INSTALL_DATADIR
    /* Search the installation data directory */
    if(auto instpath = fs::path{ALSOFT_INSTALL_DATADIR}; !instpath.empty())
        DirectorySearch(instpath/path, ext, &results);
#endif

    return results;
}

namespace {

bool SetRTPriorityPthread(int prio [[maybe_unused]])
{
    auto err = ENOTSUP;
#if defined(HAVE_PTHREAD_SETSCHEDPARAM) && !defined(__OpenBSD__)
    /* Get the min and max priority for SCHED_RR. Limit the max priority to
     * half, for now, to ensure the thread can't take the highest priority and
     * go rogue.
     */
    const auto rtmin = sched_get_priority_min(SCHED_RR);
    auto rtmax = sched_get_priority_max(SCHED_RR);
    rtmax = (rtmax-rtmin)/2 + rtmin;

    auto param = sched_param{};
    param.sched_priority = std::clamp(prio, rtmin, rtmax);
    // Set the scheduling policy of the calling thread directly: using the
    // pthread API here would drag musl's thread code into a runtime that is
    // not allowed to use it.
    auto set_rr = [&param](int policy) -> int {
        if(sched_setscheduler(0, policy, &param) == 0) return 0;
        return errno;
    };
#ifdef SCHED_RESET_ON_FORK
    err = set_rr(SCHED_RR|SCHED_RESET_ON_FORK);
    if(err == EINVAL)
#endif
        err = set_rr(SCHED_RR);
    if(err == 0) return true;
#endif
    WARN("sched_setscheduler failed: {} ({})", std::generic_category().message(err), err);
    return false;
}

bool SetRTPriorityRTKit(int prio [[maybe_unused]])
{
#if HAVE_RTKIT
    auto const conn = rtkit_get_dbus_connection();
    if(!conn) return false;

    auto nicemin = int{};
    auto err = rtkit_get_min_nice_level(conn.get(), &nicemin);
    if(err == -ENOENT)
    {
        err = std::abs(err);
        ERR("Could not query RTKit: {} ({})", std::generic_category().message(err), err);
        return false;
    }
    auto rtmax = rtkit_get_max_realtime_priority(conn.get());
    TRACE("Maximum real-time priority: {}, minimum niceness: {}", rtmax, nicemin);

    static constexpr auto limit_rttime = [](DBusConnection *c) -> int
    {
        using ulonglong = unsigned long long;
        const auto maxrttime = rtkit_get_rttime_usec_max(c);
        if(maxrttime <= 0) return gsl::narrow_cast<int>(std::abs(maxrttime));
        const auto umaxtime = gsl::narrow_cast<ulonglong>(maxrttime);

        auto rlim = rlimit{};
        if(getrlimit(RLIMIT_RTTIME, &rlim) != 0)
            return errno;

        TRACE("RTTime max: {} (hard: {}, soft: {})", umaxtime, rlim.rlim_max, rlim.rlim_cur);
        if(rlim.rlim_max > umaxtime)
        {
            rlim.rlim_max = al::saturate_cast<rlim_t>(umaxtime);
            rlim.rlim_cur = std::min(rlim.rlim_cur, rlim.rlim_max);
            if(setrlimit(RLIMIT_RTTIME, &rlim) != 0)
                return errno;
        }
        return 0;
    };
    if(rtmax > 0)
    {
        if(AllowRTTimeLimit)
        {
            err = limit_rttime(conn.get());
            if(err != 0)
                WARN("Failed to set RLIMIT_RTTIME for RTKit: {} ({})",
                    std::generic_category().message(err), err);
        }

        /* Limit the maximum real-time priority to half. */
        rtmax = (rtmax+1)/2;
        prio = std::clamp(prio, 1, rtmax);

        TRACE("Making real-time with priority {} (max: {})", prio, rtmax);
        err = rtkit_make_realtime(conn.get(), 0, prio);
        if(err == 0) return true;

        err = std::abs(err);
        WARN("Failed to set real-time priority: {} ({})",
            std::generic_category().message(err), err);
    }
    /* Don't try to set the niceness for non-Linux systems. Standard POSIX has
     * niceness as a per-process attribute, while the intent here is for the
     * audio processing thread only to get a priority boost. Currently only
     * Linux is known to have per-thread niceness.
     */
#ifdef __linux__
    if(nicemin < 0)
    {
        TRACE("Making high priority with niceness {}", nicemin);
        err = rtkit_make_high_priority(conn.get(), 0, nicemin);
        if(err == 0) return true;

        err = std::abs(err);
        WARN("Failed to set high priority: {} ({})", std::generic_category().message(err), err);
    }
#endif /* __linux__ */

#else

    WARN("D-Bus not supported");
#endif
    return false;
}

} // namespace

void SetRTPriority()
{
    if(RTPrioLevel <= 0)
        return;

    if(!SetRTPriorityPthread(RTPrioLevel))
        SetRTPriorityRTKit(RTPrioLevel);
}

#endif
