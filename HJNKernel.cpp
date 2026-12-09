#ifdef _WIN32
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN
#endif

#include "jupyter_protocol.hpp"
#include "jp_exec.hpp"
#include "jp_comm.hpp"
#include "jp_history.hpp"
#include "jp_complete.hpp"
#include "kernel_process.hpp"
#include <thread>

// Exit without running destructors: the other threads may still be using their sockets.
[[noreturn]] void quit(int code) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // let ZeroMQ deliver the last messages
    std::_Exit(code);
}

// The control channel has its own thread so that interrupts work while a cell is running.
void serve_control(zmq::socket_t& control, KernelProcess& kernel, const JsonValue& language_info, const std::string& key) {
    while (true) {
        Message req;
        if (!recv_message(control, req)) continue;

        std::string msg_type = req.header["msg_type"].s;
        JsonValue content = json_object();
        content.o["status"] = json_string("ok");

        if (msg_type == "interrupt_request") {
            kernel.interrupt();
            reply(control, req, "interrupt_reply", content, key);
        }
        else if (msg_type == "shutdown_request") {
            content.o["restart"] = json_bool(req.content["restart"].b);
            reply(control, req, "shutdown_reply", content, key);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            kernel.stop(); // on POSIX this ends us too
            quit(0);
        }
        else if (msg_type == "kernel_info_request") {
            send_kernel_info_reply(control, req, language_info, key);
        }
    }
}

// Heartbeat: echo every ping.
void serve_heartbeat(zmq::socket_t& hb) {
    while (true) {
        zmq::message_t ping;
        if (hb.recv(ping)) hb.send(ping, zmq::send_flags::none);
    }
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        std::cerr << "Usage: HJNKernel <connection_file> <kernel> [kernel args...]\n";
        return 1;
    }

    std::string conn_json = read_file(argv[1]);
    if (conn_json.empty()) {
        std::cerr << "Could not read connection file.\n";
        return 1;
    }

    // The kernel introduces itself with an "info" frame: Jupyter's language_info, or {"language_info": ...,
    // "frames": [...]} with the frames it uses beyond the basic ones (README).
    KernelProcess kernel;
    std::string tag, info;
    if (!kernel.start(argv + 2) || !kernel.read_frame(tag, info) || tag != "info") {
        std::cerr << "Kernel '" << argv[2] << "' did not start (expected an info frame first).\n";
        return 1;
    }
    JsonValue language_info = parse_json(info);
    if (language_info["language_info"].type == JsonValue::Object) language_info = JsonValue(language_info["language_info"]);

    JsonValue conn = parse_json(conn_json);
    std::string key = conn["key"].s;
    auto addr = [&](const char* port) {
        return conn["transport"].s + "://" + conn["ip"].s + ":" + std::to_string((int)conn[port].n);
    };

    zmq::context_t ctx(1);
    zmq::socket_t shell(ctx, zmq::socket_type::router);
    shell.bind(addr("shell_port"));
    zmq::socket_t iopub(ctx, zmq::socket_type::pub);
    iopub.bind(addr("iopub_port"));
    zmq::socket_t stdin_(ctx, zmq::socket_type::router);
    stdin_.bind(addr("stdin_port"));
    zmq::socket_t control(ctx, zmq::socket_type::router);
    control.bind(addr("control_port"));
    zmq::socket_t hb(ctx, zmq::socket_type::rep);
    hb.bind(addr("hb_port"));

    std::thread(serve_control, std::ref(control), std::ref(kernel), std::cref(language_info), std::cref(key)).detach();
    std::thread(serve_heartbeat, std::ref(hb)).detach();

    size_t exec_counter = 0;
    bool alive = true;

    while (alive) {
        Message req;
        if (!recv_message(shell, req)) continue;

        std::string msg_type = req.header["msg_type"].s;
        send_status(iopub, req, "busy", key);

        if (msg_type == "kernel_info_request") {
            send_kernel_info_reply(shell, req, language_info, key);
        }
        else if (msg_type == "history_request") {
            handle_history_request(shell, req, key);
        }
        else if (msg_type == "comm_open" || msg_type == "comm_msg") {
            send_comm_close(iopub, req, key);
        }
        else if (msg_type == "comm_close") {
            // nothing is open, nothing to close
        }
        else if (msg_type == "comm_info_request") {
            handle_comm_info_request(shell, req, key);
        }
        else if (msg_type == "complete_request") {
            handle_complete_request(shell, req, key);
        }
        else if (msg_type == "inspect_request") {
            handle_inspect_request(shell, req, key);
        }
        else if (msg_type == "is_complete_request") {
            handle_is_complete_request(shell, req, key);
        }
        else if (msg_type == "execute_request") {
            alive = handle_execute_request(shell, iopub, kernel, req, exec_counter, key);
        }
        else {
            std::cerr << "Unhandled message type " << msg_type << std::endl;
        }

        send_status(iopub, req, "idle", key);
    }

    // The kernel process died. What it started (a host still running a cell) goes too, and we exit so that
    // Jupyter restarts us, and with us the kernel.
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // let ZeroMQ deliver the last messages
    kernel.kill_all(); // on POSIX this ends us too
    quit(1);
}
