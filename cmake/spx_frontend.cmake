set(_spx_g2p_root "${CMAKE_CURRENT_LIST_DIR}/..")

function(spx_add_frontend component)
    set(src "${_spx_g2p_root}/src")
    set(assets "${_spx_g2p_root}/assets")
    target_sources(${component} PRIVATE
        "${src}/main.cpp" "${src}/normalization/text_normalizer.cpp"
        "${src}/normalization/markdown.cpp" "${src}/normalization/latex.cpp"
        "${src}/normalization/number_context.cpp" "${src}/normalization/symbols.cpp"
        "${src}/normalization/symbol_context.cpp"
        "${src}/normalization/units.cpp" "${src}/normalization/unit_context.cpp" "${src}/normalization/year_context.cpp"
        "${src}/speech/english_frontend.cpp" "${src}/speech/speech_frontend.cpp" "${src}/speech/embedded_speech.cpp")
    target_include_directories(${component} PRIVATE "${src}" "${src}/normalization" "${src}/speech")
    target_compile_definitions(${component} PRIVATE G2P_LIBRARY G2P_EMBEDDED_ASSETS)
    set(model "${assets}/model.bin")
    set(lexicon "${assets}/lexicon.bin")
    if(SPX_G2P_LEXICON)
        get_filename_component(lexicon "${SPX_G2P_LEXICON}" ABSOLUTE)
    endif()
    if(SPX_G2P_MODEL)
        get_filename_component(model "${SPX_G2P_MODEL}" ABSOLUTE)
    endif()
    if(SPX_MMAP_MANDARIN)
        set(model_packer "${_spx_g2p_root}/tools/pack_mmap_model.py")
        set(lexicon_packer "${_spx_g2p_root}/tools/pack_mapped_lexicon.py")
        target_compile_definitions(${component} PRIVATE SPX_MAPPED_LEXICON SPX_MMAP_MODEL)
    else()
        set(model_packer "${_spx_g2p_root}/tools/pack_embedded_model.py")
        set(lexicon_packer "${model_packer}")
    endif()
    idf_build_get_property(python PYTHON)
    foreach(asset model lexicon)
        set(packer "${${asset}_packer}")
        set(packed "${CMAKE_CURRENT_BINARY_DIR}/spx-g2p-${asset}.bin")
        add_custom_command(OUTPUT "${packed}"
            COMMAND "${python}" "${packer}" "${${asset}}" "${packed}"
            DEPENDS "${packer}" "${${asset}}" VERBATIM)
        target_add_binary_data(${component} "${packed}" BINARY RENAME_TO "${asset}_bin")
    endforeach()
    target_link_libraries(${component} PRIVATE idf::esp_rom)
    target_compile_definitions(${component} PRIVATE G2P_EMBEDDED_MODEL_COMPRESSED)
    set(english_lexicon "${assets}/speech/english_lexicon.bin")
    set(english_packer "${_spx_g2p_root}/tools/pack_english_lexicon.py")
    set(packed_english "${CMAKE_CURRENT_BINARY_DIR}/spx-g2p-english-lexicon.bin")
    set(lexicon_args)
    if(SPX_DEFLATE_ENGLISH)
        list(APPEND lexicon_args --deflate)
        target_compile_definitions(${component} PRIVATE SPX_DEFLATE_ENGLISH)
    endif()
    add_custom_command(OUTPUT "${packed_english}"
        COMMAND "${python}" "${english_packer}" "${english_lexicon}" "${packed_english}" ${lexicon_args}
        DEPENDS "${english_packer}" "${english_lexicon}" VERBATIM)
    target_add_binary_data(${component} "${packed_english}" BINARY RENAME_TO "english_lexicon_bin")
    target_add_binary_data(${component} "${assets}/speech/english_nn.bin" BINARY)
endfunction()
