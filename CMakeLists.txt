zephyr_include_directories(include)

add_subdirectory(drivers)

if(CONFIG_SORA46_TP_GESTURES)
    target_sources(app PRIVATE src/sora46/tp_gestures.c)
endif()

if(CONFIG_SORA46_TP_CONFIG_BEHAVIOR)
    target_sources(app PRIVATE src/sora46/behavior_tp_config.c)
endif()

if(CONFIG_SORA46_USER_MACRO)
    target_sources(app PRIVATE src/sora46/behavior_user_macro.c)
endif()

if(CONFIG_SORA46_TP_STUDIO_RPC)
    target_sources(app PRIVATE src/sora46/tp_rpc.c)

    list(APPEND CMAKE_MODULE_PATH ${ZEPHYR_BASE}/modules/nanopb)
    include(nanopb)
    set(NANOPB_GENERATE_CPP_APPEND_PATH TRUE)
    set(NANOPB_GENERATE_CPP_STANDALONE OFF)

    # Same pattern as zmk-module-runtime-input-processor: a separate library for the
    # generated protobuf code, with its headers visible to app.
    zephyr_library()
    file(GLOB_RECURSE SORA46_PROTO_FILES ${CMAKE_CURRENT_SOURCE_DIR}/proto/*.proto)
    nanopb_generate_cpp(sora46_proto_srcs sora46_proto_hdrs RELPATH ${CMAKE_CURRENT_SOURCE_DIR}
                        ${SORA46_PROTO_FILES})
    target_include_directories(${ZEPHYR_CURRENT_LIBRARY} PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
    target_sources(${ZEPHYR_CURRENT_LIBRARY} PRIVATE ${sora46_proto_srcs} ${sora46_proto_hdrs})
    target_include_directories(app PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/proto)
    add_dependencies(app ${ZEPHYR_CURRENT_LIBRARY})
endif()
