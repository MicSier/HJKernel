#ifndef COMM_HPP
#define COMM_HPP

#include "jupyter_protocol.hpp"

// The kernel registers no comm targets, so no comm is ever open:
// comm_open and comm_msg are answered with comm_close, comm_close needs nothing,
// and comm_info_request reports an empty set.

void send_comm_close(zmq::socket_t& iopub, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["comm_id"] = req.content["comm_id"];
    content.o["data"] = json_object();
    publish(iopub, req, "comm_close", content, key);
}

void handle_comm_info_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["comms"] = json_object();
    reply(shell, req, "comm_info_reply", content, key);
}

#endif // COMM_HPP
