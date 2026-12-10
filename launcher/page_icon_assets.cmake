function(sos_embed_page_icons asset_dir)
    file(GLOB icons CONFIGURE_DEPENDS "${asset_dir}/*.svg")
    list(SORT icons)
    set(list_file "${CMAKE_BINARY_DIR}/generated/page_icons.txt")
    set(source "${CMAKE_BINARY_DIR}/generated/page_icon_data.cpp")
    file(CONFIGURE OUTPUT "${list_file}" CONTENT "${icons}")
    # An asset copied from another checkout can be older than the generated source.
    add_custom_target(sos_page_icons
        COMMAND ${CMAKE_COMMAND} "-DINPUT_LIST=${list_file}" "-DOUTPUT=${source}"
                -DSYMBOL=kPageIconFiles -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/embed_files.cmake"
        BYPRODUCTS "${source}"
        COMMENT "Checking embedded page icons"
        VERBATIM)
    set(SOS_PAGE_ICON_SOURCE "${source}" PARENT_SCOPE)
endfunction()
