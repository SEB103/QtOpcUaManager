# Qt Core only application path helpers (portable/installed data layout).
# Shared by the GUI client and the windowless server host, which must not link
# the Qt OPC UA / SQL stack.
qt_add_library(AppCore STATIC)

target_sources(AppCore
    PRIVATE
        core/apppaths.cpp
        core/apppaths.h
)

target_include_directories(AppCore
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE
        "${CMAKE_BINARY_DIR}/generated"
)

target_link_libraries(AppCore
    PUBLIC
        Qt6::Core
)

# OPC UA worker/service layer and the reusable tree model.
qt_add_library(OpcUaCore STATIC)

target_sources(OpcUaCore
    PRIVATE
        core/addressspacesnapshot.cpp
        core/addressspacesnapshot.h
        core/browseprovider.h
        core/cloneattributes.cpp
        core/cloneattributes.h
        core/clonebrowser.cpp
        core/clonebrowser.h
        core/datatyperesolver.cpp
        core/datatyperesolver.h
        core/diagnosticslevel.h
        core/directbrowseconnection.cpp
        core/directbrowseconnection.h
        core/directbrowseprovider.cpp
        core/directbrowseprovider.h
        core/iprange.cpp
        core/iprange.h
        core/networkscanner.cpp
        core/networkscanner.h
        core/networkscanresult.h
        core/opcuaaccesslevel.h
        core/open62541convert.cpp
        core/open62541convert.h
        core/opcuaendpointaddress.cpp
        core/opcuaendpointaddress.h
        core/opcuanodedata.h
        core/opcuaservice.cpp
        core/opcuaservice.h
        core/opcuastatushint.cpp
        core/opcuastatushint.h
        core/opcuavaluedata.h
        core/opcuavaluetext.cpp
        core/opcuavaluetext.h
        core/opcuavaluetree.h
        core/qtbrowseprovider.cpp
        core/qtbrowseprovider.h
        core/snapshotdiff.cpp
        core/snapshotdiff.h
        core/snapshotcompleteness.cpp
        core/snapshotcompleteness.h
        core/snapshotrequest.cpp
        core/snapshotrequest.h
        core/snapshotvaluecodec.cpp
        core/snapshotvaluecodec.h
        core/twinfactsreader.cpp
        core/twinfactsreader.h
        core/typecatalogreader.cpp
        core/typecatalogreader.h
        core/typedictionaryreader.cpp
        core/typedictionaryreader.h
        core/structurednodereader.cpp
        core/structurednodereader.h
        models/attributesmodel.cpp
        models/attributesmodel.h
        models/dataaccessmodel.cpp
        models/dataaccessmodel.h
        models/dataviewfiltermodel.cpp
        models/dataviewfiltermodel.h
        models/nodecontext.cpp
        models/nodecontext.h
        models/logfiltermodel.cpp
        models/logfiltermodel.h
        models/logmodel.cpp
        models/logmodel.h
        models/networkscanmodel.cpp
        models/networkscanmodel.h
        models/opcuamodel.cpp
        models/opcuamodel.h
        models/structuredvalueformatter.cpp
        models/structuredvalueformatter.h
        models/trendmodel.cpp
        models/trendmodel.h
        models/treeitem.cpp
        models/treeitem.h
        models/valuehighlight.cpp
        models/valuehighlight.h
        persistence/nodedatabase.cpp
        persistence/nodedatabase.h
        project/projectdata.h
        project/projectserializer.cpp
        project/projectserializer.h
)

target_include_directories(OpcUaCore
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE
        "${CMAKE_BINARY_DIR}/generated"
)

target_link_libraries(OpcUaCore
    PUBLIC
        AppCore
        Qt6::Core
        Qt6::Network
        Qt6::OpcUa
        Qt6::Sql
    PRIVATE
        # The traversal's own Browse session (Browse/BrowseNext only). The
        # target is defined in runtime/; separate modules keep this static copy
        # apart from the one inside the Qt OPC UA backend plugin.
        open62541::open62541
)

