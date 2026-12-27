#pragma once

#include <jack/jack.h>
#include <jack/transport.h>

#include <string>
#include <vector>

// libjack, loaded with dlopen so the plugin has no link-time dependency.
// Taken from MuseScoreJACKBridge, with the audio and port functions added.
//
// A library that has been used stays loaded until the process ends:
// unloading PipeWire's libjack while its threads wind down is not safe.
struct JackApi
{
    void* library = nullptr;

    decltype(&jack_client_open) client_open = nullptr;
    decltype(&jack_client_close) client_close = nullptr;
    decltype(&jack_get_client_name) get_client_name = nullptr;
    decltype(&jack_activate) activate = nullptr;
    decltype(&jack_deactivate) deactivate = nullptr;
    decltype(&jack_set_process_callback) set_process_callback = nullptr;
    decltype(&jack_on_shutdown) on_shutdown = nullptr;
    decltype(&jack_get_sample_rate) get_sample_rate = nullptr;
    decltype(&jack_get_buffer_size) get_buffer_size = nullptr;
    decltype(&jack_port_register) port_register = nullptr;
    decltype(&jack_port_unregister) port_unregister = nullptr;
    decltype(&jack_port_name) port_name = nullptr;
    decltype(&jack_port_get_connections) port_get_connections = nullptr;
    decltype(&jack_connect) connect = nullptr;
    decltype(&jack_free) free = nullptr;
    decltype(&jack_transport_start) transport_start = nullptr;
    decltype(&jack_transport_stop) transport_stop = nullptr;
    decltype(&jack_transport_locate) transport_locate = nullptr;
    decltype(&jack_transport_query) transport_query = nullptr;
    decltype(&jack_port_get_buffer) port_get_buffer = nullptr;

    bool load(const char* path);
    void forget() { *this = JackApi{}; }

    // PipeWire's libjack, then the system one. $MUSESCORE_JACK_LIB, if set,
    // is the only one.
    static std::vector<std::string> candidates();
};
