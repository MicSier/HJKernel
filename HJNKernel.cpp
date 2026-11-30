#ifdef _WIN32
#define _WINSOCKAPI_
#define WIN32_LEAN_AND_MEAN
#endif

#include "jupyter_protocol.hpp"
#include "jp_exec.hpp"
#include "jp_comm.hpp"
#include "jp_history.hpp"
#include "ghci_bridge.hpp"

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: HJNKernel <connection_file>\n";
        return 1;
    }

    std::string conn_json = read_file(argv[1]);
    if (conn_json.empty()) {
        std::cerr << "Could not read connection file.\n";
        return 1;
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

    GHCiBridge ghci;
    ghci.start();

    size_t exec_counter = 0;

    while (true) {
        Message req;
        if (!recv_message(shell, req)) continue;

        std::string msg_type = req.header["msg_type"].s;
        send_status(iopub, req, "busy", key);

        if (msg_type == "kernel_info_request") {
            send_kernel_info_reply(shell, req, key);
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
        else if (msg_type == "execute_request") {
            if (!req.content["silent"].b && req.content["store_history"].b)
                exec_counter++;

            std::string code = req.content["code"].s;
            send_execute_input(iopub, req, code, exec_counter, key);
            std::string ghci_result = ghci.send(code);
            send_execute_result(iopub, req, ghci_result, exec_counter, key);
            send_execute_reply(shell, req, exec_counter, key);
        }
        else {
            std::cerr << "Unhandled message type " << msg_type << std::endl;
        }

        send_status(iopub, req, "idle", key);
    }

    ghci.stop();
    return 0;
}
