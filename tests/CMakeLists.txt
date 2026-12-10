find_package(Qt6 6.11 REQUIRED COMPONENTS QuickTest Test)

qt_add_executable(tst_opcuamodel
    unit/tst_opcuamodel.cpp
)

target_link_libraries(tst_opcuamodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME OpcUaModel.Unit COMMAND tst_opcuamodel)

# HelpServer lives in the application layer (app/); compile it into the test.
qt_add_executable(tst_helpserver
    unit/tst_helpserver.cpp
    "${CMAKE_SOURCE_DIR}/app/helpserver.cpp"
    "${CMAKE_SOURCE_DIR}/app/helpserver.h"
)

target_include_directories(tst_helpserver
    PRIVATE "${CMAKE_SOURCE_DIR}/app"
)

target_link_libraries(tst_helpserver
    PRIVATE
        Qt6::Network
        Qt6::Test
)

add_test(NAME HelpServer.Unit COMMAND tst_helpserver)

# UpdateController lives in the application layer (app/); compile it into the test.
# It includes the generated productinfo.h, so add the generated directory too, and
# it probes the installed/portable mode through AppPaths (src/core), which is
# compiled in directly to keep the test independent of the OpcUaCore library.
qt_add_executable(tst_updatecontroller
    unit/tst_updatecontroller.cpp
    "${CMAKE_SOURCE_DIR}/app/updatecontroller.cpp"
    "${CMAKE_SOURCE_DIR}/app/updatecontroller.h"
    "${CMAKE_SOURCE_DIR}/src/core/apppaths.cpp"
    "${CMAKE_SOURCE_DIR}/src/core/apppaths.h"
)

target_include_directories(tst_updatecontroller
    PRIVATE
        "${CMAKE_SOURCE_DIR}/app"
        "${CMAKE_SOURCE_DIR}/src"
        "${OPCUA_GENERATED_DIR}"
)

target_link_libraries(tst_updatecontroller
    PRIVATE
        Qt6::Gui
        Qt6::Network
        Qt6::Test
)

add_test(NAME UpdateController.Unit COMMAND tst_updatecontroller)

# UiZoomController lives in the application layer (app/); compile it into the test.
qt_add_executable(tst_uizoomcontroller
    unit/tst_uizoomcontroller.cpp
    "${CMAKE_SOURCE_DIR}/app/uizoomcontroller.cpp"
    "${CMAKE_SOURCE_DIR}/app/uizoomcontroller.h"
)

target_include_directories(tst_uizoomcontroller
    PRIVATE "${CMAKE_SOURCE_DIR}/app"
)

target_link_libraries(tst_uizoomcontroller
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Test
)

add_test(NAME UiZoomController.Unit COMMAND tst_uizoomcontroller)

# ThemeController lives in the application layer (app/); compile it into the test.
qt_add_executable(tst_themecontroller
    unit/tst_themecontroller.cpp
    "${CMAKE_SOURCE_DIR}/app/themecontroller.cpp"
    "${CMAKE_SOURCE_DIR}/app/themecontroller.h"
)

target_include_directories(tst_themecontroller
    PRIVATE "${CMAKE_SOURCE_DIR}/app"
)

target_link_libraries(tst_themecontroller
    PRIVATE
        Qt6::Core
        Qt6::Test
)

add_test(NAME ThemeController.Unit COMMAND tst_themecontroller)

# UiLayoutController lives in the application layer (app/); compile it into the test.
qt_add_executable(tst_uilayoutcontroller
    unit/tst_uilayoutcontroller.cpp
    "${CMAKE_SOURCE_DIR}/app/uilayoutcontroller.cpp"
    "${CMAKE_SOURCE_DIR}/app/uilayoutcontroller.h"
)

target_include_directories(tst_uilayoutcontroller
    PRIVATE "${CMAKE_SOURCE_DIR}/app"
)

target_link_libraries(tst_uilayoutcontroller
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Test
)

add_test(NAME UiLayoutController.Unit COMMAND tst_uilayoutcontroller)

qt_add_executable(tst_nodedatabase
    unit/tst_nodedatabase.cpp
)

