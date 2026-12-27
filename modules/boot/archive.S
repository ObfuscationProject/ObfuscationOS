.section .rodata
.balign 8
.global ok_archive_begin
ok_archive_begin:
#include OK_BOOT_ARCHIVE_INCLUDE
.global ok_archive_end
ok_archive_end:

#ifdef OK_DISTRO_SDK_ID
/* Keep provenance in the linked image, outside the archive extent. */
.byte 0
.ascii OK_DISTRO_SDK_ID
.byte 0
#endif
