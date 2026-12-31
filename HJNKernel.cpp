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
#include <atomic>
#include <deque>
#include <thread>

// Exit without running destructors: the other threads may still be using their sockets.
[[noreturn]] void quit(int code) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // let ZeroMQ deliver the last messages
    std::_Exit(code);
}

// An interrupt came. If it hits a running cell, that cell fails. If it comes between two cells of "Run All", nothing
// fails, and only this tells the main loop that the waiting cells must not run.
std::atomic<bool> interrupted{ false };

// The control channel has its own thread so that interrupts work while a cell is running.
void serve_control(zmq::socket_t& control, KernelProcess& kernel, const JsonValue& kernel_info, const std::string& key) {
    while (true) {
        Message req;
        if (!recv_message(control, req)) continue;

        std::string msg_type = req.header["msg_type"].s;
        JsonValue content = json_object();
        content.o["status"] = json_string("ok");

        if (msg_type == "interrupt_request") {
            interrupted = true;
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
            send_kernel_info_reply(control, req, kernel_info, key);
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
    JsonValue kernel_info = parse_json(info); // {"language_info": ..., "implementation_version": ...} from here on
    if (kernel_info["language_info"].type != JsonValue::Object) {
        JsonValue wrapped = json_object();
        wrapped.o["language_info"] = kernel_info;
        kernel_info = wrapped;
    }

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

    std::thread(serve_control, std::ref(control), std::ref(kernel), std::cref(kernel_info), std::cref(key)).detach();
    std::thread(serve_heartbeat, std::ref(hb)).detach();

    size_t exec_counter = 0;
    bool alive = true;

    // JupyterLab's "Run All" sends all cells at once. When one fails or is interrupted, those behind it are answered
    // with "aborted" instead of running.
    struct Waiting { Message req; bool abort; };
    std::deque<Waiting> waiting;
    auto arrives = [&](int ms) { // waits up to ms for requests and takes all that are there
        zmq::pollitem_t item = { shell.handle(), 0, ZMQ_POLLIN, 0 };
        while (zmq::poll(&item, 1, std::chrono::milliseconds(ms)) > 0) {
            Message req;
            if (recv_message(shell, req)) waiting.push_back({ req, false });
            ms = 0;
        }
    };
    auto abort_waiting = [&] {
        arrives(0);
        for (Waiting& w : waiting) w.abort = true;
        interrupted = false;
    };

    while (alive) {
        if (waiting.empty()) {
            arrives(100);
            if (waiting.empty()) { interrupted = false; continue; } // an interrupt with nothing to do
        }
        if (interrupted) abort_waiting();
        const Waiting next = waiting.front();
        waiting.pop_front();
        const Message& req = next.req;

        std::string msg_type = req.header["msg_type"].s;
        send_status(iopub, req, "busy", key);

        if (msg_type == "kernel_info_request") {
            send_kernel_info_reply(shell, req, kernel_info, key);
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
            handle_complete_request(shell, req, key, kernel, kernel_info);
        }
        else if (msg_type == "inspect_request") {
            handle_inspect_request(shell, req, key, kernel, kernel_info);
        }
        else if (msg_type == "is_complete_request") {
            handle_is_complete_request(shell, req, key);
        }
        else if (msg_type == "execute_request") {
            if (next.abort && stops_on_error(req)) send_aborted_reply(shell, req, key);
            else alive = handle_execute_request(shell, iopub, kernel, req, exec_counter, key, abort_waiting);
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