target_link_libraries(tst_nodedatabase
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME NodeDatabase.Unit COMMAND tst_nodedatabase)

qt_add_executable(tst_dataaccessmodel
    unit/tst_dataaccessmodel.cpp
)

target_link_libraries(tst_dataaccessmodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME DataAccessModel.Unit COMMAND tst_dataaccessmodel)

qt_add_executable(tst_nodecontext
    unit/tst_nodecontext.cpp
)

target_link_libraries(tst_nodecontext
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME NodeContext.Unit COMMAND tst_nodecontext)

qt_add_executable(tst_opcuavaluetext
    unit/tst_opcuavaluetext.cpp
)

target_link_libraries(tst_opcuavaluetext
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME OpcUaValueText.Unit COMMAND tst_opcuavaluetext)

qt_add_executable(tst_dataviewfiltermodel
    unit/tst_dataviewfiltermodel.cpp
)

target_link_libraries(tst_dataviewfiltermodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME DataViewFilterModel.Unit COMMAND tst_dataviewfiltermodel)

qt_add_executable(tst_attributesmodel
    unit/tst_attributesmodel.cpp
)

target_link_libraries(tst_attributesmodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME AttributesModel.Unit COMMAND tst_attributesmodel)

qt_add_executable(tst_logmodel
    unit/tst_logmodel.cpp
)

target_link_libraries(tst_logmodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME LogModel.Unit COMMAND tst_logmodel)

qt_add_executable(tst_opcuastatushint
    unit/tst_opcuastatushint.cpp
)

target_link_libraries(tst_opcuastatushint
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME OpcUaStatusHint.Unit COMMAND tst_opcuastatushint)

qt_add_executable(tst_opcuaendpointaddress
    unit/tst_opcuaendpointaddress.cpp
)

target_link_libraries(tst_opcuaendpointaddress
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME OpcUaEndpointAddress.Unit COMMAND tst_opcuaendpointaddress)

qt_add_executable(tst_iprange
    unit/tst_iprange.cpp
)

target_link_libraries(tst_iprange
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME IpRange.Unit COMMAND tst_iprange)

qt_add_executable(tst_networkscanmodel
    unit/tst_networkscanmodel.cpp
)

target_link_libraries(tst_networkscanmodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME NetworkScanModel.Unit COMMAND tst_networkscanmodel)

qt_add_executable(tst_networkscancontroller
    unit/tst_networkscancontroller.cpp
)

target_link_libraries(tst_networkscancontroller
    PRIVATE
        OpcUaQmlApi
        Qt6::Test
)

add_test(NAME NetworkScanController.Unit COMMAND tst_networkscancontroller)

qt_add_executable(tst_trendmodel
    unit/tst_trendmodel.cpp
)

target_link_libraries(tst_trendmodel
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME TrendModel.Unit COMMAND tst_trendmodel)

qt_add_executable(tst_projectserializer
    unit/tst_projectserializer.cpp
)

target_link_libraries(tst_projectserializer
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME ProjectSerializer.Unit COMMAND tst_projectserializer)

qt_add_executable(tst_opcuamanager
    unit/tst_opcuamanager.cpp
)

target_link_libraries(tst_opcuamanager
    PRIVATE
        OpcUaQmlApi
        Qt6::Test
)

add_test(NAME OpcUaManager.Unit COMMAND tst_opcuamanager)

qt_add_executable(tst_projectmanager
    unit/tst_projectmanager.cpp
)

target_link_libraries(tst_projectmanager
    PRIVATE
        OpcUaQmlApi
        Qt6::Test
)

add_test(NAME ProjectManager.Unit COMMAND tst_projectmanager)

qt_add_executable(tst_structuredvalueformatter
    unit/tst_structuredvalueformatter.cpp
)

target_link_libraries(tst_structuredvalueformatter
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME StructuredValueFormatter.Unit COMMAND tst_structuredvalueformatter)

qt_add_executable(tst_serverprojectserializer
    unit/tst_serverprojectserializer.cpp
)

