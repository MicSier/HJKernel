#ifndef EXEC_HPP
#define EXEC_HPP

#include "jupyter_protocol.hpp"
#include "kernel_process.hpp"

void send_execute_input(zmq::socket_t& iopub, const Message& req, const std::string& code, size_t execution_count, const std::string& key) {
    JsonValue content = json_object();
    content.o["code"] = json_string(code);
    content.o["execution_count"] = json_number((double)execution_count);
    publish(iopub, req, "execute_input", content, key);
}

void send_stream(zmq::socket_t& iopub, const Message& req, const std::string& name, const std::string& text, const std::string& key) {
    JsonValue content = json_object();
    content.o["name"] = json_string(name);
    content.o["text"] = json_string(text);
    publish(iopub, req, "stream", content, key);
}

JsonValue error_content(const std::string& error) {
    JsonValue content = json_object();
    content.o["ename"] = json_string("Error");
    content.o["evalue"] = json_string(error);
    content.o["traceback"] = json_array();
    content.o["traceback"].a.push_back(json_string(error));
    return content;
}

void send_execute_reply(zmq::socket_t& shell, const Message& req, const std::string& error, size_t execution_count, const std::string& key) {
    JsonValue content = error.empty() ? json_object() : error_content(error);
    content.o["status"] = json_string(error.empty() ? "ok" : "error");
    content.o["execution_count"] = json_number((double)execution_count);
    content.o["user_expressions"] = json_object();
    content.o["payload"] = json_array();
    reply(shell, req, "execute_reply", content, key);
}

// Sends the cell to the kernel process and forwards its output frames to IOPub
// until the kernel answers "ok" or "error". Returns false if the kernel died.
bool handle_execute_request(zmq::socket_t& shell, zmq::socket_t& iopub, KernelProcess& kernel,
    const Message& req, size_t& execution_count, const std::string& key)
{
    if (!req.content["silent"].b && req.content["store_history"].b)
        execution_count++;

    std::string code = req.content["code"].s;
    send_execute_input(iopub, req, code, execution_count, key);

    std::string cell_id = req.metadata["cellId"].s; // sent by JupyterLab / Notebook 7
    bool alive = (cell_id.empty() || kernel.write_frame("cell", cell_id)) && kernel.write_frame("exec", code);

    std::string tag, payload, error;
    while (alive && (alive = kernel.read_frame(tag, payload))) {
        if (tag == "stdout" || tag == "stderr") send_stream(iopub, req, tag, payload, key);
        else if (tag == "ok") break;
        else if (tag == "error") { error = payload.empty() ? "error" : payload; break; }
    }
    if (!alive) error = "The kernel process died.";

    if (!error.empty()) publish(iopub, req, "error", error_content(error), key);
    send_execute_reply(shell, req, error, execution_count, key);
    return alive;
}

#endif // EXEC_HPP
