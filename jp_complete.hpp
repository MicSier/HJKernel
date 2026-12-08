#ifndef COMPLETE_HPP
#define COMPLETE_HPP

#include "jupyter_protocol.hpp"

// Completion (Tab), inspection (Shift+Tab) and is_complete (consoles) are not implemented yet. Empty
// answers keep JupyterLab from waiting for them and the log free of "Unhandled message type" lines.

void handle_complete_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["matches"] = json_array();
    content.o["cursor_start"] = req.content["cursor_pos"];
    content.o["cursor_end"] = req.content["cursor_pos"];
    content.o["metadata"] = json_object();
    reply(shell, req, "complete_reply", content, key);
}

void handle_inspect_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["found"] = json_bool(false);
    content.o["data"] = json_object();
    content.o["metadata"] = json_object();
    reply(shell, req, "inspect_reply", content, key);
}

void handle_is_complete_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("unknown");
    reply(shell, req, "is_complete_reply", content, key);
}

#endif // COMPLETE_HPP