target_link_libraries(tst_serverprojectserializer
    PRIVATE
        ServerProjectCore
        Qt6::Test
)

add_test(NAME ServerProjectSerializer.Unit COMMAND tst_serverprojectserializer)

qt_add_executable(tst_serverprojectvalidator
    unit/tst_serverprojectvalidator.cpp
)

target_link_libraries(tst_serverprojectvalidator
    PRIVATE
        ServerProjectCore
        Qt6::Test
)

add_test(NAME ServerProjectValidator.Unit COMMAND tst_serverprojectvalidator)

qt_add_executable(tst_serverhostcore
    unit/tst_serverhostcore.cpp
)

target_link_libraries(tst_serverhostcore
    PRIVATE
        ServerHostCore
        Qt6::Test
)

add_test(NAME ServerHostCore.Unit COMMAND tst_serverhostcore)

qt_add_executable(tst_serverprojectnodeset
    unit/tst_serverprojectnodeset.cpp
)

target_link_libraries(tst_serverprojectnodeset
    PRIVATE
        ServerProjectCore
        Qt6::Test
)

add_test(NAME ServerProjectNodeSet.Unit COMMAND tst_serverprojectnodeset)

qt_add_executable(tst_serverclone
    unit/tst_serverclone.cpp
)

target_link_libraries(tst_serverclone
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME ServerClone.Unit COMMAND tst_serverclone)

qt_add_executable(tst_datatyperesolver
    unit/tst_datatyperesolver.cpp
)

target_link_libraries(tst_datatyperesolver
    PRIVATE
        OpcUaCore
        ServerProjectCore
        Qt6::Test
)

add_test(NAME DataTypeResolver.Unit COMMAND tst_datatyperesolver)

qt_add_executable(tst_addressspacesnapshot
    unit/tst_addressspacesnapshot.cpp
)

target_link_libraries(tst_addressspacesnapshot
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME AddressSpaceSnapshot.Unit COMMAND tst_addressspacesnapshot)

qt_add_executable(tst_snapshotdiff
    unit/tst_snapshotdiff.cpp
)

target_link_libraries(tst_snapshotdiff
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME SnapshotDiff.Unit COMMAND tst_snapshotdiff)

qt_add_executable(tst_cloneattributes
    unit/tst_cloneattributes.cpp
)

target_link_libraries(tst_cloneattributes
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME CloneAttributes.Unit COMMAND tst_cloneattributes)

qt_add_executable(tst_snapshotcompleteness
    unit/tst_snapshotcompleteness.cpp
)

target_link_libraries(tst_snapshotcompleteness
    PRIVATE
        OpcUaCore
        Qt6::Test
)

add_test(NAME SnapshotCompleteness.Unit COMMAND tst_snapshotcompleteness)

qt_add_executable(tst_open62541convert
    unit/tst_open62541convert.cpp
)

target_link_libraries(tst_open62541convert
    PRIVATE
        OpcUaCore
        Qt6::OpcUa
        Qt6::Test
        open62541::open62541
)

add_test(NAME Open62541Convert.Unit COMMAND tst_open62541convert)

qt_add_executable(tst_twinmodel
    unit/tst_twinmodel.cpp
    unit/twintestdocument.h
)

target_link_libraries(tst_twinmodel
    PRIVATE
        ServerProjectCore
        Qt6::Test
)

add_test(NAME TwinModel.Unit COMMAND tst_twinmodel)

qt_add_executable(tst_twinstructure
    unit/tst_twinstructure.cpp
    unit/twintestdocument.h
)

target_link_libraries(tst_twinstructure
    PRIVATE
        ServerProjectCore
        Qt6::Test
)

add_test(NAME TwinStructure.Unit COMMAND tst_twinstructure)


qt_add_executable(tst_cancelregistry
    unit/tst_cancelregistry.cpp
)

target_link_libraries(tst_cancelregistry
    PRIVATE
        OpcUaCliCore
        Qt6::Test
)

add_test(NAME CancelRegistry.Unit COMMAND tst_cancelregistry)

qt_add_executable(tst_serverprofiles
    unit/tst_serverprofiles.cpp
)

