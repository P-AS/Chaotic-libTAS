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

#include "McpProtocol.h"

#ifdef __unix__
#include "config.h"
#endif
#include "../shared/version.h"

#include <QtCore/QJsonDocument>

#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static const char* const INSTRUCTIONS =
    "These tools control libTAS, a program that runs a Linux or Windows game frame by frame and records the inputs of each frame in a movie, to make tool-assisted speedruns. "
    "The user sees the same game and movie in the libTAS window.\n"
    "Call `status` first. The frame N is the number of frames that were played; the inputs at index N of the movie are played by the next frame. "
    "Inputs of frames that were already played cannot be changed: go back first with `seek`, which needs a savestate at an earlier frame, so make one with `save_state` before trying things.\n"
    "The movie has two modes. In playback mode, the inputs come from the movie, that `set_input` edits, and the game pauses at its end. "
    "In recording mode, `advance` records its `input` (nothing held if not given), `resume` records the live inputs of the user, and what is recorded replaces the frames that follow.\n"
    "Tools that change something are refused unless the user allowed changes.";

/* Reused parts of the schemas */
#define ADDRESS "{\"type\":[\"string\",\"integer\"],\"description\":\"Number, hex text like \\\"0x7f001234\\\", or \\\"file+0x1234\\\" for an offset from where a file (the game executable, a library) is mapped\"}"
#define OFFSETS "{\"type\":\"array\",\"items\":{\"type\":[\"string\",\"integer\"]},\"description\":\"Pointer chain: for each offset, the pointer at the address is read and the offset is added to it\"}"
#define TYPE "{\"type\":\"string\",\"enum\":[\"u8\",\"s8\",\"u16\",\"s16\",\"u32\",\"s32\",\"u64\",\"s64\",\"f32\",\"f64\"]}"
#define VALUE "{\"type\":[\"number\",\"string\"],\"description\":\"Number, as text for large integers\"}"
#define READS "{\"type\":\"array\",\"description\":\"Memory values to read when the game gets there\",\"items\":{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"address\":" ADDRESS ",\"offsets\":" OFFSETS ",\"type\":" TYPE "},\"required\":[\"address\",\"type\"]}}"
#define INPUT "{\"type\":\"object\",\"description\":\"Inputs held during a frame. What is not given is released\",\"properties\":{" \
    "\"keys\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"X11 key names, such as Left, space, Return, z\"}," \
    "\"mouse\":{\"type\":\"object\",\"description\":\"The position is 0, 0 when not given\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"relative\":{\"type\":\"boolean\"},\"wheel\":{\"type\":\"integer\"},\"buttons\":{\"type\":\"array\",\"items\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":5},\"description\":\"1 left, 2 middle, 3 right\"}}}," \
    "\"controllers\":{\"type\":\"object\",\"description\":\"By controller number, \\\"1\\\" to \\\"4\\\"\",\"additionalProperties\":{\"type\":\"object\",\"properties\":{" \
    "\"buttons\":{\"type\":\"array\",\"items\":{\"type\":\"string\",\"enum\":[\"A\",\"B\",\"X\",\"Y\",\"Back\",\"Guide\",\"Start\",\"LeftStick\",\"RightStick\",\"LeftShoulder\",\"RightShoulder\",\"Up\",\"Down\",\"Left\",\"Right\"]}}," \
    "\"axes\":{\"type\":\"object\",\"description\":\"Values from -32768 to 32767, by name: LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger\",\"additionalProperties\":{\"type\":\"integer\"}}}}}," \
    "\"restart\":{\"type\":\"boolean\",\"description\":\"Restart the game\"}}}"
#define FAST "\"fast_forward\":{\"type\":\"boolean\",\"description\":\"Default true\"}"
#define SECONDS "\"seconds\":{\"type\":\"number\",\"description\":\"Pause after this real time. Default 120\"}"
#define COMPARE_OP "{\"type\":\"string\",\"enum\":[\"eq\",\"ne\",\"lt\",\"gt\",\"le\",\"ge\"]}"

