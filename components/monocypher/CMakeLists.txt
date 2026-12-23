# Monocypher 4.0.2 (https://monocypher.org), unmodified: Ed25519, which mbedTLS does not have.
idf_component_register(SRCS monocypher.c monocypher-ed25519.c INCLUDE_DIRS .)
