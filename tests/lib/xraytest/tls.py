"""TLS alert names reported by the independent Python test peer."""

# OpenSSL versions use different protocol prefixes for the same wire alert.
_ALERT_NAMES = {
    "SSLV3_ALERT_BAD_CERTIFICATE": "TLS_ALERT_BAD_CERTIFICATE",
    "SSLV3_ALERT_HANDSHAKE_FAILURE": "TLS_ALERT_HANDSHAKE_FAILURE",
    "TLSV1_ALERT_UNKNOWN_CA": "TLS_ALERT_UNKNOWN_CA",
}


def alert_reason(error):
    return _ALERT_NAMES.get(error.reason, error.reason)
