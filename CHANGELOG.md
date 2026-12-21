<!--
SPDX-FileCopyrightText: Copyright (C) 2025-2026 OpcUaManager Project
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Changelog

All notable changes to **OPC UA Manager** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html)
(`MAJOR.MINOR.PATCH`).

The product version is defined in exactly one place — `packaging/product.json`
(`version`). From there it flows automatically to the Help&nbsp;>&nbsp;About dialog,
the Windows executable metadata, the bundled documentation, and the installer and
update repository. To cut a release, bump that single field, then rebuild and run
`packaging/release.ps1`.

## [Unreleased]

## [1.7.3] - 2026-12-21

### Fixed
- **Static twin**: children are served in the source's browse order (the declaration order
  on CODESYS) instead of the snapshot file's alphabetical browse-path order. The twin report
  names, with counts, the nodes whose order cannot be reproduced: nodes without a captured
  browse position (snapshots of format 1, template copies of the *Fast* strategy), parents
  with more than 16 children of one reference type (open62541 orders those by NodeId hash)
  and parents whose children alternate between reference types.

### Changed
- **Snapshot diff** compares `browseIndex` when both snapshots carry it, so a changed child
  order is reported. Diffs of a PLC against a twin built by an older version therefore list
  order changes.
- **Assistant tools**: `browse` and `describe_node` answer `order`: `"browse"` when the
  children are listed in the server's order, `"file"` when some have no captured position and
  follow by browse path instead.

## [1.7.2] - 2026-12-14

### Changed
- **Maintenance Tool**: *OPC UA Manager* can be cleared under *Add or remove components*; after
  a confirmation the tool removes the program completely, like *Remove all components* (its
  button then reads *Uninstall*). Before,
  the component was mandatory without a check box, so the page offered no way to remove it.
  Its description there says what clearing it does; the page's long subtitle, which ran under
  the product name of the header, is no longer shown.

### Fixed
- **Installer**: the check box of the optional *Windows Firewall rule* component was not drawn
  while unchecked, so the component could not be selected and *Next* stayed disabled under
  *Add or remove components*; the current row no longer shows an accent bar that looked like a
  misplaced check box next to *OPC UA Manager*, and the check mark of a selected row stays
  visible.
- **Maintenance Tool**: an update now also refreshes the Maintenance Tool's own wizard
  configuration, so it shows the current version in its title and the current style; it kept
  the configuration of the first installation before.

## [1.7.1] - 2026-12-14

### Changed
- **Installer**: the Windows Firewall rule for the OPC UA server is now an optional component,
  *Windows Firewall rule*. It can be selected during installation, and added or removed later
  in the Maintenance Tool under *Add or remove components*; version 1.7.0 offered it only as a
  checkbox on a new installation, so an updated installation could not get it. A rule chosen
  with the 1.7.0 installer is kept.

## [1.7.0] - 2026-12-14

### Added
- **Autostart server**: *Server Studio > Autostart server…* deploys the open server project
  or static twin to a background host, `OpcUaServerHost.exe`, which keeps it running without
  a window while the user is logged on and, with *Start at logon*, starts it at every logon
  (per user, no administrator rights, not a Windows service). A failed runtime is restarted
  with increasing delays; a deployed project that fails to start is replaced by the previous
  one, with a warning that stays until it is dismissed. The dialog shows the live state,
  starts, stops and restarts the host, and opens the endpoint in the client.
- **Command line**: `opcuamanager-cli host` with `status`, `deploy`, `start`, `stop`,
  `restart`, `clear-warning` and `autostart on|off`.
- **Installer**: an option (off by default) that allows the OPC UA server through Windows
  Firewall; the host is stopped before an update or uninstall, and uninstalling removes the
  logon entry and the firewall rule.
- **Finding servers from an assistant**: the MCP server has a `discover` tool that searches
  the local networks, or a range named by the user, for OPC UA servers. A server found this
  way can be connected for the session and, on request, remembered in `servers.json`.
  `opcuamanager-cli discover` runs the same search once.
