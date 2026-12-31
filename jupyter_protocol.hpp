#ifndef JUPYTER_PROTOCOL_HPP
#define JUPYTER_PROTOCOL_HPP

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>
#include <zmq.hpp>
#include "json_parser.hpp"
#include "sha256.hpp"

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string make_uuid() {
    static thread_local std::mt19937 gen(std::random_device{}()); // shell and control threads both send
    std::uniform_int_distribution<uint32_t> dist(0, 0xFFFFFFFF);

    std::ostringstream ss;
    ss << std::hex << std::setfill('0')
        << std::setw(8) << dist(gen) << "-"
        << std::setw(4) << (dist(gen) & 0xFFFF) << "-"
        << std::setw(4) << ((dist(gen) & 0x0FFF) | 0x4000) << "-"
        << std::setw(4) << ((dist(gen) & 0x3FFF) | 0x8000) << "-"
        << std::setw(8) << dist(gen)
        << std::setw(4) << (dist(gen) & 0xFFFF);
    return ss.str();
}

std::string iso8601_now() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()) % 1000000;

    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif

    std::ostringstream ss;
    ss << std::put_time(&utc, "%FT%T") << "." << std::setfill('0') << std::setw(6) << us.count() << "Z";
    return ss.str();
}

// A request read from a ROUTER socket (shell or control).
struct Message {
    std::vector<std::string> identities;
    JsonValue header, parent_header, metadata, content;
};

// Wire format: [identities..., "<IDS|MSG>", signature, header, parent_header, metadata, content, buffers...]
bool recv_message(zmq::socket_t& sock, Message& msg) {
    std::vector<std::string> parts;
    do {
        zmq::message_t part;
        if (!sock.recv(part)) return false;
        parts.push_back(part.to_string());
    } while (sock.get(zmq::sockopt::rcvmore));

    size_t i = 0;
    msg.identities.clear();
    while (i < parts.size() && parts[i] != "<IDS|MSG>") msg.identities.push_back(parts[i++]);
    if (i + 5 >= parts.size()) {
        std::cerr << "Malformed message: " << parts.size() << " parts" << std::endl;
        return false;
    }

    msg.header = parse_json(parts[i + 2]);
    msg.parent_header = parse_json(parts[i + 3]);
    msg.metadata = parse_json(parts[i + 4]);
    msg.content = parse_json(parts[i + 5]);
    return true;
}

void send_message(zmq::socket_t& sock,
    const std::vector<std::string>& identities,
    const std::string& msg_type,
    const JsonValue& content,
    const JsonValue& parent_header,
    const std::string& key)
{
    static const std::string session = make_uuid();

    JsonValue header = json_object();
    header.o["msg_id"] = json_string(make_uuid());
    header.o["username"] = json_string("kernel");
    header.o["session"] = json_string(session);
    header.o["date"] = json_string(iso8601_now());
    header.o["msg_type"] = json_string(msg_type);
    header.o["version"] = json_string("5.3");

    std::string frames[4] = { header.to_string(), parent_header.to_string(), "{}", content.to_string() };
    std::string sig = key.empty() ? "" : hmac_sha256(key, frames[0] + frames[1] + frames[2] + frames[3]);

    for (const auto& id : identities) sock.send(zmq::buffer(id), zmq::send_flags::sndmore);
    sock.send(zmq::str_buffer("<IDS|MSG>"), zmq::send_flags::sndmore);
    sock.send(zmq::buffer(sig), zmq::send_flags::sndmore);
    for (int i = 0; i < 3; i++) sock.send(zmq::buffer(frames[i]), zmq::send_flags::sndmore);
    sock.send(zmq::buffer(frames[3]), zmq::send_flags::none);
}

// Reply to a request on the socket it came from (shell or control).
void reply(zmq::socket_t& sock, const Message& req, const std::string& msg_type, const JsonValue& content, const std::string& key) {
    send_message(sock, req.identities, msg_type, content, req.header, key);
}

// Broadcast on IOPub; the message type doubles as the topic.
void publish(zmq::socket_t& iopub, const Message& req, const std::string& msg_type, const JsonValue& content, const std::string& key) {
    send_message(iopub, { msg_type }, msg_type, content, req.header, key);
}

void send_status(zmq::socket_t& iopub, const Message& req, const std::string& execution_state, const std::string& key) {
    JsonValue content = json_object();
    content.o["execution_state"] = json_string(execution_state);
    publish(iopub, req, "status", content, key);
}

#ifndef HJ_COMMIT // from ./nob: which HJKernel this is
#  define HJ_COMMIT ""
#  define HJ_CHANGED ""
#endif

// kernel_info: the kernel's info frame, as {"language_info": ..., "implementation_version": ...}.
void send_kernel_info_reply(zmq::socket_t& shell, const Message& req, const JsonValue& kernel_info, const std::string& key) {
    JsonValue info = kernel_info; // operator[] is not const
    std::string bridge = std::string(HJ_COMMIT).substr(0, 12) + (HJ_CHANGED[0] ? "+changes" : "");
    std::string version = info["implementation_version"].type == JsonValue::String ? info["implementation_version"].s
                        : bridge.empty() ? "unknown" : bridge;
    JsonValue content = json_object();
    content.o["status"] = json_string("ok");
    content.o["protocol_version"] = json_string("5.3");
    content.o["implementation"] = json_string("HJNKernel");
    content.o["implementation_version"] = json_string(version);
    content.o["banner"] = json_string("HJNKernel with the " + info["language_info"]["name"].s + " kernel " + version);
    content.o["language_info"] = info["language_info"];
    content.o["help_links"] = json_array();
    bool variables = false; // the Variables panel (jp_debug.hpp) needs the kernel's "variables" frame
    for (const JsonValue& frame : info["frames"].a) variables |= frame.s == "variables";
    content.o["debugger"] = json_bool(variables);
    reply(shell, req, "kernel_info_reply", content, key);
}

#endif // JUPYTER_PROTOCOL_HPP
