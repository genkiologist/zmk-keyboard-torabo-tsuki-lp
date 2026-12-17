if(CONFIG_SHIELD_TORABO_TSUKI_LP_LEFT OR CONFIG_SHIELD_TORABO_TSUKI_LP_RIGHT)
  zephyr_library()
  zephyr_include_directories(${APPLICATION_SOURCE_DIR}/include)
  zephyr_library_sources(src/board.c src/mini_trackpad_init_reg.c)

  # iOS のアプリへキーを直接渡す通り道（src/app_link.c）。ZMK 本体は変えず、
  # HID の送信3関数の呼び出しだけを横取りする。
  if(CONFIG_ZMK_SPLIT_ROLE_CENTRAL AND CONFIG_ZMK_BLE)
    zephyr_library_sources(src/app_link.c)
    zephyr_ld_options(
      -Wl,--wrap=zmk_hog_send_keyboard_report
      -Wl,--wrap=zmk_hog_send_consumer_report
      -Wl,--wrap=zmk_hog_send_mouse_report
    )
  endif()
endif()
