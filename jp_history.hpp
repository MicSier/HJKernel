#ifndef HISTORY_HPP
#define HISTORY_HPP

#include "jupyter_protocol.hpp"

// History is not recorded, so every history_request gets an empty list.
void handle_history_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["history"] = json_array();
    reply(shell, req, "history_reply", content, key);
}

#endif // HISTORY_HPP
