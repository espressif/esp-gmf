set(srcs
 "main.c"
 "test_data.c"
 "render_common.c"
 "player_test_fixture.c"
 "test_interface.c"
 "test_lifecycle_seek.c"
 "test_frame_mode.c"
 "test_error_recovery.c"
 "test_mixer_usecase.c"
 "test_network_stream.c"
 "test_custom_decoder.c"
)

set(priv_requires
        esp_player
        esp_audio_render
        esp_video_codec
        esp_video_render
        gmf_video
        gmf_app_utils
        esp_board_manager
        esp_lcd
        fatfs
        unity
        esp_netif
        esp_wifi
        heap
        media_lib_sal
)

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES ${priv_requires}
                       REQUIRES
                       WHOLE_ARCHIVE TRUE)

target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=tearDown")
