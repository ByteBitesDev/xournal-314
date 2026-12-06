#include "PluginIpcServer.h"

#ifdef ENABLE_PLUGINS

#include <algorithm>  // for find_if
#include <random>     // for random_device
#include <stdexcept>  // for runtime_error
#include <utility>    // for move

#include <glib.h>

#include "util/raii/GLibGuards.h"  // for GErrorGuard

#include "Plugin.h"

using xoj::util::GErrorGuard;

namespace {
constexpr size_t READ_CHUNK = 64 * 1024;
constexpr size_t MAX_UNAUTHENTICATED_LINE = 256;
constexpr size_t MAX_LINE = 64 * 1024 * 1024;

auto randomToken() -> std::string {
    std::random_device rd;  // rand_s / getrandom: cryptographically secure on the supported platforms
    static constexpr char hex[] = "0123456789abcdef";
    std::string t;
    for (int i = 0; i < 8; i++) {
        uint32_t v = rd();
        for (int j = 0; j < 8; j++) {
            t += hex[v & 0xf];
            v >>= 4;
        }
    }
    return t;
}

auto constantTimeEquals(const std::string& a, const std::string& b) -> bool {
    unsigned char diff = a.size() == b.size() ? 0 : 1;
    for (size_t i = 0; i < a.size(); i++) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i % std::max<size_t>(b.size(), 1)]);
    }
    return diff == 0;
}

auto jsonEscape(const std::string& s) -> std::string {
    std::string out;
    for (unsigned char c: s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    g_snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

auto errorResponse(const std::string& msg) -> std::string {
    return R"({"id":null,"error":{"message":")" + jsonEscape(msg) + R"("}})";
}
}  // namespace

struct PluginIpcServer::Connection: std::enable_shared_from_this<PluginIpcServer::Connection> {
    PluginIpcServer* server;
    xoj::util::GObjectSPtr<GSocketConnection> conn;
    xoj::util::GObjectSPtr<GCancellable> cancellable;
    std::string buffer;
    std::string pending;  ///< response being written (must outlive the async write)
    bool authenticated = false;
    bool closed = false;

    Connection(PluginIpcServer* server, GSocketConnection* c): server(server) {
        conn.reset(c, xoj::util::ref);
        cancellable.reset(g_cancellable_new(), xoj::util::adopt);
    }

    using Holder = std::shared_ptr<Connection>;
    auto hold() -> gpointer { return new Holder(shared_from_this()); }
    static auto take(gpointer data) -> std::unique_ptr<Holder> { return std::unique_ptr<Holder>(static_cast<Holder*>(data)); }

    auto in() -> GInputStream* { return g_io_stream_get_input_stream(G_IO_STREAM(conn.get())); }
    auto out() -> GOutputStream* { return g_io_stream_get_output_stream(G_IO_STREAM(conn.get())); }

    void readMore() {
        if (closed) {
            return;
        }
        g_input_stream_read_bytes_async(in(), READ_CHUNK, G_PRIORITY_DEFAULT, cancellable.get(), onRead, hold());
    }

    static void onRead(GObject* src, GAsyncResult* res, gpointer data) {
        auto holder = take(data);
        Connection& c = **holder;
        GErrorGuard err{};
        GBytes* bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, xoj::util::out_ptr(err));
        if (!bytes || c.closed) {
            if (bytes) {
                g_bytes_unref(bytes);
            }
            c.close();
            return;
        }
        gsize size = 0;
        const auto* d = static_cast<const char*>(g_bytes_get_data(bytes, &size));
        if (size == 0) {  // EOF
            g_bytes_unref(bytes);
            c.close();
            return;
        }
        c.buffer.append(d, size);
        g_bytes_unref(bytes);
        c.processBuffer();
    }

    /// Handles complete lines in the buffer until a response is being written or more data is needed
    void processBuffer() {
        while (!closed) {
            auto pos = buffer.find('\n');
            if (pos == std::string::npos) {
                if (buffer.size() > (authenticated ? MAX_LINE : MAX_UNAUTHENTICATED_LINE)) {
                    g_warning("PluginIpcServer: line too long, closing connection");
                    close();
                    return;
                }
                readMore();
                return;
            }
            std::string line = buffer.substr(0, pos);
            buffer.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }

            if (!authenticated) {
                if (!server || !constantTimeEquals(line, server->token)) {
                    g_warning("PluginIpcServer: rejected connection with a wrong token");
                    close();
                    return;
                }
                authenticated = true;
                continue;
            }
            if (line.empty()) {
                continue;
            }

            std::string response = server ? server->handleLine(line) : errorResponse("server stopped");
            if (closed || !server) {
                return;
            }
            pending = std::move(response);
            pending += '\n';
            g_output_stream_write_all_async(out(), pending.data(), pending.size(), G_PRIORITY_DEFAULT,
                                            cancellable.get(), onWritten, hold());
            return;
        }
    }

    static void onWritten(GObject* src, GAsyncResult* res, gpointer data) {
        auto holder = take(data);
        Connection& c = **holder;
        GErrorGuard err{};
        if (!g_output_stream_write_all_finish(G_OUTPUT_STREAM(src), res, nullptr, xoj::util::out_ptr(err))) {
            c.close();
            return;
        }
        c.pending.clear();
        c.processBuffer();
    }

    void close() {
        if (closed) {
            return;
        }
        closed = true;
        g_cancellable_cancel(cancellable.get());
        g_io_stream_close(G_IO_STREAM(conn.get()), nullptr, nullptr);
        if (server) {
            std::exchange(server, nullptr)->forget(this);
        }
    }
};

