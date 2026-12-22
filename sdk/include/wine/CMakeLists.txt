
if(ENABLE_MEDIA_FOUNDATION)
    set(_mf_headers mfinternal.idl)
endif()
add_idl_headers(wineheaders ${_mf_headers} fil_data.idl iaccessible2.idl irot.idl irpcss.idl itss.idl orpc.idl winedxgi.idl)