target_link_libraries(tst_serverprofiles
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME ServerProfiles.Unit COMMAND tst_serverprofiles)

qt_add_executable(tst_discoveryregistry
    unit/tst_discoveryregistry.cpp
)

target_link_libraries(tst_discoveryregistry
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME DiscoveryRegistry.Unit COMMAND tst_discoveryregistry)

qt_add_executable(tst_mcpserver
    unit/tst_mcpserver.cpp
)

target_link_libraries(tst_mcpserver
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME McpServer.Unit COMMAND tst_mcpserver)

qt_add_executable(tst_nodequeries
    unit/tst_nodequeries.cpp
    unit/twintestdocument.h
)

target_link_libraries(tst_nodequeries
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME NodeQueries.Unit COMMAND tst_nodequeries)

qt_add_executable(tst_typequeries
    unit/tst_typequeries.cpp
    unit/twintestdocument.h
)

target_link_libraries(tst_typequeries
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME TypeQueries.Unit COMMAND tst_typequeries)

qt_add_executable(tst_agenttools
    unit/tst_agenttools.cpp
    unit/twintestdocument.h
)

target_link_libraries(tst_agenttools
    PRIVATE
        OpcUaAgentCore
        Qt6::Test
)

add_test(NAME AgentTools.Unit COMMAND tst_agenttools)

# Integration test of the agent's live sources against the CODESYS-like
# fixture server (port 48460). Read-only towards the server.
qt_add_executable(tst_agentlive
    integration/tst_agentlive.cpp
    integration/plcfixture.h
)

target_link_libraries(tst_agentlive
    PRIVATE
        OpcUaAgentCore
        Qt6::OpcUa
        Qt6::Test
        open62541::open62541
)

add_test(NAME AgentLive.Integration COMMAND tst_agentlive)

qt_add_executable(tst_serverstudioclone
    unit/tst_serverstudioclone.cpp
)

target_link_libraries(tst_serverstudioclone
    PRIVATE
        OpcUaQmlApi
        Qt6::Test
)

add_test(NAME ServerStudioClone.Unit COMMAND tst_serverstudioclone)

# Server Studio host dialog controller and port-conflict handling; starts the real
# OpcUaServerHost and OpcUaServerRuntime with private seams (slot, pipe, PKI, Run key).
qt_add_executable(tst_serverhostcontroller
    unit/tst_serverhostcontroller.cpp
)

target_link_libraries(tst_serverhostcontroller
    PRIVATE
        OpcUaQmlApi
        Qt6::Test
)

target_compile_definitions(tst_serverhostcontroller
    PRIVATE
        OPCUA_SERVER_HOST_PATH="$<TARGET_FILE:OpcUaServerHost>"
        OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverhostcontroller OpcUaServerHost OpcUaServerRuntime)

add_test(NAME ServerHostController.Unit COMMAND tst_serverhostcontroller)

qt_add_executable(tst_opcuaintegration
    integration/tst_opcuaintegration.cpp
)

target_link_libraries(tst_opcuaintegration
    PRIVATE
        Qt6::OpcUa
        Qt6::Test
)

add_test(NAME OpcUa.ExternalIntegration COMMAND tst_opcuaintegration)

# Integration test that launches the headless OpcUaServerRuntime as a fixture
# and drives a real client against it. The runtime path is injected at compile
# time so the test can locate the freshly built executable.
qt_add_executable(tst_serverruntime
    integration/tst_serverruntime.cpp
)

target_link_libraries(tst_serverruntime
    PRIVATE
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverruntime
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverruntime OpcUaServerRuntime)

add_test(NAME ServerRuntime.Integration COMMAND tst_serverruntime)

# Integration test that the runtime binds its endpoint port exclusively
# (a second runtime on a busy port exits with code 5).
qt_add_executable(tst_runtimeport
    integration/tst_runtimeport.cpp
)

target_link_libraries(tst_runtimeport
    PRIVATE
        Qt6::Network
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_runtimeport
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_runtimeport OpcUaServerRuntime)

add_test(NAME RuntimePort.Integration COMMAND tst_runtimeport)

