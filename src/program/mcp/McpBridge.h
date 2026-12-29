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

#ifndef LIBTAS_MCPBRIDGE_H_INCLUDED
#define LIBTAS_MCPBRIDGE_H_INCLUDED

/* The program that an agent starts (`Chaotic-libTAS --mcp-bridge`). It passes messages
 * between its standard input/output and the socket of the running libTAS.
 *
 * It connects when a tool is called, so that the agent does not have to be
 * restarted when libTAS is. */
namespace McpBridge {
    int run();
}

#endif
