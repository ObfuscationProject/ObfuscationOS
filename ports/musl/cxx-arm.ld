/* The bare-metal ARM scripts start the first section at the segment base.
   Map the program headers too so musl can locate the TLS template through
   AT_PHDR. Keep the linker's target-specific unwind table layout. */
SECTIONS { . = . + SIZEOF_HEADERS; }
INSERT BEFORE .interp;