# Server Studio domain model shared by the GUI editor and the headless runtime.
# Qt6::Core only: no GUI, Quick, Qt OPC UA or open62541 dependency, so the
# runtime can link it without pulling in the client stack.
qt_add_library(ServerProjectCore STATIC)

target_sources(ServerProjectCore
    PRIVATE
        serverproject/clonedatatype.cpp
        serverproject/clonedatatype.h
        serverproject/serverprojectdata.cpp
        serverproject/serverprojectdata.h
        serverproject/serverprojectnodeset.cpp
        serverproject/serverprojectnodeset.h
        serverproject/serverprojectserializer.cpp
        serverproject/serverprojectserializer.h
        serverproject/serverprojectvalidator.cpp
        serverproject/serverprojectvalidator.h
        serverproject/twinmodel.cpp
        serverproject/twinmodel.h
        serverproject/twinproject.cpp
        serverproject/twinproject.h
        serverproject/twinstructure.cpp
        serverproject/twinstructure.h
)

target_include_directories(ServerProjectCore
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(ServerProjectCore
    PUBLIC
        Qt6::Core
)

# Host foundation: slot paths, runtime output parser, slot state and backoff.
# Qt6::Core and Qt6::Network only (no GUI, Quick, Qt OPC UA or SQL).
qt_add_library(ServerHostCore STATIC)

target_sources(ServerHostCore
    PRIVATE
        serverhost/autostart.cpp
        serverhost/autostart.h
        serverhost/backoffschedule.cpp
        serverhost/backoffschedule.h
        serverhost/hostclient.cpp
        serverhost/hostclient.h
        serverhost/hostlaunch.cpp
        serverhost/hostlaunch.h
        serverhost/hostpaths.cpp
        serverhost/hostpaths.h
        serverhost/hostprotocol.h
        serverhost/hostserver.cpp
        serverhost/hostserver.h
        serverhost/hostslot.cpp
        serverhost/hostslot.h
        serverhost/hoststate.cpp
        serverhost/hoststate.h
        serverhost/jobobject.cpp
        serverhost/jobobject.h
        serverhost/rotatinglog.cpp
        serverhost/rotatinglog.h
        serverhost/runtimeoutput.cpp
        serverhost/runtimeoutput.h
        serverhost/runtimesupervisor.cpp
        serverhost/runtimesupervisor.h
)

target_include_directories(ServerHostCore
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(ServerHostCore
    PUBLIC
        Qt6::Core
        Qt6::Network
        AppCore
        ServerProjectCore
)

if(WIN32)
    target_link_libraries(ServerHostCore PRIVATE advapi32)
endif()

# C++ facade exposed to QML as the cppManagerOpcUa context property.
qt_add_library(OpcUaQmlApi STATIC)

target_sources(OpcUaQmlApi
    PRIVATE
        qmlapi/browseprogresstext.cpp
        qmlapi/browseprogresstext.h
        qmlapi/networkscancontroller.cpp
        qmlapi/networkscancontroller.h
        qmlapi/opcuamanager.cpp
        qmlapi/opcuamanager.h
        qmlapi/projectmanager.cpp
        qmlapi/projectmanager.h
        qmlapi/serverhostcontroller.cpp
        qmlapi/serverhostcontroller.h
        qmlapi/servernodemodel.cpp
        qmlapi/servernodemodel.h
        qmlapi/serversnapshotcontroller.cpp
        qmlapi/serversnapshotcontroller.h
        qmlapi/serverruntimecontroller.cpp
        qmlapi/serverruntimecontroller.h
        qmlapi/serverstudio.cpp
        qmlapi/serverstudio.h
        qmlapi/structuredvaluehighlighter.cpp
        qmlapi/structuredvaluehighlighter.h
)

target_include_directories(OpcUaQmlApi
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(OpcUaQmlApi
    PUBLIC
        OpcUaCore
        ServerProjectCore
        ServerHostCore
        Qt6::Core
        Qt6::Gui
        Qt6::Quick
)
