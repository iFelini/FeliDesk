/* FeliDesk adjustments applied on top of the stock Mbed TLS 3.6 configuration. */
#pragma once

/* Required by libdatachannel's DTLS transport. */
#define MBEDTLS_SSL_DTLS_SRTP

/* EC J-PAKE: password-authenticated key exchange used for temporary codes and passwords. */
#define MBEDTLS_ECJPAKE_C

/* TLS 1.3 in Mbed TLS 3.6 relies on the global PSA state, which is not thread safe
 * without a threading layer. FeliDesk only needs (D)TLS 1.2. */
#undef MBEDTLS_SSL_PROTO_TLS1_3
#undef MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