- **Server snapshot**: the OPC Binary type dictionaries of the server are captured with the
  snapshot, always with their content, and compared by `diff`.
- **Static twin**: the captured type dictionaries are published unchanged, with the references
  that tell which description belongs to which structure.
- **Manual**: the autostart server, finding servers from an assistant, static twins and type
  dictionaries are described in all six languages.

### Changed
- The OPC UA server refuses to start on a port that another program holds on IPv4 or IPv6.
  Server Studio names the conflict when the autostart server holds the port and offers to
  stop it.
- A portable copy keeps the certificates of its servers in its own `data` folder; existing
  ones are copied there on first use.
- The UI-language selectors (launcher and Settings) and the active-language indicator in
  the top bar show the upper-case ISO 639-1 language code (EN, DE, FR, IT, RU, UK) instead
  of a country flag; the country-flag images were removed.

### Fixed
- **Static twin**: structures that contain two-dimensional arrays, and two-dimensional arrays
  of structures, are read and written as a whole. A structure whose values changed while the
  snapshot was taken is no longer served by its members only.

## [1.6.0] - 2026-12-08

### Added
- **Command-line client** `opcuamanager-cli.exe`, installed next to the application (installer
  and portable ZIP). Commands: `endpoints`, `snapshot`, `diff` (compares two snapshots by
  namespace URI and identifier), `twin`, `find`, `describe`, `describe-type`, `read` and
  `export`. Every command prints one JSON object; exit codes 0 (done), 1 (incomplete or
  differences), 2 (error), 3 (cancelled with Ctrl+C). Passwords are read from standard input
  only.
- **MCP server for AI assistants**: `opcuamanager-cli mcp` lets an assistant such as Claude
  Code, Codex or OpenCode browse, search, describe and read OPC UA servers and snapshot files,
  read-only. It reaches only the servers listed in `servers.json`, takes passwords only from
  environment variables, never writes values or calls methods, and exports only into the
  exports folder or a configured `writeDirs` folder.
- **Static twin**: *Server Studio > New Twin…* builds a server project from a snapshot that
  serves the captured address space with its original NodeIds, data types, structure layouts
  and values.
- **Manual**: new page *Command Line and Agent Access* in all six languages, with registration
  examples for Claude Code, Codex and OpenCode; the GitHub Wiki mirror now renders code
  blocks.

### Changed
- **Server snapshot**: format version 2 records the outcome of every requested attribute and
  browse, the browse order, children cut by the node limit, ancestors, the server's operation
  limits, the session identity and the type catalog of the referenced data types. A strict
  traversal is the default in the GUI and on the command line, and a snapshot is complete only
  when every node and attribute was captured.
- Browsing uses open62541 directly when the session allows it and falls back to Qt OPC UA;
  refused Browse requests are split instead of failing.

### Fixed
- A crash when two OPC UA sessions were open in one process and the second was closed (for
  example two live sources of the MCP server): the shared backend plugin was deleted twice.
- A failed browse is no longer recorded as a node without children.

## [1.5.0] - 2026-11-26

### Added
- **Server snapshot**: *Project > Save Server Snapshot…* writes a read-only record of the
  connected server's address space to a `*.uasnapshot.json` file — original NodeIds and
  namespaces, data types with their base types, ValueRank, ArrayDimensions, access levels,
  typed values with status and timestamps, the server's identity and whether the browse was
  complete. Scope: the Objects folder, the selected node with its subtree, or the whole
  server; values, node limit and array elements are selectable. Nodes are sorted by browse
  path so two snapshots compare with a text diff.
- **Clone to Server Studio**: a progress dialog shows the captured and pending nodes and
  can cancel the clone; a cancelled clone leaves the current server project unchanged.
  The clone dialog offers a node limit of 50 000, 200 000 (default) or 1 000 000 nodes.
  It also limits the elements cloned per array (first 10 by default, first 100, or all):
  a large array such as a 1000-row recipe table of structures holds most nodes of a PLC,
  and the clone report names the limited arrays.
  With all elements, an array of structures that follows the CODESYS NodeId pattern
  `<array>[index]` is cloned from its first element: only that element is browsed, the
  members of the others are derived from it, take its data types and array shapes, and
  are confirmed by reading their values (many per request; a snapshot still reads every
  attribute), and an element that differs is browsed on its own. Read requests are sized
  from the server's MaxNodesPerRead (up to 64 variables per request).