const std::vector<McpProtocol::Tool>& McpProtocol::tools()
{
    static const std::vector<Tool> list = {
        {"status", "State of libTAS: game, frame, paused or not, movie and its mode, framerate, input devices, if changes are allowed.",
            "\"read\":" READS, {}, false},
        {"launch_game", "Launch a game, by default the one selected in libTAS, and wait until it draws. It starts paused unless told otherwise.",
            "\"game\":{\"type\":\"string\",\"description\":\"Absolute path of the executable\"},"
            "\"arguments\":{\"type\":\"string\",\"description\":\"Command-line options of the game\"},"
            "\"movie\":{\"type\":\"string\",\"description\":\"Absolute path of the movie (.ltm)\"},"
            "\"mode\":{\"type\":\"string\",\"enum\":[\"playback\",\"recording\",\"none\"],\"description\":\"By default, playback if the movie exists and recording if not. none: no movie\"},"
            "\"overwrite\":{\"type\":\"boolean\",\"description\":\"Allow recording over an existing movie\"},"
            "\"discard_unsaved\":{\"type\":\"boolean\"},"
            "\"paused\":{\"type\":\"boolean\",\"description\":\"Default true\"},"
            "\"settings\":{\"type\":\"object\",\"description\":\"Settings, as the --set option of libTAS takes them (names of the ini files), such as mouse_support, nb_controllers, virtual_steam, framerate_num. They are kept until libTAS is closed, and not saved\",\"additionalProperties\":{\"type\":[\"string\",\"number\",\"boolean\"]}}",
            {}, true},
        {"stop_game", "Stop the game. Refused if the movie has unsaved changes, unless they are to be discarded.",
            "\"discard_unsaved\":{\"type\":\"boolean\"},\"force\":{\"type\":\"boolean\",\"description\":\"Kill the game if it does not stop\"}", {}, true},
        {"pause", "Pause the game at the next frame.", "", {}, true},
        {"resume", "Let the game run. In recording mode, the live inputs of the user are recorded.", "", {}, true},
        {"advance", "Play a number of frames, then pause. In playback mode, it stops at the end of the movie.",
            "\"frames\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"Default 1\"},"
            "\"input\":" INPUT ","
            "\"read\":" READS ",\"read_every_frame\":{\"type\":\"boolean\",\"description\":\"Read the values at each frame, 2000 at most\"},"
            FAST "," SECONDS, {}, true},
        {"seek", "Go to a frame and pause. Going back loads the closest savestate made in this run of the game, and plays the movie from there, in playback mode.",
            "\"frame\":{\"type\":\"integer\",\"minimum\":1},\"read\":" READS "," FAST "," SECONDS, {"frame"}, true},
        {"advance_until", "Play until a memory value meets a condition, and pause on that frame.",
            "\"address\":" ADDRESS ",\"offsets\":" OFFSETS ",\"type\":" TYPE ","
            "\"compare\":{\"type\":\"string\",\"enum\":[\"eq\",\"ne\",\"lt\",\"gt\",\"le\",\"ge\",\"changed\"]},\"value\":" VALUE ","
            "\"max_frames\":{\"type\":\"integer\",\"description\":\"Default 3600\"},"
            "\"input\":" INPUT ",\"read\":" READS "," FAST "," SECONDS, {"address", "type", "compare"}, true},
        {"screenshot", "Picture of the current frame, without the display of libTAS.",
            "\"max_width\":{\"type\":\"integer\",\"description\":\"Scale the picture down to this width. Default 640\"},"
            "\"region\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"},\"minItems\":4,\"maxItems\":4,\"description\":\"x, y, width, height, in pixels of the game\"}", {}, false},
        {"get_input", "Inputs of the movie, from a frame. Identical frames that follow each other are grouped.",
            "\"frame\":{\"type\":\"integer\",\"description\":\"Default the current one\"},\"count\":{\"type\":\"integer\",\"description\":\"Default 60, 10000 at most\"}", {}, false},
        {"set_input", "Replace the inputs of the movie from a frame, which must not be played yet. The movie gets longer if needed. The movie must be in playback mode.",
            "\"frame\":{\"type\":\"integer\",\"description\":\"Default the current one, which the next frame plays\"},"
            "\"inputs\":{\"type\":\"array\",\"description\":\"Groups of identical frames, one after the other\",\"items\":{\"type\":\"object\",\"properties\":{"
            "\"count\":{\"type\":\"integer\",\"description\":\"Default 1\"},\"input\":" INPUT ",\"line\":{\"type\":\"string\",\"description\":\"Instead of input, a line as get_input gives\"}}}},"
            "\"merge\":{\"type\":\"boolean\",\"description\":\"Press the inputs in addition to the ones of the movie\"}", {"inputs"}, true},
        {"insert_frames", "Insert blank frames in the movie.",
            "\"frame\":{\"type\":\"integer\",\"description\":\"Default the current one\"},\"count\":{\"type\":\"integer\",\"minimum\":1}", {"count"}, true},
        {"delete_frames", "Delete frames of the movie.",
            "\"frame\":{\"type\":\"integer\"},\"count\":{\"type\":\"integer\",\"minimum\":1}", {"frame", "count"}, true},
        {"undo", "Undo the last change of the movie inputs, by the agent or by the user.", "", {}, true},
        {"redo", "Redo the last undone change of the movie inputs.", "", {}, true},
        {"set_movie_mode", "Switch the movie between playback and recording.",
            "\"mode\":{\"type\":\"string\",\"enum\":[\"playback\",\"recording\"]}", {"mode"}, true},
        {"save_movie", "Save the movie to its file, or export it to another one.",
            "\"path\":{\"type\":\"string\",\"description\":\"Absolute path\"},\"overwrite\":{\"type\":\"boolean\",\"description\":\"Replace another existing file\"}", {}, true},
        {"list_states", "Savestates made in this run of the game.", "", {}, false},
        {"save_state", "Save the state of the game in a slot, shared with the user.",
            "\"slot\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":10,\"description\":\"Default the first free one\"},\"overwrite\":{\"type\":\"boolean\"}", {}, true},
        {"load_state", "Load the state of a slot. In playback mode, the movie is kept, and its inputs up to that state must be the same as when it was saved.",
            "\"slot\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":10},\"branch\":{\"type\":\"boolean\",\"description\":\"Also bring back the movie as it was\"}", {"slot"}, true},
        {"list_markers", "Markers of the movie.", "", {}, false},
        {"set_marker", "Set the text of a marker of the movie.",
            "\"frame\":{\"type\":\"integer\",\"description\":\"Default the current one\"},\"text\":{\"type\":\"string\"}", {"text"}, true},
        {"list_memory", "Files mapped in the game memory, or all the memory sections.",
            "\"sections\":{\"type\":\"boolean\"},\"filter\":{\"type\":\"string\",\"description\":\"Text in the file name\"}", {}, false},
        {"read_memory", "Read values, bytes or text of the game memory.",
            "\"address\":" ADDRESS ",\"offsets\":" OFFSETS ","
            "\"type\":{\"type\":\"string\",\"enum\":[\"u8\",\"s8\",\"u16\",\"s16\",\"u32\",\"s32\",\"u64\",\"s64\",\"f32\",\"f64\",\"bytes\",\"string\"]},"
            "\"count\":{\"type\":\"integer\",\"description\":\"Number of values, or of bytes. 65536 bytes at most\"}", {"address", "type"}, false},
        {"write_memory", "Write a value in the game memory. A movie cannot reproduce it: only use it to try things.",
            "\"address\":" ADDRESS ",\"offsets\":" OFFSETS ",\"type\":" TYPE ",\"value\":" VALUE, {"address", "type", "value"}, true},
        {"search_start", "Start a RAM search, separate from the one of the user. Without compare, every address is kept, to be filtered by how it changes.",
            "\"type\":" TYPE ",\"compare\":" COMPARE_OP ",\"value\":" VALUE ","
            "\"begin\":" ADDRESS ",\"end\":" ADDRESS ","
            "\"unaligned\":{\"type\":\"boolean\"}", {"type"}, false},
        {"search_filter", "Keep the addresses whose value compares to a value, or to their value at the last search.",
            "\"compare\":" COMPARE_OP ",\"value\":{\"type\":[\"number\",\"string\"],\"description\":\"Compare to the previous value if not given\"},"
            "\"difference\":{\"type\":[\"number\",\"string\"],\"description\":\"Instead of compare: keep the values that changed by exactly this\"}", {}, false},
        {"search_results", "Addresses found, with their previous and current values. Only available under 10000 results.",
            "\"offset\":{\"type\":\"integer\"},\"limit\":{\"type\":\"integer\",\"description\":\"Default 50, 1000 at most\"}", {}, false},
        {"run_lua", "Run Lua code and get what it returned and printed. The movie, memory and runtime functions of libTAS are there, but not callback, input and gui, which need a script (lua_scripts). Globals are kept between calls.",
            "\"code\":{\"type\":\"string\"},\"seconds\":{\"type\":\"number\",\"description\":\"Stop the code after this time. Default 10, 60 at most\"}", {"code"}, true},
        {"lua_scripts", "List the Lua script files that run, add one (it stays until removed, and is reloaded when the file changes) or remove one.",
            "\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"add\",\"remove\"]},\"path\":{\"type\":\"string\",\"description\":\"Absolute path\"}", {"action"}, true},
        {"lua_console", "What the Lua scripts printed, and their errors.",
            "\"since\":{\"type\":\"integer\",\"description\":\"Number of the first line, given as next by the last call\"}", {}, false},
    };
    return list;
}