# Integration test that the runtime builds its address space from a .uaserver
# project and a client can browse the designed nodes.
qt_add_executable(tst_serverprojectruntime
    integration/tst_serverprojectruntime.cpp
)

target_link_libraries(tst_serverprojectruntime
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverprojectruntime
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverprojectruntime OpcUaServerRuntime)

add_test(NAME ServerProjectRuntime.Integration COMMAND tst_serverprojectruntime)

# Integration test of the headless snapshot runner against the runtime.
qt_add_executable(tst_snapshotrunner
    integration/tst_snapshotrunner.cpp
)

target_link_libraries(tst_snapshotrunner
    PRIVATE
        OpcUaCliCore
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_snapshotrunner
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_snapshotrunner OpcUaServerRuntime)

add_test(NAME SnapshotRunner.Integration COMMAND tst_snapshotrunner)

# Integration test of the opcuamanager-cli executable against the runtime.
qt_add_executable(tst_cli
    integration/tst_cli.cpp
)

target_link_libraries(tst_cli
    PRIVATE
        ServerHostCore
        ServerProjectCore
        Qt6::Network
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_cli
    PRIVATE
        OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
        OPCUA_SERVER_HOST_PATH="$<TARGET_FILE:OpcUaServerHost>"
        OPCUA_CLI_PATH="$<TARGET_FILE:opcuamanager-cli>"
)

add_dependencies(tst_cli OpcUaServerRuntime OpcUaServerHost opcuamanager-cli)

add_test(NAME Cli.Integration COMMAND tst_cli)

# Integration test of the MCP server over stdio (opcuamanager-cli mcp).
qt_add_executable(tst_mcp
    integration/tst_mcp.cpp
    integration/plcfixture.h
)

# open62541 runs the CODESYS-like fixture of the live find test (port 48461).
target_link_libraries(tst_mcp
    PRIVATE
        Qt6::Test
        open62541::open62541
)

target_compile_definitions(tst_mcp
    PRIVATE
        OPCUA_CLI_PATH="$<TARGET_FILE:opcuamanager-cli>"
)

add_dependencies(tst_mcp opcuamanager-cli)

add_test(NAME Mcp.Integration COMMAND tst_mcp)

# Integration test of the static twin: CODESYS-like fixture -> CLI snapshot ->
# twin project served by OpcUaServerRuntime -> Qt OPC UA client.
qt_add_executable(tst_twinruntime
    integration/tst_twinruntime.cpp
    integration/plcfixture.h
)

target_link_libraries(tst_twinruntime
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
        open62541::open62541
)

target_compile_definitions(tst_twinruntime
    PRIVATE
        OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
        OPCUA_CLI_PATH="$<TARGET_FILE:opcuamanager-cli>"
)

add_dependencies(tst_twinruntime OpcUaServerRuntime opcuamanager-cli)

add_test(NAME TwinRuntime.Integration COMMAND tst_twinruntime)

# Integration test for the Security Test Lab: authentication enforcement and
# encrypted-endpoint advertisement.
qt_add_executable(tst_serversecurity
    integration/tst_serversecurity.cpp
)

target_link_libraries(tst_serversecurity
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serversecurity
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serversecurity OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerSecurity.Integration COMMAND tst_serversecurity)

# Integration test for live diagnostics and the kill/reconnect workflow.
qt_add_executable(tst_serverdiagnostics
    integration/tst_serverdiagnostics.cpp
)

target_link_libraries(tst_serverdiagnostics
    PRIVATE
        Qt6::Network
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverdiagnostics
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverdiagnostics OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerDiagnostics.Integration COMMAND tst_serverdiagnostics)

# Integration test that a simulated variable's value changes propagate through
# an ordinary subscription.
qt_add_executable(tst_serversimulation
    integration/tst_serversimulation.cpp
)

target_link_libraries(tst_serversimulation
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serversimulation
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serversimulation OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerSimulation.Integration COMMAND tst_serversimulation)

# Integration test that behavior rules write their targets on client writes.
qt_add_executable(tst_serverrules
    integration/tst_serverrules.cpp
)