- **Server Studio**: structure data types. A structure variable references its
  structure type and has its members as child nodes (the way CODESYS publishes them);
  the runtime serves the type as a `Structure` subtype. Variables may be
  multi-dimensional arrays with `ArrayDimensions` (for example `Int32[2,3]`). The tree and
  the property editor show these types, and NodeSet2 export/import keeps them. Projects
  that use them are saved as `.uaserver` format version 2; all other projects stay
  version 1.

### Fixed
- **Clone to Server Studio**: an incomplete clone is no longer reported as complete. The
  browse no longer stops at 5000 nodes or after a fixed 30 seconds: it is bounded by
  the chosen node limit, a depth of 64 and 30 seconds without a server response (there is
  no overall time limit), and a dialog and the status message name the limit or timeout
  that ended it and the nodes that could not be read or browsed. Members of a structure
  or array are now found even when the structure's own value cannot be read, attribute
  reads are batched, and at most a few requests are sent to the server at a time. The
  value of a structure variable is no longer read, only its members, so a large PLC no
  longer encodes the same nested data once per nesting level. On a busy PLC, data type
  lookups during the clone are retried instead of giving up after 15 seconds, and a type
  that still cannot be determined leaves its variables without a value (reported as
  incomplete) instead of reading what may be a large structure. The progress dialog shows
  where the clone waits: browsing, metadata or value reads, or data type lookups.
- **Clone to Server Studio**: much faster on large PLCs. A variable of a simple scalar type
  is no longer browsed for children once a sample of 200 variables of the same kind had
  none (on a CODESYS PLC about nine in ten nodes; each browse cost a round trip), and the
  values travel in the same read requests as the variable metadata again. Structures,
  arrays and variables of unknown type are always browsed. The log line every 30 seconds
  shows the number and average latency of browse and read requests.
- **Clone to Server Studio**: a CODESYS structure that contains a function block instance,
  for which the server provides no type, is cloned as a structure with all its members
  instead of being reported as a failed read; the property editor states that the server
  did not provide its type.
- **Clone to Server Studio**: variable data types are now resolved through the source
  server's type hierarchy instead of falling back to `Int32` for every type outside the
  standard built-ins. CODESYS IEC aliases such as `STRING` and `UINT`, and standard
  subtypes such as `Duration`, `UtcTime` and `LocaleId`, keep their OPC UA base type
  (`String`, `UInt16`, `Double`, …) and their values. Date/time values and unresolvable
  types become `String` variables, and the status message reports how many variables use
  such a substitute type.
