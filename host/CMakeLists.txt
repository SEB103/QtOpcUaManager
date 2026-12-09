# Headless server host: supervises OpcUaServerRuntime and serves the JSON-line
# control pipe. Links ServerHostCore only (Qt6::Core and Qt6::Network); it never
# links Qt GUI, Quick, Qt OPC UA or SQL. It shares the application identity so
# the default slot directory resolves to the same per-user data location.

qt_add_executable(OpcUaServerHost WIN32
    main.cpp
)

target_include_directories(OpcUaServerHost
    PRIVATE "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(OpcUaServerHost
    PRIVATE
        ServerHostCore
)

# The GUI and the CLI resolve the host next to the application executable, so
# place it in the top-level binary dir like the runtime.
set_target_properties(OpcUaServerHost PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    WIN32_EXECUTABLE TRUE
)

opcua_add_windows_version_info(OpcUaServerHost
    DESCRIPTION "${PRODUCT_DISPLAY_NAME} Server Host"
)

install(TARGETS OpcUaServerHost
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
