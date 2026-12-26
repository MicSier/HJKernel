#ifndef EXEC_HPP
#define EXEC_HPP

#include <functional>
#include <set>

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

// Jupyter's text is UTF-8, so every byte that does not start a well-formed character becomes U+FFFD, as with
// Python's errors="replace". A character cut off at the end of the bytes waits in carry for the next frame of
// its stream, since the kernel may split its output anywhere; last flushes carry.
std::string valid_utf8(std::string& carry, const std::string& bytes, bool last) {
    std::string in = carry + bytes, out;
    carry.clear();
    size_t i = 0;
    while (i < in.size()) {
        unsigned char c = (unsigned char)in[i];
        size_t n = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        size_t j = 1; // bytes of the character that are well-formed
        for (; j < n && i + j < in.size(); j++) {
            unsigned char d = (unsigned char)in[i + j], lo = 0x80, hi = 0xBF;
            if (j == 1 && c == 0xE0) lo = 0xA0; // no overlong forms, surrogates or code points past U+10FFFF
            if (j == 1 && c == 0xED) hi = 0x9F;
            if (j == 1 && c == 0xF0) lo = 0x90;
            if (j == 1 && c == 0xF4) hi = 0x8F;
            if (d < lo || d > hi) break;
        }
        if (n > 0 && j == n) {
            out.append(in, i, n);
        } else if (n > 0 && i + j == in.size() && !last) {
            carry = in.substr(i);
            break;
        } else {
            out += "\xEF\xBF\xBD";
        }
        i += n > 0 ? j : 1;
    }
    return out;
}

// A "display" frame holds the content of a display_data message, {"data": {...}, "metadata": {...}} and
// maybe "transient": {"display_id": "..."}; it goes on as written, so that no number in it is rewritten.
// The second frame with a display id becomes update_display_data, which redraws the first in place.
void send_display(zmq::socket_t& iopub, const Message& req, const std::string& json, const std::string& key) {
    static std::set<std::string> display_ids;
    JsonValue content;
    if (!parse_json_strictly(json, content) || content.type != JsonValue::Object || content["data"].type != JsonValue::Object) {
        send_stream(iopub, req, "stderr", "not shown: a display frame needs a JSON object with \"data\", not " + json.substr(0, 200) + "\n", key);
        return;
    }
    const std::string& id = content["transient"]["display_id"].s;
    bool again = !id.empty() && !display_ids.insert(id).second;
    publish(iopub, req, again ? "update_display_data" : "display_data", json_raw(json), key);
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

// Whether the cells sent after this one must not run if it fails; so unless the request says no.
bool stops_on_error(const Message& req) {
    const JsonValue& stop = req.content["stop_on_error"];
    return stop.type != JsonValue::Bool || stop.b;
}

// The answer to a cell that does not run because one before it failed or was interrupted.
void send_aborted_reply(zmq::socket_t& shell, const Message& req, const std::string& key) {
    JsonValue content = json_object();
    content.o["status"] = json_string("aborted");
    reply(shell, req, "execute_reply", content, key);
}

// Sends the cell to the kernel process and forwards its output frames to IOPub
// until the kernel answers "ok" or "error". Returns false if the kernel died.
// A silent cell publishes nothing but busy and idle, as Jupyter's protocol asks.
// abort_waiting is called when the cell has failed, before anyone hears of it: every request that is there by
// then was sent without knowing about the failure.
bool handle_execute_request(zmq::socket_t& shell, zmq::socket_t& iopub, KernelProcess& kernel,
    const Message& req, size_t& execution_count, const std::string& key, const std::function<void()>& abort_waiting)
{
    bool silent = req.content["silent"].b, counted = !silent && req.content["store_history"].b;
    if (counted)
        execution_count++;

    std::string code = req.content["code"].s;
    if (!silent) send_execute_input(iopub, req, code, execution_count, key);

    std::string cell_id = req.metadata["cellId"].s; // sent by JupyterLab / Notebook 7
    bool alive = (cell_id.empty() || kernel.write_frame("cell", cell_id))
        && (!counted || kernel.write_frame("count", std::to_string(execution_count))) && kernel.write_frame("exec", code);

    std::string tag, payload, error, carry[3]; // carry: the start of a character, for stdout, stderr and error
    const char* streams[2] = { "stdout", "stderr" };
    while (alive && (alive = kernel.read_frame(tag, payload))) {
        int s = tag == "stdout" ? 0 : tag == "stderr" ? 1 : -1;
        if (s >= 0) {
            std::string text = valid_utf8(carry[s], payload, false);
            if (!silent && !text.empty()) send_stream(iopub, req, tag, text, key);
        }
        else if (tag == "display" && !silent) { std::string none; send_display(iopub, req, valid_utf8(none, payload, true), key); }
        else if (tag == "ok") break;
        else if (tag == "error") { error = payload.empty() ? "error" : valid_utf8(carry[2], payload, true); break; }
    }
    for (int s = 0; s < 2; s++) {
        std::string rest = valid_utf8(carry[s], "", true);
        if (!silent && !rest.empty()) send_stream(iopub, req, streams[s], rest, key);
    }
    if (!alive) error = "The kernel process died.";

    if (!error.empty() && stops_on_error(req)) abort_waiting();
    if (!error.empty() && !silent) publish(iopub, req, "error", error_content(error), key);
    send_execute_reply(shell, req, error, execution_count, key);
    return alive;
}

#endif // EXEC_HPP
