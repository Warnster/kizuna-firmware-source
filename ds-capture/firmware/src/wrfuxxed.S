.section .flashdata,"a"

#if defined(DSPICO_ENABLE_WRFUXXED)
.global gWrfuxxedPayload
gWrfuxxedPayload:
#if defined(KZ_WRFUXXED_PAYLOAD_FILE)
    .incbin KZ_WRFUXXED_PAYLOAD_FILE  @ a copy with its DLDI E4 test made strict (CMake option KZ_STRICT_DLDI, #74)
#else
    .incbin "../data/uartBufv060.bin"
#endif

gWrfuxxedPayloadDataEnd:
.global gWrfuxxedPayloadSize
.equ gWrfuxxedPayloadSize, gWrfuxxedPayloadDataEnd - gWrfuxxedPayload
#endif
.end