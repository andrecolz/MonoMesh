/* Reproduces sx1262-adsb models/assets.cmake for PlatformIO; no model changes. */
.section .rodata
.balign 4
.global shape_data
shape_data:
.incbin "src/adsb/upstream/models/pre-latch.bin"
.global shape_end
shape_end:
.balign 4
.global measured_data
measured_data:
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin"
.global measured_end
measured_end:
.balign 4
.global registers_data
registers_data:
.incbin "src/adsb/upstream/models/sequence-latch.bin"
.global registers_end
registers_end:
.balign 4
.global standard_data
standard_data:
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 0, 1296
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 0, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 1552, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 256, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 3344, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 512, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 5136, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 768, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 6928, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 1024, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 8720, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 1280, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 10512, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 1536, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 12304, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 1792, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 14096, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 2048, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 15888, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 2304, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 17680, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 2560, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 19472, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 2816, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 21264, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 3072, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 23056, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 3328, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 24848, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 3584, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 26640, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 3840, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 28432, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 4096, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 30224, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 4352, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 32016, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 4608, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 33808, 1536
.incbin "src/adsb/upstream/models/sequence-1090-interior.bin", 4864, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 35600
.global standard_end
standard_end:
.balign 4
.global fast_data
fast_data:
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 0, 1296
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 0, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 1552, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 256, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 3344, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 512, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 5136, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 768, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 6928, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 1024, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 8720, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 1280, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 10512, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 1536, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 12304, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 1792, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 14096, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 2048, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 15888, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 2304, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 17680, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 2560, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 19472, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 2816, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 21264, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 3072, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 23056, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 3328, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 24848, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 3584, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 26640, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 3840, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 28432, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 4096, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 30224, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 4352, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 32016, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 4608, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 33808, 1536
.incbin "src/adsb/upstream/models/sequence-1090-fast-interior.bin", 4864, 256
.incbin "src/adsb/upstream/models/sequence-latch-rf.bin", 35600
.global fast_end
fast_end:
.balign 4
.global short_reply_data
short_reply_data:
.incbin "src/adsb/upstream/models/sequence-short.bin"
.global short_reply_end
short_reply_end:
#if defined(__linux__)
.section .note.GNU-stack,"",@progbits
#endif
