#ifndef DEBUG_HPP
#define DEBUG_HPP

#include "jp_complete.hpp"

// JupyterLab's tree shows a variable's value only when its type is Python's int, float, bool or str or is missing,
// else the type. So a row with nothing to open, and a string, say both in the type: "double = 1.5".
inline JsonValue for_the_tree(JsonValue variables) {
    for (JsonValue& v : variables.a) {
        const std::string type = v["type"].s, value = v["value"].s;
        bool opens = v["variablesReference"].n != 0, string = !value.empty() && value[0] == '"';
        if (type.empty()) v.o.erase("type");
        else if ((!opens || string) && !value.empty()) v.o["type"] = json_string(type + " = " + value);
    }
    return variables;
}

// JupyterLab's Variables panel: the part of the Jupyter Debugger Protocol that lists and expands variables between
// cells, answered from the kernel's "variables" frames (README). There are no breakpoints and no stepping: a
// breakpoint set in the frontend comes back as not set.
inline JsonValue debug_answer(const Message& request, KernelProcess& kernel, const JsonValue& kernel_info, bool& started) {
    JsonValue req = request.content; // operator[] is not const
    std::string command = req["command"].s, answer;
    JsonValue body = json_object(), response = json_object();
    bool success = true;

    if (command == "debugInfo") {
        body.o["isStarted"] = json_bool(started);
        body.o["hashMethod"] = json_string("Murmur2");
        body.o["hashSeed"] = json_number(0);
        body.o["tmpFilePrefix"] = json_string("");
        body.o["tmpFileSuffix"] = json_string(".c");
        body.o["breakpoints"] = json_array();
        body.o["stoppedThreads"] = json_array();
        body.o["exceptionPaths"] = json_array();
        body.o["richRendering"] = json_bool(true); // the magnifier beside a variable
        body.o["copyToGlobals"] = json_bool(false);
    }
    else if (command == "initialize") {
        started = true;
    }
    else if (command == "disconnect") {
        started = false;
    }
    else if (command == "inspectVariables" || command == "variables") {
        long long reference = command == "variables" ? (long long)req["arguments"]["variablesReference"].n : 0;
        success = ask_kernel(kernel, kernel_info, "variables", std::to_string(reference), answer) && !answer.empty();
        body.o["variables"] = success ? for_the_tree(parse_json(answer)) : json_array();
    }
    else if (command == "richInspectVariables") { // a global's Shift+Tab text; formulas are typeset
        std::string name = req["arguments"]["variableName"].s;
        success = ask_kernel(kernel, kernel_info, "inspect", "0\n" + name, answer);
        if (answer.empty()) answer = "{\"text/plain\": \"only globals can be shown here, not what is inside them\"}";
        body.o["data"] = parse_json(answer);
        body.o["metadata"] = json_object();
    }
    else if (command == "setBreakpoints") {
        body.o["breakpoints"] = json_array();
    }
    else if (command == "dumpCell") {
        body.o["sourcePath"] = json_string("");
    }
    else if (command == "modules") {
        body.o["modules"] = json_array();
    }
    else if (command != "attach" && command != "configurationDone" && command != "setExceptionBreakpoints") {
        success = false;
    }

    response.o["type"] = json_string("response");
    response.o["request_seq"] = req["seq"];
    response.o["seq"] = req["seq"];
    response.o["success"] = json_bool(success);
    response.o["command"] = json_string(command);
    if (!success) response.o["message"] = json_string("'" + command + "' is not available: this kernel only lists variables");
    response.o["body"] = body;
    return response;
}

#endif // DEBUG_HPP
