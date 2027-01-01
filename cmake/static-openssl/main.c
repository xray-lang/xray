#include <openssl/ssl.h>

int main(void) {
    SSL_CTX *context = SSL_CTX_new(TLS_method());
    const int made = context && SSL_CTX_set_default_verify_paths(context);
    SSL_CTX_free(context);
    return !made;
}
