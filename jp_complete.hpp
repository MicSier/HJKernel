#ifndef COMPLETE_HPP
#define COMPLETE_HPP

#include "jupyter_protocol.hpp"
#include "kernel_process.hpp"
#include <cstdlib>

// Completion (Tab) and inspection (Shift+Tab) go to the kernel when its info frame lists the "complete" and
// "inspect" frames (README), between cells; otherwise, and for is_complete (consoles), empty answers keep
// JupyterLab from waiting for them and the log free of "Unhandled message type" lines.

// Whether the kernel's info frame lists this frame among those it uses.
inline bool kernel_uses(const JsonValue& kernel_info, const std::string& frame) {
    JsonValue info = kernel_info; // operator[] is not const
    JsonValue frames = info["frames"];
    if (frames.type != JsonValue::Array) return false;
    for (const JsonValue& f : frames.a)
        if (f.type == JsonValue::String && f.s == frame) return true;
    return false;
}

// Asks the kernel with a frame, and reads its answer in a frame of the same tag. False when the kernel does not use
// the frame or ends. Output that comes before the answer belongs to no cell (the C kernel says when it finds its
// host process gone): it goes to the log.
inline bool ask_kernel(KernelProcess& kernel, const JsonValue& kernel_info, const std::string& frame,
                       const std::string& question, std::string& answer) {
    std::string tag;
    if (!kernel_uses(kernel_info, frame) || !kernel.write_frame(frame, question)) return false;
    while (kernel.read_frame(tag, answer)) {
        if (tag == frame) return true;
        std::cerr << answer;
    }
    return false;
}

// The question of a completion or inspection: "<cursor_pos>\n<code>".
inline std::string at_cursor(const Message& req) {
    Message r = req; // operator[] is not const
    return std::to_string((long long)r.content["cursor_pos"].n) + "\n" + r.content["code"].s;
}

void handle_complete_request(zmq::socket_t& shell, const Message& req, const std::string& key, KernelProcess& kernel,
                             const JsonValue& kernel_info) {
    Message r = req;
    JsonValue content = json_object(), matches = json_array();
    double start = r.content["cursor_pos"].n, end = start;
    std::string answer; // "<start> <end>\n" and a name a line
    if (ask_kernel(kernel, kernel_info, "complete", at_cursor(req), answer)) {
        size_t line = answer.find('\n');
        start = std::strtod(answer.c_str(), nullptr);
        end = std::strtod(answer.c_str() + answer.find(' ') + 1, nullptr);
        for (size_t at = line == std::string::npos ? answer.size() : line + 1; at < answer.size();) {
            size_t next = answer.find('\n', at);
            if (next == std::string::npos) next = answer.size();
            if (next > at) matches.a.push_back(json_string(answer.substr(at, next - at)));
            at = next + 1;
        }
    }
    content.o["status"] = json_string("ok");
    content.o["matches"] = matches;
    content.o["cursor_start"] = json_number(start);
    content.o["cursor_end"] = json_number(end);
    content.o["metadata"] = json_object();
    reply(shell, req, "complete_reply", content, key);
}

void handle_inspect_request(zmq::socket_t& shell, const Message& req, const std::string& key, KernelProcess& kernel,
                            const JsonValue& kernel_info) {
    JsonValue content = json_object();
    std::string answer; // a MIME bundle, or nothing: no such name
    bool found = ask_kernel(kernel, kernel_info, "inspect", at_cursor(req), answer) && !answer.empty();
    content.o["status"] = json_string("ok");
    content.o["found"] = json_bool(found);
    content.o["data"] = found ? parse_json(answer) : json_object();
    content.o["metadata"] = json_object();
    reply(shell, req, "inspect_reply", content, key);
}

void handle_is_complete_request(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("unknown");
    reply(shell, req, "is_complete_reply", content, key);
}

#endif // COMPLETE_HPP