const McpProtocol::Tool* McpProtocol::findTool(const QString& name)
{
    for (const Tool& tool : tools()) {
        if (name == tool.name)
            return &tool;
    }
    return nullptr;
}

QJsonArray McpProtocol::toolList()
{
    QJsonArray list;
    for (const Tool& tool : tools()) {
        const QByteArray properties = QByteArray("{") + tool.schema + "}";
        QJsonObject schema{{"type", "object"}, {"properties", QJsonDocument::fromJson(properties).object()}};
        QJsonArray required;
        for (const char* name : tool.required)
            required.append(name);
        if (!required.isEmpty())
            schema["required"] = required;

        list.append(QJsonObject{{"name", tool.name}, {"description", tool.description}, {"inputSchema", schema},
            {"annotations", QJsonObject{{"readOnlyHint", !tool.changes}, {"openWorldHint", false}}}});
    }
    return list;
}

std::string McpProtocol::socketPath(std::string& error)
{
    std::string dir;
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && *runtime)
        dir = std::string(runtime) + "/Chaotic-libTAS";
    else
        dir = "/tmp/Chaotic-libTAS-mcp-" + std::to_string(getuid());

    /* Someone else could have created it in /tmp */
    struct stat st;
    if ((mkdir(dir.c_str(), 0700) < 0 && errno != EEXIST) || lstat(dir.c_str(), &st) < 0) {
        error = "Could not create the directory " + dir + ": " + strerror(errno);
        return "";
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)) {
        error = "The directory " + dir + " must only be accessible by its user";
        return "";
    }

    std::string name = "mcp";
    const char* other = getenv("LIBTAS_MCP_NAME");
    if (other && *other)
        name += std::string("-") + other;
    if (name.find('/') != std::string::npos) {
        error = "LIBTAS_MCP_NAME must not contain a slash";
        return "";
    }

    const std::string path = dir + "/" + name + ".socket";
    if (path.size() >= sizeof(sockaddr_un::sun_path)) {
        error = "The path of the socket is too long: " + path;
        return "";
    }
    return path;
}

