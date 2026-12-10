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

# Agent access to OPC UA servers: MCP protocol, server profiles, tools and
# sources (live sessions and snapshot files). Read-only towards servers.
qt_add_library(OpcUaAgentCore STATIC
    agent/agentsource.h
    agent/agenttools.cpp
    agent/agenttools.h
    agent/discoveryregistry.cpp
    agent/discoveryregistry.h
    agent/livesource.cpp
    agent/livesource.h
    agent/mcpserver.cpp
    agent/mcpserver.h
    agent/nodequeries.cpp
    agent/nodequeries.h
    agent/serverprofiles.cpp
    agent/serverprofiles.h
    agent/snapshotsource.cpp
    agent/snapshotsource.h
    agent/stdiotransport.cpp
    agent/stdiotransport.h
    agent/typequeries.cpp
    agent/typequeries.h
)

target_include_directories(OpcUaAgentCore
    PRIVATE "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(OpcUaAgentCore
    PUBLIC
        OpcUaCliCore
        ServerProjectCore
        Qt6::Core
        Qt6::OpcUa
)

# The console executable. It shares the client identity (organization and
# application name) with the GUI, so both use the same client PKI.
qt_add_executable(opcuamanager-cli
    main.cpp
    clicommands.cpp
    clicommands.h
    hostcommands.cpp
    hostcommands.h
)

target_include_directories(opcuamanager-cli
    PRIVATE "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(opcuamanager-cli
    PRIVATE
        OpcUaAgentCore
        ServerHostCore
)

# Product name, version and publisher metadata for the Windows .exe; required
# by the code-signing service for every signed executable.
opcua_add_windows_version_info(opcuamanager-cli
    DESCRIPTION "${PRODUCT_DISPLAY_NAME} Command Line"
)

# Installed next to the application, which already deploys the Qt, OpenSSL and
# OPC UA backend runtime the console executable needs.
install(TARGETS opcuamanager-cli
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
