# Headless command-line front end of the OPC UA client core.
#
# OpcUaCliCore holds the connection runner so tests can drive it in-process;
# the opcuamanager-cli executable adds argument parsing and the output
# contract. Neither links Qt GUI or Quick, and neither offers any operation
# that writes to a server.

qt_add_library(OpcUaCliCore STATIC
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