QByteArray McpProtocol::line(const QJsonObject& message)
{
    return QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
}

QJsonObject McpProtocol::result(const QJsonValue& id, const QJsonObject& result)
{
    return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

QJsonObject McpProtocol::error(const QJsonValue& id, int code, const QString& text)
{
    return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", code}, {"message", text}}}};
}

QJsonObject McpProtocol::toolError(const QJsonValue& id, const QString& text)
{
    return result(id, QJsonObject{{"isError", true},
        {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}});
}

QJsonObject McpProtocol::answer(const QJsonObject& request, const QJsonArray& tools)
{
    const QJsonValue id = request.value("id");
    const QString method = request.value("method").toString();

    if (method == "initialize") {
        /* Nothing used here differs between these versions */
        const QStringList versions = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
        QString version = request.value("params").toObject().value("protocolVersion").toString();
        if (!versions.contains(version))
            version = versions.first();

        return result(id, QJsonObject{{"protocolVersion", version},
            {"capabilities", QJsonObject{{"tools", QJsonObject()}}},
            {"serverInfo", QJsonObject{{"name", "libTAS"}, {"version", build()}}},
            {"instructions", INSTRUCTIONS}});
    }
    if (method == "ping")
        return result(id, QJsonObject());
    if (method == "tools/list")
        return result(id, QJsonObject{{"tools", tools}});

    return error(id, -32601, "Unknown method " + method);
}

QString McpProtocol::build()
{
    QString version = QString("%1.%2.%3").arg(MAJORVERSION).arg(MINORVERSION).arg(PATCHVERSION);
#ifdef LIBTAS_INTERIM_COMMIT
    version += QString("-") + LIBTAS_INTERIM_COMMIT;
#endif
    return version;
}
