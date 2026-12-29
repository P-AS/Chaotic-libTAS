/*
    Copyright 2015-2026 Clément Gallet <clement.gallet@ens-lyon.org>

    This file is part of libTAS.

    libTAS is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    libTAS is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with libTAS.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "Config.h"
#include "utils.h"
#include "KeyMapping.h"

#include <QtCore/QSettings>
#include <algorithm>
#include <fcntl.h>
#include <unistd.h> // access
#include <iostream>
#include <filesystem>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>
#include <vector>

QString Config::iniPath(const std::filesystem::path& gamepath) const {
    std::filesystem::path iniFile = configdir / gamepath.filename();
    iniFile += ".ini";
    return QString(iniFile.c_str());
}

bool Config::applyCliSetting(const std::string& key, const std::string& value)
{
    /* Parse the value only as the type expected by the key, and throw
     * std::invalid_argument if the whole value is not of that type */
    auto invalid = [&](const char* type) {
        return std::invalid_argument("Invalid value \"" + value + "\" for setting " + key + ", expected " + type);
    };
    auto parseNumber = [&](auto convert, const char* type) {
        size_t pos = 0;
        try {
            auto v = convert(value, &pos);
            if (pos == value.size())
                return v;
        }
        catch (const std::logic_error&) {}
        throw invalid(type);
    };
    auto intValue = [&] { return parseNumber([](const std::string& v, size_t* pos) { return std::stoi(v, pos); }, "an integer"); };
    auto uintValue = [&] {
        if (!value.empty() && value[0] == '-')
            throw invalid("an unsigned integer");
        unsigned long v = parseNumber([](const std::string& v, size_t* pos) { return std::stoul(v, pos); }, "an unsigned integer");
        if (v > std::numeric_limits<unsigned int>::max())
            throw invalid("an unsigned integer");
        return static_cast<unsigned int>(v);
    };
    auto int64Value = [&] { return static_cast<int64_t>(parseNumber([](const std::string& v, size_t* pos) { return std::stoll(v, pos); }, "an integer")); };
    auto floatValue = [&] { return parseNumber([](const std::string& v, size_t* pos) { return std::stof(v, pos); }, "a number"); };
    auto boolValue = [&] {
        if (value == "true" || value == "1" || value == "yes")
            return true;
        if (value == "false" || value == "0" || value == "no")
            return false;
        throw invalid("true or false");
    };

    /* SharedConfig fields – key names match QSettings keys in save()/load() */
    if      (key == "speed_divisor")            sc.speed_divisor = intValue();
    else if (key == "fastforward")              sc.fastforward = boolValue();
    else if (key == "fastforward_mode")         sc.fastforward_mode = intValue();
    else if (key == "fastforward_render")       sc.fastforward_render = intValue();
    else if (key == "logging_console")          sc.logging_console = boolValue();
    else if (key == "logging_file")             sc.logging_file = boolValue();
    else if (key == "logging_status") { /* Former setting: 0 none, 1 console, 2 file */
        int status = intValue();
        sc.logging_console = (status == 1);
        sc.logging_file = (status == 2);
        /* The values that this setting gives must not be saved either */
        cli_overridden_keys.insert("logging_console");
        cli_overridden_keys.insert("logging_file");
    }
    else if (key == "logging_level")            sc.logging_level = static_cast<LogLevel>(uintValue());
    else if (key == "logging_include_flags")    sc.logging_include_flags = uintValue();
    else if (key == "logging_exclude_flags")    sc.logging_exclude_flags = uintValue();
    else if (key == "framerate_num")            sc.initial_framerate_num = uintValue();
    else if (key == "framerate_den")            sc.initial_framerate_den = uintValue();
    else if (key == "mouse_support")            sc.mouse_support = boolValue();
    else if (key == "mouse_mode_relative")      sc.mouse_mode_relative = boolValue();
    else if (key == "mouse_prevent_warp")       sc.mouse_prevent_warp = boolValue();
    else if (key == "mouse_ignore_window_coords") sc.mouse_ignore_window_coords = boolValue();
    else if (key == "nb_controllers")           sc.nb_controllers = intValue();
    else if (key == "screen_width")             sc.screen_width = intValue();
    else if (key == "screen_height")            sc.screen_height = intValue();
    else if (key == "osd")                      sc.osd = boolValue();
    else if (key == "osd_encode")               sc.osd_encode = boolValue();
    else if (key == "osd_lua")                  sc.osd_lua = boolValue();
    else if (key == "osd_font_size")            sc.osd_font_size = floatValue();
    else if (key == "prevent_savefiles")        sc.prevent_savefiles = boolValue();
    else if (key == "audio_bitdepth")           sc.audio_bitdepth = intValue();
    else if (key == "audio_channels")           sc.audio_channels = intValue();
    else if (key == "audio_frequency")          sc.audio_frequency = intValue();
    else if (key == "audio_gain")               sc.audio_gain = floatValue();
    else if (key == "audio_mute")               sc.audio_mute = boolValue();
    else if (key == "audio_disabled")           sc.audio_disabled = boolValue();
    else if (key == "openal_soft")              sc.openal_soft = boolValue();
    else if (key == "locale")                   sc.locale = intValue();
    else if (key == "virtual_steam")            sc.virtual_steam = boolValue();
    else if (key == "steam_cloud")              sc.steam_cloud = boolValue();
    else if (key == "opengl_soft")              sc.opengl_soft = boolValue();
    else if (key == "opengl_quality")           sc.opengl_quality = intValue();
    else if (key == "async_events")             sc.async_events = intValue();
    else if (key == "wait_timeout")             sc.wait_timeout = intValue();
    else if (key == "sleep_handling")           sc.sleep_handling = intValue();
    else if (key == "debug_state")              sc.debug_state = intValue();
    else if (key == "game_specific_timing")     sc.game_specific_timing = intValue();
    else if (key == "game_specific_sync")       sc.game_specific_sync = intValue();
    else if (key == "video_codec")              sc.video_codec = intValue();
    else if (key == "video_bitrate")            sc.video_bitrate = intValue();
    else if (key == "video_framerate_num")      sc.video_framerate_num = intValue();
    else if (key == "video_framerate_den")      sc.video_framerate_den = intValue();
    else if (key == "video_width")              sc.video_width = intValue();
    else if (key == "video_height")             sc.video_height = intValue();
    else if (key == "video_filter")             sc.video_filter = intValue();
    else if (key == "audio_codec")              sc.audio_codec = intValue();
    else if (key == "audio_bitrate")            sc.audio_bitrate = intValue();
    else if (key == "savestate_settings")       sc.savestate_settings = intValue();
    /* Initial time fields (come from movie, not from ini, so no existing key) */
    else if (key == "initial_time_sec")         sc.initial_time_sec = int64Value();
    else if (key == "initial_time_nsec")        sc.initial_time_nsec = int64Value();
    else if (key == "initial_monotonic_time_sec")  sc.initial_monotonic_time_sec = int64Value();
    else if (key == "initial_monotonic_time_nsec") sc.initial_monotonic_time_nsec = int64Value();
    /* Time-tracking: main_gettimes_threshold.<function>=N (or sec_ for the
     * secondary threads), -1 to disable */
    else if (key.rfind("main_gettimes_threshold.", 0) == 0 || key.rfind("sec_gettimes_threshold.", 0) == 0) {
        static const char* const names[SharedConfig::TIMETYPE_NUMTRACKEDTYPES] = {
            "time", "gettimeofday", "clock", "clock_gettime_realtime",
            "clock_gettime_monotonic", "sdl_getticks", "sdl_getperformancecounter",
            "gettickcount", "gettickcount64", "queryperformancecounter"};
        size_t dot = key.find('.');
        std::string array = key.substr(0, dot);
        std::string name = key.substr(dot + 1);
        int t = 0;
        while (t < SharedConfig::TIMETYPE_NUMTRACKEDTYPES && name != names[t])
            t++;
        if (t == SharedConfig::TIMETYPE_NUMTRACKEDTYPES) {
            std::string list;
            for (const char* n : names)
                list += std::string(list.empty() ? "" : ", ") + n;
            throw std::invalid_argument("Unknown time function \"" + name + "\" for " + array + ", expected one of: " + list);
        }
        if (array == "main_gettimes_threshold")
            sc.main_gettimes_threshold[t] = intValue();
        else
            sc.sec_gettimes_threshold[t] = intValue();
        /* Record the key of the ini file, so that the value is not saved */
        cli_overridden_keys.insert(array + "/" + std::to_string(t + 1) + "/value");
        return true;
    }
    /* Game settings outside SharedConfig */
    else if (key == "libdir")                   libdir = value;
    else if (key == "rundir")                   rundir = value;
    else if (key == "on_movie_end")             on_movie_end = intValue();
    else if (key == "autosave")                 autosave = boolValue();
    else if (key == "autosave_delay_sec")       autosave_delay_sec = parseNumber([](const std::string& v, size_t* pos) { return std::stod(v, pos); }, "a number");
    else if (key == "autosave_frames")          autosave_frames = intValue();
    else if (key == "autosave_count")           autosave_count = intValue();
    else if (key == "auto_restart")             auto_restart = boolValue();
    else if (key == "mouse_warp")               mouse_warp = boolValue();
    else if (key == "mouse_outside_source")     mouse_outside_source = intValue();
    else if (key == "mouse_read_unfocused")     mouse_read_unfocused = boolValue();
    else if (key == "use_proton")               use_proton = boolValue();
    else if (key == "proton_path")              proton_path = value;
    /* General settings (libTAS.ini) */
    else if (key == "debugger")                 debugger = intValue();
    else if (key == "strace_events")            strace_events = value;
    else if (key == "allow_downloads")          allow_downloads = intValue();
    else if (key == "datadir" || key == "steamuserdir" || key == "tempmoviedir" ||
             key == "savestatedir" || key == "ramsearchdir" ||
             key == "extralib32dir" || key == "extralib64dir") {
        std::filesystem::path& dir = (key == "datadir") ? datadir :
                                     (key == "steamuserdir") ? steamuserdir :
                                     (key == "tempmoviedir") ? tempmoviedir :
                                     (key == "savestatedir") ? savestatedir :
                                     (key == "ramsearchdir") ? ramsearchdir :
                                     (key == "extralib32dir") ? extralib32dir : extralib64dir;
        dir = value;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    }
    else return false;

    cli_overridden_keys.insert(key);
    return true;
}