PluginIpcServer::PluginIpcServer(Plugin* plugin, std::string callback, uint16_t requestedPort):
        plugin(plugin), callback(std::move(callback)), token(randomToken()) {
    service.reset(g_socket_service_new(), xoj::util::adopt);

    xoj::util::GObjectSPtr<GInetAddress> loopback(g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4),
                                                  xoj::util::adopt);
    xoj::util::GObjectSPtr<GSocketAddress> addr(g_inet_socket_address_new(loopback.get(), requestedPort),
                                                xoj::util::adopt);
    GSocketAddress* effective = nullptr;
    GErrorGuard err{};
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(service.get()), addr.get(), G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_TCP, nullptr, &effective, xoj::util::out_ptr(err))) {
        throw std::runtime_error(std::string("Could not open IPC socket: ") + (err ? err->message : "unknown error"));
    }
    xoj::util::GObjectSPtr<GSocketAddress> effectiveAddr(effective, xoj::util::adopt);
    port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effectiveAddr.get()));

    g_signal_connect(service.get(), "incoming", G_CALLBACK(onIncoming), this);
    g_socket_service_start(service.get());
}

PluginIpcServer::~PluginIpcServer() {
    g_signal_handlers_disconnect_by_data(service.get(), this);
    g_socket_service_stop(service.get());
    g_socket_listener_close(G_SOCKET_LISTENER(service.get()));
    auto conns = std::move(connections);
    for (auto& c: conns) {
        c->server = nullptr;
        c->close();
    }
}

auto PluginIpcServer::onIncoming(GSocketService*, GSocketConnection* conn, GObject*, gpointer self) -> gboolean {
    auto* server = static_cast<PluginIpcServer*>(self);
    auto c = std::make_shared<Connection>(server, conn);
    server->connections.push_back(c);
    c->readMore();
    return TRUE;
}

void PluginIpcServer::forget(Connection* c) {
    auto it = std::find_if(connections.begin(), connections.end(), [c](const auto& p) { return p.get() == c; });
    if (it != connections.end()) {
        connections.erase(it);
    }
}

auto PluginIpcServer::handleLine(const std::string& line) -> std::string {
    if (busy) {
        // A request on another connection is still running (e.g. it opened a modal dialog)
        return errorResponse("Xournal++ is busy with another request");
    }
    busy = true;
    std::string error;
    auto result = plugin->callFunctionWithStringResult(callback, line, error);
    busy = false;
    if (!result) {
        return errorResponse("Lua error: " + error);
    }
    return *result;
}

#endif
