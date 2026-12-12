# Adapt the pinned external module without writing to the user's LiberNT tree.
set(conn_source "${bt}/bthmini/conn.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${conn_source}")
file(READ "${conn_source}" conn)
function(auth_hook marker replacement)
    string(FIND "${conn}" "${marker}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "Unsupported bthmini/conn.c, missing hook: ${marker}")
    endif()
    string(REPLACE "${marker}" "${replacement}" updated "${conn}")
    set(conn "${updated}" PARENT_SCOPE)
endfunction()

auth_hook("    PBTHMINI_DEVICE Dev;\n} BTHMINI_AUTH_CONTEXT"
          "    PBTHMINI_DEVICE Dev;\n    KSPIN_LOCK Lock;\n    LIST_ENTRY Clients;\n} BTHMINI_AUTH_CONTEXT")
auth_hook("WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BTHMINI_AUTH_CONTEXT, BthAuthGetContext)"
          "WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BTHMINI_AUTH_CONTEXT, BthAuthGetContext)\n#include \"authnotify.h\"")
auth_hook("WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BTHMINI_AUTH_CONTEXT);"
          "AuthConfigure(Init);\n    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BTHMINI_AUTH_CONTEXT);")
auth_hook("BthAuthGetContext(Child)->Dev = Dev;"
          "BthAuthGetContext(Child)->Dev = Dev;\n    KeInitializeSpinLock(&BthAuthGetContext(Child)->Lock);\n    InitializeListHead(&BthAuthGetContext(Child)->Clients);")
auth_hook("BTHMINI_AUTH_REQUEST Request;" "BTHMINI_AUTH_REQUEST Request = {0};")
auth_hook("Request.NumericValue = NumericValue;"
          "Request.NumericValue = NumericValue;\n    AuthPublish(Dev->AuthPdo, &Request);")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/conn.c" CONTENT "${conn}" @ONLY)
target_sources(bthmini PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/conn.c")
target_include_directories(bthmini PRIVATE "${bt}/bthmini")