/* Settings given on the command line only apply to this run, so remember the
 * values of these keys in an ini file before saving, to put them back after */
static std::map<QString, QVariant> keepCliValues(QSettings& settings, const std::unordered_set<std::string>& keys)
{
    std::map<QString, QVariant> values;
    for (const auto& key : keys)
        for (const QString& path : {QString(key.c_str()), QString("shared/") + key.c_str()})
            if (settings.contains(path))
                values[path] = settings.value(path);
    return values;
}

static void restoreCliValues(QSettings& settings, const std::unordered_set<std::string>& keys, const std::map<QString, QVariant>& values)
{
    for (const auto& key : keys) {
        for (const QString& path : {QString(key.c_str()), QString("shared/") + key.c_str()}) {
            auto it = values.find(path);
            if (it != values.end())
                settings.setValue(path, it->second);
            else
                settings.remove(path);
        }
    }
}

void Config::save(const std::filesystem::path& gamepath) {
    /* Save only if game file exists */
    if (!std::filesystem::exists(gamepath))
        return;

    /* Save the gamepath in recent gamepaths */
    std::erase(recent_gamepaths, gamepath);
    recent_gamepaths.push_front(gamepath);

    /* Save the option in recent options */
    std::erase(recent_args, gameargs);
    recent_args.push_front(gameargs);

    /* Open the general preferences */
    std::filesystem::path generalPath = configdir / "libTAS.ini";

    QSettings general_settings(QString(generalPath.c_str()), QSettings::IniFormat);
    general_settings.setFallbacksEnabled(false);
    auto general_cli_values = keepCliValues(general_settings, cli_overridden_keys);

    general_settings.remove("recent_gamepaths");
    general_settings.beginWriteArray("recent_gamepaths");
    int i = 0;
    for (auto& path : recent_gamepaths) {
        general_settings.setArrayIndex(i++);
        general_settings.setValue("gamepath", path.c_str());
        if (i > 10) break;
    }
    general_settings.endArray();

    general_settings.setValue("debugger", debugger);
    general_settings.setValue("strace_events", strace_events.c_str());
    general_settings.setValue("allow_downloads", allow_downloads);

    general_settings.setValue("datadir", datadir.c_str());
    general_settings.setValue("steamuserdir", steamuserdir.c_str());
    general_settings.setValue("tempmoviedir", tempmoviedir.c_str());
    general_settings.setValue("savestatedir", savestatedir.c_str());
    general_settings.setValue("ramsearchdir", ramsearchdir.c_str());
    general_settings.setValue("extralib32dir", extralib32dir.c_str());
    general_settings.setValue("extralib64dir", extralib64dir.c_str());

    /* Open the preferences for the game */
    QSettings settings(iniPath(gamepath), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    auto game_cli_values = keepCliValues(settings, cli_overridden_keys);

    /* Save recent options */
    settings.remove("recent_args");
    settings.beginWriteArray("recent_args");
    i = 0;
    for (auto& args : recent_args) {
        settings.setArrayIndex(i++);
        settings.setValue("args", args.c_str());
        if (i > 10) break;
    }
    settings.endArray();

    settings.setValue("gameargs", gameargs.c_str());
    settings.setValue("moviefile", moviefile.c_str());
    settings.setValue("dumpfile", dumpfile.c_str());
    settings.setValue("screenshotfile", screenshotfile.c_str());
    settings.setValue("ffmpegoptions", ffmpegoptions.c_str());
    settings.setValue("libdir", libdir.c_str());
    settings.setValue("rundir", rundir.c_str());
    settings.setValue("on_movie_end", on_movie_end);
    settings.setValue("autosave", autosave);
    settings.setValue("autosave_delay_sec", autosave_delay_sec);
    settings.setValue("autosave_frames", autosave_frames);
    settings.setValue("autosave_count", autosave_count);
    settings.setValue("auto_restart", auto_restart);
    settings.setValue("mouse_warp", mouse_warp);
    settings.setValue("mouse_outside_source", mouse_outside_source);
    settings.setValue("mouse_read_unfocused", mouse_read_unfocused);
    settings.setValue("use_proton", use_proton);
    settings.setValue("proton_path", proton_path.c_str());

    settings.remove("env_overrides");
    settings.beginWriteArray("env_overrides");
    i = 0;
    for (const auto& env_var : env_overrides) {
        settings.setArrayIndex(i++);
        settings.setValue("name", env_var.first.c_str());
        settings.setValue("value", env_var.second.c_str());
    }
    settings.endArray();

    settings.setValue("editor_autoscroll", editor_autoscroll);
    settings.setValue("editor_rewind_seek", editor_rewind_seek);
    settings.setValue("editor_rewind_fastforward", editor_rewind_fastforward);
    settings.setValue("editor_panel_marker", editor_panel_marker);
    settings.setValue("editor_marker_pause", editor_marker_pause);
    settings.setValue("editor_move_marker", editor_move_marker);

    settings.beginGroup("keymapping");

    settings.remove("hotkeys");
    settings.beginWriteArray("hotkeys");
    i = 0;
    for (auto& hmap : km->hotkey_mapping) {
        settings.setArrayIndex(i++);
        settings.setValue("keysym", hmap.first);
        settings.setValue("hotkey", QVariant::fromValue(hmap.second));
    }
    settings.endArray();

    settings.remove("inputs");
    settings.beginWriteArray("inputs");

    i = 0;
    for (auto& imap : km->input_mapping) {
        settings.setArrayIndex(i++);
        settings.setValue("keysym", imap.first);
        settings.setValue("input", QVariant::fromValue(imap.second));
    }
    settings.endArray();

    settings.endGroup();

    settings.beginGroup("shared");

    settings.setValue("speed_divisor", sc.speed_divisor);
    settings.setValue("fastforward_mode", sc.fastforward_mode);
    settings.setValue("fastforward_render", sc.fastforward_render);
    settings.setValue("logging_console", sc.logging_console);
    settings.setValue("logging_file", sc.logging_file);
    settings.remove("logging_status"); /* Former setting */
    settings.setValue("logging_level", sc.logging_level);
    settings.setValue("logging_include_flags", sc.logging_include_flags);
    settings.setValue("logging_exclude_flags", sc.logging_exclude_flags);
    settings.setValue("framerate_num", sc.initial_framerate_num);
    settings.setValue("framerate_den", sc.initial_framerate_den);
    settings.setValue("mouse_support", sc.mouse_support);
    settings.setValue("mouse_mode_relative", sc.mouse_mode_relative);
    settings.setValue("mouse_prevent_warp", sc.mouse_prevent_warp);
    settings.setValue("mouse_ignore_window_coords", sc.mouse_ignore_window_coords);
    settings.setValue("nb_controllers", sc.nb_controllers);
    settings.setValue("screen_width", sc.screen_width);
    settings.setValue("screen_height", sc.screen_height);
    settings.setValue("osd", sc.osd);
    settings.setValue("osd_encode", sc.osd_encode);
    settings.setValue("osd_lua", sc.osd_lua);
    settings.setValue("osd_font_size", sc.osd_font_size);
    settings.setValue("prevent_savefiles", sc.prevent_savefiles);
    settings.setValue("audio_bitdepth", sc.audio_bitdepth);
    settings.setValue("audio_channels", sc.audio_channels);
    settings.setValue("audio_frequency", sc.audio_frequency);
    settings.setValue("audio_gain", sc.audio_gain);
    settings.setValue("audio_mute", sc.audio_mute);
    settings.setValue("audio_disabled", sc.audio_disabled);
    settings.setValue("video_codec", sc.video_codec);
    settings.setValue("video_bitrate", sc.video_bitrate);
    settings.setValue("video_framerate_num", sc.video_framerate_num);
    settings.setValue("video_framerate_den", sc.video_framerate_den);
    settings.setValue("video_width", sc.video_width);
    settings.setValue("video_height", sc.video_height);
    settings.setValue("video_filter", sc.video_filter);
    settings.setValue("audio_codec", sc.audio_codec);
    settings.setValue("audio_bitrate", sc.audio_bitrate);
    settings.setValue("locale", sc.locale);
    settings.setValue("virtual_steam", sc.virtual_steam);
    settings.setValue("steam_cloud", sc.steam_cloud);
    settings.setValue("openal_soft", sc.openal_soft);
    settings.setValue("opengl_soft", sc.opengl_soft);
    settings.setValue("opengl_quality", sc.opengl_quality);
    settings.setValue("async_events", sc.async_events);
    settings.setValue("wait_timeout", sc.wait_timeout);
    settings.setValue("sleep_handling", sc.sleep_handling);
    settings.setValue("game_specific_timing", sc.game_specific_timing);
    settings.setValue("game_specific_sync", sc.game_specific_sync);

    settings.beginWriteArray("main_gettimes_threshold");
    for (int t=0; t<SharedConfig::TIMETYPE_NUMTRACKEDTYPES; t++) {
        settings.setArrayIndex(t);
        settings.setValue("value", sc.main_gettimes_threshold[t]);
    }
    settings.endArray();

    settings.setValue("savestate_settings", sc.savestate_settings);

    settings.endGroup();

    restoreCliValues(general_settings, cli_overridden_keys, general_cli_values);
    restoreCliValues(settings, cli_overridden_keys, game_cli_values);
}

void Config::saveMcpSettings() {
    std::filesystem::path generalPath = configdir / "libTAS.ini";
    QSettings general_settings(QString(generalPath.c_str()), QSettings::IniFormat);
    general_settings.setFallbacksEnabled(false);

    general_settings.setValue("mcp_allow_changes", mcp_allow_changes);
}

void Config::saveDefaultFfmpeg(const std::filesystem::path& gamepath) {
    /* Save only if game file exists */
    if (!std::filesystem::exists(gamepath))
        return;

    /* Open the general preferences */
    std::filesystem::path generalPath = configdir / "libTAS.ini";
    QSettings general_settings(QString(generalPath.c_str()), QSettings::IniFormat);

    general_settings.setFallbacksEnabled(false);

    general_settings.setValue("ffmpegoptions", ffmpegoptions.c_str());
}

/* Directory where programs store their data */
static std::filesystem::path dataHome()
{
    const char* path = getenv("XDG_DATA_HOME");
    if (path)
        return path;
    return std::filesystem::path(getenv("HOME")) / ".local" / "share";
}

bool Config::canImport(const std::filesystem::path& original_configdir) const
{
    std::error_code ec;
    if (!std::filesystem::exists(original_configdir / "libTAS.ini", ec))
        return false;

    QSettings settings(QString((configdir / "libTAS.ini").c_str()), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    return !settings.value("import_asked", false).toBool();
}

bool Config::canMovePrefixes(const std::filesystem::path& original_configdir) const
{
    /* With another data directory, we use the same one, and its prefixes */
    const std::filesystem::path original_datadir = dataHome() / "libTAS";
    QSettings settings(QString((original_configdir / "libTAS.ini").c_str()), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    if (settings.value("datadir", original_datadir.c_str()).toString().toStdString() != original_datadir.string())
        return false;

    std::error_code ec;
    const std::filesystem::path prefixes = original_datadir / "proton";
    return std::filesystem::is_directory(prefixes, ec) && !std::filesystem::is_empty(prefixes, ec) && !ec;
}

void Config::setImportAsked() const
{
    QSettings settings(QString((configdir / "libTAS.ini").c_str()), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);
    settings.setValue("import_asked", true);
}

/* Move a directory, also to another filesystem. When it fails, the original is
 * left as it was */
static void moveDirectory(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec)
{
    std::filesystem::rename(from, to, ec);
    if (ec != std::errc::cross_device_link)
        return;

    ec.clear();
    std::filesystem::copy(from, to, std::filesystem::copy_options::recursive | std::filesystem::copy_options::copy_symlinks, ec);
    std::error_code remove_ec;
    std::filesystem::remove_all(ec ? to : from, remove_ec);
}

std::string Config::importSettings(const std::filesystem::path& original_configdir, bool move_prefixes) const
{
    const std::filesystem::path original_datadir = dataHome() / "libTAS";
    const std::filesystem::path new_datadir = dataHome() / "Chaotic-libTAS";
    const auto options = std::filesystem::copy_options::recursive | std::filesystem::copy_options::copy_symlinks;

    std::string errors;
    std::error_code ec;
    auto checkError = [&errors, &ec] (const std::filesystem::path& path) {
        if (ec)
            errors += path.string() + ": " + ec.message() + "\n";
        ec.clear();
    };

    std::filesystem::copy(original_configdir, configdir, options | std::filesystem::copy_options::overwrite_existing, ec);
    checkError(original_configdir);

    /* The directories are always saved. Forget those that are in the default
     * data directory of the original libTAS, otherwise both programs would
     * delete the savestates of each other. */
    {
        const std::string original_prefix = original_datadir.string() + "/";
        QSettings settings(QString((configdir / "libTAS.ini").c_str()), QSettings::IniFormat);
        settings.setFallbacksEnabled(false);
        for (const char* key : {"datadir", "steamuserdir", "tempmoviedir", "savestatedir", "ramsearchdir", "extralib32dir", "extralib64dir"}) {
            const std::string dir = settings.value(key).toString().toStdString() + "/";
            if (dir.compare(0, original_prefix.size(), original_prefix) == 0)
                settings.remove(key);
        }
    }

    std::filesystem::create_directories(new_datadir / "proton", ec);
    checkError(new_datadir);

    /* Savestates are left out: they are large, and are removed at each start */
    for (const char* dir : {"movie", "steam", "lib_i386", "lib_amd64"}) {
        if (std::filesystem::exists(original_datadir / dir, ec))
            std::filesystem::copy(original_datadir / dir, new_datadir / dir, options | std::filesystem::copy_options::skip_existing, ec);
        checkError(original_datadir / dir);
    }

    if (move_prefixes) {
        /* List them first, as moving them changes the directory */
        std::vector<std::filesystem::path> prefixes;
        for (std::filesystem::directory_iterator it(original_datadir / "proton", ec), end; !ec && (it != end); it.increment(ec))
            prefixes.push_back(it->path());
        checkError(original_datadir / "proton");

        for (const auto& prefix : prefixes) {
            const std::filesystem::path to = new_datadir / "proton" / prefix.filename();
            if (std::filesystem::exists(to, ec))
                ec = std::make_error_code(std::errc::file_exists);
            else
                moveDirectory(prefix, to, ec);
            checkError(prefix);
        }
    }

    return errors;
}

void Config::load(const std::filesystem::path& gamepath) {

    /* Open the general preferences */
    std::filesystem::path generalPath = configdir / "libTAS.ini";
    QSettings general_settings(QString(generalPath.c_str()), QSettings::IniFormat);
    general_settings.setFallbacksEnabled(false);

    int size = general_settings.beginReadArray("recent_gamepaths");
    if (size > 0)
        recent_gamepaths.clear();
    for (int i = 0; i < size; ++i) {
        general_settings.setArrayIndex(i);
        std::string path = general_settings.value("gamepath").toString().toStdString();
        recent_gamepaths.push_back(path);
    }
    general_settings.endArray();

#ifdef __unix__
    debugger = general_settings.value("debugger", debugger).toInt();
#elif defined(__APPLE__) && defined(__MACH__)
    debugger = DEBUGGER_LLDB;
#endif
    strace_events = general_settings.value("strace_events").toString().toStdString();
    allow_downloads = general_settings.value("allow_downloads", allow_downloads).toInt();
    mcp_allow_changes = general_settings.value("mcp_allow_changes", mcp_allow_changes).toBool();

    ffmpegoptions = general_settings.value("ffmpegoptions", ffmpegoptions.c_str()).toString().toStdString();

    if (general_settings.contains("datadir")) {
        datadir = general_settings.value("datadir").toString().toStdString();
    }
    else {
        datadir = dataHome() / "Chaotic-libTAS";
    }

    std::filesystem::path subpath;

    subpath = datadir / "steam";
    steamuserdir = general_settings.value("steamuserdir", subpath.c_str()).toString().toStdString();

    subpath = datadir / "movie";
    tempmoviedir = general_settings.value("tempmoviedir", subpath.c_str()).toString().toStdString();

    subpath = datadir / "states";
    savestatedir = general_settings.value("savestatedir", subpath.c_str()).toString().toStdString();

    subpath = datadir / "ramsearch";
    ramsearchdir = general_settings.value("ramsearchdir", subpath.c_str()).toString().toStdString();

    subpath = datadir / "lib_i386";
    extralib32dir = general_settings.value("extralib32dir", subpath.c_str()).toString().toStdString();

    subpath = datadir / "lib_amd64";
    extralib64dir = general_settings.value("extralib64dir", subpath.c_str()).toString().toStdString();

    createDirectories();

    if (gamepath.empty())
        return;

    /* Open the preferences for the game */
    QSettings settings(iniPath(gamepath), QSettings::IniFormat);
    settings.setFallbacksEnabled(false);

    size = settings.beginReadArray("recent_args");
    recent_args.clear();
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        std::string args = settings.value("args").toString().toStdString();
        recent_args.push_back(args);
    }
    settings.endArray();

    gameargs = settings.value("gameargs", "").toString().toStdString();

    std::filesystem::path default_moviefile = gamepath;
    default_moviefile += ".ltm";
    moviefile = settings.value("moviefile", default_moviefile.c_str()).toString().toStdString();

    std::filesystem::path default_dumpfile = gamepath;
    default_dumpfile += ".mkv";
    dumpfile = settings.value("dumpfile", default_dumpfile.c_str()).toString().toStdString();

    std::filesystem::path default_screenshotfile = gamepath.parent_path() / "screenshot.png";
    screenshotfile = settings.value("screenshotfile", default_screenshotfile.c_str()).toString().toStdString();

    ffmpegoptions = settings.value("ffmpegoptions", ffmpegoptions.c_str()).toString().toStdString();

    libdir = settings.value("libdir", "").toString().toStdString();
    rundir = settings.value("rundir", "").toString().toStdString();

    on_movie_end = settings.value("on_movie_end", on_movie_end).toInt();
    autosave = settings.value("autosave", autosave).toBool();
    autosave_delay_sec = settings.value("autosave_delay_sec", autosave_delay_sec).toDouble();
    autosave_frames = settings.value("autosave_frames", autosave_frames).toInt();
    autosave_count = settings.value("autosave_count", autosave_count).toInt();
    auto_restart = settings.value("auto_restart", auto_restart).toBool();
    mouse_warp = settings.value("mouse_warp", mouse_warp).toBool();
    mouse_outside_source = settings.value("mouse_outside_source", mouse_outside_source).toInt();
    mouse_read_unfocused = settings.value("mouse_read_unfocused", mouse_read_unfocused).toBool();
    use_proton = settings.value("use_proton", use_proton).toBool();
    proton_path = settings.value("proton_path", "").toString().toStdString();

    env_overrides.clear();
    size = settings.beginReadArray("env_overrides");
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        std::string name = settings.value("name").toString().toStdString();
        std::string value = settings.value("value").toString().toStdString();
        if (!name.empty())
            env_overrides.emplace_back(name, value);
    }
    settings.endArray();

    editor_autoscroll = settings.value("editor_autoscroll", editor_autoscroll).toBool();
    editor_rewind_seek = settings.value("editor_rewind_seek", editor_rewind_seek).toBool();
    editor_rewind_fastforward = settings.value("editor_rewind_fastforward", editor_rewind_fastforward).toBool();
    editor_panel_marker = settings.value("editor_panel_marker", editor_panel_marker).toBool();
    editor_marker_pause = settings.value("editor_marker_pause", editor_marker_pause).toBool();
    editor_move_marker = settings.value("editor_move_marker", editor_move_marker).toBool();

    /* Load key mapping */

    settings.beginGroup("keymapping");

    size = settings.beginReadArray("hotkeys");
    km->default_hotkeys();
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        keysym_t keysym = settings.value("keysym").toInt();
        HotKey hotkey = settings.value("hotkey").value<HotKey>();
        km->reassign_hotkey(hotkey, keysym);
    }
    settings.endArray();

    size = settings.beginReadArray("inputs");
    if (size > 0)
        km->input_mapping.clear();
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        keysym_t keysym = settings.value("keysym").toInt();
        SingleInput si = settings.value("input").value<SingleInput>();
        km->reassign_input(si, keysym);
    }
    settings.endArray();

    settings.endGroup();

    /* Load shared config */
    settings.beginGroup("shared");

    sc.speed_divisor = settings.value("speed_divisor", sc.speed_divisor).toInt();
    sc.fastforward_mode = settings.value("fastforward_mode", sc.fastforward_mode).toInt();
    sc.fastforward_render = settings.value("fastforward_render", sc.fastforward_render).toInt();
    if (settings.contains("logging_status")) {
        /* Former setting: 0 none, 1 console, 2 file */
        int status = settings.value("logging_status").toInt();
        sc.logging_console = (status == 1);
        sc.logging_file = (status == 2);
    }
    sc.logging_console = settings.value("logging_console", sc.logging_console).toBool();
    sc.logging_file = settings.value("logging_file", sc.logging_file).toBool();
    sc.logging_level = settings.value("logging_level", sc.logging_level).toUInt();
    sc.logging_include_flags = settings.value("logging_include_flags", sc.logging_include_flags).toUInt();
    sc.logging_exclude_flags = settings.value("logging_exclude_flags", sc.logging_exclude_flags).toUInt();
    sc.initial_framerate_num = settings.value("framerate_num", sc.initial_framerate_num).toUInt();
    sc.initial_framerate_den = settings.value("framerate_den", sc.initial_framerate_den).toUInt();
    sc.mouse_support = settings.value("mouse_support", sc.mouse_support).toBool();
    sc.mouse_mode_relative = settings.value("mouse_mode_relative", sc.mouse_mode_relative).toBool();
    sc.mouse_prevent_warp = settings.value("mouse_prevent_warp", sc.mouse_prevent_warp).toBool();
    sc.mouse_ignore_window_coords = settings.value("mouse_ignore_window_coords", sc.mouse_ignore_window_coords).toBool();
    sc.nb_controllers = settings.value("nb_controllers", sc.nb_controllers).toInt();
    sc.screen_width = settings.value("screen_width", sc.screen_width).toInt();
    sc.screen_height = settings.value("screen_height", sc.screen_height).toInt();
    sc.osd = settings.value("osd", sc.osd).toBool();
    sc.osd_encode = settings.value("osd_encode", sc.osd_encode).toBool();
    sc.osd_lua = settings.value("osd_lua", sc.osd_lua).toBool();
    sc.osd_font_size = settings.value("osd_font_size", sc.osd_font_size).toDouble();
    sc.prevent_savefiles = settings.value("prevent_savefiles", sc.prevent_savefiles).toBool();
    sc.audio_bitdepth = settings.value("audio_bitdepth", sc.audio_bitdepth).toInt();
    sc.audio_channels = settings.value("audio_channels", sc.audio_channels).toInt();
    sc.audio_frequency = settings.value("audio_frequency", sc.audio_frequency).toInt();
    sc.audio_gain = settings.value("audio_gain", sc.audio_gain).toFloat();
    sc.audio_mute = settings.value("audio_mute", sc.audio_mute).toBool();
    sc.audio_disabled = settings.value("audio_disabled", sc.audio_disabled).toBool();
    sc.openal_soft = settings.value("openal_soft", sc.openal_soft).toBool();
    sc.locale = settings.value("locale", sc.locale).toInt();
    sc.virtual_steam = settings.value("virtual_steam", sc.virtual_steam).toBool();
    sc.steam_cloud = settings.value("steam_cloud", sc.steam_cloud).toBool();
    sc.async_events = settings.value("async_events", sc.async_events).toInt();
    sc.wait_timeout = settings.value("wait_timeout", sc.wait_timeout).toInt();
    sc.sleep_handling = settings.value("sleep_handling", sc.sleep_handling).toInt();
    sc.game_specific_timing = settings.value("game_specific_timing", sc.game_specific_timing).toInt();
    sc.game_specific_sync = settings.value("game_specific_sync", sc.game_specific_sync).toInt();

    sc.video_codec = settings.value("video_codec", sc.video_codec).toInt();
    sc.video_bitrate = settings.value("video_bitrate", sc.video_bitrate).toInt();
    sc.video_framerate_num = settings.value("video_framerate_num", sc.video_framerate_num).toInt();
    sc.video_framerate_den = settings.value("video_framerate_den", sc.video_framerate_den).toInt();
    sc.video_width = settings.value("video_width", sc.video_width).toInt();
    sc.video_height = settings.value("video_height", sc.video_height).toInt();
    sc.video_filter = settings.value("video_filter", sc.video_filter).toInt();
    sc.audio_codec = settings.value("audio_codec", sc.audio_codec).toInt();
    sc.audio_bitrate = settings.value("audio_bitrate", sc.audio_bitrate).toInt();
    sc.savestate_settings = settings.value("savestate_settings", sc.savestate_settings).toInt();
    sc.opengl_soft = settings.value("opengl_soft", sc.opengl_soft).toBool();
    sc.opengl_quality = settings.value("opengl_quality", sc.opengl_quality).toInt();

    size = settings.beginReadArray("main_gettimes_threshold");
    for (int t=0; t<size; t++) {
        settings.setArrayIndex(t);
        sc.main_gettimes_threshold[t] = settings.value("value", sc.main_gettimes_threshold[t]).toInt();
    }
    settings.endArray();

    settings.endGroup();
}

void Config::createDirectories()
{
    try {
        std::filesystem::create_directories(datadir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << datadir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(steamuserdir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << steamuserdir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(tempmoviedir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << tempmoviedir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(savestatedir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << savestatedir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(ramsearchdir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << ramsearchdir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(extralib32dir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << extralib32dir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }

    try {
        std::filesystem::create_directory(extralib64dir);
    }
    catch (std::filesystem::filesystem_error const& ex) {
        std::cerr << "Cannot create dir " << extralib64dir << std::endl;
        std::cerr << "what():  " << ex.what() << std::endl;
        return;
    }
}
