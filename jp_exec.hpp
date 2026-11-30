#ifndef EXEC_HPP
#define EXEC_HPP

#include "jupyter_protocol.hpp"

void send_execute_input(zmq::socket_t& iopub, const Message& req, const std::string& code, size_t execution_count, const std::string& key) {
    JsonValue content = json_object();
    content.o["code"] = json_string(code);
    content.o["execution_count"] = json_number((double)execution_count);
    publish(iopub, req, "execute_input", content, key);
}

void send_execute_result(zmq::socket_t& iopub, const Message& req, const std::string& result, size_t execution_count, const std::string& key) {
    JsonValue data = json_object();
    data.o["text/plain"] = json_string(result);

    JsonValue content = json_object();
    content.o["execution_count"] = json_number((double)execution_count);
    content.o["data"] = data;
    content.o["metadata"] = json_object();
    publish(iopub, req, "execute_result", content, key);
}

void send_execute_reply(zmq::socket_t& shell, const Message& req, size_t execution_count, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["execution_count"] = json_number((double)execution_count);
    content.o["user_expressions"] = json_object();
    content.o["payload"] = json_array();
    reply(shell, req, "execute_reply", content, key);
}

#endif // EXEC_HPP
