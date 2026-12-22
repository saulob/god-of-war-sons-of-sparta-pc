// The libssl functions src/online/websocket_posix.cpp loads by name on Linux. Android links OpenSSL statically with
// hidden symbols (--exclude-libs), so dlsym cannot find them.
#include <cstring>

#include <openssl/err.h>
#include <openssl/ssl.h>

namespace {

struct Symbol {
    const char* name;
    void* address;
};

template <typename Function>
void* Address(Function* function) {
    return reinterpret_cast<void*>(function);
}

} // namespace

extern "C" void* sos_android_openssl_symbol(const char* name) {
    static const Symbol kSymbols[] = {
        {"TLS_client_method", Address(&TLS_client_method)},
        {"SSL_CTX_new", Address(&SSL_CTX_new)},
        {"SSL_CTX_free", Address(&SSL_CTX_free)},
        {"SSL_CTX_ctrl", Address(&SSL_CTX_ctrl)},
        {"SSL_CTX_set_default_verify_paths", Address(&SSL_CTX_set_default_verify_paths)},
        {"SSL_CTX_set_verify", Address(&SSL_CTX_set_verify)},
        {"SSL_CTX_load_verify_locations", Address(&SSL_CTX_load_verify_locations)},
        {"SSL_new", Address(&SSL_new)},
        {"SSL_free", Address(&SSL_free)},
        {"SSL_ctrl", Address(&SSL_ctrl)},
        {"SSL_set_fd", Address(&SSL_set_fd)},
        {"SSL_set1_host", Address(&SSL_set1_host)},
        {"SSL_connect", Address(&SSL_connect)},
        {"SSL_read", Address(&SSL_read)},
        {"SSL_write", Address(&SSL_write)},
        {"SSL_get_error", Address(&SSL_get_error)},
        {"ERR_clear_error", Address(&ERR_clear_error)},
    };
    if (!name) return nullptr;
    for (const Symbol& symbol : kSymbols)
        if (std::strcmp(symbol.name, name) == 0) return symbol.address;
    return nullptr;
}