target_link_libraries(tst_serverrules
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverrules
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverrules OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerRules.Integration COMMAND tst_serverrules)

# Integration test that the recursive clone browser captures the full subtree.
qt_add_executable(tst_serverclonebrowse
    integration/tst_serverclonebrowse.cpp
)

target_link_libraries(tst_serverclonebrowse
    PRIVATE
        OpcUaCore
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverclonebrowse
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverclonebrowse OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerCloneBrowse.Integration COMMAND tst_serverclonebrowse)

# Integration test of the clone traversal against an in-process open62541 server
# (large address space, multiple references, unreadable values, limits).
qt_add_executable(tst_clonetraversal
    integration/tst_clonetraversal.cpp
)

target_link_libraries(tst_clonetraversal
    PRIVATE
        OpcUaCore
        OpcUaQmlApi
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
        open62541::open62541
)

target_compile_definitions(tst_clonetraversal
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_clonetraversal OpcUaServerRuntime)

add_test(NAME CloneTraversal.Integration COMMAND tst_clonetraversal)

# Integration test for custom enumeration data types.
qt_add_executable(tst_serverenum
    integration/tst_serverenum.cpp
)

target_link_libraries(tst_serverenum
    PRIVATE
        ServerProjectCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverenum
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverenum OpcUaServerRuntime appOpcUaManager)

add_test(NAME ServerEnum.Integration COMMAND tst_serverenum)

# Integration test for the two-stage network scanner against the headless runtime,
# a silent TCP listener, and a closed port on 127.0.0.1.
qt_add_executable(tst_networkscanner
    integration/tst_networkscanner.cpp
)

target_link_libraries(tst_networkscanner
    PRIVATE
        OpcUaCore
        Qt6::Test
)

target_compile_definitions(tst_networkscanner
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_networkscanner OpcUaServerRuntime)

add_test(NAME NetworkScanner.Integration COMMAND tst_networkscanner)

qt_add_executable(tst_qml
    qml/tst_qml.cpp
)

target_sources(tst_qml
    PRIVATE
        qml/tst_attributes.qml
        qml/tst_dataview.qml
        qml/tst_diagnostics.qml
        qml/tst_layoutstate.qml
        qml/tst_trend.qml
        qml/tst_treedrag.qml
        qml/tst_menubar.qml
        qml/README.md
)

target_compile_definitions(tst_qml
    PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml"
)

target_link_libraries(tst_qml
    PRIVATE
        Baseplugin
        OpcUaCore
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickTest
)

add_test(NAME OpcUaManager.QmlSmoke COMMAND tst_qml)
set_tests_properties(OpcUaManager.QmlSmoke PROPERTIES
    ENVIRONMENT "QML2_IMPORT_PATH=${QT_QML_OUTPUT_DIRECTORY}"
)

# Integration test of the host's runtime supervisor (deploy, fallback, backoff)
# against the real OpcUaServerRuntime.
qt_add_executable(tst_runtimesupervisor
    integration/tst_runtimesupervisor.cpp
)

target_link_libraries(tst_runtimesupervisor
    PRIVATE
        ServerHostCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_runtimesupervisor
    PRIVATE OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_runtimesupervisor OpcUaServerRuntime)

add_test(NAME RuntimeSupervisor.Integration COMMAND tst_runtimesupervisor)

# Integration test of OpcUaServerHost.exe (control pipe, deploy, single instance,
# stop and kill-on-close) against the real host and runtime executables.
qt_add_executable(tst_serverhost
    integration/tst_serverhost.cpp
)

target_link_libraries(tst_serverhost
    PRIVATE
        ServerHostCore
        Qt6::OpcUa
        Qt6::Test
)

target_compile_definitions(tst_serverhost
    PRIVATE
        OPCUA_SERVER_HOST_PATH="$<TARGET_FILE:OpcUaServerHost>"
        OPCUA_SERVER_RUNTIME_PATH="$<TARGET_FILE:OpcUaServerRuntime>"
)

add_dependencies(tst_serverhost OpcUaServerHost OpcUaServerRuntime)

add_test(NAME ServerHost.Integration COMMAND tst_serverhost)
