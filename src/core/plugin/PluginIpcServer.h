/*
 * Xournal++
 *
 * Localhost line-based IPC server owned by a Lua plugin (used by the ClaudeBridge / MCP plugin)
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include "config-features.h"  // for ENABLE_PLUGINS

#ifdef ENABLE_PLUGINS

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gio/gio.h>

#include "util/raii/GObjectSPtr.h"

class Plugin;

/**
 * @brief TCP server bound to 127.0.0.1 that hands every received line to a Lua function of its plugin.
 *
 * Protocol: the first line a client sends must be the token (otherwise the connection is closed). Every following
 * line is passed as string to the Lua callback; the string the callback returns is written back, followed by '\n'.
 * Requests of one connection are handled strictly in order. All callbacks run in the default main context (UI
 * thread), so the Lua callback may use the whole app.* API.
 */
class PluginIpcServer final {
public:
    /// @throws std::runtime_error if the socket cannot be bound
    PluginIpcServer(Plugin* plugin, std::string callback, uint16_t port);
    ~PluginIpcServer();

    PluginIpcServer(const PluginIpcServer&) = delete;
    PluginIpcServer& operator=(const PluginIpcServer&) = delete;

    auto getPort() const -> uint16_t { return port; }
    auto getToken() const -> const std::string& { return token; }

    struct Connection;

private:
    static auto onIncoming(GSocketService* service, GSocketConnection* conn, GObject* source, gpointer self)
            -> gboolean;

    friend struct Connection;
    void forget(Connection* c);
    auto handleLine(const std::string& line) -> std::string;

    Plugin* plugin;
    std::string callback;
    std::string token;
    uint16_t port = 0;
    bool busy = false;
    xoj::util::GObjectSPtr<GSocketService> service;
    std::vector<std::shared_ptr<Connection>> connections;
};

#endif
