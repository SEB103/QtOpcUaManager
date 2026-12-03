# Headless command-line front end of the OPC UA client core.
#
# OpcUaCliCore holds the connection runner so tests can drive it in-process;
# the opcuamanager-cli executable adds argument parsing and the output
# contract. Neither links Qt GUI or Quick, and neither offers any operation
# that writes to a server.

qt_add_library(OpcUaCliCore STATIC
    cancelregistry.cpp
    cancelregistry.h
    snapshotrunner.cpp
    snapshotrunner.h
)

target_include_directories(OpcUaCliCore
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(OpcUaCliCore
    PUBLIC
        OpcUaCore
        Qt6::Core
        Qt6::OpcUa
)

# The console executable. It shares the client identity (organization and
# application name) with the GUI, so both use the same client PKI.
qt_add_executable(opcuamanager-cli
    main.cpp
    clicommands.cpp
    clicommands.h
)

target_include_directories(opcuamanager-cli
    PRIVATE "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(opcuamanager-cli
    PRIVATE
        OpcUaCliCore
        ServerProjectCore
)
