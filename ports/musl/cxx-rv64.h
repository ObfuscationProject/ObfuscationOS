/* With only .tbss, the RISC-V linker can give PT_TLS a file offset
 * incongruent with its address. Keep a byte of initialized TLS even
 * under --gc-sections so the loader sees an aligned template. */
static __thread unsigned char tls_anchor __attribute__((used, retain)) = 1;
