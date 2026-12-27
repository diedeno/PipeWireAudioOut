#include "JackApi.h"

#include <dlfcn.h>
#include <glob.h>

#include <cstdlib>

bool JackApi::load(const char* path)
{
    forget();

    library = dlopen(path, RTLD_NOW | RTLD_LOCAL);

    if (!library)
        return false;

    bool ok = true;

    #define LOAD(member) \
        member = reinterpret_cast<decltype(member)>( \
            dlsym(library, "jack_" #member)); \
        ok = ok && member != nullptr

    LOAD(client_open);
    LOAD(client_close);
    LOAD(get_client_name);
    LOAD(activate);
    LOAD(deactivate);
    LOAD(set_process_callback);
    LOAD(on_shutdown);
    LOAD(get_sample_rate);
    LOAD(get_buffer_size);
    LOAD(port_register);
    LOAD(port_unregister);
    LOAD(port_name);
    LOAD(port_get_connections);
    LOAD(connect);
    LOAD(free);
    LOAD(transport_start);
    LOAD(transport_stop);
    LOAD(transport_locate);
    LOAD(transport_query);
    LOAD(port_get_buffer);

    #undef LOAD

    if (!ok)
        forget();

    return ok;
}

std::vector<std::string> JackApi::candidates()
{
    std::vector<std::string> result;

    if (const char* overridePath = std::getenv("MUSESCORE_JACK_LIB"))
    {
        if (*overridePath != '\0')
            return { overridePath };
    }

    const char* patterns[] = {
        "/usr/lib/*/pipewire-*/jack/libjack.so.0",
        "/usr/lib/pipewire-*/jack/libjack.so.0",
        "/usr/lib64/pipewire-*/jack/libjack.so.0",
        "/lib/*/pipewire-*/jack/libjack.so.0"
    };

    for (const char* pattern : patterns)
    {
        glob_t matches{};

        if (glob(pattern, 0, nullptr, &matches) == 0)
        {
            for (size_t i = 0; i < matches.gl_pathc; ++i)
                result.emplace_back(matches.gl_pathv[i]);
        }

        globfree(&matches);
    }

    result.emplace_back("libjack.so.0");

    return result;
}