- **Clone to Server Studio**: structures are cloned as structures of their original type
  (named after the server's DataType, for example `ST_HMI_Button`) instead of `String`,
  arrays of structures as arrays of that type, and arrays keep their rank and
  dimensions. One-element arrays (such as `ServerArray`) are no longer split into
  characters, and a value that could not be read stays empty instead of becoming `0`.
- **Server Studio**: the property editor of the selected node scrolls inside its panel;
  in a small window its fields no longer overlap the Security section below.

## [1.4.1] - 2026-11-24

Patch release for the update check.

### Fixed
- **Check for updates dialog**: the dialog showed two *Close* buttons; it now
  shows a single *Close* button next to *Check again*.

## [1.4.0] - 2026-11-10

Feature release for the Data View: rows with the same name can be told apart
at a glance, and the columns can be arranged the way you work.

### Added
- **Context column**: right after Display Name, it shows where each variable
  lives, in IEC notation starting at the GVL or program — for example
  `V_HMI.astTestPrepContainer[1].stRefOffset` — so rows with the same name,
  such as the `value` member of every element of an array of structures, can
  be told apart. A narrow column keeps the end of the path visible, the full
  node path is shown on hover, and sorting treats array indexes as numbers
  (`[2]` before `[10]`).
- **Movable columns**: drag the middle of a column header to the left or
  right to change the column order; dragging near its edge still resizes the
  column. A marker shows where the column will land, and the row number stays
  first. Copying rows and CSV export follow the visible order.
- **Column layout for new projects**: the column order, visibility, and
  widths you arrange are saved with the project and also become the starting
  layout of every new project, so the columns do not have to be arranged
  again after a restart.

### Changed
- **Row numbers and sorting**: `#` is the number of the row in the order the
  variables were added and stays with its row when the table is sorted;
  sorting by `#` restores that order. New rows are always appended at the end,
  and the sort is no longer saved in the project, so a project always opens
  in the order the rows were added.
- **Calmer table**: name, value, and status keep their full strength, while
  the reference columns — row number, context, data type, interval,
  timestamps, node path, node id, and server — are drawn muted, like the
  second column of the Attributes panel. A row still waiting for its first
  value dims its primary columns only.

### Fixed
- **Discard when quitting**: answering *Discard* in the unsaved-changes prompt
  now quits the application instead of showing the prompt again. The same
  applies when quitting to install an update.

## [1.3.1] - 2026-10-08

Patch release that completes the interface zoom.

### Added
- **Zoom with the mouse wheel**: holding `Ctrl` while turning the wheel zooms
  in (away from you) or out (towards you), one step per notch, on every screen
  and over any list, table or tree. High-resolution wheels and touchpads step
  once per notch-equivalent instead of jumping through all levels. The wheel
  without `Ctrl` still scrolls as before.

## [1.3.0] - 2026-10-07

Feature release for a personal workspace: the application now opens the way
you left it — same theme, same zoom, same window and pane layout.

### Added
- **Interface zoom** like the page zoom of a web browser: `Ctrl++` (also
  `Ctrl+=`), `Ctrl+-` and `Ctrl+0` on every screen, plus a **View > Zoom**
  submenu. Steps go from 50% to 200%. Layouts reflow instead of being cut off,
  and menus, dialogs and tooltips scale too. The status bar shows the zoom
  when it is not 100% (click to reset), and a short badge confirms each
  change. The zoom is remembered between sessions.
- **Color theme on the start page**: a theme selector next to the language
  offers *System*, *Light* and *Dark*. *System* follows the Windows light or
  dark mode. The workspace opens in the chosen theme, and the choice is
  remembered between sessions.
- **The window and pane layout is restored at the next start**: the window
  size, position and state (normal, maximized or full screen), the widths of
  Address Space, Data View and Attributes, the split between Address Space and
  the segments, and the split inside the Attributes panel. A window last shown
  on a monitor that is no longer connected opens on the primary screen.
- **Full screen mode** with **View > Full Screen** or `F11`; pressing it again
  returns to the normal or maximized window.

### Changed
- The **View** menu theme switch now stores an explicit light or dark choice,
  so the theme no longer resets to the Windows setting at the next start.
- Dialogs of the main window are centered and sized for the current zoom.

### Documentation
- The user manual (all languages) describes choosing the color theme on the
  start page, the interface zoom, full screen mode, and which window and pane
  settings are remembered between sessions.

## [1.2.0] - 2026-10-03

Feature release for working with monitored values: highlighted values,
drag and drop into the Data View, copyable attributes, and a refreshed look
with the teal accent in both themes.

### Added
- The **Value** column of the Data View is colored like the structured Value
  panel: strings, booleans and numbers each in their own color, following the
  light or dark theme. Array elements are colored one by one. The displayed
  text, tooltip, copy, CSV export and sorting still use the plain value.
- Nodes can be dragged from the address space and from segment trees into the
  Data View. A preview with the node icon and name follows the pointer. On a
  touch screen a long press starts the drag, while a plain swipe still scrolls
  the tree. Nodes already in the Data View are refused.
- Attribute names and values in the **Attributes** panel can be selected with
  the mouse and copied with `Ctrl+C`; `Ctrl+A` selects a whole field.
- The address space and segment trees scroll horizontally, so deep branches
  and long display names are no longer cut off.

### Changed
- The interface uses the teal accent sparingly in both themes. Pane headers,
  the menu bar and dividers get teal-tinted neutral colors instead of plain
  white in the light theme, and pane titles have stronger contrast.
- The status bar shows the connection state: a teal line and tint when
  connected, amber while connecting, neutral when offline.
- The open menu title, highlighted menu items, the selected tree node, the
  highlighted Data View row and the Server Studio selection share one teal
  highlight. Split handles turn teal while hovered.
- The Data View and the Attributes panel no longer shade every other row.

### Fixed
- Dragging a node into the Data View did nothing; the drop was never
  delivered.
- Removing rows from the Data View left the matching tree checkboxes checked,
  so a removed node could not be added again by drag and drop.
- Clicking a row in the Data View did not highlight it.
- After switching to the light theme the Value column kept the pale
  dark-theme colors.
- `Ctrl+C` in the Attributes panel and in the structured value view copied the
  node id instead of the selected text.

### Documentation
- The user manual (all languages) explains how to add variables to the Data
  View: with the tree check box or by drag and drop, including the long press
  on touch screens, and what happens to duplicates and removed rows. It also
  mentions copying text from the Attributes panel.

### Build and release
- Changing the version in `packaging/product.json` now triggers a CMake
  reconfigure, so an incremental build no longer keeps the old version in the
  executable metadata.
- Fixed MSVC warning C4804 in the trend model.

## [1.1.0] - 2026-09-30

Feature release: finding OPC UA servers on the network, and reliable
connections to remote servers that report their own host name.

### Added
- **Scan network…** in the connection form: scans the IPv4 subnets this PC is
  connected to (or a range typed as `10.10.1.0/24`, `10.10.1.1-254`,
  `10.10.1.5-10.10.1.40` or a single address) for OPC UA servers. Only port
  `4840` is checked by default; further ports can be entered as a list or
  range. One scan covers at most 1024 addresses and 16 ports.
- The scan result table shows each server's name, security policies and
  supported logins while the scan runs; open ports that do not answer as an
  OPC UA server are shown dimmed. Double-clicking a server (or **Use**) puts
  its address into the connection form and requests its endpoints
  automatically.
- Scanning is possible while a session is connected; using a scanned server
  requires disconnecting first.
- The **Discovery URL** field lists the ten most recently connected server
  addresses (without user credentials).

### Fixed
- Connecting to remote servers that advertise their own host name (for
  example a PLC panel reached at `opc.tcp://10.10.1.2:4840` that reports
  `opc.tcp://AOPT690:4840`) failed with an empty endpoint list. The client now
  keeps using the address it actually reached, lists duplicated endpoints
  once, and explains when an entered host name cannot be resolved.
- Reopening a project whose stored endpoint differs from the current list only
  in the endpoint host now selects the same endpoint (security policy, mode
  and login) instead of silently falling back to the first one.

### Documentation and translations
- The user manual (all languages) describes the network scanner and the
  host-name case in Troubleshooting.
- All new texts are translated into German, English (UK), French, Italian,
  Russian and Ukrainian.
- Seven messages of the update dialog that were still shown in English in every
  language are now translated.

### Build and release
- The CI and release workflows extract the Qt archives with 7-Zip, because the
  current Python archive library rejects the Qt WebView package.

## [1.0.2] - 2026-09-30

Bug-fix release for the menu icons introduced in 1.0.1.

### User interface
- Submenu entries (OPC UA, Open Recent, Value Format, Toolbars) showed their
  icons at twice the size of the other menu items; all menu icons now have
  the same size.
- The menu bar titles are text-only again; icons are shown only inside the
  dropdown menus and submenus.

## [1.0.1] - 2026-09-30

Maintenance release: menu icons, clearer installer tooling, installation
guidance for unsigned builds, and a more robust release build.

### User interface
- Menu bar titles, menu items and submenus show Material Symbols icons; the
  icons follow the light/dark theme.

### Windows distribution
- The Maintenance Tool and `Setup.exe` use their own icon, so they are no
  longer mistaken for the application.
- `packaging/release.ps1` resolves `git.exe` on every build and passes it to
  CMake, so a Git for Windows update no longer breaks the open62541 download
  with a stale cached path.
- Release binaries are not code-signed yet; the SignPath integration stays
  dormant until the project is accepted, and releases are published unsigned.

### Documentation
- README, download page and user manual (all languages) explain every way to
  install (installer, portable ZIP, build from source), how to verify the
  SHA-256 checksum, and how to handle Windows SmartScreen for unsigned builds.
- The user manual is also published to the GitHub Wiki.

### Project
- Security policy (`SECURITY.md`) and Dependabot updates for GitHub Actions.

## [1.0.0] - 2026-09-15

First stable release. OPC UA Manager is a Qt&nbsp;6 desktop application for
browsing, testing, and simulating OPC UA servers, pairing an OPC UA client with a
built-in server studio.

### OPC UA client
- Connect to an OPC UA server (discovery, endpoint selection, anonymous /
  username-password / certificate identities) with the network work on a dedicated
  worker thread.
- Browse the address space with lazy child fetching; inspect node attributes.
- Read, write, and subscribe to variables; live values in the Data View with
  sorting, filtering, and per-row controls.
- Plot selected variables as trends.
- Decode structured (CODESYS-style) values by browsing the instance subtree.
- Persist monitored nodes in a local SQLite database.

### OPC UA Server Studio
- Design an OPC UA server address space (`.uaserver` projects) and run it as a
  separate headless process embedding open62541.
- Security Test Lab: None and Basic256Sha256 endpoints, a self-signed server
  certificate in an independent PKI, anonymous and username/password access, and
  real server-side certificate trust (trust list + rejected store + UI).
- Live runtime diagnostics over a local channel, with kill/reconnect failure
  testing.
- Value simulation (counter, toggle, random, sine, ramp) writing real data-change
  notifications.
- Custom enumeration data types; model-level NodeSet2 import and export.
- Clone the address space of a connected server into a new server project, carrying
  current client values.
- Open the running local server directly in the built-in client.

### User interface and languages
- Multilingual UI (English, German, Russian, Ukrainian) with live language
  switching and per-user persistence; country-flag indicators in the language
  selector and the top bar.

### Help and documentation
- Integrated, offline, versioned documentation (QDoc): a per-language user +
  developer guide (EN/DE/RU/UK) plus the C++/QML API reference, cross-linked.
- Help&nbsp;>&nbsp;Documentation opens the docs in an embedded viewer, served over a
  local loopback HTTP server; the online Qt reference opens in the same view.
- The documentation follows the application light/dark theme and uses the
  application's Teal accent.

### Licensing and About
- Help&nbsp;>&nbsp;About dialog with version, build, toolchain, and third-party
  license information; GPL-3.0-or-later licensing infrastructure (LICENSES/, NOTICE,
  THIRD-PARTY notices, REUSE).

### Windows distribution
- Reproducible release pipeline (`packaging/release.ps1`) producing a Qt Installer
  Framework installer, a portable ZIP, and an update repository from one canonical
  deployment.
- All product identity and the version come from the single source
  `packaging/product.json`; installed-vs-portable data locations are handled by
  `AppPaths`.

[1.7.3]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.7.3
[1.7.2]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.7.2
[1.7.1]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.7.1
[1.7.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.7.0
[1.6.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.6.0
[1.5.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.5.0
[1.4.1]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.4.1
[1.4.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.4.0
[1.3.1]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.3.1
[1.3.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.3.0
[1.2.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.2.0
[1.1.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.1.0
[1.0.2]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.0.2
[1.0.1]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.0.1
[1.0.0]: https://github.com/SEB103/QtOpcUaManager/releases/tag/v1.0.0
