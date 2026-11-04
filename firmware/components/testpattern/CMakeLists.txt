# camera_driver_testpattern: cycles through the embedded 320x240 test frames
# (about 71 KB in flash). The driver is declared in camera.h.
idf_component_register(
    SRCS "testpattern.c"
    PRIV_REQUIRES camera
    EMBED_FILES
        "frames/frame_01.jpg"
        "frames/frame_02.jpg"
        "frames/frame_03.jpg"
        "frames/frame_04.jpg"
        "frames/frame_05.jpg"
        "frames/frame_06.jpg"
        "frames/frame_07.jpg"
        "frames/frame_08.jpg"
        "frames/frame_09.jpg"
        "frames/frame_10.jpg"
)
